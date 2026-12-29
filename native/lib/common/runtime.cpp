#include "runtime.hpp"
#include <algorithm>
#include <cstdio>
#include <csignal>
#include <sys/utsname.h>
#include <nlohmann/json.hpp>

namespace eaidk {
Options parse(Args args, std::initializer_list<std::string_view> flags,
              std::initializer_list<std::string_view> values) {
    Options result;
    bool positional = false;
    while (!args.empty()) {
        auto word = args.front();
        args = args.subspan(1);
        if (positional || !word.starts_with('-') || word == "-") {
            result.positional.push_back(word);
            continue;
        }
        if (word == "--") { positional = true; continue; }
        auto eq = word.find('=');
        auto key = word.substr(0, eq);
        std::string_view val;
        if (std::ranges::contains(values, key)) {
            if (eq != word.npos) val = word.substr(eq+1);
            else {
                if (args.empty() || args.front().starts_with('-')) throw UsageError("missing value");
                val = args.front();
                args = args.subspan(1);
            }
            if (val.empty()) throw UsageError("empty value");
        } else if (!std::ranges::contains(flags, word)) throw UsageError("unknown option");
        if (!result.named.emplace(key, val).second) throw UsageError("duplicate option");
    }
    return result;
}

// Data only: never source, expand variables, or evaluate substitutions.
Settings config(std::string_view text) {
    if (text.size() > 65536 || text.contains('\0')) throw std::invalid_argument("invalid config");
    Settings result;
    while (!text.empty()) {
        auto end = text.find('\n');
        auto line = text.substr(0, end);
        text.remove_prefix(end == text.npos ? text.size() : end + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        auto start = line.find_first_not_of(" \t");
        if (start == line.npos || line[start] == '#') continue;
        line.remove_prefix(start);
        auto sep = line.find('=');
        auto key = line.substr(0, sep);
        if (sep == line.npos || key.empty() || key.size() > 128 || result.size() >= 256 ||
            key.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") != key.npos)
            throw std::invalid_argument("invalid config key");
        auto value = line.substr(sep + 1);
        if (value.starts_with('\'') || value.starts_with('"')) {
            if (value.size() < 2 || value.back() != value.front()) throw std::invalid_argument("invalid quotes");
            value = value.substr(1, value.size()-2);
        }
        if (!result.emplace(key, value).second) throw std::invalid_argument("duplicate config key");
    }
    return result;
}
std::string release() {
    struct utsname system{};
    if (uname(&system)) throw std::runtime_error("uname failed");
    return system.release;
}
void log_error(std::string_view message) {
    std::string line(message.substr(0, 512));
    for (auto &c : line) if (static_cast<unsigned char>(c) < 32 || c == 127) c = '?';
    std::fprintf(stderr, "eaidk: %s\n", line.c_str());
}
void print_json(const nlohmann::json &value) {
    auto line = value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    if (std::puts(line.c_str()) == EOF || std::fflush(stdout)) throw std::runtime_error("JSON output failed");
}
static volatile std::sig_atomic_t stopped;
static void stop(int n) { stopped = n; }
int interrupted() noexcept { return stopped; }
void handle_signals() {
    struct sigaction sa{};
    sa.sa_handler = stop;
    sigemptyset(&sa.sa_mask);
    for (int n : {SIGINT, SIGTERM, SIGHUP})
        if (sigaction(n, &sa, nullptr)) throw std::runtime_error("signal setup");
}
}
