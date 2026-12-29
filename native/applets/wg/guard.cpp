#include "guard.hpp"
#include <charconv>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace eaidk::gateway {
namespace {
using namespace std::chrono_literals;
uint64_t decimal(std::string_view text) {
    uint64_t n{};
    auto [end,ec]=std::from_chars(text.data(),text.data()+text.size(),n);
    if (ec!=std::errc{} || end!=text.data()+text.size()) throw std::runtime_error("bad guard number");
    return n;
}
void increment(uint64_t &n) { if (n<UINT64_MAX) ++n; }
std::string load(const Path &path) try {
    auto text=read_file(path,256);
    if (text.ends_with('\n')) text.pop_back();
    if (text.empty()) throw std::runtime_error("empty guard record");
    return text;
} catch (const std::system_error &e) {
    if (e.code()!=std::errc::no_such_file_or_directory) throw;
    return {};
}
struct State {
    Path path;
    uint64_t failures{}, last{}, attempts{}, recovered{}, count{};
    std::string cause="none";
    explicit State(const Path &file):path(file) {
        auto text=load(path);
        if (text.empty()) return;
        std::istringstream in(text);
        std::string a,b,c,d,e,extra;
        if (!(in>>a>>b>>c>>d>>e>>cause) || in>>extra || cause.size()>32 ||
            cause.find_first_not_of("abcdefghijklmnopqrstuvwxyz-")!=cause.npos)
            throw std::runtime_error("invalid guard state");
        failures=decimal(a); last=decimal(b); attempts=decimal(c); recovered=decimal(d); count=decimal(e);
    }
    void save() const {
        std::ostringstream out;
        out<<failures<<' '<<last<<' '<<attempts<<' '<<recovered<<' '<<count<<' '<<cause<<'\n';
        replace_file(path,out.str());
    }
};
}

int Guard::tick(std::string_view action,uint64_t now,uint64_t epoch) const {
    if (!monitor.cert.board || !now) return 1;
    if (action!="guard" && action!="apply" && action!="remove" && action!="rollback") return 2;
    if (mkdir(dir.c_str(),0700) && errno!=EEXIST) return 1;
    struct stat info{};
    if (lstat(dir.c_str(),&info) || !S_ISDIR(info.st_mode) || info.st_uid!=geteuid() || (info.st_mode&0022)) return 1;
    auto held=lock(dir/"guard.lock");
    if (action=="remove" || action=="rollback") return remove()?0:1;
    auto wg="wg-quick@"+monitor.iface()+".service";
    const std::string wss="wg-eaidk-wstunnel.service";
    auto ctl=[&](const std::string &verb,const std::string &unit,std::string flag="") {
        Command cmd{"/usr/bin/systemctl",verb};
        if (!flag.empty()) cmd.push_back(flag);
        cmd.push_back(unit);
        return monitor.exec(cmd,3s);
    };
    auto enabled=[&](const auto &unit){return ctl("is-enabled",unit,"--quiet").ok();};
    auto probe=[&]() -> std::string {
        if (!ctl("is-active",wg,"--quiet").ok()) return "wg-inactive";
        if (!ctl("is-active",wss,"--quiet").ok()) return "wss-inactive";
        if (!monitor.exec({"/usr/bin/ping","-4","-n","-q","-c1","-W2","-I",monitor.iface(),
                           monitor.get("WG_GATEWAY","10.66.0.1")},3s).ok()) return "no-echo";
        return {};
    };
    State state(dir/"guard.state");
    auto cooldown=decimal(monitor.get("WG_TRANSPORT_RESTART_COOLDOWN","90"));
    if (!cooldown || cooldown>86400 || state.last>now) return 1;
    auto due=[&](uint64_t last){return !last || (now>=last && now-last>=cooldown);};
    auto reason=probe();
    if (reason.empty()) {
        if (action=="guard" && present()) {
            if (state.failures) { state.failures=0; state.save(); }
            return 0;
        }
        pause();
        if (probe().empty()) {
            try {
                if (!apply() || !present()) { remove(); return 1; }
            } catch (...) { remove(); throw; }
            if (action=="guard") {
                if (state.failures) { state.recovered=epoch; increment(state.count); }
                state.failures=0;
                state.save();
            }
            return 0;
        }
        reason="unstable";
    }
    if (action=="apply") { remove(); return 1; }
    increment(state.failures);
    bool inactive=reason.ends_with("-inactive");
    bool withdrawn=(!inactive && state.failures<2) || remove();
    if (inactive) {
        for (const auto &unit:{wg,wss}) {
            auto status=ctl("is-active",unit);
            if (status.reason!=Stop::exited || (status.out!="inactive\n" && status.out!="failed\n") || !enabled(unit)) continue;
            auto file=dir/(unit+".start");
            auto previous=load(file);
            if (!previous.empty() && !due(decimal(previous))) continue;
            replace_file(file,std::to_string(now)+"\n");
            ctl("reset-failed",unit);
            if (ctl("start",unit,"--no-block").ok()) increment(state.attempts);
        }
    } else if (reason=="no-echo" && state.failures>=3 && due(state.last) && enabled(wss)) {
        // Reserve the cooldown before any external action, even on process death.
        state.last=now;
        state.cause=reason;
        state.save();
        if (!tls()) reason="tls-or-uplink";
        else if (ctl("restart",wss,"--no-block").ok()) increment(state.attempts);
    }
    if (state.cause!="tls-or-uplink" || reason!="no-echo") state.cause=reason;
    state.save();
    return withdrawn?0:1;
}
}
