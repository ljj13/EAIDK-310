#include "boot_files.hpp"
#include <iostream>
int main(int argc,char **argv) try {
    if (argc!=2) return 2;
    std::cout<<eaidk::storage::audit_modules(argv[1])<<'\n';
    return 0;
} catch (const std::exception &e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
