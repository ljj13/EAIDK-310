#include "runtime.hpp"
#include <array>
#include <cerrno>
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
using namespace eaidk;
using namespace std::literals;
static void check(bool ok) { if (!ok) throw std::runtime_error("check failed"); }
static void reject(auto fn) {
    try { fn(); } catch (const std::invalid_argument &) { return; }
    throw std::runtime_error("unexpected acceptance");
}
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    std::string_view mode(argv[1]);
    if (mode == "cli") {
        auto options = [](auto words) { return parse(words, {"--json"}, {"--backend"}).named; };
        check(options(std::array{"--backend=raw"sv,"--json"sv}).at("--backend") == "raw");
        reject([&]{ options(std::array{"--json=yes"sv}); });
        reject([&]{ options(std::array{"--backend"sv,"--json"sv}); });
        reject([&]{ options(std::array{"--json"sv,"--json"sv}); });
        reject([&]{ options(std::array{"--unknown"sv}); });
        auto words = std::array{"show"sv,"--"sv,"--json"sv};
        check(parse(words, {}, {}).positional.at(1) == "--json");
    } else if (mode == "config") {
        check(config(" # demo\r\nA='$(false)=foo'\n").at("A") == "$(false)=foo");
        reject([]{ config("A=1\nA=2"); });
        reject([]{ config("x='broken"); });
        reject([]{ config("A=B\0C"sv); });
        reject([]{ config(std::string(65537, 'a')); });
    } else if (mode == "system") {
        check(!release().empty());
        log_error("test\nonly");
    } else if (mode == "exec") {
        auto r = run({"/usr/bin/printf", "%s", "$(false) $HOME; *"});
        check(r.ok() && r.out == "$(false) $HOME; *" && r.err.empty());
        check(run({"/usr/bin/false"}).code == 1);
        check(run({"/usr/bin/env"}).out == "PATH=/usr/sbin:/usr/bin:/sbin:/bin\nLC_ALL=C\n");
        check(run({"/nonexistent/eaidk-command"}).code == 127);
        r = run({"/usr/bin/ls", "/nonexistent/eaidk-file"});
        check(r.code == 2 && !r.err.empty() && r.out.empty());
        reject([]{ run({"printf"}); });
        reject([]{ run({"/usr/bin/true", std::string("a\0b",3)}); });
    } else if (mode == "timeout") {
        auto start = Clock::now();
        check(run({"/usr/bin/sleep", "10"}, 80ms).reason == Stop::timeout);
        check(run({"/usr/bin/yes"}, 3s, 10000).reason == Stop::overflow);
        check(Clock::now() - start < 4s);
        check(waitpid(-1, nullptr, WNOHANG) == -1 && errno == ECHILD);
    } else if (mode == "signals") {
        handle_signals();
        auto parent = getpid();
        auto sender = fork();
        if (sender < 0) return 3;
        if (!sender) { usleep(80000); kill(parent, SIGTERM); _exit(0); }
        auto r = run({"/usr/bin/sleep", "5"});
        check(waitpid(sender, nullptr, 0) == sender && interrupted() == SIGTERM);
        check(r.reason == Stop::cancelled && !r.ok());
        check(run({"/usr/bin/true"}).reason == Stop::cancelled);
    } else return 2;
}
