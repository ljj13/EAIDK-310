#include "guard.hpp"
#include <iostream>
using namespace eaidk;
using namespace eaidk::gateway;
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while(false)
int main() {
    CHECK(!std::filesystem::equivalent("/proc/self/ns/net","/proc/1/ns/net"));
    char tmp[]="/tmp/server-XXXXXX";
    CHECK(mkdtemp(tmp));
    Settings env;
    Certificate cert{"","","","",false};
    bool enabled=false,fail=false,bad_rule=false;
    int starts=0;
    std::string state="inactive\n";
    Monitor m{env,cert,[&](Command cmd,auto timeout) -> Result {
        if (cmd.front()=="/usr/bin/systemctl") {
            CHECK(cmd.back()=="wg-quick@wg-eaidk.service" || cmd.back()=="wg-eaidk-wstunnel.service");
            if (cmd[1]=="is-active") return {3,Stop::exited,state,""};
            if (cmd[1]=="is-enabled") return {enabled?0:1,Stop::exited,"",""};
            if (cmd[1]=="reset-failed") return {0,Stop::exited,"",""};
            CHECK(cmd[1]=="start" && cmd[2]=="--no-block");
            ++starts;
            return {fail?1:0,Stop::exited,"",""};
        }
        CHECK(cmd.front()=="/usr/sbin/ip" || cmd.front()=="/usr/sbin/nft");
        if (bad_rule && cmd[1].starts_with("destroy table")) cmd[1]+="invalid syntax\n";
        auto r=run(cmd,timeout);
        if (!r.ok() && cmd.size()==2 && !bad_rule) std::cerr<<r.err;
        return r;
    },{}};
    auto action=[&](auto verb){return server(m,verb,tmp,std::cout);};
    auto table=[] {return run({"/usr/sbin/nft","list","table","inet","wg_eaidk"});};
    auto legacy=table();
    CHECK(legacy.ok() && legacy.out.contains("masquerade"));
    CHECK(action("apply")==0 && table().out==legacy.out);
    bad_rule=true;
    CHECK(action("apply")==1 && table().out==legacy.out);
    bad_rule=false;
    CHECK(action("remove")==0 && action("remove")==0 && !table().ok());
    CHECK(action("recover")==0 && !starts && table().out==legacy.out);
    enabled=true;
    CHECK(run({"/usr/sbin/ip","link","add","wg-eaidk","type","dummy"}).ok());
    CHECK(action("recover")==1 && !starts);
    CHECK(run({"/usr/sbin/ip","link","del","wg-eaidk"}).ok());
    CHECK(run({"/usr/sbin/ip","link","add","wg-eaidk","type","wireguard"}).ok());
    CHECK(action("recover")==0 && starts==2);
    CHECK(!run({"/usr/sbin/ip","link","show","dev","wg-eaidk"}).ok());
    for (auto active:{"activating\n","reloading\n","active\n"}) {
        state=active;
        CHECK(action("recover")==0 && starts==2);
    }
    state="failed\n"; fail=true;
    CHECK(action("recover")==1 && starts==3);
    for (auto invalid:{"10.66.0.2/24","10.66.0.500/32","10.66.0.2;flush ruleset/32","192.0.2.1/32"}) {
        env["WG_BOARD_ADDRESS"]=invalid;
        CHECK(action("apply")==1);
    }
    env.clear(); env["WG_WAN"]="eth0\"";
    CHECK(action("apply")==1);
    env.clear(); cert.board=true;
    CHECK(action("remove")==1 && table().out==legacy.out);
    std::filesystem::remove_all(tmp);
    std::cout<<"server recovery and NAT differential passed\n";
}
