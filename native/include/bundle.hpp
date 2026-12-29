#pragma once
#include "io.hpp"
#include <set>
#include <map>
namespace eaidk::storage {
// Private, disposable extraction only. No trust in contents before manifest checks.
class Archive {
    Path scratch;
    void extract(const Path &file);
public:
    Path root;
    std::string release, digest;
    size_t members{};
    bool sidecar_verified{};
    std::set<std::string> files;
    Archive(const Path &file,const Path &parent);
    Archive(const Archive &)=delete;
    Archive &operator=(const Archive &)=delete;
    ~Archive();
};
struct Payload {
    std::string image, initrd, dtb, modules;
    std::map<std::string,std::string> hashes;
    size_t module_count{};
};
Payload verify_payload(const Archive &archive);
}
