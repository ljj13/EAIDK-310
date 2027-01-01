#include "ota_health.hpp"
#include <arpa/inet.h>
#include <algorithm>
#include <charconv>
#include <sstream>

namespace eaidk::update {
using std::string;
namespace {
string strip(const string &s) {
    auto start=s.find_first_not_of(" \t\n\r");
    return start==string::npos ? "" : s.substr(start,s.find_last_not_of(" \t\n\r")-start+1);
}
bool address(const string &s,int family) {
    auto line=strip(s);
    if (line.contains('\0') || line.contains('\n')) return false;
    std::istringstream words(line);
    string device,state;
    if (!(words>>device>>state) || device!="eth0" || state!="UP") return false;
    in6_addr bytes{};
    bool usable=false;
    for (string word; words>>word;) {
        auto slash=word.find('/');
        if (slash==string::npos) {
            if (word=="tentative" || word=="dadfailed") usable=false;
            continue;
        }
        if (usable) return true;
        unsigned prefix{};
        auto end=word.data()+word.size();
        auto parsed=std::from_chars(word.data()+slash+1,end,prefix);
        usable=parsed.ec==std::errc{} && parsed.ptr==end && prefix<=(family==AF_INET?32u:128u) &&
               inet_pton(family,word.substr(0,slash).c_str(),&bytes)==1;
    }
    return usable;
}
bool passed(const json &items) {
    return !items.empty() && std::ranges::all_of(items,[](const json &c){return c.at("ok")==true;});
}
}
int health_result(const json &report) {
    return !passed(report.at("critical")) ? 6 : !passed(report.at("remote")) ? 7 : 0;
}
json Checks::probe(const Path &boot,const string &expected,int retries,int wait) const {
    if (retries>10 || wait<0 || wait>300) throw UsageError("health retry budget exceeded");
    json critical=json::array(), remote=json::array();
    auto check=[&](string name,bool ok,string detail){
        critical.push_back({{"check",name},{"ok",ok},{"detail",detail}});
    };
    check("kernel_release",!kernel.empty(),kernel);
    if (!expected.empty()) check("kernel_is_candidate",kernel==expected,kernel+" vs "+expected);
    auto opts=command({"findmnt","-n","-o","OPTIONS","/"},5);
    auto flags=strip(opts.out);
    check("root_rw",opts.ok() && (","+flags+",").contains(",rw,"),flags);
    auto system=command({"systemctl","is-system-running"},5);
    auto mode=strip(system.out);
    check("systemd_running",(system.ok() && mode=="running") ||
          (system.reason==Stop::exited && (system.code==0 || system.code==1) && mode=="degraded"),mode);
    check("boot_readable",!text(boot/"extlinux/extlinux.conf").empty(),boot.string());
    check("emmc_present",present("/dev/mmcblk2"),"/dev/mmcblk2");
    check("eth0_present",present("/sys/class/net/eth0"),"/sys/class/net/eth0");
    check("zram_present",present("/dev/zram0"),"/dev/zram0");
    auto comp=strip(text("/sys/block/zram0/comp_algorithm"));
    check("zram_lz4",comp.contains("[lz4]"),comp);
    bool thermal=false;
    for (int i=0;i<6;++i)
        if (!strip(text("/sys/class/thermal/thermal_zone"+std::to_string(i)+"/temp")).empty()) thermal=true;
    check("thermal_readable",thermal,"thermal_zone*");
    auto log=command({"dmesg"},10);
    std::istringstream lines(log.out);
    int hits=0;
    for (string line; std::getline(lines,line);) {
        for (char &c:line) if (c>='A' && c<='Z') c=static_cast<char>(c+32);
        if (line.contains("kernel panic") || line.contains("oops")) ++hits;
    }
    bool readable=log.ok() && !strip(log.out).empty();
    check("no_panic_oops",readable && !hits,readable ? std::to_string(hits)+" hits" : "kernel log unavailable");
    for (string mount:{"/","/boot"}) check("mount"+mount,command({"findmnt","-n",mount},5).ok(),mount);

    int attempts=0;
    do {
        ++attempts;
        remote.clear();
        auto add=[&](string name,bool ok,string detail=""){
            remote.push_back({{"check",name},{"ok",ok},{"detail",detail}});
        };
        auto v4=command({"ip","-4","-br","addr","show","eth0"},5);
        add("dhcpv4",v4.ok() && address(v4.out,AF_INET),strip(v4.out));
        add("gw4",command({"ping","-c1","-W2","172.31.180.33"},4).ok());
        add("portal4",command({"curl","-4","-sS","-o","/dev/null","-w","%{http_code}","--max-time","8","http://net.szu.edu.cn/"},10).ok());
        auto v6=command({"ip","-6","-br","addr","show","eth0","scope","global"},5);
        add("v6_addr",v6.ok() && address(v6.out,AF_INET6),strip(v6.out));
        add("v6_internet",command({"curl","-6","-sS","-o","/dev/null","-w","%{http_code}","--max-time","12","https://www.debian.org/"},14).ok());
        add("v6_dns",command({"nslookup","-timeout=4","debian.org"},10).ok());
        auto active=[&](string service){
            auto r=command({"systemctl","is-active",service},5);
            add(service,r.ok() && strip(r.out)=="active");
        };
        active("shellcrash");
        auto proxy=command({"curl","-x","http://127.0.0.1:7890","-sS","-o","/dev/null","-w","%{http_code}","--max-time","12","http://www.gstatic.com/generate_204"},14);
        auto code=strip(proxy.out);
        add("proxy7890_v4",proxy.ok() && (code=="204" || code=="200"),code);
        active("tailscaled");
        auto ts=command({"tailscale","status"},8);
        auto first=ts.out.substr(0,ts.out.find('\n'));
        std::istringstream row(first);
        string ip,host;
        row>>ip>>host;
        in_addr self{};
        add("tailscale_online",ts.ok() && !first.contains('\0') && inet_pton(AF_INET,ip.c_str(),&self)==1 &&
            host=="eaidk-310" && !first.contains("offline"),first.substr(0,60));
        if (passed(remote) || attempts>=retries) break;
        pause(wait);
    } while (true);
    return {{"critical",critical},{"critical_pass",passed(critical)},{"remote",remote},
            {"remote_pass",passed(remote)},{"remote_attempts",attempts},{"checked_at",utc()}};
}
}
