#pragma once
#include "io.hpp"
#include <set>
#include <map>
namespace eaidk::storage {
// Private, disposable extraction only. No trust in contents before manifest checks.
struct BundleTree {
    Path root;
    std::string release;
    std::set<std::string> files;
};
class Archive : public BundleTree {
    Path scratch;
    void extract(const Path &file);
public:
    std::string digest;
    size_t members{};
    bool sidecar_verified{};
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
Payload verify_payload(const BundleTree &archive);
}
