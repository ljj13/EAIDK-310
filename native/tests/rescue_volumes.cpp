#include "rescue.hpp"
#include "raw.h"
#include <sys/mman.h>
#include <unistd.h>
#include <iostream>
#include <cstdlib>
extern "C" int __real_renameat2(int,const char *,int,const char *,unsigned);
extern "C" int __wrap_renameat2(int a,const char *from,int b,const char *to,unsigned flags) {
    int rc=__real_renameat2(a,from,b,to,flags);
    if (!rc && std::getenv("EAIDK_TEST_DAMAGE") && eaidk::Path(to).filename().string().starts_with("Image-")) {
        if (truncate(to,1)) std::abort();
    }
    return rc;
}
int main(int argc,char **argv) try {
    if (argc<5) return 2;
    eaidk::recovery::Volumes v{argv[1],argv[2],argv[3]};
    std::string_view op=argv[4];
    if (op=="kernel-install") {
        std::vector<std::string_view> args(argv+5,argv+argc);
        v.install(args);
        return 0;
    }
    if (op=="fsck") return v.fsck();
    if (op=="status") {
        eaidk::Fd disk(memfd_create("raw-fixture",MFD_CLOEXEC));
        raw_record r{};
        r.sequence=77;
        for (int lba:{RAW_LBA_A,RAW_LBA_B}) {
            uint8_t bytes[RAW_SIZE]{};
            raw_encode(bytes,&r);
            if (pwrite(disk.get(),bytes,sizeof bytes,lba*512)!=RAW_SIZE) return 3;
            ++r.sequence;
        }
        return v.audit(disk.get());
    }
    if (op=="detach") v.detach();
    else if (op=="audit") v.audit();
    else if (op=="ro" || op=="rw") v.attach(op=="ro");
    else return 2;
    return 0;
} catch (const std::exception &e) {
    std::cerr<<e.what()<<'\n';
    return 100;
}
