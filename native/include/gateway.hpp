#pragma once
#include "io.hpp"
#include "runtime.hpp"
#include <iosfwd>
#include <functional>

namespace eaidk::gateway {
struct Certificate {
    std::string name, endpoint;
    Path ca, leaf;
    bool board;
    // Verification succeeds even inside the warning period. Only the
    // reporting commands turn the 30-day warning into exit status 1.
    bool verify(std::ostream *report, bool &warning) const;
    int status(std::ostream &report) const;
};
using Command = std::vector<std::string>;
struct Monitor {
    const Settings &env;
    const Certificate &cert;
    std::function<Result(const Command &,std::chrono::seconds)> exec;
    std::function<std::string(const Path &)> read;
    std::string get(std::string_view key,const std::string &fallback) const;
    std::string iface() const;
    int status(std::ostream &out,int64_t now,const std::string &digest) const;
    int diagnose(std::ostream &out) const;
    int benchmark(Args args,std::ostream &out,std::ostream &err) const;
};
}
