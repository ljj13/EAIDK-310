#pragma once
#include "runtime.hpp"

namespace eaidk {
// A failed table lookup alone cannot distinguish absence from access errors.
template<class List> bool policy_absent(const Result &lookup,List list) {
    if (lookup.reason!=Stop::exited || lookup.code!=1) return false;
    auto tables=list();
    return tables.ok() && !tables.out.contains("wg_eaidk_policy");
}
}
