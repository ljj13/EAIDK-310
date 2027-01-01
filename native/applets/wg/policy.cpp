#include "guard.hpp"
#include <algorithm>
#include <arpa/inet.h>
#include <sstream>
#include <thread>
#include <ctime>

namespace eaidk::gateway {
namespace {
using namespace std::chrono_literals;
std::string address(std::string value) {
    in_addr ip{};
    if (value.contains('\0') || inet_pton(AF_INET,value.c_str(),&ip)!=1)
        throw std::invalid_argument("invalid IPv4 address");
    return value;
}
bool contains(const Result &result,const Command &pattern) {
    if (!result.ok()) return false;
    std::istringstream lines(result.out);
    for (std::string line;std::getline(lines,line);) {
        std::istringstream words(line);
        Command row;
        for (std::string word;words>>word;) row.push_back(word);
        if (std::ranges::search(row,pattern).begin()!=row.end()) return true;
    }
    return false;
}
struct Routes {
    const Monitor &m;
    Path file;
    std::string dev,wan,board,gw,net;
    Routes(const Monitor &monitor,const Path &rules):m(monitor),file(rules),dev(m.iface()),wan(m.get("WG_WAN","eth0")),
        board(m.get("WG_BOARD_IP",m.get("WG_ADDRESS","10.66.0.2"))),
        gw(address(m.get("WG_GATEWAY","10.66.0.1"))),net(m.get("WG_SUBNET","10.66.0.0/24")) {
        board=address(board.substr(0,board.find('/')));
        // The P13 nft file has a fixed mark. Never flush a configurable system table.
        if (m.get("WG_MARK","0x66")!="0x66" || m.get("WG_TABLE_ID","66")!="66" ||
            wan==dev || wan.size()>15 || wan.starts_with('-') ||
            wan.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_.-")!=wan.npos)
            throw std::invalid_argument("unsupported P13 policy profile");
        auto slash=net.find('/');
        if (slash==net.npos || net.substr(slash)!="/24") throw std::invalid_argument("invalid WG subnet");
        address(net.substr(0,slash));
    }
    Result ip(Command args) const {
        args.insert(args.begin(),{"/usr/sbin/ip","-N","-4"});
        return m.exec(args,3s);
    }
    bool nft(const std::string &verb) const {
        return m.exec({"/usr/sbin/nft",verb,"table","inet","wg_eaidk_policy"},3s).ok();
    }
    bool present() const {
        auto rules=ip({"rule","show"});
        return contains(rules,{"90:","from",board,"lookup","66"}) &&
            contains(rules,{"100:","from","all","fwmark","0x66","lookup","66"}) && nft("list") &&
            contains(ip({"route","show","table","66"}),{"default","dev",dev}) &&
            contains(ip({"route","get","1.1.1.1","mark","0x66"}),{"dev",dev,"table","66"}) &&
            contains(ip({"route","get","192.168.84.3","mark","0x66"}),{"dev",wan,"table","66"});
    }
    bool remove() const {
        bool ok=nft("destroy");
        const Command source_rule{"90:","from",board,"lookup","66"};
        const Command mark_rule{"100:","from","all","fwmark","0x66","lookup","66"};
        for (int i=0;i<8;++i) {
            auto rules=ip({"rule","show"});
            if (!rules.ok()) return false;
            bool source=contains(rules,source_rule);
            bool mark=contains(rules,mark_rule);
            if (!source && !mark) {
                auto all=ip({"route","show","table","all"});
                if (!all.ok()) return false;
                if (contains(all,{"table","66"}) && !ip({"route","flush","table","66"}).ok()) return false;
                // Other network managers do not hold our lock. Verify withdrawal
                // after the last mutation; do not chase a competing writer.
                if (!ok) return false;
                auto routes=ip({"route","show","table","all"});
                auto final_rules=ip({"rule","show"});
                auto tables=m.exec({"/usr/sbin/nft","list","tables"},3s);
                return routes.ok() && !contains(routes,{"table","66"}) && final_rules.ok() &&
                    !contains(final_rules,source_rule) && !contains(final_rules,mark_rule) &&
                    tables.ok() && !contains(tables,{"table","inet","wg_eaidk_policy"});
            }
            if (source && !ip({"rule","del","pref","90","from",board,"lookup","66"}).ok()) ok=false;
            if (mark && !ip({"rule","del","pref","100","fwmark","0x66","lookup","66"}).ok()) ok=false;
        }
        return false;
    }
    bool apply() const {
        auto via=m.get("WG_WAN_GATEWAY","");
        if (via.empty()) {
            auto defaults=ip({"route","show","default","dev",wan});
            if (!defaults.ok()) return false;
            std::istringstream in(defaults.out);
            for (std::string token;in>>token;) if (token=="via") { in>>via; break; }
        }
        if (via.empty()) return false;
        address(via);
        if (!remove()) return false;
        for (const std::string &dst:Command{"default",net,gw+"/32"})
            if (!ip({"route","replace",dst,"dev",dev,"table","66"}).ok()) return false;
        for (auto dst:{"100.64.0.0/10","172.16.0.0/12","192.168.0.0/16"})
            if (!ip({"route","replace",dst,"via",via,"dev",wan,"table","66"}).ok()) return false;
        return ip({"route","replace","169.254.0.0/16","dev",wan,"scope","link","table","66"}).ok() &&
            ip({"rule","add","pref","90","from",board,"lookup","66"}).ok() &&
            ip({"rule","add","pref","100","fwmark","0x66","lookup","66"}).ok() &&
            m.exec({"/usr/sbin/nft","-f",file.string()},3s).ok();
    }
};
}
int policy(const Monitor &monitor,std::string_view action,const Path &dir,const Path &rules) {
    require_root();
    if (!monitor.cert.board) return 1;
    Routes routes(monitor,rules);
    Guard g{monitor,dir,[&]{return routes.present();},[&]{return routes.apply();},[&]{return routes.remove();},
        [&]{bool warning=false; return monitor.cert.verify(nullptr,warning);},[]{std::this_thread::sleep_for(1s);}};
    timespec uptime{};
    auto now=std::time(nullptr);
    if (clock_gettime(CLOCK_BOOTTIME,&uptime) || uptime.tv_sec<0 || now<0) return 1;
    return g.tick(action,static_cast<uint64_t>(uptime.tv_sec),static_cast<uint64_t>(now));
}
}
