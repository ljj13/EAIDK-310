#include "gateway.hpp"
#include <iostream>
#include <nlohmann/json.hpp>

using namespace eaidk;
using namespace eaidk::gateway;
int main() {
    auto fixture=nlohmann::json::parse(std::cin);
    Certificate cert{"","","","",fixture.at("role")=="board"};
    Settings env=fixture.at("env").get<Settings>();
    Monitor monitor{env,cert,[&](const Command &args,auto){
        std::string key=Path(args.front()).filename();
        for (size_t i=1;i<args.size();++i) key+=" "+args[i];
        if (key=="wg show wg-eaidk") throw std::runtime_error("unfiltered WG query");
        auto &record=fixture.at("commands").at(key);
        return Result{record.at(0).get<int>(),Stop::exited,record.at(1).get<std::string>(),""};
    },[](const Path &path){
        if (path!="/sys/class/net/wg-eaidk/mtu") throw std::runtime_error("unexpected path");
        return "1280\n";
    }};
    return monitor.status(std::cout,1000,std::string(64,'a'));
}
