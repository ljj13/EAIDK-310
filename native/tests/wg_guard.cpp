#include "guard.hpp"
#include <iostream>

using namespace eaidk;
using namespace eaidk::gateway;
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while(false)

int main() {
    char tmp[]="/tmp/guard-XXXXXX";
    CHECK(mkdtemp(tmp));
    Path dir(tmp);
    Settings env;
    Certificate cert{"","","","",true};
    bool up=true,echo=false,enabled=true,policy=true,valid=false,unstable=false,partial=false,crash=false;
    int starts=0,restarts=0,probes=0,checks=0,removes=0;
    Monitor m{env,cert,[&](const Command &cmd,auto timeout) -> Result {
        CHECK(timeout.count()==3);
        auto ok=[](bool success,std::string out=""){return Result{success?0:3,Stop::exited,out,""};};
        if (cmd.front()=="/usr/bin/ping") {
            CHECK(cmd==Command({"/usr/bin/ping","-4","-n","-q","-c1","-W2","-I","wg-eaidk","10.66.0.1"}));
            ++probes;
            return ok(echo);
        }
        CHECK(cmd.front()=="/usr/bin/systemctl");
        bool transport=cmd.back()=="wg-eaidk-wstunnel.service";
        CHECK(transport || cmd.back()=="wg-quick@wg-eaidk.service");
        if (cmd[1]=="is-enabled") return ok(enabled);
        if (cmd[1]=="is-active") return ok(up || !transport,up || !transport?"active\n":"inactive\n");
        CHECK(transport && enabled);
        if (cmd[1]=="reset-failed") return ok(true);
        CHECK(cmd[2]=="--no-block");
        if (cmd[1]=="start") ++starts;
        else { CHECK(cmd[1]=="restart" && valid); ++restarts; }
        return ok(true);
    },{}};
    Guard g{m,dir,[&]{return policy;},[&]{policy=true; return !partial;},
            [&]{++removes; policy=false; return true;},[&]{
                ++checks;
                if (crash) throw std::runtime_error("injected stop");
                return valid;
            },[&]{if (unstable) echo=false;}};
    auto tick=[&](uint64_t t){CHECK(g.tick("guard",t,1000+t)==0);};
    auto state=[&]{return read_file(dir/"guard.state");};
    tick(10); CHECK(policy && !removes);
    tick(25); CHECK(!policy && removes==1 && !checks);
    tick(40); CHECK(checks==1 && !restarts && state()=="3 40 0 0 0 tls-or-uplink\n");
    valid=true;
    tick(129); CHECK(checks==1 && state()=="4 40 0 0 0 tls-or-uplink\n");
    tick(130); CHECK(restarts==1 && state()=="5 130 1 0 0 no-echo\n");
    crash=true;
    try { tick(220); CHECK(false); } catch (const std::runtime_error &e) { CHECK(std::string(e.what())=="injected stop"); }
    crash=false;
    tick(235); CHECK(restarts==1 && state()=="7 220 1 0 0 no-echo\n");
    echo=true; unstable=true;
    tick(250); CHECK(!policy && state().ends_with(" unstable\n"));
    unstable=false; echo=true; partial=true;
    CHECK(g.tick("guard",265,1265)==1 && !policy);
    partial=false;
    tick(280); CHECK(policy && state()=="0 220 1 1280 1 unstable\n");
    up=false; enabled=false;
    tick(295); CHECK(!policy && !starts && state().ends_with(" wss-inactive\n"));
    enabled=true;
    tick(310); tick(399); CHECK(starts==1);
    tick(400); CHECK(starts==2 && state()=="4 220 3 1280 1 wss-inactive\n");
    up=true;
    tick(415); CHECK(policy && state()=="0 220 3 1415 2 wss-inactive\n");
    int before=probes;
    {
        auto held=lock(dir/"guard.lock");
        try { tick(430); CHECK(false); } catch (const std::system_error &e) { CHECK(e.code().value()==EWOULDBLOCK); }
    }
    CHECK(before==probes);
    CHECK(g.tick("rollback",430,1430)==0 && !policy);
    CHECK(g.tick("apply",445,1445)==0 && policy && probes==before+2);
    echo=false;
    CHECK(g.tick("apply",460,1460)==1 && !policy);
    before=probes;
    for (auto bytes:{"-1 0 0 0 0 none", "1 2", "0 0 0 0 0 none extra", "18446744073709551616 0 0 0 0 none"}) {
        replace_file(dir/"guard.state",bytes);
        bool rejected=false;
        try { g.tick("guard",475,1475); } catch (const std::runtime_error &) { rejected=true; }
        CHECK(rejected && before==probes);
    }
    CHECK(g.tick("remove",490,1490)==0);
    cert.board=false;
    CHECK(g.tick("apply",505,1505)==1 && before==probes);
    std::filesystem::remove_all(dir);
    std::cout<<"guard transitions, cooldown, crash, lock and corrupt records passed\n";
}
