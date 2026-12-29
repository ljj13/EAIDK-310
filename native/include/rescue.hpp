#pragma once
#include "io.hpp"
#include "runtime.hpp"
namespace eaidk::recovery {
bool tf_source(std::string_view source);
void require_tf();
void check_gpt(int fd);
Fd emmc(bool writable);
struct Volumes {
    Path root,boot,target;
    int fsck() const;
    void audit() const;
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
