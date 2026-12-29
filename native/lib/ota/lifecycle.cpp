#include "ota_store.hpp"
#include "raw.h"
#include <iostream>
#include <unistd.h>

namespace eaidk::update {
namespace {
int raw_transition(const Path &device, raw_action action, const std::string &label) {
    if (getuid() || geteuid()) return 3;
    std::array<uint8_t,16> bytes{};
    if (label.size()>sizeof bytes) return 2;
    std::copy(label.begin(),label.end(),bytes.begin());
    raw_request req{device.c_str(),action,true,true,bytes.data(),label.size()};
    raw_snapshot out{};
    auto err=raw_execute(&req,&out);
    if (err!=RAW_OK || out.selection!=RAW_OK) return err==RAW_BUSY?5:4;
    return 0;
}
}
int arm_candidate(const Path &state_dir,const Path &device) try {
    if (getuid() || geteuid()) return 3;
    Store store(state_dir); auto state=store.read();
    auto current=state.value("state","");
    if (current!="STAGED" && current!="ARMED") return 5;
    auto release=state.value("release",""); if (release.empty()) return 5;
    if (current=="ARMED") return 0;
    int rc=raw_transition(device,RAW_ARM,release); if (rc) return rc;
    state["state"]="ARMED"; state["backend"]="RAW_REDUNDANT"; state["bootstate_device"]=device.string();
    store.publish(state,{{"note","candidate armed by native lifecycle"}});
    std::cout<<"candidate armed via RAW_REDUNDANT\n"; return 0;
} catch (...) { return 1; }
int rollback_candidate(const Path &state_dir,const Path &device) try {
    if (getuid() || geteuid()) return 3;
    Store store(state_dir); auto state=store.read();
    auto current=state.value("state","");
    if (current!="ARMED" && current!="HEALTH_PENDING" && current!="HEALTHY" && current!="FAILED") return 5;
    int rc=raw_transition(device,RAW_CLEAR,""); if (rc) return rc;
    state["state"]="ROLLED_BACK"; state["backend"]="RAW_REDUNDANT";
    store.publish(state,{{"note","candidate rolled back by native lifecycle"}});
    std::cout<<"rolled back via RAW_REDUNDANT\n"; return 0;
} catch (...) { return 1; }
}
