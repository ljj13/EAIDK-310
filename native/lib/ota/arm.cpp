#include "boot_files.hpp"
#include "ota_auth.hpp"
#include "ota_bundle.hpp"
#include "raw_json.hpp"
#include <cstring>
#include <iostream>
#include <sys/file.h>
#include <unistd.h>

namespace eaidk::update {
namespace {
std::string fingerprint(const raw_snapshot &s) {
    Sha256 sum;
    sum.update(reinterpret_cast<const char *>(&s.sectors),sizeof s.sectors);
    return sum.finish();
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
}

int arm(const Settings &opts,const Path &dir,const Path &boot,const Path &modules) try {
    try { if (!arm_platform(opts,dir,boot,modules)) return 3; }
    catch (const std::exception &) { return 3; }
    Store store(dir);
    auto state=store.read();
    const auto phase=state.at("state");
    if (phase!="STAGED" && phase!="ARMING" && phase!="ARMED") return 5;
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
    try { conf=verify_installed(dir,boot,modules,staged,stable_uuid(append)); }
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
            state.at("arm_after")!=hash) return 5;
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
                {"arm_candidate",conf.identity},{"arm_before",hash},{"arm_after",after}});
            store.publish(state,{{"release",state.at("release")},{"arm_after",after}});
        } else if (state.at("arm_before")!=hash || state.at("arm_after")!=after) return 5;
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
