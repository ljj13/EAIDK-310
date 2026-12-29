#include "bundle.hpp"
#include <iostream>
int main(int argc,char **argv) try {
    if (argc!=3) return 2;
    eaidk::storage::Archive bundle(argv[1],argv[2]);
    auto payload=eaidk::storage::verify_payload(bundle);
    std::cout<<bundle.release<<' '<<payload.module_count<<' '<<payload.hashes.size()<<' '<<payload.dtb<<'\n';
    return 0;
} catch (const std::exception &e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
