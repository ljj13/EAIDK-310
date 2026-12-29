#include "ota_feeder.hpp"
#include "runtime.hpp"
#include "feed_payload.hpp"
#include <array>
#include <fcntl.h>
#include <iostream>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

namespace eaidk::update {
namespace {
constexpr auto service="eaidk-ota-trial-feed.service";
struct Object {
    Path path;
    std::string_view bytes;
    mode_t mode;
    bool matches() const {
        struct stat st{};
        return !lstat(path.c_str(),&st) && S_ISREG(st.st_mode) && st.st_nlink==1 && st.st_uid==geteuid() &&
               (st.st_mode&07777)==mode && st.st_size==static_cast<off_t>(bytes.size()) && read_file(path,bytes.size())==bytes;
    }
    void publish() const {
        auto dir=path.parent_path();
        Fd parent(open(dir.c_str(),O_RDONLY|O_CLOEXEC|O_DIRECTORY|O_NOFOLLOW));
        if (!matches()) {
            Fd fd(open(dir.c_str(),O_TMPFILE|O_WRONLY|O_CLOEXEC|O_NOFOLLOW,0600));
            auto data=bytes;
            while (!data.empty()) {
                auto n=write(fd.get(),data.data(),data.size());
                if (n<0 && errno==EINTR) continue;
                if (n<=0 || interrupted()) throw std::runtime_error("feeder write failed");
                data.remove_prefix(static_cast<size_t>(n));
            }
            auto src="/proc/self/fd/"+std::to_string(fd.get());
            if (fchmod(fd.get(),mode) || fsync(fd.get()) || interrupted() ||
                linkat(AT_FDCWD,src.c_str(),parent.get(),path.filename().c_str(),AT_SYMLINK_FOLLOW))
                throw std::runtime_error("feeder publish failed");
        }
        if (fsync(parent.get()) || !matches()) throw std::runtime_error("feeder durability failure");
    }
};
auto objects(const Path &root) {
    std::array<Object,2> files{{{root/"usr/local/sbin/eaidk-trial-feed",{reinterpret_cast<const char *>(feeder),sizeof feeder},0755},
                               {root/"etc/systemd/system"/service,{reinterpret_cast<const char *>(unit),sizeof unit},0644}}};
    for (auto &file:files) {
        for (auto parent=file.path.parent_path();;parent=parent.parent_path()) {
            struct stat st{};
            if (!root.is_absolute() || lstat(parent.c_str(),&st) || !S_ISDIR(st.st_mode) || st.st_uid!=geteuid() ||
                (st.st_mode&0022)) throw std::runtime_error("unsafe feeder destination");
            if (parent==root) break;
            if (parent=="/") throw std::runtime_error("bad feeder root");
        }
    }
    return files;
}
}
static bool exact_properties(std::string_view properties,const std::array<std::string_view,4> &expected) {
    // Empty properties are only guaranteed to be printed with --all.
    unsigned seen=0;
    while (!properties.empty()) {
        auto end=properties.find('\n');
        if (end==properties.npos) return false;
        auto line=properties.substr(0,end);
        properties.remove_prefix(end+1);
        unsigned bit=0;
        for (size_t i=0;i<expected.size();++i) if (line==expected[i]) bit=1u<<i;
        if (!bit || (seen&bit)) return false;
        seen|=bit;
    }
    return seen==15;
}
bool loaded_feeder(std::string_view properties) {
    return exact_properties(properties,{"FragmentPath=/etc/systemd/system/eaidk-ota-trial-feed.service",
                                        "DropInPaths=","LoadState=loaded","NeedDaemonReload=no"});
}
bool idle_feeder(std::string_view properties) {
    return exact_properties(properties,{"ActiveState=inactive","SubState=dead","MainPID=0","Result=success"});
}

// Pre-arm only. Opening a watchdog can start it: inspect metadata instead.
bool watchdog_idle(const Path &root,const Systemctl &ctl) {
    const auto sys=root/"sys/class/watchdog/watchdog0";
    struct stat node{};
    if (lstat((root/"dev/watchdog0").c_str(),&node) || !S_ISCHR(node.st_mode)) return false;
    const auto id=std::to_string(major(node.st_rdev))+":"+std::to_string(minor(node.st_rdev))+"\n";
    return read_file(sys/"dev",64)==id && read_file(sys/"identity",128)=="Synopsys DesignWare Watchdog\n" &&
           std::filesystem::canonical(sys/"device/driver")==root/"sys/bus/platform/drivers/dw_wdt" &&
           read_file(sys/"nowayout",32)=="0\n" && feeder_ready(root,ctl) && ctl("idle") &&
           read_file(sys/"state",32)=="inactive\n";
}
bool feeder_control(std::string_view action) {
    std::vector<std::string> argv{"/usr/bin/systemctl",std::string(action)};
    if (action=="idle") argv={"/usr/bin/systemctl","show","--all","--property=ActiveState","--property=SubState",
                              "--property=MainPID","--property=Result"};
    if (action=="show") argv.insert(argv.end(),{"--all","--property=FragmentPath","--property=DropInPaths",
                                                "--property=LoadState","--property=NeedDaemonReload"});
    if (action!="daemon-reload") argv.emplace_back(service);
    auto result=run(argv,std::chrono::seconds(15));
    if (!result.ok()) return false;
    if (action=="is-enabled") return result.out=="enabled\n";
    if (action=="show") return loaded_feeder(result.out);
    if (action=="idle") return idle_feeder(result.out);
    return true;
}
bool feeder_ready(const Path &root,const Systemctl &ctl) {
    for (auto &item:objects(root)) if (!item.matches()) return false;
    return ctl("show") && ctl("is-enabled");
}
int deploy_feeder(const Path &root,const Systemctl &ctl) {
    auto files=objects(root);
    for (auto &file:files) if (std::filesystem::symlink_status(file.path).type()!=std::filesystem::file_type::not_found &&
                                !file.matches()) return 5;
    for (auto &file:files) file.publish();
    if (!ctl("daemon-reload") || !ctl("show") || (!ctl("is-enabled") && !ctl("enable")) || !feeder_ready(root,ctl)) return 1;
    return 0;
}
int install_feeder() {
    if (getuid() || geteuid()) return 3;
    auto guard=lock("/run/eaidk-ota-feeder.lock");
    if (read_file("/proc/cmdline",8192).contains("eaidk_ota_")) return 5;
    int rc=deploy_feeder("/",feeder_control);
    if (!rc) std::cout<<"TRIAL_FEED_INSTALL=PASS\n  /usr/local/sbin/eaidk-trial-feed\n  /etc/systemd/system/"
                      <<service<<" (enabled; runs only on eaidk_ota_trial= boots)\n";
    return std::cout.flush()?rc:1;
}
}
