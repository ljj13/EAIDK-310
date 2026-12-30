#include "ota_cleanup.hpp"
#include <cerrno>
#include <iostream>
#include <unistd.h>

static std::string fault;
static int remaining;
extern "C" int __real_fsync(int);
extern "C" int __real_unlinkat(int,const char *,int);
extern "C" int __wrap_fsync(int fd) {
    if (fault=="sync" && !--remaining) {errno=EIO;return -1;}
    return __real_fsync(fd);
}
extern "C" int __wrap_unlinkat(int fd,const char *path,int flags) {
    if (fault=="unlink" && !--remaining) {errno=EIO;return -1;}
    int rc=__real_unlinkat(fd,path,flags);
    if (fault=="crash" && !--remaining) _exit(73);
    return rc;
}
int main(int argc,char **argv) try {
    if (argc==2) std::cout<<eaidk::update::tree_manifest(argv[1]);
    else if (argc==5) {
        fault=argv[3];
        remaining=std::stoi(argv[4]);
        eaidk::update::erase_tree(argv[1],eaidk::read_file(argv[2],8*1024*1024));
    } else return 2;
    return 0;
} catch (const std::exception &e) {std::cerr<<e.what()<<'\n';return 1;}
