#include "health.hpp"
#include "policy_probe.hpp"
#include <cstdlib>
#include <ctime>
#include <map>
#include <charconv>

namespace eaidk::monitor {
namespace {
string setting(const char *name, const char *fallback) {
    auto value=std::getenv(name);
    return value ? value : fallback;
}

Json connectivity(const Source &s) {
    auto v6=setting("EAIDK_HEALTH_V6_PROBE","https://dns.alidns.com/");
    auto v4=setting("EAIDK_HEALTH_V4_PROBE","https://dns.alidns.com/");
    auto direct=[&](const string &family,const string &url) {
        if (!(url.starts_with("https://") || url.starts_with("http://")) || url.size()>4096) return false;
        // No user curlrc, glob expansion or option parsing of supplied URLs.
        return s.cmd({"curl","-q","-g",family,"-s","-o","/dev/null","-m","8","-w","%{http_code}","--",url}).ok();
    };
    return {{"v6_probe",v6},{"v6_internet",direct("-6",v6)},{"v4_direct",direct("-4",v4)},
            {"proxy_7890",s.cmd({"curl","-q","-s","-o","/dev/null","-m","5","-x","http://127.0.0.1:7890",
                                "-w","%{http_code}","https://www.google.com/generate_204"}).ok()}};
}

Json field(const Json &obj,const char *key) {
    return obj.contains(key) ? obj.at(key) : Json(nullptr);
}
Json tailscale(const Source &s) {
    auto v=s.cmd({"tailscale","version"});
    Json result={{"installed",v.ok()},{"backend_state",nullptr},{"self_online",nullptr},{"self_ip",nullptr},
                 {"controlReachable",nullptr},{"peers_online",nullptr},{"version",nullptr}};
    if (!v.ok()) return result;
    auto version=lines(trim(v.out));
    if (!version.empty()) result["version"]=version.front();
    auto r=s.cmd({"tailscale","status","--json"},30);
    if (!r.ok()) return result;
    auto ts=Json::parse(r.out,nullptr,false);
    if (!ts.is_object()) return result;
    result["backend_state"]=field(ts,"BackendState");
    auto self=field(ts,"Self");
    result["self_online"]=field(self,"Online");
    auto ips=field(self,"TailscaleIPs");
    if (ips.is_array() && !ips.empty()) result["self_ip"]=ips.front();
    result["controlReachable"]=field(field(ts,"ControlHealth"),"reachable");
    auto warnings=field(ts,"Health");
    result["health_warnings"]=warnings.is_array()?warnings:Json::array();
    size_t online=0;
    for (auto &peer : field(ts,"Peer")) if (field(peer,"Online")==true) ++online;
    result["peers_online"]=online;
    return result;
}
Json nftables(const Source &s) {
    auto r=s.cmd({"nft","list","ruleset"},30);
    if (!r.ok()) return {{"ruleset_readable",false}};
    auto rules=lines(r.out);
    auto tables=std::ranges::count_if(rules,[](const string &line){return line.starts_with("table ");});
    return {{"ruleset_readable",true},{"lines",rules.size()},{"tables",tables}};
}
Words routes(const Result &r) {
    Words result;
    if (r.ok()) for (auto &line : lines(r.out)) if (!trim(line).empty()) result.push_back(trim(line));
    return result;
}
}

namespace {
Json number(const string &s) {
    uint64_t n{};
    auto end=s.data()+s.size();
    auto [p,ec]=std::from_chars(s.data(),end,n);
    if (ec!=std::errc{} || p!=end) return nullptr;
    return n;
}
Json unit(const Source &s,const string &name) {
    auto a=s.cmd({"systemctl","is-active",name});
    auto active=trim(a.out), enabled=trim(s.cmd({"systemctl","is-enabled",name}).out);
    if (active.empty()) active=a.code==127?"unknown":"inactive";
    return {{"unit",name},{"active",active},{"enabled",enabled.empty()?"unknown":enabled}};
}
Json diagnostics(const Source &s) {
    if (!s.root) return {{"permission_required",true}};
    // MainPID, ping, sockets and live TLS run serially (5+6+5+6 seconds).
    auto r=s.cmd({"/usr/local/sbin/eaidk-wg","diagnose"},25);
    Json result={{"exit_code",r.code}};
    static const Words allowed={"strict_process","failed_probes","restart_requests","recovery_unix","recoveries",
        "last_failure","tunnel_avg_ms","wss_established","tls_live","tls_disk","leaf_expiry","ca_expiry","expiry_warning_30d"};
    for (auto &line:lines(r.out)) {
        auto pos=line.find('=');
        if (pos==string::npos) continue;
        auto key=line.substr(0,pos);
        if (std::ranges::find(allowed,key)!=allowed.end() ||
            (key.starts_with("tcp_") && key.size()>4 && key.find_first_not_of("0123456789",4)==string::npos))
            result[key]=trim(line.substr(pos+1));
    }
    return result;
}
Json peers(const Source &s,const string &iface,int64_t limit) {
    Json list=Json::array();
    std::map<string,size_t> index;
    auto peer=[&](const string &key)->Json& {
        auto [it,added]=index.emplace(key,list.size());
        if (added) list.push_back({{"public_key",key},{"latest_handshake_unix",nullptr},{"handshake_age_seconds",nullptr},
            {"fresh",false},{"rx_bytes",nullptr},{"tx_bytes",nullptr},{"endpoint",nullptr},{"allowed_ips",Json::array()},
            {"persistent_keepalive_seconds",nullptr}});
        return list.at(it->second);
    };
    // Never request dump/showconf, private keys or preshared keys.
    for (const string &name:Words{"latest-handshakes","transfer","endpoints","allowed-ips","persistent-keepalive"}) {
        auto r=s.cmd({"wg","show",iface,name});
        if (!r.ok()) continue;
        for (auto &line:lines(r.out)) {
            auto c=split(line);
            if (c.size()<2) continue;
            if (name=="endpoints") peer(c[0])["endpoint"]=nullable(c[1]=="(none)"?"":c[1]);
            else if (name=="allowed-ips") {
                auto values=trim(line.substr(line.find(c[0])+c[0].size()));
                Words ips;
                for (size_t i=0;i<values.size();) {
                    auto end=values.find(',',i);
                    if (i!=end) ips.push_back(values.substr(i,end-i));
                    if (end==string::npos) break;
                    i=end+1;
                }
                peer(c[0])["allowed_ips"]=ips;
            } else if (name=="transfer") {
                if (c.size()!=3 || number(c[1]).is_null() || number(c[2]).is_null()) continue;
                auto &p=peer(c[0]);
                p["rx_bytes"]=number(c[1]); p["tx_bytes"]=number(c[2]);
            } else if (c.size()==2 && !number(c[1]).is_null()) {
                auto &p=peer(c[0]);
                if (name=="persistent-keepalive") p["persistent_keepalive_seconds"]=number(c[1]);
                else if (number(c[1])!=0) p["latest_handshake_unix"]=number(c[1]);
            }
        }
    }
    auto now=static_cast<uint64_t>(s.snapshot_time<0?std::time(nullptr):s.snapshot_time);
    for (auto &p:list) if (!p["latest_handshake_unix"].is_null()) {
        auto stamp=p["latest_handshake_unix"].get<uint64_t>();
        auto age=now-std::min(now,stamp);
        p["handshake_age_seconds"]=age;
        p["fresh"]=stamp<=now && limit>=0 && age<=static_cast<uint64_t>(limit) &&
            p["rx_bytes"].is_number_unsigned() && p["rx_bytes"].get<uint64_t>()>0 &&
            p["tx_bytes"].is_number_unsigned() && p["tx_bytes"].get<uint64_t>()>0;
    }
    return list;
}
}

Json Source::wireguard() const {
    auto iface=setting("EAIDK_HEALTH_WG_IFACE","wg-eaidk");
    if (iface.empty() || iface.size()>15 || iface.front()=='-' || iface=="." || iface==".." ||
        iface.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.+-")!=string::npos)
        throw UsageError("invalid WireGuard interface");
    auto mark=setting("EAIDK_HEALTH_WG_MARK","0x66");
    auto limit=integer(trim(setting("EAIDK_HEALTH_WG_MAX_AGE","180")));
    if (limit.is_null()) limit=180;
    auto base="/sys/class/net/"+iface;
    std::error_code ec;
    Json wg={{"interface",iface},{"kernel_interface_present",std::filesystem::is_directory(prefix+base,ec)},
        {"wg_service",unit(*this,"wg-quick@"+iface+".service")},{"transport_service",unit(*this,"wg-eaidk-wstunnel.service")},
        {"policy_timer",unit(*this,"wg-eaidk-policy.timer")},{"available",false},{"permission_required",false},{"note",nullptr},
        {"public_key",nullptr},{"listening_port",nullptr},{"mtu",number(text(base+"/mtu"))},{"addresses",Json::array()},{"peers",Json::array()}};
    auto addr=cmd({"ip","-o","-4","addr","show","dev",iface});
    if (addr.ok()) for (auto &line:lines(addr.out)) {
        auto c=split(line);
        if (c.size()>=4 && c[2]=="inet") wg["addresses"].push_back(c[3]);
    }
    auto pub=cmd({"wg","show",iface,"public-key"});
    if (pub.code==127) wg["note"]="wg command unavailable";
    else if (!pub.ok() || trim(pub.out).empty()) {
        wg["permission_required"]=!root;
        wg["note"]="peer state unavailable; run with sudo or ensure interface exists";
    } else {
        wg["available"]=true; wg["public_key"]=trim(pub.out);
        auto port=cmd({"wg","show",iface,"listen-port"});
        if (port.ok()) wg["listening_port"]=number(trim(port.out));
        wg["peers"]=peers(*this,iface,limit.get<int64_t>());
    }
    bool rule=false,active=false;
    auto rules=cmd({"ip","rule","show"});
    for (auto &line:routes(rules)) {
        auto c=split(line);
        for (size_t i=3;i<c.size();++i) if (c[i-3]=="fwmark" && c[i-2]==mark && c[i-1]=="lookup" &&
            (c[i]=="wgexit" || c[i]=="66")) rule=true;
    }
    Json route=nullptr;
    auto table=cmd({"ip","route","show","table","wgexit"});
    for (auto &line:routes(table)) if (line.starts_with("default ")) {
        route=line;
        auto c=split(line);
        for (size_t i=1;i<c.size();++i) if (c[i-1]=="dev" && c[i]==iface) active=true;
        break;
    }
    auto nft=cmd({"nft","list","table","inet","wg_eaidk_policy"});
    Json present=nullptr;
    if (root && nft.ok()) present=true;
    else if (root && policy_absent(nft,[&]{return cmd({"nft","list","tables"});})) present=false;
    bool healthy=std::ranges::any_of(wg["peers"],[](const Json &p){return p.at("fresh")==true;});
    string state="degraded-or-unknown";
    if (healthy && rule && active && present==true) state="active";
    else if (!healthy && rules.ok() && table.ok() && !rule && route.is_null() && present==false) state="original-ipv4-fallback";
    wg["egress"]={{"mark",mark},{"table","wgexit"},{"table_id",setting("EAIDK_HEALTH_WG_TABLE","66")},
        {"state",state},{"nft_table_present",present},{"fwmark_rule_present",rule},{"default_route",route},
        {"main_default_routes",routes(cmd({"ip","-4","route","show","default"}))},{"max_handshake_age_seconds",limit}};
    return {{"wireguard",wg},{"diagnostics",diagnostics(*this)},{"failed_units",failed()}};
}

Json Source::network() const {
    Json interfaces=Json::array();
    Json eth={{"driver",nullptr},{"speed",nullptr},{"duplex",nullptr},{"link",nullptr},{"interface",nullptr}};
    auto addr=cmd({"ip","-br","addr"});
    if (addr.ok()) for (auto &line : lines(addr.out)) {
        auto cols=split(line);
        if (cols.size()<2) continue;
        auto &name=cols.front();
        interfaces.push_back({{"name",name},{"state",cols[1]},{"addresses",Words(cols.begin()+2,cols.end())}});
        if (!eth["interface"].is_null() || !(name.starts_with("eth") || name.starts_with("end")) || name.contains('/')) continue;
        eth["interface"]=name;
        auto base="/sys/class/net/"+name+"/";
        for (auto key : {"driver","speed","duplex"}) {
            auto value=text(base+key);
            if (value!="Unknown!") eth[key]=nullable(value);
        }
        eth["link"]=nullable(text(base+"operstate"));
    }
    Words dns;
    for (auto &line : lines(text("/etc/resolv.conf"))) {
        auto row=trim(line);
        if (row.starts_with("nameserver ")) dns.push_back(trim(row.substr(11)));
    }
    return {{"interfaces",interfaces},{"eth",eth},{"default_routes",routes(cmd({"ip","route","show","default"}))},
            {"dns",dns},{"connectivity",connectivity(*this)},{"tailscale",tailscale(*this)},{"nftables",nftables(*this)}};
}
}
