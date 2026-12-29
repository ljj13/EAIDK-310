#pragma once
#include "io.hpp"
#include "runtime.hpp"
#include <iosfwd>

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
}
