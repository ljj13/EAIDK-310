#include "boot_files.hpp"
#include <nlohmann/json.hpp>
#include <iostream>
int main(int argc,char **argv) try {
    if (argc!=2) return 2;
    eaidk::print_json(eaidk::storage::offline(argv[1]));
    return 0;
} catch (const std::exception &e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
