#pragma once
#include "ota_store.hpp"
#include "runtime.hpp"
#include <functional>

namespace eaidk::update {
struct Checks {
    std::string kernel;
    std::function<bool(const Path &)> present;
    std::function<std::string(const Path &)> text;
    std::function<Result(std::vector<std::string>,int)> command;
    std::function<void(int)> pause;
    json probe(const Path &boot,const std::string &expected,int retries,int wait) const;
};
int health_result(const json &report);
Checks live_checks();
struct Epoch;
bool fresh_health(const json &state,const Epoch &now);
struct KnownBundle { Path file,scratch; std::string pin; };
int known_commit(const Settings &opts,const Path &dir,const Path &boot,const Path &modules,const KnownBundle &known);
int ota_health(const Settings &opts,const Path &dir,const Path &boot,const Path &modules,Args args,
               const KnownBundle *known=nullptr);
}
