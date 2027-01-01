#include "gateway.hpp"
#include <iostream>
#include <sstream>
using namespace eaidk;
using namespace eaidk::gateway;
using namespace std::literals;

static void check(bool ok) { if (!ok) throw std::runtime_error("WG probe mismatch"); }
int main(int argc,char **argv) {
    Settings settings{{"WG_ADDRESS","10.66.0.2/24"}};
    Certificate cert{"test.internal","","/nonexistent-ca","",true};
    bool healthy=true;
    const auto prefix="/usr/local/bin/wstunnel\0client\0--tls-verify-certificate\0"s;
    const auto sni="--tls-sni-override\0test.internal\0"s;
    auto command=prefix+sni;
    std::string extra;
    Command seen;
    std::chrono::seconds duration{};
    Monitor monitor{settings,cert,[&](const Command &cmd,auto timeout){
        seen=cmd;
        duration=timeout;
        Result r{0,Stop::exited,"",""};
        if (cmd.front()=="/usr/bin/systemctl") r.out="123\n";
        else if (cmd.front()=="/usr/bin/ping") {
            check(cmd.at(7)=="wg-eaidk");
            r.out="rtt min/avg/max/mdev = 1.000/2.321/4.333/0.230 ms\n";
            if (!healthy) r.code=1;
        } else if (cmd.front()=="/usr/bin/ss") {
            r.out="pid=1234, cubic cwnd:9\npid=123, hidden bbr rtt:12/2 cwnd:10 mss:1220 retrans:0/1 bytes_retrans:12 snd_wnd:20\n";
        } else {
            check(cmd.front()=="/usr/bin/iperf3");
            if (!healthy) r.reason=Stop::timeout;
        }
        return r;
    },[&](const Path &path)->std::string {
        if (path.filename()=="guard.state") return "2 10 4 22 3 tunnel\n";
        if (path.filename()=="cmdline") return command;
        return extra+"SSL_CERT_FILE=/etc/eaidk-wg/wss-ca.pem\0SSL_CERT_DIR=/etc/eaidk-wg/empty-trust"s+(healthy?"":"-bad")+'\0';
    }};
    std::string_view down[]={"down"},bad[]={"--daemon"};
    if (argc==3) {
        // Test-only runner; no executable override in the applet.
        settings={{"WG_ADDRESS","127.0.0.1"},{"WG_GATEWAY","127.0.0.1"},{"WG_IFACE","lo"}};
        cert.board=std::string_view(argv[2])!="server";
        monitor.exec=[&](Command cmd,auto timeout){cmd.front()=argv[1];return run(cmd,timeout);};
        return monitor.benchmark(std::string_view(argv[2])=="down"?Args(down):Args{},std::cout,std::cerr);
    }
    std::ostringstream text;
    check(monitor.diagnose(text)==1);
    check(text.str()=="strict_process=true\nfailed_probes=2\nrestart_requests=4\nrecovery_unix=22\nrecoveries=3\nlast_failure=tunnel\n"
        "tunnel_avg_ms=2.321\ntcp_1=bbr rtt:12/2 cwnd:10 mss:1220 retrans:0/1 bytes_retrans:12 snd_wnd:20 \nwss_established=1\ntls_live=failed-or-unreachable\n");
    for (const auto &invalid:{prefix+"test.internal\0"s,prefix+"--tls-sni-override\0other\0test.internal\0"s,
             prefix+sni+sni,prefix+sni+"--tls-sni-override=other\0"s,prefix+sni+"--tls-verify-certificate=false\0"s,
             prefix+"--\0"s+sni,"other\0"s+prefix+sni}) {
        command=invalid;
        text.str("");
        check(monitor.diagnose(text)==1 && text.str().starts_with("strict_process=false\n"));
    }
    command=prefix+sni;
    for (const auto &duplicate:{"SSL_CERT_FILE=/tmp/other\0"s,"SSL_CERT_DIR=/tmp/other\0"s}) {
        extra=duplicate;
        text.str("");
        check(monitor.diagnose(text)==1 && text.str().starts_with("strict_process=false\n"));
    }
    extra.clear();
    check(monitor.benchmark({},text,text)==0 && duration==25s);
    check(seen==Command{"/usr/bin/iperf3","-4","-c","10.66.0.1","-B","10.66.0.2","--bind-dev","wg-eaidk","-p","35215","-t","15","-l","4K","-b","2M","-w","32K"});
    healthy=false;
    text.str("");
    check(monitor.diagnose(text)==1 && text.str().starts_with("strict_process=false\n") && text.str().contains("tunnel_avg_ms=unavailable"));
    check(monitor.benchmark(down,text,text)==124 && seen.back()=="-R" && seen.at(15)=="8M");
    check(monitor.benchmark(bad,text,text)==1);
    cert.board=false;
    healthy=true;
    check(monitor.benchmark(down,text,text)==1);
    check(monitor.benchmark({},text,text)==0 && duration==45s);
    check(seen==Command{"/usr/bin/iperf3","-s","-1","-4","-B","10.66.0.2","--bind-dev","wg-eaidk","-p","35215","--server-bitrate-limit","10M/5","--server-max-duration","16"});
}
