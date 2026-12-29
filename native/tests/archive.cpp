#include "bundle.hpp"
#include <iostream>
int main(int argc,char **argv) try {
    if (argc!=3) return 2;
    eaidk::storage::Archive bundle(argv[1],argv[2]);
    std::cout<<bundle.release<<' '<<bundle.digest<<' '<<bundle.files.size()<<'\n';
    for (const auto &name:bundle.files)
        std::cout<<eaidk::sha256(bundle.root/name,96*1024*1024)<<"  "<<name<<'\n';
    return 0;
} catch (const std::exception &e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
