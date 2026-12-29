#include "rescue.hpp"
#include <sys/file.h>
#include <iostream>
namespace eaidk {
int bootstate(Args);
int rescue(Args args) {
    if (!args.empty() && args.front()=="kernel-install") {
        require_root();
        auto disk=recovery::emmc(false);
        if (flock(disk.get(),LOCK_EX|LOCK_NB)) throw std::runtime_error("eMMC busy");
        recovery::partitions(disk.get()).install(args.subspan(1));
        return 0;
    }
    if (!args.empty() && args.front()=="uboot-restore") {
        require_root();
        auto image=recovery::Restore::load(args.subspan(1));
        auto disk=recovery::emmc(true);
        recovery::check_gpt(disk.get());
        image.apply(disk.get());
        std::cout<<"UBOOT_RESTORE=VERIFIED\n";
        return 0;
    }
    if (args.size()>1) throw UsageError("expected one rescue command");
    auto op=args.empty()?std::string_view("status"):args.front();
    if (op=="--help" || op=="-h") {
        std::cout<<"Usage: eaidk-rescue [status] | gpt | bootstate | fsck | mount-root | umount-root | extlinux-check\n"
                    "       eaidk-rescue kernel-install BUNDLE.tar.zst [--yes]\n"
                    "       eaidk-rescue uboot-restore FILE --window {idbloader|uboot} --yes\n"
                    "Only pinned P10 images; type RESTORE to confirm.\n"
                    "fsck: interactive repairs on a terminal; otherwise read-only.\n";
        return 0;
    }
    if (op=="fsck" || op=="mount-root" || op=="umount-root") {
        auto device=recovery::emmc(true);
        auto volumes=recovery::partitions(device.get());
        if (op=="fsck") return volumes.fsck();
        if (op=="mount-root") {
            volumes.attach(false);
            std::cout<<"mounted at /mnt/emmc\n";
        } else {
            volumes.detach();
            std::cout<<"unmounted\n";
        }
        return 0;
    }
    if (op!="bootstate" && op!="gpt" && op!="extlinux-check" && op!="status") throw UsageError("unknown rescue command");
    auto disk=recovery::emmc(false);
    if (op=="status") {
        if (flock(disk.get(),LOCK_EX|LOCK_NB)) throw std::runtime_error("eMMC busy");
        auto health=[](const char *key) {
            try {
                auto value=read_file(Path("/sys/block/mmcblk2/device")/key,64);
                if (value.ends_with('\n')) value.pop_back();
                return value;
            } catch (const std::exception &) { return std::string("unknown"); }
        };
        std::cout<<"== boot device : "<<recovery::require_tf()<<"\n== eMMC        : /dev/mmcblk2\n"
                 <<"== eMMC health : pre_eol="<<health("pre_eol_info")<<" life="<<health("life_time")<<"\n\n== GPT\n";
        auto table=run({"/usr/sbin/sfdisk","-d","/dev/mmcblk2"});
        std::cout<<(table.ok()?table.out:"(unreadable)\n");
        auto rc=recovery::partitions(disk.get()).audit(disk.get());
        return table.ok()?rc:1;
    }
    if (op=="extlinux-check") {
        if (flock(disk.get(),LOCK_EX|LOCK_NB)) throw std::runtime_error("eMMC busy");
        recovery::partitions(disk.get()).audit();
        return 0;
    }
    if (op=="bootstate") {
        constexpr std::string_view inspect[]={"inspect","--backend","raw","--raw-device","/dev/mmcblk2","--strict","--json"};
        return bootstate(inspect);
    }
    auto result=run({"/usr/sbin/sfdisk","-d","/dev/mmcblk2"});
    std::cout<<result.out;
    std::cerr<<result.err;
    recovery::check_gpt(disk.get());
    return result.ok()?0:1;
}
}
