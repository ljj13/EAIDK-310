#include "ota_auth.hpp"
#include "ota_bundle.hpp"
#include "raw.h"
#include <fcntl.h>
#include <iostream>
#include <unistd.h>

namespace eaidk { int ota(Args); }
namespace eaidk::update {
Epoch current_epoch() { return {"fixture",1700000000,120}; }
std::string physical_console() { return "/dev/ttyS2"; }
Fd install_disk(const Path &boot,const Path &,const std::string &append) {
    if (stable_uuid(append)!="10000000-0000-4000-8000-000000000001") throw Conflict("UUID mismatch");
    return Fd(open((boot/"raw").c_str(),O_RDONLY|O_NOFOLLOW));
}
}
int main(int argc,char **argv) try {
    if (argc==6 && std::string_view(argv[1])=="contract") {
        eaidk::update::Store store(argv[2]);
        try {
            auto candidate=eaidk::update::verify_installed(argv[2],argv[3],argv[4],store.read(),argv[5]);
            std::cout<<candidate.identity.dump()<<'\n';
            return 0;
        } catch (const std::exception &e) { std::cerr<<e.what()<<'\n'; return 3; }
    }
    if (argc==3 && std::string_view(argv[1])=="image") {
        eaidk::Fd fd(open(argv[2],O_WRONLY|O_CREAT|O_EXCL,0600));
        raw_record rec{};
        rec.sequence=77;
        for (auto sector:{RAW_LBA_A,RAW_LBA_B}) {
            uint8_t bytes[RAW_SIZE];
            raw_encode(bytes,&rec);
            if (pwrite(fd.get(),bytes,RAW_SIZE,sector*RAW_SIZE)!=RAW_SIZE) return 2;
            ++rec.sequence;
        }
        return 0;
    }
    std::vector<std::string_view> args(argv+1,argv+argc);
    return eaidk::ota(args);
} catch (const std::exception &e) { std::cerr<<e.what()<<'\n'; return 1; }
