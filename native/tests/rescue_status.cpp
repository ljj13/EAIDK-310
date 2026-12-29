#include "rescue.hpp"
#include <fcntl.h>
#include <iostream>
int main(int argc,char **argv) {
    if (argc!=3) return 2;
    eaidk::Fd disk(open(argv[2],O_RDONLY|O_CLOEXEC|O_NOFOLLOW));
    return eaidk::recovery::overview(argv[1],disk.get(),std::cout);
}
