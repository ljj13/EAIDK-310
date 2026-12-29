#include "guard.hpp"
#include <arpa/inet.h>
#include <sys/stat.h>
#include <ostream>
#include <format>

namespace eaidk::gateway {
namespace {
using namespace std::chrono_literals;
bool restore(const Monitor &m,const std::string &dev,const std::string &unit,bool tunnel) {
    auto ctl=[&](Command args){
        args.insert(args.begin(),"/usr/bin/systemctl");
        args.push_back(unit);
        return m.exec(args,5s);
    };
    auto state=ctl({"is-active"});
    if (state.reason!=Stop::exited) return false;
    if (state.out=="active\n" || state.out=="activating\n" || state.out=="reloading\n") return true;
    if (state.out!="failed\n" && state.out!="inactive\n") return false;
    auto enabled=ctl({"is-enabled","--quiet"});
    if (!enabled.ok()) return enabled.reason==Stop::exited && enabled.code==1;
    if (tunnel) {
        auto link=m.exec({"/usr/sbin/ip","link","show","dev",dev},3s);
        if (link.ok()) {
            // Never remove a non-WG device merely because the name matches.
            auto wg=m.exec({"/usr/sbin/ip","-o","link","show","dev",dev,"type","wireguard"},3s);
            if (!wg.ok() || wg.out.empty() || !m.exec({"/usr/sbin/ip","link","delete","dev",dev,"type","wireguard"},3s).ok()) return false;
        } else if (link.reason!=Stop::exited || link.code!=1) return false;
    }
    ctl({"reset-failed"});
    return ctl({"start","--no-block"}).ok();
}
}

int server(const Monitor &m,std::string_view action,const Path &dir,std::ostream &out) {
    require_root();
    if (m.cert.board) return 1;
    if (action!="recover" && action!="apply" && action!="remove") return 2;
    auto dev=m.iface(),wan=m.get("WG_WAN","eth0"),cidr=m.get("WG_BOARD_ADDRESS","10.66.0.2/32");
    auto peer=cidr.substr(0,cidr.find('/'));
    in_addr ip{};
    if (wan==dev || wan.size()>15 || wan.starts_with('-') || wan=="." || wan==".." ||
        wan.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_.-")!=wan.npos ||
        !peer.starts_with("10.66.0.") || peer.contains('\0') || cidr!=peer+"/32" ||
        inet_pton(AF_INET,peer.c_str(),&ip)!=1) return 1;
    if (mkdir(dir.c_str(),0700) && errno!=EEXIST) return 1;
    struct stat st{};
    if (lstat(dir.c_str(),&st) || !S_ISDIR(st.st_mode) || st.st_uid || (st.st_mode&0022)) return 1;
    auto held=lock(dir/"firewall.lock");
    if (action=="remove") return m.exec({"/usr/sbin/nft","destroy","table","inet","wg_eaidk"},3s).ok()?0:1;
    if (action=="recover") {
        if (!restore(m,dev,"wg-quick@"+dev+".service",true) || !restore(m,dev,"wg-eaidk-wstunnel.service",false)) return 1;
        auto table=m.exec({"/usr/sbin/nft","list","table","inet","wg_eaidk"},3s);
        if (table.ok()) {
            out<<"server: dedicated NAT table already present; services requested\n";
            return 0;
        }
        if (table.reason!=Stop::exited || table.code!=1) return 1;
    }
    // One nft transaction: a rejected replacement leaves the old filter intact.
    auto rules=std::format(R"(destroy table inet wg_eaidk
table inet wg_eaidk {{
 chain forward {{
  type filter hook forward priority filter; policy accept;
  iifname "{0}" ip saddr {2} ip daddr {{ 10.0.0.0/8, 100.64.0.0/10, 169.254.0.0/16, 172.16.0.0/12, 192.168.0.0/16 }} counter drop
  iifname "{0}" ip saddr != {2} counter drop
  iifname "{0}" oifname "{1}" ip saddr {2} counter accept
  iifname "{1}" oifname "{0}" ct state established,related counter accept
 }}
 chain postrouting {{
  type nat hook postrouting priority srcnat; policy accept;
  iifname "{0}" oifname "{1}" ip saddr {2} counter masquerade
 }}
}}
)",dev,wan,peer);
    if (!m.exec({"/usr/sbin/nft",rules},5s).ok()) return 1;
    out<<"wg-eaidk-firewall: applied (peer "<<cidr<<", "<<dev<<" -> "<<wan<<")\n";
    return 0;
}
}
