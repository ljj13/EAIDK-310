#include "health.hpp"
#include <iostream>
#include <unistd.h>

namespace eaidk {
using namespace monitor;
static Result execute(Words args, int timeout) {
    if (args.front()=="/usr/local/sbin/eaidk-wg") {
        // Never execute the public alias: during rollout it may still be a shell script.
        if (args.size()!=2 || args[1]!="diagnose") return {127,Stop::exited,{},{}};
        return run({"/proc/self/exe","wg","diagnose"},std::chrono::seconds(timeout),512*1024);
    }
    for (const char *dir : {"/usr/sbin/", "/usr/bin/"}) {
        string exe = dir + args.front();
        if (access(exe.c_str(), X_OK)) continue;
        args.front() = exe;
        auto result = run(args,std::chrono::seconds(timeout),512*1024);
        if (result.reason == Stop::timeout || result.reason == Stop::overflow) return {124,Stop::exited,{},{}};
        return result;
    }
    return {127,Stop::exited,{},{}};
}
static string scalar(const Json &v) {
    if (v.is_null()) return "None";
    if (v.is_boolean()) return v.get<bool>() ? "True" : "False";
    return v.is_string() ? v.get<string>() : v.dump();
}
static void render(const Json &j, const string &pad = {}) {
    if (j.is_object()) {
        for (auto &[key,v] : j.items()) {
            std::cout << pad << key << ':';
            if (v.is_structured()) { std::cout << '\n'; render(v,pad+"  "); }
            else std::cout << ' ' << scalar(v) << '\n';
        }
    } else for (auto &v : j) {
        if (v.is_structured()) { render(v,pad); std::cout << '\n'; }
        else std::cout << pad << "- " << scalar(v) << '\n';
    }
}
int health(Args args) {
    for (auto arg : args) {
        if (arg=="-h" || arg=="--help") { std::puts("Usage: eaidk-health {status,boot,usb,storage,network,wireguard} [--json]"); return 0; }
        if (arg=="--version") { std::puts("eaidk-health 1.1.0"); return 0; }
    }
    auto opts = parse(args,{"--json"},{});
    if (opts.positional.size()!=1) throw UsageError("expected one health view");
    auto view = opts.positional.front();
    Source source{"",execute,geteuid()==0};
    auto data = source.collect(view);
    if (opts.named.contains("--json")) std::cout << data.dump(2,' ',false,Json::error_handler_t::replace) << '\n';
    else {
        std::cout << "eaidk-health " << view << " @ " << scalar(data.at("collected_at")) << '\n';
        render(data);
    }
    return 0;
}
}
