#include "rescue.hpp"
#include "raw.h"
#include <fcntl.h>
#include <iostream>
#include <sys/stat.h>
using namespace eaidk;
using namespace eaidk::recovery;
int main(int argc,char **argv) {
    if (argc!=2) return 2;
    for (auto s:{"/dev/mmcblk0p2","/dev/mmcblk1p1"}) if (!tf_source(s)) return 2;
    for (auto s:{"/dev/mmcblk10p1","/dev/mmcblk2p2","/dev/mmcblk1p0","/dev/mmcblk0p","/dev/mmcblk0p1/.."})
        if (tf_source(s)) return 2;
    Fd image(open(argv[1],O_RDONLY|O_NOFOLLOW|O_CLOEXEC));
    struct stat st{};
    if (fstat(image.get(),&st) || !S_ISREG(st.st_mode) || raw_emmc_fd(image.get())) return 2;
    try { check_gpt(image.get()); }
    catch (const std::runtime_error &e) { std::cerr<<e.what(); return 1; }
}
