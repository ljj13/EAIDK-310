#pragma once
#include "applet.hpp"
#include <chrono>
#include <map>
#include <vector>
#include <string>
#include <stdexcept>
#include <nlohmann/json_fwd.hpp>

namespace eaidk {
struct UsageError : std::invalid_argument { using std::invalid_argument::invalid_argument; };
using Clock = std::chrono::steady_clock;
using Settings = std::map<std::string, std::string, std::less<>>;
struct Options {
    Settings named;
    std::vector<std::string_view> positional;
};
Options parse(Args args, std::initializer_list<std::string_view> flags,
              std::initializer_list<std::string_view> values);
Settings config(std::string_view text);
std::string release();
void log_error(std::string_view message);
void print_json(const nlohmann::json &value);
void handle_signals();
int interrupted() noexcept;
enum class Stop { exited, signal, timeout, overflow, cancelled };
struct Result {
    int code = -1;
    Stop reason = Stop::exited;
    std::string out, err;
    bool ok() const { return reason == Stop::exited && code == 0; }
};
// Only pass trusted absolute executable names; arguments remain literal.
Result run(const std::vector<std::string> &args,
           std::chrono::milliseconds timeout = std::chrono::seconds(5),
           size_t limit = 128*1024);
}
