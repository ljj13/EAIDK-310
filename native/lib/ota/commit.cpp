#include "ota_trial.hpp"
#include "ota_auth.hpp"
#include "ota_health.hpp"
#include "raw_json.hpp"
#include "boot_files.hpp"
#include <cstring>
#include <iostream>
#include <sys/file.h>
#include <unistd.h>

namespace eaidk::update {
namespace {
using std::string;
string digest(const void *data,size_t size) {
    Sha256 hash;
    hash.update(static_cast<const char *>(data),size);
    return hash.finish();
}
string fingerprint(const raw_snapshot &s) { return digest(s.sectors,sizeof s.sectors); }
json sectors(const raw_snapshot &s) {
    return json::array({s.sectors[0],s.sectors[1]});
}
raw_snapshot restore(const json &bytes) {
    raw_snapshot result{};
    if (!bytes.is_array() || bytes.size()!=2) throw Conflict("invalid trial snapshot");
    for (size_t i=0;i<2;++i) {
        const auto &row=bytes.at(i);
        if (!row.is_array() || row.size()!=RAW_SIZE) throw Conflict("invalid trial sector");
        for (size_t j=0;j<RAW_SIZE;++j) {
            const auto &v=row.at(j);
            if (!v.is_number_unsigned() || v.get<uint64_t>()>255) throw Conflict("invalid trial byte");
            result.sectors[i][j]=v.get<uint8_t>();
        }
    }
    return result;
}
// Only exact prefixes of this trial's clear operation may be resumed.
unsigned position(const raw_snapshot &initial,const raw_snapshot &live,const json &expected) {
    auto trial=initial; // Replay on a copy while retaining the initial evidence.
    unsigned found=3;
    json chain=json::array();
    for (unsigned i=0;i<=2;++i) {
        chain.push_back(fingerprint(trial));
        if (!std::memcmp(trial.sectors,live.sectors,sizeof live.sectors)) found=i;
        if (i==2) break;
        raw_step step{};
        if (raw_plan(&step,trial.sectors[0],trial.sectors[1],RAW_CLEAR,nullptr,0) || step.writes!=2-i)
            throw Conflict("unexpected clear plan");
        std::memcpy(trial.sectors[step.target],step.bytes,RAW_SIZE);
    }
    if (chain!=expected || found>2) throw Conflict("unexpected RAW checkpoint");
    return found;
}
json promotion_intent(const string &before,const CommitFiles &files,const raw_snapshot &trial) {
    const auto &after=files.menu.after;
    return {{"before",before},{"after_sha256",digest(after.data(),after.size())},
            {"files",files.files_digest},{"trial",sectors(trial)}};
}

// The firmware must have advanced the exact saved trial, not just booted
// with an arbitrary count above bootlimit.
raw_snapshot next_fallback(raw_snapshot trial) {
    auto &pair=trial.pair;
    if (raw_select(&pair,trial.sectors[0],RAW_SIZE,trial.sectors[1],RAW_SIZE) ||
        pair.errors[0] || pair.errors[1]) throw Conflict("invalid trial copies");
    auto result=raw_simulate(&pair,RAW_BOOTLIMIT);
    if (!result.stored || result.route!=RAW_ALTBOOT) throw Conflict("unexpected firmware transition");
    raw_encode(trial.sectors[pair.selected],&pair.records[pair.selected]);
    return trial;
}
}

// A same-release trial never promotes or rotates any files. Retain the original
// committed metadata and bind the new evidence to this particular trial boot.
int known_commit(const Settings &opts,const Path &dir,const Path &boot,const Path &modules,const KnownBundle &known) try {
    if (!arm_platform(opts,dir,boot,modules)) return 3;
    Store store(dir);
    auto saved=store.read();
    bool retry=saved.at("state")=="COMMITTING";
    if ((!retry && saved.at("state")!="HEALTHY") || !saved.value("known_good",false) ||
        saved.at("bundle_sha256")!=known.pin || saved.contains("commit_intent")) return 5;
    auto verdict=saved;
    verdict["state"]="HEALTHY";
    auto baseline=saved.at("committed_baseline");
    auto serialized=baseline.dump();
    auto path=storage::checked(boot,"extlinux/extlinux.conf");
    auto text=read_file(path,65536);
    auto menu=storage::parse_menu(text);
    if (baseline.contains("known_good") || baseline.at("release")!=saved.at("release") ||
        baseline.at("promoted_default")!=menu.selected || digest(serialized.data(),serialized.size())!=saved.at("baseline_sha256").get<string>() ||
        digest(text.data(),text.size())!=saved.at("stable_menu_sha256").get<string>()) return 5;
    // Do not use the promotion exception in authorized(): stable never changed.
    const auto epoch=current_epoch();
    auto grant=[&]{return current_epoch().boot==epoch.boot && authorized(opts,verdict,menu.selected);};
    if (!grant()) return 3;
    string append;
    for (auto &[name,fields]:menu.entries) if (name==menu.selected) append=fields.at("APPEND");
    auto uuid=stable_uuid(append);
    auto identity=known_good_files(boot,modules,known.file,known.scratch,baseline,known.pin,append,uuid);
    const auto &chain=verdict.at("arm_successors").at("trial_clear");
    auto fd=trial_disk(boot,modules,append);
    if (flock(fd.get(),LOCK_SH|LOCK_NB)) return 5;
    auto live=inspect_pair(fd.get());
    auto trial=retry?restore(saved.at("known_trial")):live;
    auto step=position(trial,live,chain);
    const auto origin=verdict.at("health_boot_id").get<string>();
    bool normal=origin!=epoch.boot;
    bool renew=!fresh_health(verdict,epoch);
    const auto id=verdict.at("release").get<string>();
    if (renew) {
        if (!retry || epoch.boot.empty() || epoch.boot==verdict.at("arm_boot_id").get<string>()) return 3;
        for (auto key:{"health_epoch","health_boottime"}) {
            const auto &n=verdict.at(key);
            if (!n.is_number_unsigned() || n.get<uint64_t>()>INT64_MAX) return 5;
        }
        Epoch issued{origin,verdict.at("health_epoch").get<int64_t>(),verdict.at("health_boottime").get<int64_t>()};
        if (!fresh_health(verdict,issued) || epoch.wall<issued.wall || (!normal && epoch.uptime<issued.uptime)) return 5;
        if (normal) {
            // Only a committed authority permits completion from a later normal boot.
            const auto &authority=live.pair.records[live.pair.selected];
            if (!step || authority.upgrade || authority.count ||
                known_good_route(identity,verdict,trial,origin,id,identity.at("parsed").at("append").get<string>(),uuid)!=Route::trial)
                return 5;
        }
    }
    auto gate=[&](bool feeding){
        auto cmd=running_cmdline();
        bool route=normal ? (cmd==append || cmd==append+"\n") && !cmd.contains("eaidk_ota_") &&
            live_checks().kernel==id && idle_platform(boot) :
            known_good_route(identity,verdict,trial,epoch.boot,live_checks().kernel,cmd,uuid)==Route::trial &&
            (!feeding || active_platform(boot));
        auto now=current_epoch();
        bool recent=renew ? now.wall>=epoch.wall && now.wall-epoch.wall<900 && now.uptime>=epoch.uptime &&
            now.uptime-epoch.uptime<900 : fresh_health(verdict,now);
        return route && recent &&
            read_file(path,65536)==text && sha256(storage::checked(boot,"extlinux/extlinux-candidate.conf"),65536)==
            identity.at("conf_sha256").get<string>() && store.read()==saved && grant() && !interrupted();
    };
    if (!gate(step<2)) return 5;
    json recovery=nullptr;
    if (renew) {
        if (!normal && step==2 && !idle_platform(boot)) return 5;
        auto report=live_checks().probe(boot,id,1,0);
        if (int rc=health_result(report)) return rc;
        if (!gate(step<2) || (step==2 && !idle_platform(boot))) return 5;
        recovery={{"boot_id",epoch.boot},{"normal",normal},{"step",step},{"health",report}};
    }
    if (!retry) {
        auto intent=saved;
        intent["state"]="COMMITTING";
        intent["known_trial"]=sectors(trial);
        store.publish(intent,{{"operation","known-good-commit-intent"},{"release",saved.at("release")}});
        saved=store.read();
        if (saved.at("known_trial")!=sectors(trial) || saved.at("state")!="COMMITTING") return 5;
    }
    if (step<2) {
        if (!gate(true) || flock(fd.get(),LOCK_UN)) return 3;
        raw_request request{"/dev/mmcblk2",RAW_CLEAR,true,true,nullptr,0};
        raw_snapshot result{};
        if (raw_execute_if(&request,&live,&result) || position(trial,result,chain)!=2) return 1;
    }
    if (flock(fd.get(),LOCK_SH|LOCK_NB) || fsync(fd.get())) return 1;
    auto final=inspect_pair(fd.get());
    if (position(trial,final,chain)!=2 || !gate(false)) return 1;
    for (const auto &r:final.pair.records) if (r.upgrade || r.count) return 1;
    baseline["commit_boot_id"]=epoch.boot;
    baseline["candidate_identity"]=identity;
    baseline["bootstate"]=raw_description(final);
    store.publish(baseline,{{"operation","known-good-commit"},{"release",baseline.at("release")},
        {"commit_boot_id",baseline.at("commit_boot_id")},{"health_trial",verdict.at("health_trial")},
        {"trial_boot_id",origin},{"recovery",recovery},
        {"bootstate",baseline.at("bootstate")}});
    return 0;
} catch (const Conflict &e) { log_error(e.what()); return 5; }

// Cancellation, trial rejection and firmware fallback share clear checkpoints.
// No rollback may publish a menu or silently undo a promotion.
int rollback(const Settings &opts,const Path &dir,const Path &boot,const Path &modules,const KnownBundle *known) try {
    try { if (!arm_platform(opts,dir,boot,modules)) return 3; }
    catch (const std::exception &) { return 3; }
    Store store(dir);
    auto state=store.read();
    auto phase=state.at("state");
    bool retry=phase=="ROLLBACK_PENDING";
    const bool unpromoted=!known && phase=="COMMITTING";
    if (known ? (!state.value("known_good",false) || state.at("bundle_sha256")!=known->pin) : state.contains("known_good")) return 5;
    if (!retry && !unpromoted && phase!="ARMING" && phase!="ARMED" && phase!="HEALTH_PENDING" &&
        phase!="HEALTHY" && phase!="FAILED") return 5;
    auto path=storage::checked(boot,"extlinux/extlinux.conf");
    auto text=read_file(path,65536);
    auto menu=storage::parse_menu(text);
    if (unpromoted && (state.contains("rollback_intent") || !state.contains("commit_intent") ||
        state.at("commit_intent").at("before")!=text)) return 5;
    if (!authorized(opts,state,menu.selected)) return 3;
    string append;
    for (auto &[name,fields]:menu.entries) if (name==menu.selected) append=fields.at("APPEND");
    auto uuid=stable_uuid(append);
    auto epoch=current_epoch().boot;
    if (epoch.empty() || state.at("backend")!="RawBootstateBackend" || state.at("arm_boot_id").get<string>().empty() ||
        state.at("arm_candidate")!=state.at("candidate_identity") || state.contains("commit_intent")!=unpromoted) return 5;
    Candidate candidate;
    json identity,baseline;
    if (known) {
        baseline=state.at("committed_baseline");
        auto serialized=baseline.dump();
        if (baseline.contains("known_good") || baseline.at("release")!=state.at("release") ||
            baseline.at("promoted_default")!=menu.selected || digest(serialized.data(),serialized.size())!=state.at("baseline_sha256").get<string>() ||
            digest(text.data(),text.size())!=state.at("stable_menu_sha256").get<string>()) return 5;
        identity=known_good_files(boot,modules,known->file,known->scratch,baseline,known->pin,append,uuid);
    } else if (unpromoted) {
        auto files=commit_files(dir,boot,modules,state,uuid,text);
        const auto &intent=state.at("commit_intent");
        auto trial=restore(intent.at("trial"));
        auto evidence=state;
        evidence["state"]="HEALTHY";
        auto origin=state.at("health_boot_id").get<string>();
        if (origin==epoch || state.at("health_trial")!=fingerprint(trial) ||
            intent!=promotion_intent(text,files,trial) ||
            boot_route(evidence,trial,origin,state.at("release").get<string>(),
                       files.trial.identity.at("parsed").at("append").get<string>(),uuid)!=Route::trial ||
            state.at("arm_successors").at("fallback")!=fingerprint(next_fallback(trial))) return 5;
        candidate=std::move(files.trial);
        identity=candidate.identity;
    } else {
        auto staged=state;
        staged["state"]="STAGED";
        candidate=verify_installed(dir,boot,modules,staged,uuid);
        identity=candidate.identity;
        (void)storage::inventory(boot,modules);
    }
    if (identity!=state.at("arm_candidate")) return 5;
    auto read=[&]{auto fd=trial_disk(boot,modules,append); return inspect_pair(fd.get());};
    auto live=read();
    // A reset between durable intent and RAW write leaves nothing to clear.
    // Hold the device lock until metadata publication; never re-arm on recovery.
    if (!known && phase=="ARMING" && state.at("arm_before")==fingerprint(live)) {
        auto fd=install_disk(boot,modules,append);
        if (!unwritten_arm(state,inspect_pair(fd.get())) || state.contains("rollback_intent")) return 5;
        auto cmd=running_cmdline();
        if (cmd.ends_with('\n')) cmd.pop_back();
        candidate.verify();
        if (cmd!=append || cmd.contains("eaidk_ota_") || menu.selected!="rockchip-kernel-"+live_checks().kernel ||
            !idle_platform(boot) || read_file(path,65536)!=text || current_epoch().boot!=epoch ||
            interrupted() || !authorized(opts,state,menu.selected)) return 3;
        json event={{"operation","cancel-unwritten-arm"},{"release",state.at("release")},
                    {"arm_boot_id",state.at("arm_boot_id")},{"arm_before",state.at("arm_before")},{"boot",epoch}};
        for (auto key:{"arm_before","arm_after","arm_candidate","arm_successors","arm_boot_id","backend"}) state.erase(key);
        state["state"]="STAGED";
        store.publish(state,event);
        return 0;
    }
    auto start=retry?restore(state.at("rollback_intent").at("sectors")):live;
    auto hash=fingerprint(start);
    const auto &next=state.at("arm_successors");
    string kind=state.at("arm_after")==hash?"cancel":next.at("trial")==hash?"trial":
                next.at("fallback")==hash?"fallback":"";
    if (kind.empty() || (unpromoted && kind!="fallback")) return 5;
    auto origin=retry?state.at("rollback_intent").at("boot").get<string>():epoch;
    json intent={{"kind",kind},{"boot",origin},{"sectors",sectors(start)},
                 {"menu",digest(text.data(),text.size())}};
    if (origin.empty() || (retry && state.at("rollback_intent")!=intent) ||
        (kind=="cancel")!=(state.at("arm_boot_id")==origin)) return 5;
    // A reset before the first clear may have advanced the boot counter.
    // Replay only the pinned firmware transitions, never infer from count alone.
    bool advanced=false;
    if (origin!=epoch && live.pair.records[live.pair.selected].upgrade) {
        if (state.at("arm_boot_id")==epoch || kind=="fallback") return 5;
        (void)position(start,start,next.at(kind+"_clear"));
        for (unsigned n=0;n<2 && kind!="fallback";++n) {
            raw_pair pair{};
            if (raw_select(&pair,start.sectors[0],RAW_SIZE,start.sectors[1],RAW_SIZE) ||
                pair.errors[0] || pair.errors[1]) return 5;
            auto result=raw_simulate(&pair,RAW_BOOTLIMIT);
            if (!result.stored || result.route!=(kind=="cancel"?RAW_CANDIDATE:RAW_ALTBOOT)) return 5;
            raw_encode(start.sectors[pair.selected],&pair.records[pair.selected]);
            kind=kind=="cancel"?"trial":"fallback";
            if (next.at(kind)!=fingerprint(start)) return 5;
            if (!std::memcmp(start.sectors,live.sectors,sizeof live.sectors)) {
                advanced=true;
                break;
            }
        }
        if (!advanced) return 5;
        origin=epoch;
        intent.update(json{{"kind",kind},{"boot",origin},{"sectors",sectors(start)}});
    }
    const auto &chain=next.at(kind+"_clear");
    auto step=position(start,live,chain);
    if (origin!=epoch && !step) return 5;
    auto evidence=state;
    evidence["state"]="ARMED";
    auto gate=[&](unsigned checkpoint){
        if (known) {
            if (sha256(storage::checked(boot,"extlinux/extlinux-candidate.conf"),65536)!=identity.at("conf_sha256").get<string>()) return false;
        } else candidate.verify();
        auto kernel=live_checks().kernel,cmd=running_cmdline();
        if (cmd.ends_with('\n')) cmd.pop_back();
        auto route=[&]{return known?known_good_route(identity,evidence,start,origin,kernel,cmd,uuid):
                                    boot_route(evidence,start,origin,kernel,cmd,uuid);};
        if (origin!=epoch || kind=="cancel" || kind=="fallback") {
            if (menu.selected!="rockchip-kernel-"+kernel || append!=cmd || cmd.contains("eaidk_ota_") || !idle_platform(boot)) return false;
            if (kind=="fallback" && route()!=Route::fallback) return false;
        } else if (route()!=Route::trial ||
                   (checkpoint<2 && !active_platform(boot))) return false;
        return read_file(path,65536)==text && current_epoch().boot==epoch && !interrupted() && authorized(opts,state,menu.selected);
    };
    if (!gate(step)) return 3;
    if (!retry || advanced) {
        if (unpromoted) state.erase("commit_intent");
        state["state"]="ROLLBACK_PENDING";
        state["rollback_intent"]=intent;
        store.publish(state,{{"release",state.at("release")},{"route",kind}});
    }
    if (step<2) {
        if (!gate(step)) return 3;
        raw_request request{"/dev/mmcblk2",RAW_CLEAR,true,true,nullptr,0};
        raw_snapshot result{};
        if (raw_execute_if(&request,&live,&result) || position(start,result,chain)!=2) return 1;
    }
    auto fd=trial_disk(boot,modules,append);
    if (flock(fd.get(),LOCK_SH|LOCK_NB) || fsync(fd.get())) return 1;
    auto final=inspect_pair(fd.get());
    if (position(start,final,chain)!=2 || !gate(2)) return 1;
    for (const auto &r:final.pair.records) if (r.upgrade || r.count) return 1;
    if (known) {
        // Restore the prior committed release, never attribute success to a rejected trial.
        baseline["bootstate"]=raw_description(final);
        store.publish(baseline,{{"operation","known-good-rollback"},{"release",baseline.at("release")},
            {"route",kind},{"bootstate",baseline.at("bootstate")}});
        return 0;
    }
    state.erase("rollback_intent");
    state["state"]="ROLLED_BACK";
    state["previous_release"]=state.at("release");
    state["bootstate"]=raw_description(final);
    state["rollback_route"]=kind;
    store.publish(state,{{"release",state.at("release")},{"route",kind},{"bootstate",state.at("bootstate")}});
    std::cout<<"rolled back via RawBootstateBackend; bootstate cleared, stable extlinux entry is the boot default\n";
    return std::cout.flush()?0:1;
} catch (const Conflict &e) { log_error(e.what()); return 5; }

int commit(const Settings &opts,const Path &dir,const Path &boot,const Path &modules,bool recover) try {
    try { if (!arm_platform(opts,dir,boot,modules)) return 3; }
    catch (const std::exception &) { return 3; }
    Store store(dir);
    auto state=store.read();
    bool retry=state.at("state")=="COMMITTING";
    if (recover && (!retry || state.contains("known_good") || state.contains("rollback_intent") ||
                    state.at("previous_state")!="HEALTHY")) return 5;
    if (!retry && state.at("state")!="HEALTHY") return 5;
    auto verdict=state;
    verdict["state"]="HEALTHY";
    const auto path=storage::checked(boot,"extlinux/extlinux.conf");
    auto actual=read_file(path,65536);
    auto stable=storage::parse_menu(actual).selected;
    if (!authorized(opts,state,stable,true)) return 3;
    auto before=retry?state.at("commit_intent").at("before").get<string>():actual;
    auto old=storage::parse_menu(before);
    string append;
    for (auto &[name,fields]:old.entries) if (name==old.selected) append=fields.at("APPEND");
    auto uuid=stable_uuid(append);
    auto read=[&]{auto fd=trial_disk(boot,modules,append); return inspect_pair(fd.get());};
    const auto live=read();
    const auto trial=retry?restore(state.at("commit_intent").at("trial")):live;
    const auto epoch=current_epoch();
    const bool normal=retry && state.at("health_boot_id")!=epoch.boot;
    // Ordinary commit never clears an armed authority on a normal boot.
    // Explicit recovery must match the entire altboot chain instead, and
    // can only complete a promotion already published by a healthy trial.
    if (recover && (!normal || actual==before)) return 5;
    if (recover) {
        for (auto key:{"health_epoch","health_boottime"}) {
            const auto &value=state.at(key);
            if (!value.is_number_unsigned() || value.get<uint64_t>()>INT64_MAX) return 5;
        }
        if (state.at("health_epoch").get<int64_t>()>epoch.wall ||
            !fresh_health(verdict,{state.at("health_boot_id").get<string>(),
                                   state.at("health_epoch").get<int64_t>(),state.at("health_boottime").get<int64_t>()})) return 5;
    }
    const auto start=recover?next_fallback(trial):trial;
    const auto &next=verdict.at("arm_successors");
    if (recover && next.at("fallback")!=fingerprint(start)) return 5;
    const auto &chain=next.at(recover?"fallback_clear":"trial_clear");
    auto step=position(start,live,chain);
    const auto id=state.at("release").get<string>();
    auto ready=[&]{
        auto cmd=running_cmdline();
        if (cmd.ends_with('\n')) cmd.pop_back();
        return !interrupted() && cmd==append && !cmd.contains("eaidk_ota_") &&
            stable=="rockchip-kernel-"+id && live_checks().kernel==id && idle_platform(boot) &&
            read_file(path,65536)==actual && current_epoch().boot==epoch.boot && authorized(opts,state,stable,true);
    };
    if (normal) {
        const auto &authority=live.pair.records[live.pair.selected];
        if (recover && !step) {
            if (authority.upgrade!=1 || authority.count!=2) return 5;
        } else if (!step || authority.upgrade || authority.count) return 5;
        if (epoch.boot.empty() || epoch.boot==state.at("arm_boot_id").get<string>() ||
            state.at("health_trial")!=fingerprint(trial) ||
            boot_route(verdict,trial,state.at("health_boot_id").get<string>(),id,
                       state.at("candidate_identity").at("parsed").at("append").get<string>(),uuid)!=Route::trial) return 5;
        if (!ready()) return 3;
        auto report=live_checks().probe(boot,id,1,0);
        if (int rc=health_result(report)) return rc;
        if (!ready()) return 3;
        if (recover) state["recovery_route"]="promoted-altboot";
        state["recovery_boot_id"]=epoch.boot;
        state["recovery_health"]=report;
    } else if (retry && !fresh_health(verdict,epoch)) {
        // Only elapsed time is renewable. Reject malformed evidence, a
        // backwards clock or a different route even with a new token.
        for (auto key:{"health_epoch","health_boottime"}) {
            const auto &n=state.at(key);
            if (!n.is_number_unsigned() || n.get<uint64_t>()>INT64_MAX) return 3;
        }
        Epoch issued{epoch.boot,state.at("health_epoch").get<int64_t>(),state.at("health_boottime").get<int64_t>()};
        if (!fresh_health(verdict,issued) || epoch.wall<issued.wall || epoch.uptime<issued.uptime) return 3;
        auto valid=[&]{
            return !interrupted() && current_epoch().boot==epoch.boot &&
                boot_route(verdict,trial,epoch.boot,live_checks().kernel,running_cmdline(),uuid)==Route::trial &&
                (step==2 ? idle_platform(boot) : active_platform(boot)) &&
                read_file(path,65536)==actual && authorized(opts,state,stable,true);
        };
        if (!valid()) return 3;
        auto report=live_checks().probe(boot,id,1,0);
        if (int rc=health_result(report)) return rc;
        if (!valid()) return 3;
        // Keep original evidence intact. A subsequent interrupted retry
        // must probe again; this renewal lasts only for this invocation.
        verdict["health_epoch"]=epoch.wall;
        verdict["health_boottime"]=epoch.uptime;
        state["recovery_boot_id"]=epoch.boot;
        state["recovery_health"]=report;
    }
    auto gate=[&](const string &text,bool feeding) {
        auto now=current_epoch();
        if (normal) return text==actual && ready();
        return !interrupted() && fresh_health(verdict,now) &&
            boot_route(verdict,trial,now.boot,live_checks().kernel,running_cmdline(),uuid)==Route::trial &&
            (!feeding || active_platform(boot)) && read_file(path,65536)==text &&
            authorized(opts,state,storage::parse_menu(text).selected,true) &&
            fresh_health(verdict,current_epoch()) && !interrupted();
    };
    if (!gate(actual,step<2)) return 3;
    auto files=commit_files(dir,boot,modules,state,uuid,before);
    auto &menu=files.menu;
    auto intent=promotion_intent(before,files,trial);
    if (((step || recover) && actual!=menu.after) || (retry && state.at("commit_intent")!=intent)) return 5;
    if (!normal) {
        auto fd=trial_disk(boot,modules,append);
        if (position(trial,inspect_pair(fd.get()),chain)!=step || !gate(actual,step<2)) return 3;
        if (!retry) {
            state["state"]="COMMITTING";
            state["commit_intent"]=intent;
            store.publish(state,{{"release",state.at("release")},{"note","promote then clear"}});
        }
        files.trial.verify();
        if (!gate(actual,step<2)) return 3;
        menu.publish();
    }
    if (step<2) {
        files.trial.verify();
        if (!gate(menu.after,true)) return 3;
        raw_request request{"/dev/mmcblk2",RAW_CLEAR,true,true,nullptr,0};
        raw_snapshot result{};
        if (raw_execute_if(&request,&live,&result) || position(start,result,chain)!=2) return 1;
    }
    auto fd=trial_disk(boot,modules,append);
    if (flock(fd.get(),LOCK_SH|LOCK_NB) || fsync(fd.get())) return 1;
    auto final=inspect_pair(fd.get());
    if (position(start,final,chain)!=2 || !gate(menu.after,false)) return 1;
    for (const auto &r:final.pair.records) if (r.upgrade || r.count) return 1;
    files.trial.verify();
    state.erase("commit_intent");
    state["state"]="COMMITTED";
    state["commit_boot_id"]=epoch.boot;
    state["previous_release"]=old.selected.substr(string("rockchip-kernel-").size());
    state["promoted_default"]=menu.label;
    state["bootstate"]=raw_description(final);
    json event={{"release",state.at("release")},{"promoted_default",menu.label},
                {"commit_boot_id",state.at("commit_boot_id")},{"bootstate",state.at("bootstate")}};
    if (recover) event.update(json{{"operation","recover-commit"},{"route",state.at("recovery_route")},
        {"trial_boot_id",state.at("health_boot_id")},{"fallback",fingerprint(start)},{"checkpoint",step}});
    store.publish(state,event);
    std::cout<<"candidate committed via RawBootstateBackend; extlinux default -> "<<menu.label
             <<"; bootstate cleared (bootcount=0, upgrade_available=0)\n";
    return std::cout.flush()?0:1;
} catch (const Conflict &e) { log_error(e.what()); return 5; }
}
