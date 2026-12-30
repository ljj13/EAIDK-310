#pragma once
#include "ota_store.hpp"
#include "runtime.hpp"
#include <set>

namespace eaidk::update {
// Caller holds Store. Keep the returned shared media lock until publication completes.
Fd retirement_gate(const Settings &opts,const Path &dir,const Path &boot,const Path &modules,const json &state);
json retire(const Settings &opts,const Path &dir,const Path &boot,const Path &modules,const std::string &id);
struct Retirement {
    std::string menu;
    std::set<std::string> unlink;
};
Retirement retirement_plan(const json &graph,const std::string &id,const std::string &original,const Path &modules);
}
