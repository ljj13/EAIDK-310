#pragma once
#include "ota_store.hpp"
#include "runtime.hpp"

namespace eaidk::update {
struct Epoch { std::string boot; int64_t wall,uptime; };
Epoch current_epoch();
std::string physical_console();
int authorize_local(const Settings &opts,Args args);
bool authorized(const Settings &opts,const json &state,const std::string &stable,bool committing=false);
}
