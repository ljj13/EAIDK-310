#include "ota_bundle.hpp"
#include "ota_feeder.hpp"
#include "ota_health.hpp"
#include "ota_trial.hpp"
#include <thread>
#include <unistd.h>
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
bool active_platform(const Path &) { return watchdog_active("/",feeder_control,feeder_snapshot); }
std::string running_cmdline() { return read_file("/proc/cmdline",8192); }
Checks live_checks() {
    return {release(),[](const Path &p){return std::filesystem::exists(p);},
        [](const Path &p){try {return read_file(p,65536);} catch (const std::exception &) {return std::string{};}},
        [](std::vector<std::string> args,int seconds){
            for (auto dir:{"/usr/bin/","/usr/sbin/"}) {
                auto exe=dir+args.front();
                if (access(exe.c_str(),X_OK)) continue;
                args.front()=exe;
                return run(args,std::chrono::seconds(seconds),exe=="/usr/bin/dmesg"?4194304:65536);
            }
            return Result{};
        },[](int seconds){
            for (int i=0;i<seconds && !interrupted();++i) std::this_thread::sleep_for(std::chrono::seconds(1));
            if (interrupted()) throw std::runtime_error("health interrupted");
        }};
}
Fd trial_disk(const Path &boot,const Path &modules,const std::string &append) {
    require_root();
    auto on=[](const Path &dir,const char *device) {
        struct stat mounted{},part{};
        return !lstat(dir.c_str(),&mounted) && S_ISDIR(mounted.st_mode) &&
               !lstat(device,&part) && S_ISBLK(part.st_mode) && mounted.st_dev==part.st_rdev;
    };
    if (boot!="/boot" || (modules!="/lib/modules" && modules!="/usr/lib/modules") ||
        !on(boot,"/dev/mmcblk2p1") || !on("/","/dev/mmcblk2p2") || !on(modules,"/dev/mmcblk2p2") ||
        mounted_uuid(append)!=stable_uuid(append) ||
        !storage::kernel_id(release()))
        throw std::runtime_error("not an eMMC boot");
    auto marker=read_file(storage::checked(boot,"eaidk-ota/BACKEND"),22);
    if (marker!="RawBootstateBackend 1" && marker!="RawBootstateBackend 1\n") throw Conflict("backend mismatch");
    Fd disk(open("/dev/mmcblk2",O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC));
    if (!raw_emmc_fd(disk.get())) throw std::runtime_error("invalid eMMC identity");
    return disk;
}
Fd install_disk(const Path &boot,const Path &modules,const std::string &append) {
    auto disk=trial_disk(boot,modules,append);
    if (running_cmdline().contains("eaidk_ota_")) throw Conflict("not a normal eMMC boot");
    auto menu=storage::parse_menu(read_file(storage::checked(boot,"extlinux/extlinux.conf"),65536));
    if (menu.selected!="rockchip-kernel-"+release()) throw Conflict("running stable mismatch");
    for (auto &[label,fields]:menu.entries) if (label==menu.selected &&
        (fields.at("LINUX")!="/Image-"+release() || fields.at("APPEND")!=append))
        throw Conflict("unexpected stable boot entry");
    return disk;
}
}
