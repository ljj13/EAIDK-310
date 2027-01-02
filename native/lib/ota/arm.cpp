#include "boot_files.hpp"
#include "ota_auth.hpp"
#include "ota_bundle.hpp"
#include "raw_json.hpp"
#include "ota_trial.hpp"
#include "ota_retire.hpp"
#include "ota_health.hpp"
#include <sstream>
#include <cstring>
#include <iostream>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace eaidk::update {
namespace {
// Admission only: never make clearing an existing trial depend on new permissions.
void recovery_gate(const Path &boot,const Path &modules,const std::string &stable) {
    auto trusted=[](const Path &path) {
        struct stat st{};
        if (lstat(path.c_str(),&st) || st.st_uid!=geteuid() || (st.st_mode&0022) ||
            !(S_ISDIR(st.st_mode) || S_ISREG(st.st_mode)))
            throw Conflict("untrusted recovery module path: "+path.string());
    };
    trusted(modules);
    const auto graph=storage::inventory(boot,modules);
    if (stable!="rockchip-kernel-"+graph.at("stable").get<std::string>()) throw Conflict("stable menu mismatch");
    size_t visited=0;
    for (const auto &role:graph.at("protected").items()) {
        auto tree=storage::checked(modules,role.key());
        trusted(tree);
        for (std::filesystem::recursive_directory_iterator it(tree),end;it!=end;++it) {
            if (interrupted() || ++visited>262144 || it.depth()>64) throw Conflict("module audit interrupted or oversized");
            trusted(it->path());
        }
    }
}

std::string fingerprint(const raw_snapshot &s) {
    Sha256 sum;
    sum.update(reinterpret_cast<const char *>(&s.sectors),sizeof s.sectors);
    return sum.finish();
}
json clear_chain(const raw_snapshot &initial) {
    auto disk=initial; // Advance a private copy, never the observed sectors.
    json chain=json::array({fingerprint(disk)});
    for (unsigned remaining:{2u,1u}) {
        raw_step step{};
        if (raw_plan(&step,disk.sectors[0],disk.sectors[1],RAW_CLEAR,nullptr,0) || step.writes!=remaining)
            throw Conflict("cannot predict redundant RAW clear");
        std::memcpy(disk.sectors[step.target],step.bytes,RAW_SIZE);
        chain.push_back(fingerprint(disk));
    }
    return chain;
}
json successors(raw_snapshot s) {
    if (raw_select(&s.pair,s.sectors[0],RAW_SIZE,s.sectors[1],RAW_SIZE) ||
        s.pair.errors[0] || s.pair.errors[1]) throw Conflict("invalid arm result");
    auto advance=[&](raw_route route) {
        auto boot=raw_simulate(&s.pair,RAW_BOOTLIMIT);
        if (!boot.stored || boot.route!=route) throw Conflict("unexpected firmware route");
        int index=s.pair.selected;
        raw_encode(s.sectors[index],&s.pair.records[index]);
        return fingerprint(s);
    };
    auto cancel=clear_chain(s);
    auto trial=advance(RAW_CANDIDATE);
    auto commit=clear_chain(s);
    auto fallback=advance(RAW_ALTBOOT);
    return {{"trial",trial},{"fallback",fallback},{"cancel_clear",cancel},
            {"trial_clear",commit},{"fallback_clear",clear_chain(s)}};
}
}
bool unwritten_arm(const json &state,const raw_snapshot &before) {
    if (state.at("state")!="ARMING" || state.at("previous_state")!="STAGED" ||
        state.at("arm_before")!=fingerprint(before)) return false;
    for (const auto &record:before.pair.records) if (record.upgrade || record.count) return false;
    raw_step step{};
    if (raw_plan(&step,before.sectors[0],before.sectors[1],RAW_ARM,nullptr,0) || step.writes!=1) return false;
    auto after=before;
    std::memcpy(after.sectors[step.target],step.bytes,RAW_SIZE);
    return state.at("arm_after")==fingerprint(after) && state.at("arm_successors")==successors(after);
}

raw_snapshot inspect_pair(int fd) {
    raw_snapshot s{};
    if (flock(fd,LOCK_SH|LOCK_NB) ||
        pread(fd,s.sectors[0],RAW_SIZE,RAW_LBA_A*RAW_SIZE)!=RAW_SIZE ||
        pread(fd,s.sectors[1],RAW_SIZE,RAW_LBA_B*RAW_SIZE)!=RAW_SIZE ||
        pread(fd,s.diag,RAW_SIZE,RAW_LBA_DIAG*RAW_SIZE)!=RAW_SIZE ||
        raw_select(&s.pair,s.sectors[0],RAW_SIZE,s.sectors[1],RAW_SIZE) ||
        s.pair.errors[0] || s.pair.errors[1]) throw Conflict("invalid or busy RAW pair");
    return s;
}

json known_good_prepare(const Settings &opts,const Path &dir,const Path &boot,const Path &modules,
                        const Path &file,const Path &scratch,const std::string &pin,Preparation action) {
    if (!arm_platform(opts,dir,boot,modules)) throw Conflict("not local OTA storage");
    Store store(dir);
    const auto saved=store.read();
    const bool cancel=action==Preparation::cancel_unarmed;
    const bool arm_now=action==Preparation::arm_prepared;
    bool retry=action!=Preparation::preview && saved.at("state")=="ARMING" && saved.value("known_good",false);
    if ((cancel || arm_now) && !retry) throw Conflict("no pending known-good preparation");
    const auto &state=retry?saved.at("committed_baseline"):saved;
    auto epoch=current_epoch().boot;
    auto cmd=running_cmdline();
    auto append=cmd;
    if (append.ends_with('\n')) append.pop_back();
    // A crash after the conditional write can leave ARMING with the exact armed
    // pair. This branch may only acknowledge it, never write or plan another arm.
    auto fd=[&]() -> Fd {
        if (arm_now) {
            auto disk=install_disk(boot,modules,append);
            auto seen=inspect_pair(disk.get());
            if (seen.pair.records[seen.pair.selected].upgrade) return disk;
        }
        return retirement_gate(opts,dir,boot,modules,state);
    }();
    auto before=inspect_pair(fd.get());
    const auto &selected=before.pair.records[before.pair.selected];
    const auto &other=before.pair.records[1-before.pair.selected];
    const bool acknowledge=arm_now && selected.upgrade;
    if (state.contains("known_good") || state.at("bundle_sha256")!=pin || selected.count || other.count || other.upgrade)
        throw Conflict("invalid known-good baseline");
    auto next=before;
    if (acknowledge) {
        if (saved.at("arm_after")!=fingerprint(before) || selected.sequence<=other.sequence ||
            selected.sequence-other.sequence!=1 || state.at("state")!="COMMITTED" ||
            state.at("commit_boot_id")==epoch || !idle_platform(boot) ||
            !authorized(opts,saved,state.at("promoted_default").get<std::string>()))
            throw Conflict("unexpected armed pair or stale authorization");
    } else {
        raw_step step{};
        if (raw_plan(&step,before.sectors[0],before.sectors[1],RAW_ARM,nullptr,0) || step.writes!=1)
            throw Conflict("cannot plan known-good arm");
        std::memcpy(next.sectors[step.target],step.bytes,RAW_SIZE);
    }
    auto path=storage::checked(boot,"extlinux/extlinux.conf");
    auto original=read_file(path,65536);
    auto identity=known_good_files(boot,modules,file,scratch,state,pin,append,stable_uuid(append));
    auto stable=identity.at("stable_default").get<std::string>();
    if (!cancel && !acknowledge) recovery_gate(boot,modules,stable);
    json binding={{"candidate_identity",identity},{"release",state.at("release")},{"bundle_sha256",pin}};
    if (store.read()!=saved || read_file(path,65536)!=original || running_cmdline()!=cmd ||
        live_checks().kernel!=state.at("release").get<std::string>() || fingerprint(inspect_pair(fd.get()))!=fingerprint(before) ||
        !idle_platform(boot) || current_epoch().boot!=epoch || !authorized(opts,binding,stable) || interrupted())
        throw Conflict("known-good preflight changed or authorization expired");
    Sha256 menu,baseline;
    auto serialized=state.dump();
    baseline.update(serialized.data(),serialized.size());
    menu.update(original.data(),original.size());
    json intent={{"candidate_identity",identity},{"arm_boot_id",epoch},{"arm_before",fingerprint(before)},
                 {"arm_after",fingerprint(next)},{"arm_successors",successors(next)},
                 {"stable_menu_sha256",menu.finish()},{"baseline_sha256",baseline.finish()}};
    if (action==Preparation::preview) return intent;
    if (acknowledge) intent["arm_before"]=saved.at("arm_before");
    // Never inherit stale authorization, health or upgrade fields into this transaction.
    intent.update(json{{"state","ARMING"},{"known_good",true},{"committed_baseline",state},
                       {"arm_candidate",identity},{"backend","RawBootstateBackend"},
                       {"release",state.at("release")},{"bundle_sha256",pin}});
    if (!retry) store.publish(intent,{{"operation","known-good-prepare"},{"release",state.at("release")},
                                     {"arm_before",intent.at("arm_before")},{"arm_after",intent.at("arm_after")}});
    auto actual=store.read();
    if (actual.at("previous_state")!="COMMITTED" || !actual.at("updated").is_string())
        throw Conflict("missing known-good transition");
    actual.erase("previous_state");
    actual.erase("updated");
    // After an intervening normal boot a fresh grant permits cancellation only.
    // The historical boot ID is for audit, never used for current authorization.
    if (cancel) {
        auto started=saved.at("arm_boot_id").get<std::string>();
        if (started.empty()) throw Conflict("missing preparation boot ID");
        intent["arm_boot_id"]=started;
    }
    if (actual!=intent) throw Conflict("known-good intent diverged");
    if (arm_now) {
        auto gate=[&] {
            auto bytes=read_file(storage::checked(boot,"extlinux/extlinux-candidate.conf"),65536);
            Sha256 trial;
            trial.update(bytes.data(),bytes.size());
            return trial.finish()==identity.at("conf_sha256").get<std::string>() &&
                   store.read()==saved && running_cmdline()==cmd && read_file(path,65536)==original &&
                   idle_platform(boot) && current_epoch().boot==epoch && authorized(opts,binding,stable) && !interrupted();
        };
        if (!acknowledge) {
            if (!gate() || flock(fd.get(),LOCK_UN)) throw Conflict("known-good arm gate changed");
            raw_request request{"/dev/mmcblk2",RAW_ARM,true,true,nullptr,0};
            raw_snapshot result{};
            if (raw_execute_if(&request,&before,&result) || fingerprint(result)!=fingerprint(next))
                throw Conflict("conditional known-good arm failed");
        }
        auto disk=install_disk(boot,modules,append);
        if (flock(disk.get(),LOCK_SH|LOCK_NB) || fsync(disk.get())) throw Conflict("armed pair sync failed");
        auto durable=inspect_pair(disk.get());
        if (fingerprint(durable)!=fingerprint(next) || !gate()) throw Conflict("armed pair not acknowledged");
        intent["state"]="ARMED";
        intent["bootstate"]=raw_description(durable);
        store.publish(intent,{{"operation","known-good-arm"},{"release",state.at("release")},
                              {"recovered",acknowledge},{"bootstate",intent.at("bootstate")}});
        return store.read();
    }
    if (cancel) {
        if (fingerprint(inspect_pair(fd.get()))!=intent.at("arm_before").get<std::string>() ||
            !idle_platform(boot) || current_epoch().boot!=epoch || !authorized(opts,binding,stable) || interrupted())
            throw Conflict("unarmed cancellation preconditions changed");
        store.publish(state,{{"operation","known-good-cancel-unarmed"},{"release",state.at("release")},
                             {"prepared_on",intent.at("arm_boot_id")},{"cancelled_on",epoch},
                             {"arm_before",intent.at("arm_before")}});
        return store.read();
    }
    return intent;
}

static Route classify(const json *verified,const json &state,const raw_snapshot &disk,const std::string &boot_id,
                      const std::string &kernel,const std::string &cmdline,const std::string &mounted) try {
    using std::string;
    const auto &phase=state.at("state");
    const auto &identity=state.at("candidate_identity");
    auto id=state.at("release").get<string>(),digest=state.at("bundle_sha256").get<string>();
    bool same=identity.at("stable_default")=="rockchip-kernel-"+id;
    if (verified) {
        if (!same || kernel!=id || *verified!=identity || state.at("known_good")!=true) return Route::unknown;
    } else if (same || state.contains("known_good")) return Route::unknown;
    if ((phase!="ARMING" && phase!="ARMED" && phase!="HEALTHY") ||
        boot_id.empty() || state.at("arm_boot_id").get<string>().empty() || state.at("arm_boot_id")==boot_id ||
        state.at("backend")!="RawBootstateBackend" || state.at("arm_candidate")!=identity ||
        identity.at("backend")!="RAW_REDUNDANT" || identity.at("release")!=id || identity.at("bundle_sha256")!=digest ||
        !storage::kernel_id(id) || digest.size()!=64 || digest.find_first_not_of("0123456789abcdef")!=string::npos ||
        cmdline.size()>8192 || cmdline.contains('\0')) return Route::unknown;
    raw_pair pair{};
    if (raw_select(&pair,disk.sectors[0],RAW_SIZE,disk.sectors[1],RAW_SIZE) || pair.errors[0] || pair.errors[1])
        return Route::unknown;
    auto &current=pair.records[pair.selected],&prior=pair.records[1-pair.selected];
    if (current.upgrade!=1 || prior.upgrade!=1 || current.sequence<=prior.sequence ||
        current.sequence-prior.sequence!=1 || current.count!=prior.count+1) return Route::unknown;
    auto marker="eaidk_ota_trial="+id+"@"+digest.substr(0,12);
    auto append=identity.at("parsed").at("append").get<string>();
    if (identity.at("marker")!=marker || !append.ends_with(" "+marker)) return Route::unknown;
    append.resize(append.size()-marker.size()-1);
    constexpr std::string_view hang=" eaidk_ota_hang_test=1";
    bool injected=append.ends_with(hang);
    if (injected) append.resize(append.size()-hang.size());
    std::istringstream tokens(cmdline);
    string base;
    unsigned markers=0;
    for (string token;tokens>>token;) {
        if (token==marker) ++markers;
        else base+=token+" ";
    }
    if (stable_uuid(append)!=mounted || stable_uuid(base)!=mounted) return Route::unknown;
    const auto &next=state.at("arm_successors");
    if ((verified && injected) || (current.count!=1 && current.count!=2)) return Route::unknown;
    auto expected=current.count==1?append+" "+marker:append;
    if (cmdline!=expected && cmdline!=expected+"\n") return Route::unknown;
    if (next.at(current.count==1?"trial_clear":"fallback_clear")!=clear_chain(disk)) return Route::unknown;
    if (current.count==1 && next.at("trial")==fingerprint(disk) && kernel==id && markers==1 && !injected &&
        (phase!="HEALTHY" || state.at("health_boot_id")==boot_id)) return Route::trial;
    if (current.count==2 && next.at("fallback")==fingerprint(disk) && !markers && (verified || kernel!=id) &&
        storage::kernel_id(kernel) && identity.at("stable_default")=="rockchip-kernel-"+kernel) return Route::fallback;
    return Route::unknown;
} catch (const std::exception &) { return Route::unknown; }

Route boot_route(const json &state,const raw_snapshot &disk,const std::string &boot_id,
                 const std::string &kernel,const std::string &cmdline,const std::string &mounted) {
    return classify(nullptr,state,disk,boot_id,kernel,cmdline,mounted);
}

Route known_good_route(const json &verified,const json &state,const raw_snapshot &disk,const std::string &boot_id,
                       const std::string &kernel,const std::string &cmdline,const std::string &mounted) {
    return classify(&verified,state,disk,boot_id,kernel,cmdline,mounted);
}

int arm(const Settings &opts,const Path &dir,const Path &boot,const Path &modules) try {
    try { if (!arm_platform(opts,dir,boot,modules)) return 3; }
    catch (const std::exception &) { return 3; }
    Store store(dir);
    auto state=store.read();
    const auto phase=state.at("state");
    if (state.contains("known_good") || (phase!="STAGED" && phase!="ARMING" && phase!="ARMED")) return 5;
    const auto path=storage::checked(boot,"extlinux/extlinux.conf");
    const auto original=read_file(path,65536);
    auto menu=storage::parse_menu(original);
    auto stable=menu.selected;
    if (!authorized(opts,state,stable)) return 3;
    std::string append;
    for (auto &[label,fields]:menu.entries) if (label==stable) append=fields.at("APPEND");
    auto epoch=current_epoch().boot;
    auto staged=state;
    staged["state"]="STAGED"; // only for rechecking the installed payload, never published
    Candidate conf;
    try {
        conf=verify_installed(dir,boot,modules,staged,stable_uuid(append));
        recovery_gate(boot,modules,stable);
    }
    catch (const std::exception &e) { log_error(e.what()); return 3; }
    auto gate=[&] {
        conf.verify();
        return idle_platform(boot) && read_file(path,65536)==original && current_epoch().boot==epoch &&
               !interrupted() && authorized(opts,state,stable);
    };
    auto read=[&] { auto fd=install_disk(boot,modules,append); return inspect_pair(fd.get()); };
    auto before=read();
    if (!gate()) return 3;
    auto hash=fingerprint(before);
    if (phase!="STAGED" && (state.at("arm_boot_id")!=epoch || state.at("backend")!="RawBootstateBackend" ||
        state.at("arm_candidate")!=conf.identity)) return 5;
    const auto &pair=before.pair;
    const auto &selected=pair.records[pair.selected];
    if (selected.upgrade) {
        // A retry can acknowledge an exact durable result, never issue a second arm.
        if (phase=="STAGED" || selected.count || pair.records[1-pair.selected].upgrade ||
            state.at("arm_after")!=hash || state.at("arm_successors")!=successors(before)) return 5;
        if (phase=="ARMED") {
            if (state.at("bootstate")!=raw_description(before)) return 5;
            std::cout<<"already armed via RawBootstateBackend; bootstate unchanged\n";
            return std::cout.flush()?0:1;
        }
    } else {
        raw_step step{};
        if (phase=="ARMED" || pair.records[1-pair.selected].upgrade || selected.count || pair.records[1-pair.selected].count ||
            raw_plan(&step,before.sectors[0],before.sectors[1],RAW_ARM,nullptr,0) || step.writes!=1) return 5;
        auto expected=before;
        std::memcpy(expected.sectors[step.target],step.bytes,RAW_SIZE);
        auto after=fingerprint(expected);
        if (phase=="STAGED") {
            state.update(json{{"state","ARMING"},{"backend","RawBootstateBackend"},{"arm_boot_id",epoch},
                {"arm_candidate",conf.identity},{"arm_before",hash},{"arm_after",after},
                {"arm_successors",successors(expected)}});
            store.publish(state,{{"release",state.at("release")},{"arm_after",after}});
        } else if (state.at("arm_before")!=hash || state.at("arm_after")!=after ||
                   state.at("arm_successors")!=successors(expected)) return 5;
        if (!gate()) return 3;
        raw_request request{"/dev/mmcblk2",RAW_ARM,true,true,nullptr,0};
        raw_snapshot result{};
        if (raw_execute_if(&request,&before,&result) || fingerprint(result)!=after) return 1;
    }
    // A previous invocation may have died between pwrite and fsync. Do not
    // acknowledge page-cache contents alone. Hold the read lock through publish.
    auto fd=install_disk(boot,modules,append);
    if (flock(fd.get(),LOCK_SH|LOCK_NB) || fsync(fd.get())) return 1;
    auto actual=inspect_pair(fd.get());
    if (state.at("arm_after")!=fingerprint(actual) || !gate()) return 1;
    state["state"]="ARMED";
    state["bootstate"]=raw_description(actual);
    store.publish(state,{{"release",state.at("release")},{"bootstate",state.at("bootstate")}});
    std::cout<<"candidate armed via RawBootstateBackend: /dev/mmcblk2\n";
    return std::cout.flush()?0:1;
} catch (const Conflict &e) { log_error(e.what()); return 5; }
}
