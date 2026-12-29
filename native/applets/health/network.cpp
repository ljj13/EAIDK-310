#include "health.hpp"
#include <cstdlib>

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
