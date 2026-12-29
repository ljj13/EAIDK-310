#include "ota_bundle.hpp"
#include "ota_feeder.hpp"
#include "boot_files.hpp"
#include "raw.h"
#include <fcntl.h>
#include <sys/stat.h>

namespace eaidk::update {
bool arm_platform(const Settings &opts,const Path &dir,const Path &boot,const Path &modules) {
    require_root();
    return dir=="/var/lib/eaidk-ota" && boot=="/boot" && modules=="/lib/modules" &&
        (!opts.contains("--config-dir") || opts.at("--config-dir")=="/etc/eaidk-ota") &&
        (!opts.contains("--run-dir") || opts.at("--run-dir")=="/run/eaidk-ota");
}
bool idle_platform(const Path &) { return watchdog_idle("/",feeder_control); }
Fd install_disk(const Path &boot,const Path &modules,const std::string &append) {
    require_root();
    auto on=[](const Path &dir,const char *device) {
        struct stat mounted{},part{};
        return !lstat(dir.c_str(),&mounted) && S_ISDIR(mounted.st_mode) &&
               !lstat(device,&part) && S_ISBLK(part.st_mode) && mounted.st_dev==part.st_rdev;
    };
    if (boot!="/boot" || (modules!="/lib/modules" && modules!="/usr/lib/modules") ||
        !on(boot,"/dev/mmcblk2p1") || !on("/","/dev/mmcblk2p2") || !on(modules,"/dev/mmcblk2p2") ||
        mounted_uuid(append)!=stable_uuid(append) || read_file("/proc/cmdline",8192).contains("eaidk_ota_") ||
        !storage::kernel_id(release()))
        throw std::runtime_error("not a normal eMMC boot");
    auto marker=read_file(storage::checked(boot,"eaidk-ota/BACKEND"),22);
    auto menu=storage::parse_menu(read_file(storage::checked(boot,"extlinux/extlinux.conf"),65536));
    if ((marker!="RawBootstateBackend 1" && marker!="RawBootstateBackend 1\n") ||
        menu.selected!="rockchip-kernel-"+release()) throw Conflict("running stable or backend mismatch");
    for (auto &[label,fields]:menu.entries) if (label==menu.selected &&
        (fields.at("LINUX")!="/Image-"+release() || fields.at("APPEND")!=append))
        throw Conflict("unexpected stable boot entry");
    Fd disk(open("/dev/mmcblk2",O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC));
    if (!raw_emmc_fd(disk.get())) throw std::runtime_error("invalid eMMC identity");
    return disk;
}
}
