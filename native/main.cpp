#include "runtime.hpp"
#include <nlohmann/json.hpp>
#include <array>
#include <exception>
#include <cstdio>
#include <unistd.h>

namespace eaidk {
#define APPLET(name) int name(Args);
#include <registry.inc>
#undef APPLET
static constexpr Applet commands[] = {
#define APPLET(name) {#name, name},
#include <registry.inc>
#undef APPLET
    {{}, nullptr}
};
}

int main(int argc, char **argv) try {
    using namespace eaidk;
    if (geteuid() != getuid() || getegid() != getgid()) return 126;
    if (argc < 1 || argc > 129) return 2;
    std::array<std::string_view, 128> storage{};
    for (int i = 1; i < argc; ++i) storage[static_cast<size_t>(i - 1)] = argv[i];
    auto args = Args(storage).first(static_cast<size_t>(argc - 1));
    std::string_view name(argv[0]);
    // Restricted self-dispatch for health. Normal applet and role checks still apply.
    if (name=="/proc/self/exe" && args.size()==2 && args[0]=="wg" && args[1]=="diagnose")
        name="eaidk";
    name.remove_prefix(name.rfind('/') + 1);
    if (name == "eaidk") {
        name = args.empty() ? "help" : args.front();
        if (!args.empty()) args = args.subspan(1);
        if (name == "help" || name == "--help" || name == "list") {
            if (!args.empty()) return 2;
            if (name != "list") std::puts("Usage: eaidk help | version [--json] | list | APPLET [ARGS...]\nFor applet usage: eaidk APPLET --help");
            for (const auto &cmd : commands) if (cmd.run) std::puts(cmd.name.data());
            return 0;
        }
        if (name == "version" || name == "--version") {
            if (args.size()==1 && args.front()=="--json") {
                auto features=nlohmann::json::array();
                for (const auto &cmd:commands) if (cmd.run) features.push_back(cmd.name);
                print_json({{"version",EAIDK_VERSION},{"profile",EAIDK_PROFILE},{"revision",EAIDK_REVISION},
                            {"compiler",__VERSION__},{"applets",features},{"raw_abi",1}});
                return 0;
            }
            if (!args.empty()) return 2;
            std::puts("eaidk " EAIDK_VERSION " " EAIDK_PROFILE " " EAIDK_REVISION);
            return 0;
        }
    } else if (name.starts_with("eaidk-")) name.remove_prefix(6);
    else return 127;
    for (const auto &cmd : commands) if (cmd.run && name == cmd.name) return cmd.run(args);
    std::fputs("eaidk: unknown or disabled applet\n", stderr);
    return 127;
} catch (const eaidk::UsageError &e) {
    eaidk::log_error(e.what());
    return 2;
} catch (const std::exception &e) {
    eaidk::log_error(e.what());
    return 1;
}
