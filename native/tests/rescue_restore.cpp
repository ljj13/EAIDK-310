#include "rescue.hpp"
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>
namespace { std::string_view fault; }
extern "C" {
int __real_fsync(int);
ssize_t __real_pread(int,void *,size_t,off_t);
ssize_t __real_pwrite(int,const void *,size_t,off_t);
int __wrap_fsync(int fd) { return fault=="sync"?-1:__real_fsync(fd); }
ssize_t __wrap_pwrite(int fd,const void *p,size_t n,off_t off) {
    return __real_pwrite(fd,p,fault=="short"?511:n,off);
}
ssize_t __wrap_pread(int fd,void *p,size_t n,off_t off) {
    auto rc=__real_pread(fd,p,fault=="read"?511:n,off);
    if (fault=="corrupt" && rc>0 && off>=12*1024*1024-65536) static_cast<char *>(p)[rc-1]^=1;
    return rc;
}
}
int main(int argc,char **argv) try {
    if (argc<4 || dup2(std::stoi(argv[1]),3)<0) return 2;
    --argc; ++argv;
    struct stat st{};
    if (argc<3 || fstat(3,&st) || !S_ISREG(st.st_mode) || st.st_size!=16*1024*1024) return 2;
    fault=argv[1];
    std::vector<std::string_view> args(argv+2,argv+argc);
    using eaidk::recovery::Restore;
    if (fault=="load") Restore::load(args).apply(3);
    else {
        bool idb=args.front()=="idbloader";
        Restore{idb,std::string((idb?16192u:8192u)*512u,'X')}.apply(3);
    }
    return 0;
} catch (const std::exception &e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
