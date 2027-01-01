#include "rescue.hpp"
#include "boot_files.hpp"
#include <nlohmann/json.hpp>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <sstream>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>

namespace eaidk::recovery {
namespace {
void check(bool ok,const char *why) {
    if (!ok) throw std::runtime_error(why);
}
void syscall_ok(int rc,const char *what) {
    if (rc<0) throw std::system_error(errno,std::generic_category(),what);
}
std::string number(const Path &path) {
    struct stat st{};
    check(!lstat(path.c_str(),&st) && S_ISBLK(st.st_mode),"expected partition block device");
    return std::to_string(major(st.st_rdev))+":"+std::to_string(minor(st.st_rdev));
}
void safe_dir(const Path &path) {
    struct stat st{};
    check(!lstat(path.c_str(),&st) && S_ISDIR(st.st_mode) && !st.st_uid && !(st.st_mode&0022),
          "unsafe rescue mount directory");
}
struct Mounted { bool root=false,boot=false; };
Mounted inspect(const Volumes &v) {
    auto root=number(v.root),boot=number(v.boot);
    check(root!=boot,"duplicate partition");
    Mounted m;
    std::istringstream table(read_file("/proc/self/mountinfo",4*1024*1024));
    std::string line;
    bool seen=false;
    while (std::getline(table,line)) {
        std::istringstream row(line);
        std::string id,parent,dev,sub,path;
        check(bool(row>>id>>parent>>dev>>sub>>path),"invalid mountinfo");
        seen=true;
        if (path==v.target || path==v.target/"boot") {
            bool first=path==v.target;
            auto &flag=first?m.root:m.boot;
            check(!flag && dev==(first?root:boot) && sub=="/" && line.contains(" - ext4 "),
                  "wrong or stacked rescue mount");
            flag=true;
        } else check(dev!=root && dev!=boot && !path.starts_with(v.target.string()+"/"),
                     "partition already in use or nested mount");
    }
    check(seen && (!m.boot || m.root),"inconsistent mount table");
    return m;
}
void idle(const Volumes &v) {
    check(!inspect(v).root,"unmount both partitions first");
    // Also detect consumers outside our mount namespace. Release before e2fsck/mount.
    for (auto p:{v.boot,v.root}) {
        Fd probe(open(p.c_str(),O_RDONLY|O_EXCL|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));
    }
}
int interactive(const Path &p) {
    // Keep the foreground process group so e2fsck can ask for each repair.
    auto pid=fork();
    syscall_ok(pid,"fork");
    if (!pid) {
        if (close_range(3,~0u,0)) _exit(126);
        char locale[]="LC_ALL=C",path[]="PATH=/usr/sbin:/usr/bin:/sbin:/bin";
        char *env[]={locale,path,nullptr};
        execle("/usr/sbin/e2fsck","e2fsck","-f",p.c_str(),nullptr,env);
        _exit(127);
    }
    auto end=Clock::now()+std::chrono::minutes(30);
    bool cancelled=false,forced=false;
    for (;;) {
        int status=0;
        auto rc=waitpid(pid,&status,WNOHANG);
        if (rc<0 && errno==EINTR) continue;
        syscall_ok(rc,"waitpid");
        if (rc) return !cancelled && WIFEXITED(status)?WEXITSTATUS(status):8;
        if (interrupted() || Clock::now()>=end) {
            if (!cancelled) {
                kill(pid,SIGINT);
                cancelled=true;
                end=Clock::now()+std::chrono::seconds(5);
            } else if (Clock::now()>=end) {
                // Reap after escalation, but bound the wait for stuck device I/O.
                if (forced || (kill(pid,SIGKILL) && errno!=ESRCH)) return 8;
                forced=true;
                end=Clock::now()+std::chrono::seconds(5);
            }
        }
        poll(nullptr,0,50);
    }
}
}
Volumes partitions(int disk) {
    check_gpt(disk);
    auto part=[](const std::string &name,const std::string &start,const std::string &size) {
        Path sys=Path("/sys/class/block/mmcblk2")/name;
        Path dev=Path("/dev")/name;
        check(read_file(sys/"dev",64)==number(dev)+"\n" && read_file(sys/"start",64)==start+"\n" &&
              read_file(sys/"size",64)==size+"\n","kernel partition mapping differs from GPT");
        return dev;
    };
    return {part("mmcblk2p2","557056","14712799"),part("mmcblk2p1","32768","524288"),"/mnt/emmc"};
}
int Volumes::fsck() const {
    int combined=0;
    for (auto &p:{boot,root}) {
        idle(*this);
        if (interrupted()) return 32;
        if (isatty(0) && isatty(1) && isatty(2)) combined|=interactive(p);
        else {
            auto r=run({"/usr/sbin/e2fsck","-fn",p},std::chrono::minutes(30));
            std::cout<<r.out;
            std::cerr<<r.err;
            combined|=r.reason==Stop::exited?r.code:8;
        }
        if (combined&~5) break;
    }
    return combined;
}
void Volumes::attach(bool readonly) const {
    idle(*this);
    safe_dir(target.parent_path());
    std::filesystem::create_directory(target);
    safe_dir(target);
    check(std::filesystem::is_empty(target),"refusing to hide rescue files");
    auto child=target/"boot";
    unsigned long flags=MS_NODEV|MS_NOSUID|MS_NOEXEC;
    if (readonly) flags|=MS_RDONLY;
    auto add=[&](const Path &dev,const Path &dest) {
        syscall_ok(mount(dev.c_str(),dest.c_str(),"ext4",flags,readonly?"noload":nullptr),"mount ext4");
    };
    add(root,target);
    bool second=false;
    try {
        safe_dir(child);
        add(boot,child);
        second=true;
        check(inspect(*this).boot,"rescue mount verification failed");
    } catch (...) {
        if (second) syscall_ok(umount2(child.c_str(),UMOUNT_NOFOLLOW),"undo boot mount");
        syscall_ok(umount2(target.c_str(),UMOUNT_NOFOLLOW),"undo root mount");
        throw;
    }
}
bool Volumes::prepare_write() const {
    auto before=inspect(*this);
    if (!before.root) attach(false);
    try {
        safe_dir(target.parent_path());
        safe_dir(target);
        safe_dir(target/"boot");
        check(inspect(*this).boot,"both ext4 mounts required");
    } catch (...) {
        if (!before.root) detach();
        throw;
    }
    return !before.root;
}
int Volumes::audit(int status_disk) const {
    auto before=inspect(*this);
    auto child=target/"boot";
    nlohmann::json report;
    int result=0;
    if (!before.root) attach(true);
    else {
        safe_dir(target.parent_path());
        safe_dir(target);
        safe_dir(child);
        if (!before.boot) {
            Fd probe(open(boot.c_str(),O_RDONLY|O_EXCL|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));
        }
        if (!before.boot) syscall_ok(mount(boot.c_str(),child.c_str(),"ext4",
            MS_RDONLY|MS_NODEV|MS_NOSUID|MS_NOEXEC,"noload"),"mount boot");
    }
    auto cleanup=[&] {
        if (!before.root) detach();
        else if (!before.boot) syscall_ok(umount2(child.c_str(),UMOUNT_NOFOLLOW),"unmount boot");
    };
    try {
        check(inspect(*this).boot,"unverified boot mount");
        if (status_disk>=0) result=overview(target,status_disk,std::cout);
        else report=storage::offline(target);
    } catch (...) {
        cleanup();
        throw;
    }
    cleanup();
    if (status_disk<0) print_json(report);
    return result;
}
void Volumes::detach() const {
    auto m=inspect(*this);
    check(m.root,"no rescue root mount");
    if (m.boot) syscall_ok(umount2((target/"boot").c_str(),UMOUNT_NOFOLLOW),"unmount boot");
    syscall_ok(umount2(target.c_str(),UMOUNT_NOFOLLOW),"unmount root");
    check(!inspect(*this).root,"rescue mounts remain");
}
}
