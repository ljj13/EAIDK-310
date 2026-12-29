#include "rescue.hpp"
#include <iostream>
int main(int argc,char **argv) try {
    if (argc!=5) return 2;
    eaidk::recovery::Volumes v{argv[1],argv[2],argv[3]};
    std::string_view op=argv[4];
    if (op=="fsck") return v.fsck();
    if (op=="detach") v.detach();
    else if (op=="audit") v.audit();
    else if (op=="ro" || op=="rw") v.attach(op=="ro");
    else return 2;
    return 0;
} catch (const std::exception &e) {
    std::cerr<<e.what()<<'\n';
    return 100;
}
