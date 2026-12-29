#include "ota_feeder.hpp"
#include <iostream>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

static int at,step,fault;
static std::string fake_device;
static bool active_fixture;
static bool inject() {
    if (!at || ++step!=at) return false;
    if (!fault) _exit(86);
    errno=fault;
    return true;
}
extern "C" {
int __real_lstat(const char *,struct stat *);
int __wrap_lstat(const char *path,struct stat *st) {
    if (fake_device.empty() || fake_device!=path) return __real_lstat(path,st);
    *st={};
    st->st_mode=S_IFCHR|0600;
    st->st_rdev=active_fixture?makedev(1,3):makedev(247,0);
    return 0;
}
ssize_t __real_write(int,const void *,size_t);
int __real_fsync(int);
int __real_linkat(int,const char *,int,const char *,int);
ssize_t __wrap_write(int fd,const void *buf,size_t n) { return inject()?-1:__real_write(fd,buf,n); }
int __wrap_fsync(int fd) { return inject()?-1:__real_fsync(fd); }
int __wrap_linkat(int a,const char *b,int c,const char *d,int flags) {
    return inject()?-1:__real_linkat(a,b,c,d,flags);
}
}
int main(int argc,char **argv) {
    using namespace eaidk;
    using namespace eaidk::update;
    namespace fs=std::filesystem;
    auto check=[](bool ok){ if (!ok) throw std::runtime_error("feeder install assertion"); };
    const std::string base="LoadState=loaded\nFragmentPath=/etc/systemd/system/eaidk-ota-trial-feed.service\n";
    const std::string good=base+"DropInPaths=\nNeedDaemonReload=no\n";
    check(loaded_feeder(good));
    for (auto bad:{base,good+"DropInPaths=\n","X"+good,good+"LoadState=masked\n",
                  base+"DropInPaths=/etc/override.conf\nNeedDaemonReload=no\n",
                  base+"DropInPaths=\nNeedDaemonReload=yes\n"}) check(!loaded_feeder(bad));
    char temp[]="/tmp/eaidk-feeder-XXXXXX";
    check(argc==3 && mkdtemp(temp));
    Path root=temp,bin=root/"usr/local/sbin/eaidk-trial-feed",unit=root/"etc/systemd/system/eaidk-ota-trial-feed.service";
    fs::create_directories(bin.parent_path());
    fs::create_directories(unit.parent_path());
    bool enabled=false;
    std::string failure;
    auto ctl=[&](std::string_view action) {
        if (failure==action) return false;
        if (action=="enable") return enabled=true;
        if (action=="is-enabled") return enabled;
        check(action=="show" || action=="daemon-reload" || action=="idle");
        return true;
    };
    auto reset=[&]{fs::remove(bin);fs::remove(unit);enabled=false;};
    for (int i=1;i<=8;++i) for (int err:{0,EIO,ENOSPC}) {
        reset();
        auto pid=fork();
        check(pid>=0);
        if (!pid) {
            at=i;fault=err;
            try { _exit(deploy_feeder(root,ctl)); } catch (...) { _exit(step==at?87:88); }
        }
        int status{};
        check(waitpid(pid,&status,0)==pid && WIFEXITED(status) && WEXITSTATUS(status)==(err?87:86));
        check(fs::exists(bin)==(i>=4) && fs::exists(unit)==(i>=8));
        check(!deploy_feeder(root,ctl) && feeder_ready(root,ctl));
        check(read_file(bin,4194304)==read_file(argv[1],4194304) && read_file(unit)==read_file(argv[2]));
    }
    for (auto bad:{"daemon-reload","show","is-enabled","enable"}) {
        reset(); failure=bad;
        check(deploy_feeder(root,ctl)==1);
        failure.clear(); check(!deploy_feeder(root,ctl));
    }
    const std::string idle="MainPID=0\nResult=success\nActiveState=inactive\nSubState=dead\n";
    check(idle_feeder(idle));
    for (auto bad:{idle+"MainPID=0\n", idle.substr(10), "X"+idle, idle+"ActiveState=active\n"})
        check(!idle_feeder(bad));
    auto sys=root/"sys/class/watchdog/watchdog0", driver=root/"sys/bus/platform/drivers/dw_wdt";
    fs::create_directories(sys/"device");
    fs::create_directories(driver);
    fs::create_directory_symlink(driver,sys/"device/driver");
    replace_file(sys/"identity","Synopsys DesignWare Watchdog\n");
    replace_file(sys/"nowayout","0\n");
    replace_file(sys/"state","inactive\n");
    replace_file(sys/"dev","247:0\n");
    check(!watchdog_idle(root,ctl));
    fake_device=root/"dev/watchdog0"; // lstat only; no actual device exists
    check(watchdog_idle(root,ctl));
    for (auto key:{"dev","identity","nowayout","state"}) {
        auto saved=read_file(sys/key);
        replace_file(sys/key,"1\n");
        check(!watchdog_idle(root,ctl));
        replace_file(sys/key,saved);
    }
    for (auto bad:{"show","idle","is-enabled"}) {
        failure=bad;
        check(!watchdog_idle(root,ctl));
    }
    failure.clear();
    // /dev/null stands in for the device (only stat; never opened).
    active_fixture=true;
    auto proc=root/"proc/42";
    fs::create_directories(proc/"fd");
    fs::create_symlink(bin,proc/"exe");
    replace_file(sys/"state","active\n");
    replace_file(sys/"timeout","28\n");
    replace_file(sys/"dev","1:3\n");
    std::string running="SubState=running\nResult=success\nActiveState=active\nMainPID=42\n";
    auto snapshot=[&]{return running;};
    auto active=[&]{return watchdog_active(root,ctl,snapshot);};
    check(!active());
    fs::create_symlink("/dev/null",proc/"fd/3");
    check(active() && !watchdog_idle(root,ctl));
    fs::create_symlink("/dev/null",proc/"fd/4");
    check(!active());
    fs::remove(proc/"fd/4");
    unsigned calls=0;
    check(!watchdog_active(root,ctl,[&]{return ++calls==1?running:idle;}));
    for (auto bad:{idle,running+"MainPID=42\n",running.substr(0,running.size()-1),
                   running+"Result=failed\n",std::string("ActiveState=active\n")})
        check(!watchdog_active(root,ctl,[&]{return bad;}));
    for (auto key:{"dev","identity","nowayout","state","timeout"}) {
        auto saved=read_file(sys/key);
        replace_file(sys/key,"0x0\n");
        check(!active());
        replace_file(sys/key,saved);
    }
    fs::remove(proc/"exe");
    fs::create_symlink(unit,proc/"exe");
    check(!active());
    active_fixture=false;
    replace_file(sys/"state","inactive\n");
    replace_file(sys/"dev","247:0\n");
    check(watchdog_idle(root,ctl));
    fs::remove(sys/"device/driver");
    fs::create_directory_symlink(driver.parent_path(),sys/"device/driver");
    check(!watchdog_idle(root,ctl));
    fake_device.clear();
    reset(); replace_file(unit,"# ExecStart=/usr/local/sbin/eaidk-trial-feed\n");
    check(deploy_feeder(root,ctl)==5 && !fs::exists(bin));
    reset(); fs::create_symlink(argv[1],bin);
    check(deploy_feeder(root,ctl)==5 && !fs::exists(unit));
    reset(); replace_file(bin,"legacy");
    check(deploy_feeder(root,ctl)==5 && read_file(bin)=="legacy");
    fs::remove_all(root);
}
