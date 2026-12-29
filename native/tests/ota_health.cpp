#include "ota_health.hpp"
#include <iostream>
using namespace eaidk;
using namespace eaidk::update;
int main() {
    std::string line;
    while (std::getline(std::cin,line)) {
        auto input=json::parse(line);
        size_t index=0;
        int pauses=0;
        auto &files=input.at("files");
        Checks checks{"fixture",[&](const Path &p){return files.contains(p.string());},
            [&](const Path &p){return files.value(p.string(),std::string{});},
            [&](std::vector<std::string> args,int timeout){
                auto &step=input.at("steps").at(index++);
                if (step.at(0)!=args || timeout<=0 || timeout>15) throw std::runtime_error("probe drift");
                return Result{step.at(1).get<int>(),Stop::exited,step.at(2).get<std::string>(),{}};
            },[&](int seconds){if (seconds!=60) throw std::runtime_error("retry wait"); ++pauses;}};
        try {
            auto report=checks.probe("/boot",input.at("expected"),input.at("tries"),60);
            if (index!=input.at("steps").size() || pauses+1!=report.at("remote_attempts")) return 1;
            std::cout<<json::array({health_result(report),report})<<'\n';
        } catch (const UsageError &) { std::cout<<"null\n"; }
    }
}
