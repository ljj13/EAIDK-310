#pragma once
#include "io.hpp"
#include "runtime.hpp"
#include <functional>
#include <nlohmann/json.hpp>

namespace eaidk::monitor {
using Json = nlohmann::ordered_json;
using Words = std::vector<std::string>;
using std::string;
string trim(std::string_view s);
Words lines(const string &s);
Words split(const string &s);
Json integer(std::string_view s);
Json nullable(const string &s);
// Injection is internal to the fixture target; no environment or CLI overrides.
struct Source {
    string prefix;
    std::function<Result(Words, int)> command;
    bool root;
    int64_t snapshot_time = -1;
    string text(const string &path) const;
    Words entries(const string &dir, std::string_view starts) const;
    Result cmd(Words args, int timeout=20) const { return command(std::move(args),timeout); }
    Json identity() const;
    Json thermal() const;
    Json failed() const;
    Json disk() const;
    Json status() const;
    Json boot() const;
    Json storage() const;
    Json network() const;
    Json wireguard() const;
    Json collect(std::string_view view) const;
};
}
