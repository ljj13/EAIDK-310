#pragma once
#include "io.hpp"
#include <nlohmann/json.hpp>

namespace eaidk::update {
using nlohmann::json;
json document(const Path &path, size_t limit = 1024*1024);
json snapshot(const Path &dir);
std::string utc();

// Metadata only. Boot files, RAW and authorization are never replayed here.
// Caller establishes a trusted parent and verifies lifecycle preconditions.
class Store {
    const Path dir;
    Fd guard;
    void finish();
public:
    enum class Mode { normal, prune };
    explicit Store(const Path &root,Mode mode=Mode::normal);
    json read() const { return snapshot(dir); }
    void publish(json next, json event);
};
}
