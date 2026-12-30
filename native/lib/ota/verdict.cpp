#include "ota_health.hpp"
#include "ota_trial.hpp"
#include "ota_auth.hpp"
#include "boot_files.hpp"
#include <charconv>
#include <iostream>

namespace eaidk::update {
namespace {
int show(const json &report,bool machine) {
    if (machine) print_json(report);
    else {
        auto group=[&](const char *key,const char *label) {
            for (auto &r:report.at(key)) std::cout<<"  "<<label<<(r.at("ok")==true?" PASS  ":" FAIL  ")
                <<r.at("check").get<std::string>()<<"  "<<r.at("detail").get<std::string>()<<'\n';
        };
        group("critical","CRIT"); group("remote","REMO");
        std::cout<<"CRITICAL_BOOT_HEALTH="<<(report.at("critical_pass")==true?"PASS":"FAIL")
                 <<"\nREMOTE_HEALTH="<<(report.at("remote_pass")==true?"PASS":"FAIL")<<'\n';
    }
    return std::cout.flush()?health_result(report):1;
}
}
// Freshness is necessary but does not replace local authorization or live trial gates.
bool fresh_health(const json &state,const Epoch &now) try {
    auto recent=[&](const char *key,int64_t end) {
        const auto &n=state.at(key);
        if (!n.is_number_integer() || end<0 || (n.is_number_unsigned() && n.get<uint64_t>()>INT64_MAX)) return false;
        auto start=n.get<int64_t>();
        return start>=0 && start<=end && end-start<900;
    };
    return state.at("state")=="HEALTHY" && !now.boot.empty() && state.at("health_boot_id")==now.boot &&
        state.at("health_trial")==state.at("arm_successors").at("trial") &&
        state.at("arm_candidate")==state.at("candidate_identity") &&
        recent("health_epoch",now.wall) && recent("health_boottime",now.uptime);
} catch (const json::exception &) { return false; }

int ota_health(const Settings &opts,const Path &dir,const Path &boot,const Path &modules,Args args,
               const KnownBundle *known) try {
    auto parsed=parse(args,{}, {"--expected-release","--network-retries","--network-retry-wait"});
    if (!parsed.positional.empty()) throw UsageError("unexpected health argument");
    auto number=[&](const char *key,int fallback,int limit){
        if (!parsed.named.contains(key)) return fallback;
        const auto &v=parsed.named.at(key);
        int value=0;
        auto end=v.data()+v.size();
        auto [ptr,err]=std::from_chars(v.data(),end,value);
        if (ptr!=end || err!=std::errc{} || value<0 || value>limit) throw UsageError("invalid retry budget");
        return value;
    };
    int tries=number("--network-retries",3,10),wait=number("--network-retry-wait",60,300);
    try { if (!arm_platform(opts,dir,boot,modules)) return 3; }
    catch (const std::exception &) { return 3; }
    Store store(dir);
    auto state=store.read();
    auto phase=state.at("state");
    if (state.contains("known_good")!=(known!=nullptr)) return 5;
    if (known && (state.at("known_good")!=true || state.at("bundle_sha256")!=known->pin)) return 5;
    auto source=live_checks();
    auto probe=[&]{return source.probe(boot,parsed.named["--expected-release"],tries,wait);};
    bool machine=opts.contains("--json");
    if (phase!="ARMING" && phase!="ARMED" && phase!="HEALTHY") {
        if (known) return 5;
        if (running_cmdline().contains("eaidk_ota_trial=") && phase!="COMMITTED") return 5;
        return show(probe(),machine);
    }
    auto epoch=current_epoch().boot;
    auto path=storage::checked(boot,"extlinux/extlinux.conf");
    auto original=read_file(path,65536);
    auto menu=storage::parse_menu(original);
    std::string append;
    for (auto &[name,fields]:menu.entries) if (name==menu.selected) append=fields.at("APPEND");
    auto uuid=stable_uuid(append);
    auto evidence=[&]() -> json {
        if (!known) return nullptr;
        const auto &baseline=state.at("committed_baseline");
        auto text=baseline.dump();
        Sha256 digest,menu_hash;
        digest.update(text.data(),text.size());
        menu_hash.update(original.data(),original.size());
        if (baseline.contains("known_good") || baseline.at("release")!=state.at("release") ||
            baseline.at("promoted_default")!=menu.selected || digest.finish()!=state.at("baseline_sha256").get<std::string>() ||
            menu_hash.finish()!=state.at("stable_menu_sha256").get<std::string>()) throw Conflict("known-good baseline changed");
        return known_good_files(boot,modules,known->file,known->scratch,baseline,known->pin,append,uuid);
    };
    auto gate=[&](int fd,const json &identity){
        auto disk=inspect_pair(fd);
        auto route=known?known_good_route(identity,state,disk,epoch,source.kernel,running_cmdline(),uuid):
                         boot_route(state,disk,epoch,source.kernel,running_cmdline(),uuid);
        return !interrupted() && current_epoch().boot==epoch && read_file(path,65536)==original &&
            route==Route::trial && active_platform(boot);
    };
    // An interrupted recheck must not leave an older positive verdict eligible for commit.
    if (phase=="HEALTHY") {
        if (state.at("health_boot_id")!=epoch) return 5;
        for (auto key:{"health_boot_id","health_checked_at","health_trial","health_epoch","health_boottime"})
            state.erase(key);
        state["state"]="ARMED";
        store.publish(state,{{"release",state.at("release")},{"note","health recheck"}});
        state=store.read();
    }
    {
        auto verified=evidence();
        auto fd=trial_disk(boot,modules,append);
        if (!gate(fd.get(),verified)) return 5;
    }
    const auto start=current_epoch();
    if (start.boot!=epoch) return 5;
    auto report=probe();
    if (health_result(report)) return show(report,machine);
    auto verified=evidence();
    Candidate candidate;
    if (!known) {
        auto staged=state;
        staged["state"]="STAGED";
        candidate=verify_installed(dir,boot,modules,staged,uuid);
    }
    auto fd=trial_disk(boot,modules,append);
    if (!gate(fd.get(),verified) || store.read()!=state) return 5;
    if (!known) {
        if (candidate.identity!=state.at("arm_candidate")) return 5;
        candidate.verify();
    }
    if (interrupted()) return 1;
    state["state"]="HEALTHY";
    state["health_boot_id"]=epoch;
    state["health_checked_at"]=report.at("checked_at");
    state["health_trial"]=state.at("arm_successors").at("trial");
    state["health_epoch"]=start.wall;
    state["health_boottime"]=start.uptime;
    if (!fresh_health(state,current_epoch())) return 5;
    store.publish(state,{{"release",state.at("release")},{"health_boot_id",epoch},{"note","health PASS on candidate"}});
    return show(report,machine);
} catch (const Conflict &e) { log_error(e.what()); return 5; }
}
