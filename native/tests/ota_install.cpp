#include "ota_auth.hpp"
#include "ota_trial.hpp"
#include "ota_bundle.hpp"
#include "raw.h"
#include <fcntl.h>
#include <iostream>
#include <unistd.h>

namespace eaidk { int ota(Args); }
static eaidk::Path image;
extern "C" raw_error __real_raw_execute_if(const raw_request *,const raw_snapshot *,raw_snapshot *);
extern "C" raw_error __wrap_raw_execute_if(const raw_request *r,const raw_snapshot *expected,raw_snapshot *out) {
    auto request=*r;
    request.device=false;
    request.path=image.c_str();
    if (std::filesystem::exists(image.parent_path()/"before-write")) _exit(71);
    auto rc=__real_raw_execute_if(&request,expected,out);
    if (!rc && std::filesystem::exists(image.parent_path()/"after-write")) _exit(72);
    return rc;
}
namespace eaidk::update {
bool arm_platform(const Settings &,const Path &,const Path &boot,const Path &) {
    image=boot/"raw";
    return std::filesystem::is_regular_file(image);
}
bool idle_platform(const Path &boot) { return std::filesystem::exists(boot/"idle"); }
Epoch current_epoch() { return {"fixture",1700000000,120}; }
std::string physical_console() { return "/dev/ttyS2"; }
Fd install_disk(const Path &boot,const Path &,const std::string &append) {
    if (stable_uuid(append)!="10000000-0000-4000-8000-000000000001") throw Conflict("UUID mismatch");
    return Fd(open((boot/"raw").c_str(),O_RDONLY|O_NOFOLLOW));
}
}
int main(int argc,char **argv) try {
    if (argc==3 && std::string_view(argv[1])=="routes") {
        using namespace eaidk::update;
        for (auto &item:document(argv[2])) {
            raw_snapshot disk{};
            auto sectors=item.at("sectors").get<std::vector<uint8_t>>();
            if (sectors.size()!=sizeof disk.sectors) return 2;
            std::memcpy(disk.sectors,sectors.data(),sectors.size());
            auto got=boot_route(item.at("state"),disk,item.at("boot"),item.at("kernel"),item.at("cmd"),item.at("uuid"));
            std::cout<<(got==Route::trial?"trial":got==Route::fallback?"fallback":"unknown")<<'\n';
        }
        return 0;
    }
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
