#include "ota_bundle.hpp"
#include "ota_auth.hpp"
#include "boot_files.hpp"
#include "raw.h"
#include <iostream>
#include <sys/file.h>
#include <unistd.h>

namespace eaidk::update {
namespace {
using std::string;
void committed(int fd) {
    uint8_t a[RAW_SIZE],b[RAW_SIZE];
    raw_pair pair{};
    if (pread(fd,a,RAW_SIZE,RAW_LBA_A*RAW_SIZE)!=RAW_SIZE || pread(fd,b,RAW_SIZE,RAW_LBA_B*RAW_SIZE)!=RAW_SIZE ||
        raw_select(&pair,a,RAW_SIZE,b,RAW_SIZE) || pair.errors[0] || pair.errors[1] ||
        pair.records[0].upgrade || pair.records[1].upgrade || pair.records[0].count || pair.records[1].count)
        throw Conflict("candidate install requires two committed RAW records");
}
}
int install_candidate(const Settings &opts,const Path &dir,const Path &boot,const Path &modules,bool hang) try {
    try { (void)current_epoch(); } catch (const std::exception &) { return 3; }
    if (!dir.is_absolute() || dir.lexically_normal()!=dir || std::filesystem::canonical(dir)!=dir) return 3;
    Store store(dir);
    auto state=store.read();
    if (state.at("state")!="STAGED") return 5;
    auto id=state.at("release").get<string>(),digest=state.at("bundle_sha256").get<string>();
    auto menu=storage::checked(boot,"extlinux/extlinux.conf");
    auto original=read_file(menu,65536);
    auto stable=storage::parse_menu(original).selected;
    if (!authorized(opts,state,stable)) return 3;
    auto payload=staged_payload(dir,state,id);
    auto root=dir/"staging"/id;
    auto plan=install_plan(boot,modules,root,id,payload);
    if (plan.at("current_default")!=stable || !plan.at("space_ok").get<bool>()) return 1;
    auto append=plan.at("extlinux_entry").at("APPEND").get<string>();
    auto disk=install_disk(boot,modules,append);
    if (flock(disk.get(),LOCK_SH|LOCK_NB)) return 5;
    auto conf=candidate(boot,plan,id,digest,stable_uuid(append),hang);
    auto gate=[&] {
        committed(disk.get());
        return !interrupted() && read_file(menu,65536)==original && authorized(opts,state,stable);
    };
    if (!gate()) return 3;
    auto tree=modules/id;
    if (std::filesystem::exists(tree)) install_modules(modules,root,payload,id,digest,true);
    auto installed=install_boot(boot,root,payload);
    if (!gate()) return 3;
    installed[tree.string()]=install_modules(modules,root,payload,id,digest);
    if (!gate()) return 3;
    install_boot(boot,root,payload,true);
    conf.publish();
    installed[conf.path.string()]=conf.identity.at("conf_sha256");
    if (!gate()) return 3;
    json event={{"release",id},{"installed",installed},{"candidate_identity",conf.identity},
        {"note","installed "+id+" versioned files to /boot, modules to /lib/modules and the candidate trial entry"}};
    state.update(event);
    store.publish(state,event);
    std::cout<<"INSTALL=PASS\n";
    for (auto &path:{boot/payload.image.substr(5),boot/payload.initrd.substr(5),boot/payload.dtb.substr(5),tree,conf.path})
        std::cout<<"  "<<path.string()<<"  "<<installed.at(path.string()).get<string>().substr(0,16)<<"…\n";
    return std::cout.flush()?0:1;
} catch (const Conflict &e) { log_error(e.what()); return 5; }
}
