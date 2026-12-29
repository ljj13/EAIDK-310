#include "ota_bundle.hpp"
#include <iostream>
#include <unistd.h>

static int fault,at,step;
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
    return inject()?-1:__real_write(fd,buf,n);
}
int __wrap_fsync(int fd) { return inject()?-1:__real_fsync(fd); }
int __wrap_renameat2(int a,const char *b,int c,const char *d,unsigned flags) {
    return inject()?-1:__real_renameat2(a,b,c,d,flags);
}
}
int main(int argc,char **argv) {
    if (argc!=5) return 90;
    using namespace eaidk;
    try {
        Path parent=argv[2];
        storage::Archive archive(argv[1],parent.parent_path());
        auto payload=storage::verify_payload(archive);
        fault=std::stoi(argv[4]);
        at=std::stoi(argv[3]);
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
