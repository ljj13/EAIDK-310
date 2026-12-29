#pragma once
#include "gateway.hpp"

namespace eaidk::gateway {
// One timer invocation. Policy operations share guard.lock with manual actions.
struct Guard {
    const Monitor &monitor;
    Path dir;
    std::function<bool()> present, apply, remove, tls;
    std::function<void()> pause;
    int tick(std::string_view action,uint64_t uptime,uint64_t epoch) const;
};
}
