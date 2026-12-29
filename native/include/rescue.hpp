#pragma once
#include "io.hpp"
#include "runtime.hpp"
namespace eaidk::recovery {
bool tf_source(std::string_view source);
std::string require_tf();
int overview(const Path &target,int disk,std::ostream &out);
void check_gpt(int fd);
Fd emmc(bool writable);
struct Volumes {
    Path root,boot,target;
    int fsck() const;
    int audit(int status_disk=-1) const;
    void install(Args args) const;
    bool prepare_write() const;
    void attach(bool readonly) const;
    void detach() const;
};
Volumes partitions(int disk);
struct Restore {
    bool idb;
    std::string image;
    static Restore load(Args args);
    void apply(int fd) const;
};
}
