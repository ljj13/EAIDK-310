#include "ota_feeder.hpp"
#include <iostream>
#include <sys/wait.h>
#include <unistd.h>

static int at,step,fault;
static bool inject() {
    if (!at || ++step!=at) return false;
    if (!fault) _exit(86);
    errno=fault;
    return true;
}
extern "C" {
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
        check(action=="show" || action=="daemon-reload");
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
    reset(); replace_file(unit,"# ExecStart=/usr/local/sbin/eaidk-trial-feed\n");
    check(deploy_feeder(root,ctl)==5 && !fs::exists(bin));
    reset(); fs::create_symlink(argv[1],bin);
    check(deploy_feeder(root,ctl)==5 && !fs::exists(unit));
    reset(); replace_file(bin,"legacy");
    check(deploy_feeder(root,ctl)==5 && read_file(bin)=="legacy");
    fs::remove_all(root);
}
