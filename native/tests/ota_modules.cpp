#include "ota_bundle.hpp"
#include <iostream>
#include <unistd.h>

static int fault,at,step;
static bool boot,first=true;
static bool inject() {
    if (!at || ++step!=at) return false;
    if (!fault) _exit(86);
    errno=fault;
    return true;
}
extern "C" {
ssize_t __real_write(int,const void *,size_t);
int __real_fsync(int);
int __real_renameat2(int,const char *,int,const char *,unsigned);
ssize_t __wrap_write(int fd,const void *buf,size_t n) {
    if ((!boot || first) && inject()) return -1;
    first=false;
    return __real_write(fd,buf,n);
}
int __real_linkat(int,const char *,int,const char *,int);
int __wrap_linkat(int a,const char *b,int c,const char *d,int flags) {
    first=true;
    return inject()?-1:__real_linkat(a,b,c,d,flags);
}
int __wrap_fsync(int fd) { return inject()?-1:__real_fsync(fd); }
int __wrap_renameat2(int a,const char *b,int c,const char *d,unsigned flags) {
    return inject()?-1:__real_renameat2(a,b,c,d,flags);
}
}
int main(int argc,char **argv) {
    if (argc!=5 && argc!=6) return 90;
    using namespace eaidk;
    try {
        Path parent=argv[2];
        storage::Archive archive(argv[1],parent.parent_path());
        auto payload=storage::verify_payload(archive);
        fault=std::stoi(argv[4]);
        at=std::stoi(argv[3]);
        if (argc==6) {
            boot=first=true;
            auto result=update::install_boot(parent,archive.root,payload);
            at=0;
            update::install_boot(parent,archive.root,payload,true);
            std::cout<<result.dump()<<'\n';
            return 0;
        }
        auto run=[&](bool audit) {
            return update::install_modules(parent,archive.root,payload,archive.release,archive.digest,audit);
        };
        auto result=run(false);
        at=0;
        if (run(true)!=result) return 91;
        std::cout<<result<<'\n';
    } catch (const std::exception &e) {
        std::cerr<<e.what()<<'\n';
        return at && at==step?87:88;
    }
}
