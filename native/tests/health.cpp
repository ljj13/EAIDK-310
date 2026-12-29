#include "health.hpp"
#include <iostream>
using namespace eaidk::monitor;
int main(int argc,char **argv) {
    if (argc!=3) return 2;
    Json fixture;
    std::cin >> fixture;
    Source src{argv[1],[&](Words args,int) -> eaidk::Result {
        string key;
        for (auto &s : args) { if (!key.empty()) key+=' '; key+=s; }
        if (!fixture.contains(key)) return {127,eaidk::Stop::exited,{},{}};
        auto &entry=fixture.at(key);
        return {entry.at(0).get<int>(),eaidk::Stop::exited,entry.at(1).get<string>(),{}};
    },fixture.value("_root",false),1000};
    std::cout << src.collect(argv[2]).dump() << '\n';
}
