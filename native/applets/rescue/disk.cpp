#include "rescue.hpp"
#include "bytes_le.h"
#include "raw.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/sysmacros.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

namespace eaidk::recovery {
namespace {
void ensure(bool valid,const char *reason) {
    if (!valid) throw std::runtime_error(reason);
}
constexpr uint64_t sectors=15269888;
uint64_t le64(const uint8_t *p) {
    return eaidk_load_le32(p) | (uint64_t{eaidk_load_le32(p+4)}<<32);
}
template<size_t N> auto load(int fd,uint64_t lba) {
    std::array<uint8_t,N> data{};
    ensure(pread(fd,data.data(),N,static_cast<off_t>(512*lba))==static_cast<ssize_t>(N),"GPT short read");
    return data;
}
bool nonzero(const uint8_t *p) {
    return std::any_of(p,p+16,[](auto b){return b!=0;});
}
auto header(int fd,bool primary) {
    auto here=primary?1:sectors-1;
    auto h=load<512>(fd,here);
    auto p=h.data();
    ensure(!memcmp(p,"EFI PART",8) && eaidk_load_le32(p+8)==65536 && eaidk_load_le32(p+12)==92,
           "invalid GPT signature/version");
    auto crc=eaidk_load_le32(p+16);
    eaidk_store_le32(p+16,0);
    ensure(crc32(0,p,92)==crc && eaidk_load_le32(p+20)==0,"GPT header checksum");
    ensure(le64(p+24)==here && le64(p+32)==(primary?sectors-1:1) && le64(p+40)>=34 &&
           le64(p+40)<=32768 && le64(p+48)==sectors-34 && nonzero(p+56) &&
           le64(p+72)==(primary?2:sectors-33) && eaidk_load_le32(p+80)==128 &&
           eaidk_load_le32(p+84)==128,"unexpected GPT geometry");
    return h;
}
std::string devno(dev_t d) {
    return std::to_string(major(d))+":"+std::to_string(minor(d))+"\n";
}
}
bool tf_source(std::string_view source) {
    if (!source.starts_with("/dev/mmcblk0p") && !source.starts_with("/dev/mmcblk1p")) return false;
    source.remove_prefix(13);
    return !source.empty() && source.size()<=3 && source.front()!='0' &&
           source.find_first_not_of("0123456789")==source.npos;
}
std::string require_tf() {
    auto r=run({"/usr/bin/findmnt","-n","-o","SOURCE","/"});
    if (r.out.ends_with('\n')) r.out.pop_back();
    struct stat root{},node{};
    ensure(r.ok() && tf_source(r.out) && !stat("/",&root) && !lstat(r.out.c_str(),&node) &&
           S_ISBLK(node.st_mode) && node.st_rdev==root.st_dev,"not booted from TF");
    auto sys="/sys/class/block/"+r.out.substr(5,7);
    ensure(read_file(sys+"/device/type",32)=="SD\n" &&
            read_file(sys+"/"+r.out.substr(5)+"/dev",32)==devno(root.st_dev),"TF identity mismatch");
    return r.out.substr(0,12);
}
void check_gpt(int fd) {
    ensure(lseek(fd,0,SEEK_END)==static_cast<off_t>(sectors*512),"unexpected eMMC capacity");
    auto m=load<512>(fd,0);
    ensure(m[510]==0x55 && m[511]==0xaa && m[450]==0xee && eaidk_load_le32(&m[454])==1 &&
           eaidk_load_le32(&m[458])==sectors-1 && !m[466] && !m[482] && !m[498],"invalid protective MBR");
    auto a=header(fd,true),b=header(fd,false);
    auto entries=load<16384>(fd,2);
    auto p=entries.data();
    ensure(!memcmp(&a[40],&b[40],32) && !memcmp(&a[80],&b[80],12) && entries==load<16384>(fd,sectors-33)
           && crc32(0,p,16384)==eaidk_load_le32(&a[88]),"GPT copies or array checksum disagree");
    constexpr uint8_t boot[]={0xff,0xc2,0x13,0xbc,0xe6,0x59,0x62,0x42,0xa3,0x52,0xb2,0x75,0xfd,0x6f,0x71,0x72};
    constexpr uint8_t root[]={0xaf,0x3d,0xc6,0x0f,0x83,0x84,0x72,0x47,0x8e,0x79,0x3d,0x69,0xd8,0x47,0x7d,0xe4};
    ensure(!memcmp(p,boot,16) && !memcmp(p+128,root,16) && nonzero(p+16) && nonzero(p+144) &&
           memcmp(p+16,p+144,16) && le64(p+32)==32768 && le64(p+40)==557055 &&
           le64(p+160)==557056 && le64(p+168)==sectors-34,"unexpected boot/root partitions");
    for (int i=2;i<128;++i) ensure(!nonzero(p+128*i),"extra GPT partition");
}
Fd emmc(bool writable) {
    require_root();
    require_tf();
    Fd disk(open("/dev/mmcblk2",O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK|(writable?O_RDWR|O_SYNC:O_RDONLY)));
    ensure(raw_emmc_fd(disk.get()),"wrong eMMC identity");
    ensure(!flock(disk.get(),(writable?LOCK_EX:LOCK_SH)|LOCK_NB),"eMMC busy");
    return disk;
}
}
