#include "guard.hpp"
#include <iostream>
using namespace eaidk;
using namespace eaidk::gateway;
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while(false)
int main(int argc,char **argv) {
    CHECK(argc==2 && !std::filesystem::equivalent("/proc/self/ns/net","/proc/1/ns/net"));
    char tmp[]="/tmp/policy-XXXXXX";
    CHECK(mkdtemp(tmp));
    Path dir(tmp);
    Certificate cert{"","","","",true};
    Settings env;
    bool echo=true;
    std::string drift;
    bool flushed=false;
    Monitor m{env,cert,[&](const Command &cmd,auto timeout) -> Result {
        if (cmd.front()=="/usr/bin/systemctl") {
            CHECK(cmd[1]=="is-active");
            return {0,Stop::exited,"active\n",""};
        }
        if (cmd.front()=="/usr/bin/ping") return {echo?0:1,Stop::exited,"",""};
        CHECK(cmd.front()=="/usr/sbin/ip" || cmd.front()=="/usr/sbin/nft");
        if (flushed && ((drift=="route-read" && cmd.at(1)=="-N" && cmd.at(3)=="route") ||
                        (drift=="rule-read" && cmd.at(1)=="-N" && cmd.at(3)=="rule") ||
                        (drift=="nft-read" && cmd==Command{"/usr/sbin/nft","list","tables"})))
            return {-1,Stop::timeout,"",""};
        auto r=run(cmd,timeout);
        if (r.ok() && cmd==Command{"/usr/sbin/ip","-N","-4","route","flush","table","66"}) {
            flushed=true;
            // An independent writer races the last successful mutation.
            if (drift=="route") CHECK(run({"/usr/sbin/ip","route","add","default","dev","wg-eaidk","table","66"}).ok());
            if (drift=="mark") CHECK(run({"/usr/sbin/ip","rule","add","pref","100","fwmark","0x66","lookup","66"}).ok());
            if (drift=="nft") CHECK(run({"/usr/sbin/nft","add","table","inet","wg_eaidk_policy"}).ok());
        }
        if (!r.ok()) std::cerr<<r.err;
        return r;
    },{}};
    auto check=[&](bool active){
        for (auto dst:{"1.1.1.1","192.168.84.3","100.64.0.1","172.20.1.1","169.254.1.1"}) {
            auto r=run({"/usr/sbin/ip","-N","route","get",dst,"mark","0x66"});
            CHECK(r.ok() && r.out.contains(active && std::string_view(dst)=="1.1.1.1"?"dev wg-eaidk":"dev eth0"));
            CHECK(r.out.contains("table 66")==active);
        }
        CHECK(run({"/usr/sbin/nft","list","table","inet","wg_eaidk_policy"}).ok()==active);
        CHECK(run({"/usr/sbin/ip","route","get","1.1.1.1"}).out.contains("dev eth0"));
    };
    auto tick=[&](std::string_view verb){CHECK(policy(m,verb,dir,argv[1])==0);};
    tick("apply"); check(true);
    tick("guard"); check(true);
    echo=false;
    tick("guard"); check(true);
    tick("guard"); check(false);
    echo=true;
    tick("guard"); check(true);
    tick("rollback"); tick("remove"); check(false);
    for (auto item:{"route","mark","nft","route-read","rule-read","nft-read"}) {
        tick("apply"); check(true);
        flushed=false;
        drift=item;
        CHECK(policy(m,"rollback",dir,argv[1])==1);
        CHECK(flushed);
        drift.clear();
        tick("remove"); check(false);
    }
    CHECK(policy(m,"apply",dir,dir/"missing.nft")==1); check(false);
    std::filesystem::remove_all(dir);
    std::cout<<"policy apply, guard, fallback, recovery, rollback and missing nft passed\n";
}
