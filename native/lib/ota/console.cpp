#include "ota_auth.hpp"
#include <ctime>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

namespace eaidk::update {
Epoch current_epoch() {
    require_root();
    timespec uptime{},wall{};
    auto id=read_file("/proc/sys/kernel/random/boot_id",64);
    if (id.size()!=37 || id.back()!='\n' || clock_gettime(CLOCK_BOOTTIME,&uptime) ||
        clock_gettime(CLOCK_REALTIME,&wall)) throw std::runtime_error("missing authorization clock");
    id.pop_back();
    return {id,wall.tv_sec,uptime.tv_sec};
}
std::string physical_console() {
    require_root();
    struct stat st{};
    if (!isatty(0) || fstat(0,&st) || !S_ISCHR(st.st_mode)) return {};
    auto path=std::filesystem::read_symlink("/proc/self/fd/0");
    if ((path=="/dev/ttyS2" && st.st_rdev==makedev(4,66)) ||
        (path=="/dev/tty1" && st.st_rdev==makedev(4,1))) return path.string();
    return {};
}
}
