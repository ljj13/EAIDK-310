#include "ota_auth.hpp"
#include "ota_retire.hpp"
#include <sys/file.h>
#include <sys/statvfs.h>
#include "ota_trial.hpp"
#include "ota_health.hpp"
#include "ota_bundle.hpp"
#include "raw.h"
#include <fcntl.h>
#include <iostream>
#include <unistd.h>

namespace eaidk { int ota(Args); }
static eaidk::Path image;
static eaidk::Path pending;
static int health_checks,syncs;
static std::string failure;
extern "C" int __real_fsync(int);
extern "C" int __real_statvfs(const char *,struct statvfs *);
extern "C" int __wrap_statvfs(const char *path,struct statvfs *info) {
    int rc=__real_statvfs(path,info);
    if (!rc && failure.starts_with("limited")) {
        info->f_bavail=(5*1024*1024)/info->f_frsize;
        info->f_favail=12;
        if (failure=="limited-bytes") --info->f_bavail;
        if (failure=="limited-inodes") --info->f_favail;
    }
    return rc;
}
extern "C" int __real_unlink(const char *);
extern "C" int __wrap_unlink(const char *path) {
    if (failure=="retire-crash" && std::string_view(path).contains("/Image-")) {
        if (!__real_unlink(path)) _exit(74);
        return -1;
    }
    return __real_unlink(path);
}
extern "C" ssize_t __real_write(int,const void *,size_t);
extern "C" int __wrap_fsync(int fd) {
    if (failure=="modules-published" && std::filesystem::equivalent(
            "/proc/self/fd/"+std::to_string(fd),image.parent_path().parent_path()/"modules")) _exit(78);
    if (failure=="before-menu" &&
        std::filesystem::read_symlink("/proc/self/fd/"+std::to_string(fd)).parent_path()==image.parent_path()/"extlinux") _exit(77);
    if (failure=="prune-sync" && ++syncs==4) {errno=EIO; return -1;}
    if (failure=="prune-partial" && std::filesystem::exists(pending) &&
        std::filesystem::read_symlink("/proc/self/fd/"+std::to_string(fd)).filename()=="payload") _exit(75);
    if (failure=="prune-history" && std::filesystem::exists(pending) &&
        std::filesystem::read_symlink("/proc/self/fd/"+std::to_string(fd)).filename()=="history") _exit(76);
    if (failure=="retire-menu" && std::filesystem::equivalent("/proc/self/fd/"+std::to_string(fd),image.parent_path()/"extlinux")) {
        errno=EIO;
        return -1;
    }
    if (failure=="retire-sync" && ++syncs==4) {errno=EIO; return -1;}
    if (failure=="rollback-crash" && !access(pending.c_str(),F_OK)) _exit(73);
    if (health_checks==2 && ++syncs==2) {
        if (failure=="crash") _exit(73);
        if (failure=="sync") {errno=EIO; return -1;}
    }
    return __real_fsync(fd);
}
extern "C" ssize_t __wrap_write(int fd,const void *data,size_t size) {
    if (fd>2 && ((health_checks==2 && (failure=="space" || failure=="write")) ||
        failure=="rollback-space" || failure=="rollback-write")) {
        errno=failure.ends_with("space")?ENOSPC:EIO;
        return -1;
    }
    return __real_write(fd,data,size);
}
extern "C" raw_error __real_raw_execute_if(const raw_request *,const raw_snapshot *,raw_snapshot *);
extern "C" raw_error __wrap_raw_execute_if(const raw_request *r,const raw_snapshot *expected,raw_snapshot *out) {
    auto request=*r;
    request.device=false;
    request.path=image.c_str();
    if (std::filesystem::exists(image.parent_path()/"before-write")) _exit(71);
    auto rc=__real_raw_execute_if(&request,expected,out);
    if (!rc && std::filesystem::exists(image.parent_path()/"after-write")) _exit(72);
    return rc;
}
namespace eaidk::update {
bool arm_platform(const Settings &,const Path &dir,const Path &boot,const Path &) {
    pending=dir/".metadata-intent";
    image=boot/"raw";
    if (std::filesystem::exists(boot/"rollback-fault")) failure="rollback-"+read_file(boot/"rollback-fault");
    if (std::filesystem::exists(boot/"retire-fault")) failure="retire-"+read_file(boot/"retire-fault");
    return std::filesystem::is_regular_file(image);
}
bool idle_platform(const Path &boot) { return std::filesystem::exists(boot/"idle"); }
static Path fixture() {return image.parent_path();}
Epoch current_epoch() {
    if (!image.empty() && std::filesystem::exists(fixture()/"later")) return {"later",1700002100,60};
    if (!image.empty() && std::filesystem::exists(fixture()/"elapsed")) return {"normal",1700001900,945};
    if (!image.empty() && std::filesystem::exists(fixture()/"same-boot")) return {"fixture",1700000000,120};
    if (!image.empty() && std::filesystem::exists(fixture()/"reboot")) return {"normal",1700001000,45};
    if (!image.empty() && std::filesystem::exists(fixture()/"expired")) return {"next",1700000900,1020};
    return {!image.empty() && std::filesystem::exists(fixture()/"cmdline")?"next":"fixture",1700000000,120};
}
std::string running_cmdline() {return read_file(fixture()/"cmdline");}
bool active_platform(const Path &boot) {
    if (++health_checks==2 && std::filesystem::exists(boot/"fault")) failure=read_file(boot/"fault");
    return std::filesystem::exists(boot/"active");
}
Checks live_checks() {
    return {read_file(fixture()/"kernel"),[](const Path &){return true;},[](const Path &){return "[lz4]";},
        [](std::vector<std::string> args,int){
            std::string out="ok";
            if (args.front()=="findmnt") out="rw,relatime";
            if (args.front()=="systemctl") out=args.back()=="is-system-running"?"running":"active";
            if (args.front()=="ip") out=args[1]=="-4"?"eth0 UP 192.0.2.1/24":"eth0 UP 2001:db8::1/64";
            if (args.front()=="curl") out="204";
            if (args.front()=="tailscale") {
                out="100.64.0.1 eaidk-310 user linux -";
                if (std::filesystem::exists(fixture()/"stop")) std::filesystem::remove(fixture()/"active");
            }
            return Result{std::filesystem::exists(fixture()/args.front())?1:0,Stop::exited,out,{}};
        },[](int){}};
}
std::string physical_console() { return "/dev/ttyS2"; }
Fd install_disk(const Path &boot,const Path &,const std::string &append) {
    if (stable_uuid(append)!="10000000-0000-4000-8000-000000000001") throw Conflict("UUID mismatch");
    return Fd(open((boot/"raw").c_str(),O_RDONLY|O_NOFOLLOW));
}
Fd trial_disk(const Path &boot,const Path &modules,const std::string &append) {return install_disk(boot,modules,append);}
}
int main(int argc,char **argv) try {
    if (argc==4 && (std::string_view(argv[1])=="known-commit" || std::string_view(argv[1])=="known-rollback")) {
        eaidk::Path root(argv[2]);
        eaidk::Settings opts={{"--config-dir",root.string()},{"--run-dir",(root/"run").string()}};
        eaidk::update::KnownBundle known{root/"bundle.tar.zst",root/"scratch",argv[3]};
        if (std::string_view(argv[1])=="known-rollback")
            return eaidk::update::rollback(opts,root/"state",root/"boot",root/"modules",&known);
        return eaidk::update::known_commit(opts,root/"state",root/"boot",root/"modules",
            {root/"bundle.tar.zst",root/"scratch",argv[3]});
    }
    if (argc==4 && std::string_view(argv[1])=="known-health") {
        eaidk::Path root(argv[2]);
        eaidk::update::KnownBundle known{root/"bundle.tar.zst",root/"scratch",argv[3]};
        return eaidk::update::ota_health({{"--json",""}},root/"state",root/"boot",root/"modules",{},&known);
    }
    if (argc==4 && (std::string_view(argv[1])=="known-preview" || std::string_view(argv[1])=="known-prepare" ||
                    std::string_view(argv[1])=="known-cancel" || std::string_view(argv[1])=="known-arm")) {
        using eaidk::update::Preparation;
        eaidk::Path root(argv[2]);
        eaidk::Settings opts={{"--config-dir",root.string()},{"--run-dir",(root/"run").string()}};
        auto action=std::string_view(argv[1])=="known-preview"?Preparation::preview:Preparation::persist;
        if (std::string_view(argv[1])=="known-cancel") action=Preparation::cancel_unarmed;
        if (std::string_view(argv[1])=="known-arm") action=Preparation::arm_prepared;
        auto result=eaidk::update::known_good_prepare(opts,root/"state",root/"boot",root/"modules",
                                                     root/"bundle.tar.zst",root/"scratch",argv[3],action);
        std::cout<<result.dump()<<'\n';
        return 0;
    }
    if (argc==3 && std::string_view(argv[1])=="retirement-gate") {
        using namespace eaidk::update;
        eaidk::Path root(argv[2]);
        eaidk::Settings opts={{"--config-dir",root.string()},{"--run-dir",(root/"run").string()}};
        Store store(root/"state");
        auto held=retirement_gate(opts,root/"state",root/"boot",root/"modules",store.read());
        eaidk::Fd contender(open(image.c_str(),O_RDONLY));
        return flock(contender.get(),LOCK_EX|LOCK_NB)<0 && errno==EWOULDBLOCK?0:2;
    }
    if (argc==7 && std::string_view(argv[1])=="promotion") {
        using namespace eaidk::update;
        Store store(argv[2]);
        auto state=store.read();
        if (std::string_view(argv[6])=="retry") state["state"]="COMMITTING";
        auto files=commit_files(argv[2],argv[3],argv[4],state,"10000000-0000-4000-8000-000000000001",
                                eaidk::read_file(argv[5],65536));
        std::cout<<json{{"after",files.menu.after},{"digest",files.files_digest}}.dump();
        return 0;
    }
    if (argc==3 && std::string_view(argv[1])=="fresh") {
        using namespace eaidk::update;
        const auto state=document(argv[2]);
        for (Epoch now:std::vector<Epoch>{{"next",1700000000,120},{"next",1700000899,1019},
                {"next",1700000900,121},{"next",1700000001,1020},{"next",1699999999,121},
                {"next",1700000001,119},{"other",1700000001,121}}) std::cout<<fresh_health(state,now);
        return 0;
    }
    if (argc==3 && std::string_view(argv[1])=="routes") {
        using namespace eaidk::update;
        for (auto &item:document(argv[2])) {
            raw_snapshot disk{};
            auto sectors=item.at("sectors").get<std::vector<uint8_t>>();
            if (sectors.size()!=sizeof disk.sectors) return 2;
            std::memcpy(disk.sectors,sectors.data(),sectors.size());
            auto got=item.contains("verified")?
                known_good_route(item.at("verified"),item.at("state"),disk,item.at("boot"),item.at("kernel"),item.at("cmd"),item.at("uuid")):
                boot_route(item.at("state"),disk,item.at("boot"),item.at("kernel"),item.at("cmd"),item.at("uuid"));
            std::cout<<(got==Route::trial?"trial":got==Route::fallback?"fallback":"unknown")<<'\n';
        }
        return 0;
    }
    if (argc==6 && std::string_view(argv[1])=="contract") {
        eaidk::update::Store store(argv[2]);
        try {
            auto candidate=eaidk::update::verify_installed(argv[2],argv[3],argv[4],store.read(),argv[5]);
            std::cout<<candidate.identity.dump()<<'\n';
            return 0;
        } catch (const std::exception &e) { std::cerr<<e.what()<<'\n'; return 3; }
    }
    if (argc==3 && std::string_view(argv[1])=="image") {
        eaidk::Fd fd(open(argv[2],O_WRONLY|O_CREAT|O_EXCL,0600));
        raw_record rec{};
        rec.sequence=77;
        for (auto sector:{RAW_LBA_A,RAW_LBA_B}) {
            uint8_t bytes[RAW_SIZE];
            raw_encode(bytes,&rec);
            if (pwrite(fd.get(),bytes,RAW_SIZE,sector*RAW_SIZE)!=RAW_SIZE) return 2;
            ++rec.sequence;
        }
        return 0;
    }
    std::vector<std::string_view> args(argv+1,argv+argc);
    if (args.size()>3 && args[2]=="--boot-dir") image=eaidk::Path(args[3])/"raw";
    if (!image.empty() && std::filesystem::exists(image.parent_path()/"install-fault"))
        failure=eaidk::read_file(image.parent_path()/"install-fault");
    if (!image.empty() && std::filesystem::exists(image.parent_path()/"prune-fault")) {
        pending=eaidk::Path(args[1])/".prune-intent";
        failure=eaidk::read_file(image.parent_path()/"prune-fault");
    }
    return eaidk::ota(args);
} catch (const std::exception &e) { std::cerr<<e.what()<<'\n'; return 1; }
