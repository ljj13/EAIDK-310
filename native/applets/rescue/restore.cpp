#include "rescue.hpp"
#include <array>
#include <cstring>
#include <iostream>
#include <openssl/evp.h>
#include <poll.h>
#include <unistd.h>

namespace eaidk::recovery {
namespace {
// P10 actually captured 16192 sectors, not the entire gap up to LBA 16384.
constexpr size_t length(bool idb) { return (idb?16192u:8192u)*512u; }
void confirm() {
    auto deadline=Clock::now()+std::chrono::seconds(60);
    for (char expected:std::string_view("RESTORE\n")) {
        auto left=std::chrono::duration_cast<std::chrono::milliseconds>(deadline-Clock::now());
        pollfd input{0,POLLIN,0};
        char c=0;
        if (interrupted() || left.count()<=0 || poll(&input,1,static_cast<int>(left.count()))!=1 ||
            read(0,&c,1)!=1 || c!=expected) throw std::runtime_error("restore aborted");
    }
}
}
Restore Restore::load(Args args) {
    auto options=parse(args,{"--yes"},{"--window"});
    auto window=options.named["--window"];
    if (options.positional.size()!=1 || !options.named.contains("--yes") ||
        (window!="uboot" && window!="idbloader"))
        throw UsageError("uboot-restore FILE --window {idbloader|uboot} --yes");
    bool idb=window=="idbloader";
    auto image=read_file(options.positional.front(),length(idb));
    std::array<unsigned char,32> digest{};
    size_t n=0;
    if (image.size()!=length(idb) || !EVP_Q_digest(nullptr,"SHA256",nullptr,image.data(),image.size(),digest.data(),&n)
        || n!=digest.size()) throw std::runtime_error("invalid restore image");
    constexpr char hex[]="0123456789abcdef";
    std::string sum;
    for (auto b:digest) { sum+=hex[b>>4]; sum+=hex[b&15]; }
    if (sum!=(idb?"b0986fbe7129739c08eee9e51fd1ce49b5a241924349e2e49b2304454c4a6a6a":
                 "ffeedcb6607c4cda2e9a87754fec875fd24fc8499af573ad4b865587033b4904"))
        throw std::runtime_error("unrecognized P10 restore image");
    return {idb,std::move(image)};
}
void Restore::apply(int fd) const {
    if (image.size()!=length(idb)) throw std::runtime_error("invalid window length");
    off_t base=idb?64*512:16384*512;
    std::cout<<"ABOUT TO RAW-WRITE /dev/mmcblk2 "<<(idb?"idbloader [64,16256)":"uboot [16384,24576)")
             <<"\nInterruption may require Maskrom recovery.\ntype exactly RESTORE to continue: "<<std::flush;
    if (!std::cout) throw std::runtime_error("confirmation unavailable");
    confirm();
    if (interrupted() || pwrite(fd,image.data(),image.size(),base)!=static_cast<ssize_t>(image.size()) || fsync(fd))
        throw std::runtime_error("restore write/sync failed; do not reboot");
    std::array<char,65536> bytes;
    for (size_t i=0;i<image.size();i+=bytes.size()) {
        auto len=std::min(bytes.size(),image.size()-i);
        if (pread(fd,bytes.data(),len,base+static_cast<off_t>(i))!=static_cast<ssize_t>(len) ||
            std::memcmp(bytes.data(),image.data()+i,len)) throw std::runtime_error("READBACK MISMATCH; do not reboot");
    }
}
}
