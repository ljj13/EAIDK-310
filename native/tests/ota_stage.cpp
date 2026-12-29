#include "ota_bundle.hpp"
#include <unistd.h>
#include <iostream>

static int fault,at,step;
static bool published;
static bool inject() {
    if (++step!=at) return false;
    if (!fault) _exit(86);
    errno=fault;
    return true;
}
extern "C" {
ssize_t __real_write(int,const void *,size_t);
int __real_fsync(int);
int __real_renameat2(int,const char *,int,const char *,unsigned);
ssize_t __wrap_write(int fd,const void *buf,size_t n) {
    if (!step && inject()) return -1;
    return __real_write(fd,buf,n);
}
int __wrap_fsync(int fd) {
    if (published && inject()) return -1;
    return __real_fsync(fd);
}
int __wrap_renameat2(int a,const char *b,int c,const char *d,unsigned flags) {
    if (inject()) return -1;
    published=true;
    return __real_renameat2(a,b,c,d,flags);
}
}
int main(int argc,char **argv) {
    if (argc!=5) return 90;
    at=std::stoi(argv[3]);
    fault=std::stoi(argv[4]);
    try { return eaidk::update::stage(argv[1],argv[2]); }
    catch (const std::exception &e) { std::cerr<<e.what()<<'\n'; return step==at?87:88; }
}
