#include "gateway.hpp"
#include "policy_probe.hpp"
#include <algorithm>
#include <charconv>
#include <sstream>

namespace eaidk::gateway {
namespace {
using namespace std::chrono_literals;
std::string trim(std::string s) {
    while (s.ends_with('\n')) s.pop_back();
    return s;
}
template<class T> T number(const std::string &s) {
    T n{};
    auto [end,err]=std::from_chars(s.data(),s.data()+s.size(),n);
    return err==std::errc{} && end==s.data()+s.size() && n>0?n:0;
}
using Rows=std::vector<std::vector<std::string>>;
Rows rows(const std::string &text) {
    Rows result;
    std::istringstream lines(text);
    for (std::string line;std::getline(lines,line);) {
        std::istringstream words(line);
        auto &row=result.emplace_back();
        for (std::string word;words>>word;) row.push_back(word);
    }
    return result;
}
std::string first(const Rows &data,size_t col) {
    return data.empty() || data.front().size()<=col?"":data.front()[col];
}
std::string join(const Rows &data,size_t col,bool rest,char sep) {
    std::string result;
    for (const auto &row:data) {
        if (!result.empty()) result+=sep;
        for (size_t i=col;i<row.size();++i) {
            if (i>col) result+=' ';
            result+=row[i];
            if (!rest) break;
        }
    }
    return result;
}
bool marked(const Rows &rules,const std::string &mark,const std::string &table) {
    for (const auto &r:rules)
        if (r.size()>=7 && r[1]=="from" && r[2]=="all" && r[3]=="fwmark" && r[4]==mark &&
            r[5]=="lookup" && (r[6]==table || r[6]=="wgexit")) return true;
    return false;
}
}

int Monitor::status(std::ostream &out,int64_t now,const std::string &digest) const {
    const auto dev=iface();
    auto query=[&](const Command &cmd){return exec(cmd,5s);};
    auto text=[&](const Command &cmd){
        auto r=query(cmd);
        return r.ok()?trim(r.out):std::string{};
    };
    auto service=[&](const std::string &unit){
        // systemctl prints inactive/disabled even on nonzero exit.
        auto active=query({"/usr/bin/systemctl","is-active",unit});
        auto enabled=query({"/usr/bin/systemctl","is-enabled",unit});
        return trim(active.out)+"/"+trim(enabled.out);
    };
    auto wg=service("wg-quick@"+dev+".service"), transport=service("wg-eaidk-wstunnel.service");
    out<<std::boolalpha<<"role="<<(cert.board?"board":"server")<<"\niface="<<dev<<"\nwg_service="<<wg
       <<"\ntransport_service="<<transport<<" transport=wss-over-native-ipv6-tcp\n";
    if (cert.board) out<<"transport_local_udp=127.0.0.1:"<<get("WG_LOCAL_UDP_PORT","51819")<<'\n';
    else out<<"transport_upstream_udp=127.0.0.1:"<<get("WG_LISTEN_PORT","51820")<<'\n';
    if (query({"/usr/sbin/ip","link","show","dev",dev}).ok()) {
        auto addresses=rows(text({"/usr/sbin/ip","-o","-4","addr","show","dev",dev}));
        out<<"interface=up addresses="<<join(addresses,3,false,',')<<" mtu="
           <<trim(read("/sys/class/net/"+dev+"/mtu"))<<'\n';
    } else out<<"interface=absent\n";
    bool fresh=false;
    // Use only public selectors. Never request a dump containing private keys.
    auto stamps=query({"/usr/bin/wg","show",dev,"latest-handshakes"});
    if (stamps.ok()) {
        auto field=[&](const std::string &key){return rows(text({"/usr/bin/wg","show",dev,key}));};
        auto handshakes=rows(stamps.out);
        auto peer=first(handshakes,0);
        auto select=[&](const Rows &data,size_t width){
            std::vector<std::string> match;
            for (const auto &row:data) if (!row.empty() && row.front()==peer) {
                if (!match.empty() || row.size()!=width) return std::vector<std::string>{};
                match=row;
            }
            return match;
        };
        auto handshake=select(handshakes,2);
        auto stamp=handshake.empty()?0:number<int64_t>(handshake[1]);
        auto transfer=select(field("transfer"),3);
        auto rx=transfer.empty()?0:number<uint64_t>(transfer[1]);
        auto tx=transfer.empty()?0:number<uint64_t>(transfer[2]);
        auto endpoint=select(field("endpoints"),2);
        auto age=stamp && now>=0?now-stamp:-1;
        auto limit=number<int64_t>(get("WG_MAX_HANDSHAKE_AGE","180"));
        fresh=stamp && age>=0 && age<=limit && rx && tx;
        out<<"handshake_unix="<<(stamp?std::to_string(stamp):"never")<<" handshake_age_s="<<age
           <<" fresh="<<fresh<<" max_age_s="<<limit<<"\ntransfer_rx_bytes="<<rx<<" transfer_tx_bytes="<<tx
           <<"\nwg_allowed_ips="<<join(field("allowed-ips"),1,true,';')
           <<"\nwg_local_endpoint="<<(endpoint.empty()?"":endpoint[1])<<'\n';
    } else out<<"peer=unavailable\n";
    if (cert.board) {
        auto mark=get("WG_MARK","0x66"),table=get("WG_TABLE_ID","66");
        out<<"policy_service="<<service("wg-eaidk-policy.service")<<" timer="<<service("wg-eaidk-policy.timer")<<'\n';
        auto lookup=query({"/usr/sbin/nft","list","table","inet","wg_eaidk_policy"});
        bool nft=lookup.ok();
        auto rules=query({"/usr/sbin/ip","rule","show"});
        auto entries=query({"/usr/sbin/ip","route","show","table",table});
        bool rule=rules.ok() && marked(rows(rules.out),mark,table);
        auto routes=entries.ok()?rows(entries.out):Rows{};
        bool route=std::ranges::any_of(routes,[&](const auto &r){
            return r.size()>=3 && r[0]=="default" && r[1]=="dev" && r[2]==dev;
        });
        bool live=fresh && wg.starts_with("active/") && transport.starts_with("active/");
        bool fallback=!live && rules.ok() && entries.ok() && !rule && routes.empty() &&
            policy_absent(lookup,[&]{return query({"/usr/sbin/nft","list","tables"});});
        auto policy=live && nft && rule && route?"active":
            fallback?"original-ipv4-fallback":"transition-or-degraded";
        auto main=text({"/usr/sbin/ip","-4","route","show","default"});
        std::ranges::replace(main,'\n',';');
        out<<"ipv4_egress_policy="<<policy<<" nft="<<nft<<" rule="<<rule<<" route="<<route
           <<" selected=mark_"<<mark<<"_table_"<<table<<"\nmain_default="<<main<<'\n';
    } else {
        bool fw=query({"/usr/sbin/nft","list","table","inet","wg_eaidk"}).ok();
        auto port=get("WG_PUBLIC_SSH_PORT","2222");
        bool proxy=get("WG_PUBLIC_SSH_ENABLED","1")=="1" &&
            text({"/usr/bin/ss","-lnt","sport = :"+port}).contains("LISTEN");
        out<<"forwarding="<<text({"/usr/sbin/sysctl","-n","net.ipv4.ip_forward"})
           <<" firewall_service="<<service("wg-eaidk-firewall.service")<<" nat_table="<<fw
           <<"\npublic_ssh_port="<<port<<" listening="<<proxy<<" target="<<get("WG_SSH_TARGET","10.66.0.2:22")
           <<" only_key_auth_checked_on_board=true\n";
    }
    auto failed=query({"/usr/bin/systemctl","--failed","--no-legend","--plain"});
    if (!failed.ok()) return 1;
    out<<"failed_units="<<std::ranges::count(failed.out,'\n')<<"\nwstunnel_sha256="<<digest<<'\n';
    return digest.empty()?1:0;
}
}
