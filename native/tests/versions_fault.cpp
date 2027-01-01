#include <cerrno>
#include <cstdlib>
#include <string_view>
#include <unistd.h>

static bool fault(std::string_view mode) {
    const char *value=std::getenv("TEST_VERSION_FAULT");
    return value && value==mode;
}
extern "C" ssize_t __real_write(int,const void *,size_t);
extern "C" ssize_t __wrap_write(int fd,const void *p,size_t n) {
    if (fd>2 && fault("space")) { errno=ENOSPC; return -1; }
    return __real_write(fd,p,n);
}
extern "C" int __real_renameat2(int,const char *,int,const char *,unsigned);
extern "C" int __wrap_renameat2(int a,const char *src,int b,const char *dest,unsigned flags) {
    if (fault("install")) _exit(71);
    return __real_renameat2(a,src,b,dest,flags);
}
extern "C" int __real_rename(const char *,const char *);
extern "C" int __wrap_rename(const char *src,const char *dest) {
    if (fault("activate")) _exit(72);
    return __real_rename(src,dest);
}
