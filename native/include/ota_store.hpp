#pragma once
#include "io.hpp"
#include <nlohmann/json.hpp>

namespace eaidk::update {
using nlohmann::json;
json document(const Path &path, size_t limit = 1024*1024);
json snapshot(const Path &dir);
std::string utc();
int arm_candidate(const Path &state_dir,const Path &device);
int rollback_candidate(const Path &state_dir,const Path &device);

// Metadata only. Boot files, RAW and authorization are never replayed here.
// Caller establishes a trusted parent and verifies lifecycle preconditions.
class Store {
    const Path dir;
    Fd guard;
    void finish();
public:
    explicit Store(const Path &root);
    json read() const { return snapshot(dir); }
    void publish(json next, json event);
};
}
