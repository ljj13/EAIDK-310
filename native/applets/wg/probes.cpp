#include "gateway.hpp"
#include <arpa/inet.h>
#include <sstream>

namespace eaidk::gateway {
using namespace std::chrono_literals;
namespace {
bool digits(std::string_view s) {
    return !s.empty() && s.find_first_not_of("0123456789")==s.npos;
}
std::string ipv4(std::string s) {
    in_addr addr{};
    if (s.contains('\0') || inet_pton(AF_INET,s.c_str(),&addr)!=1)
        throw std::invalid_argument("invalid WG IPv4 address");
    return s;
}
bool strict(const Monitor &m,const std::string &pid) try {
    const auto base="/proc/"+pid+"/";
    auto cmd=m.read(base+"cmdline"), env=m.read(base+"environ");
    if (!cmd.ends_with('\0') || !env.ends_with('\0')) return false;
    std::istringstream args(cmd),vars(env);
    std::string word;
    if (!std::getline(args,word,'\0') || word!="/usr/local/bin/wstunnel" ||
        !std::getline(args,word,'\0') || word!="client") return false;
    unsigned verify=0,sni=0,file=0,dir=0;
    while (std::getline(args,word,'\0')) {
        if (word=="--" || word.starts_with("--tls-verify-certificate=") ||
            word.starts_with("--tls-sni-override=")) return false;
        if (word=="--tls-verify-certificate") ++verify;
        if (word=="--tls-sni-override") {
            if (!std::getline(args,word,'\0') || word!=m.cert.name) return false;
            ++sni;
        }
    }
    while (std::getline(vars,word,'\0')) {
        if (word.starts_with("SSL_CERT_FILE=")) {
            if (word!="SSL_CERT_FILE=/etc/eaidk-wg/wss-ca.pem") return false;
            ++file;
        }
        if (word.starts_with("SSL_CERT_DIR=")) {
            if (word!="SSL_CERT_DIR=/etc/eaidk-wg/empty-trust") return false;
            ++dir;
        }
    }
    return verify==1 && sni==1 && file==1 && dir==1;
} catch (const std::exception &) { return false; }
void sockets(std::ostream &out,const std::string &pid,const std::string &data) {
    unsigned count=0;
    std::istringstream lines(data);
    for (std::string line;std::getline(lines,line);) {
        if (!line.contains("pid="+pid+",")) continue;
        out<<"tcp_"<<++count<<'=';
        std::istringstream fields(line);
        for (std::string s;fields>>s;) {
            if (s=="cubic" || s=="bbr" || s=="reno" || s.starts_with("rtt:") ||
                s.starts_with("cwnd:") || s.starts_with("mss:") || s.starts_with("retrans:") ||
                s.starts_with("bytes_retrans:") || s.starts_with("snd_wnd:")) out<<s<<' ';
        }
        out<<'\n';
    }
    out<<"wss_established="<<count<<'\n';
}
std::string average(const Result &ping) {
    if (!ping.ok()) return "unavailable";
    std::istringstream lines(ping.out);
    for (std::string s;std::getline(lines,s);) {
        if (!s.starts_with("rtt ")) continue;
        std::istringstream fields(s);
        for (int i=0;i<5;++i) if (!std::getline(fields,s,'/')) return "unavailable";
        if (!s.empty() && s.find_first_not_of("0123456789.")==s.npos) return s;
    }
    return "unavailable";
}
}
std::string Monitor::get(std::string_view key,const std::string &fallback) const {
    auto it=env.find(key);
    return it==env.end() || it->second.empty()?fallback:it->second;
}
std::string Monitor::iface() const {
    auto s=get("WG_IFACE","wg-eaidk");
    if (s.size()>15 || s.starts_with('-') || s=="." || s==".." ||
        s.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_.-")!=s.npos)
        throw std::invalid_argument("invalid WG interface");
    return s;
}
int Monitor::diagnose(std::ostream &out) const {
    auto unit=exec({"/usr/bin/systemctl","show","wg-eaidk-wstunnel","-p","MainPID","--value"},5s);
    if (!unit.ok()) return 1;
    auto pid=unit.out;
    if (pid.ends_with('\n')) pid.pop_back();
    if (!digits(pid) || pid.size()>10) return 1;
    if (cert.board) {
        out<<"strict_process="<<(!pid.starts_with('0') && strict(*this,pid)?"true":"false")<<'\n';
        std::string state;
        try { state=read("/run/eaidk-wg/guard.state"); } catch (const std::exception &) {}
        if (!state.empty()) {
            std::istringstream fields(state);
            std::string fail,last,attempts,recovered,count,cause;
            if (!(fields>>fail>>last>>attempts>>recovered>>count>>cause) || !digits(fail) ||
                !digits(last) || !digits(attempts) || !digits(recovered) || !digits(count)) return 1;
            out<<"failed_probes="<<fail<<"\nrestart_requests="<<attempts<<"\nrecovery_unix="<<recovered
               <<"\nrecoveries="<<count<<"\nlast_failure="<<cause<<'\n';
        }
    }
    auto peer=cert.board?get("WG_GATEWAY","10.66.0.1"):get("WG_BOARD_ADDRESS","10.66.0.2");
    auto ping=exec({"/usr/bin/ping","-4","-nq","-c2","-i.3","-W2","-I",iface(),ipv4(peer.substr(0,peer.find('/')))},6s);
    out<<"tunnel_avg_ms="<<average(ping)<<'\n';
    auto ss=exec({"/usr/bin/ss","-Htin6pO","state","established"},5s);
    if (!ss.ok()) return 1;
    sockets(out,pid,ss.out);
    return cert.status(out);
}
int Monitor::benchmark(Args args,std::ostream &out,std::ostream &err) const {
    auto src=get("WG_ADDRESS","");
    auto address=ipv4(src.substr(0,src.find('/')));
    Command cmd{"/usr/bin/iperf3"};
    if (cert.board) {
        if (args.size()>1 || (!args.empty() && args.front()!="up" && args.front()!="down")) {
            err<<"eaidk-wg: use up or down\n";
            return 1;
        }
        bool down=!args.empty() && args.front()=="down";
        cmd.insert(cmd.end(),{"-4","-c",ipv4(get("WG_GATEWAY","10.66.0.1")),"-B",address,
            "--bind-dev",iface(),"-p","35215","-t","15","-l","4K","-b",down?"8M":"2M"});
        if (down) cmd.push_back("-R"); else cmd.insert(cmd.end(),{"-w","32K"});
    } else {
        if (!args.empty()) { err<<"eaidk-wg: server takes no arguments\n"; return 1; }
        cmd.insert(cmd.end(),{"-s","-1","-4","-B",address,"--bind-dev",iface(),"-p","35215",
            "--server-bitrate-limit","10M/5","--server-max-duration","16"});
    }
    auto r=exec(cmd,cert.board?25s:45s);
    out<<r.out;
    err<<r.err;
    if (r.reason==Stop::timeout) return 124;
    if (r.code==127) { err<<"eaidk-wg: install iperf3 without enabling the daemon\n"; return 1; }
    return r.code<0?1:r.code;
}
}
