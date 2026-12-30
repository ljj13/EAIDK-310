#include "guard.hpp"
#include <iostream>
#include <csignal>
#include <ctime>
#include <optional>

namespace eaidk {
int wg(Args args) {
    constexpr auto usage="Usage: sudo eaidk-wg status | cert-status | diagnose | benchmark [up|down] | recover | uninstall --yes | firewall apply|remove | policy guard|apply|remove|rollback\n";
    if (args.size()==1 && (args.front()=="help" || args.front()=="--help" || args.front()=="-h")) {
        std::cout<<usage;
        return 0;
    }
    require_root();
    // Serialize before reading the role: never recover from stale configuration
    // after uninstall. ExecStop firewall remove must still run during disable.
    std::optional<Fd> management;
    if (!args.empty() && (args.front()=="recover" || args.front()=="uninstall" ||
        args.front()=="policy" || (args.front()=="firewall" && args.size()==2 && args[1]=="apply")))
        management.emplace(lock("/run/eaidk-wg-management.lock"));
    auto role=read_file("/etc/eaidk-wg/role",32);
    if (role.ends_with('\n')) role.pop_back();
    bool board=role=="board";
    if (!board && role!="server") throw std::runtime_error("no installed WG role");
    auto env=config(read_file("/etc/eaidk-wg/"+role+".env",65536));
    auto &name=env["WG_TLS_SERVER_NAME"];
    if (name.empty()) name="eaidk-wg.internal";
    gateway::Certificate cert{name,env["WG_PUBLIC_ENDPOINT"],board?"/etc/eaidk-wg/wss-ca.pem":
        "/etc/eaidk-wg/pki/issuer/ca.pem",env["WG_TLS_CERT"],board};
    std::signal(SIGPIPE,SIG_IGN);
    if (args.size()==1 && args.front()=="cert-status") return cert.status(std::cout);
    gateway::Monitor monitor{env,cert,[](const auto &cmd,auto timeout){return run(cmd,timeout);},
        [](const Path &path){return read_file(path,131072);}};
    if (!args.empty() && args.front()=="uninstall")
        return gateway::uninstall(monitor,args.subspan(1),"/",std::cout);
    if (args.size()==1 && args.front()=="recover") {
        if (!board) return gateway::server(monitor,"recover","/run/eaidk-wg",std::cout);
        return gateway::policy(monitor,"guard","/run/eaidk-wg","/usr/local/lib/eaidk-wg/nft-wg-policy.nft");
    }
    if (args.size()==2 && args.front()=="firewall" && args[1]!="recover")
        return gateway::server(monitor,args[1],"/run/eaidk-wg",std::cout);
    if (args.size()==2 && args.front()=="policy")
        return gateway::policy(monitor,args[1],"/run/eaidk-wg","/usr/local/lib/eaidk-wg/nft-wg-policy.nft");
    if (args.size()==1 && args.front()=="status") {
        std::string digest;
        try { digest=sha256("/usr/local/bin/wstunnel",128*1024*1024); }
        catch (const std::exception &) { log_error("cannot hash wstunnel"); }
        return monitor.status(std::cout,std::time(nullptr),digest);
    }
    if (args.size()==1 && args.front()=="diagnose") return monitor.diagnose(std::cout);
    if (!args.empty() && args.front()=="benchmark")
        return monitor.benchmark(args.subspan(1),std::cout,std::cerr);
    std::cout<<usage;
    return 2;
}
}
