#pragma once
#include "io.hpp"
#include <set>
namespace eaidk::storage {
// Private, disposable extraction only. No trust in contents before manifest checks.
class Archive {
    Path scratch;
    void extract(const Path &file);
public:
    Path root;
    std::string release, digest;
    std::set<std::string> files;
    Archive(const Path &file,const Path &parent);
    Archive(const Archive &)=delete;
    Archive &operator=(const Archive &)=delete;
    ~Archive();
};
}
