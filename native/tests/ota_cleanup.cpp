#include "ota_cleanup.hpp"
#include "runtime.hpp"
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <unistd.h>

static std::string fault;
static int remaining;
static int copied=-1;
extern "C" int __real_dup(int);
extern "C" int __wrap_dup(int fd) {
    int result=__real_dup(fd);
    if (fault=="interrupt" && !--remaining && result>=0) {
        copied=result;
        std::raise(SIGTERM);
    }
    return result;
}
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
        if (fault=="interrupt") eaidk::handle_signals();
        remaining=std::stoi(argv[4]);
        eaidk::update::erase_tree(argv[1],eaidk::read_file(argv[2],8*1024*1024));
    } else return 2;
    return 0;
} catch (const std::exception &e) {
    if (fault=="interrupt" && (copied<0 || eaidk::interrupted()!=SIGTERM ||
        fcntl(copied,F_GETFD)!=-1 || errno!=EBADF)) return 4;
    std::cerr<<e.what()<<'\n';return 1;
}
