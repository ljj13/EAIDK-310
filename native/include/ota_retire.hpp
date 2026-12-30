#pragma once
#include "ota_store.hpp"
#include <set>

namespace eaidk::update {
struct Retirement {
    std::string menu;
    std::set<std::string> unlink;
};
Retirement retirement_plan(const json &graph,const std::string &id,const std::string &original,const Path &modules);
}
