#include "ota_bundle.hpp"
#include "boot_files.hpp"
#include <algorithm>
#include <fcntl.h>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

namespace eaidk::update {
namespace fs=std::filesystem;
namespace {
using std::string;
constexpr uint64_t mib=1<<20;
struct Volume {
    struct statvfs info{};
    dev_t device;
    uint64_t free;
    explicit Volume(const Path &root) {
        struct stat st{};
        if (lstat(root.c_str(),&st) || !S_ISDIR(st.st_mode) || statvfs(root.c_str(),&info) ||
            !info.f_frsize || info.f_frsize>mib || info.f_bavail>UINT64_MAX/info.f_frsize)
            throw std::runtime_error("invalid install filesystem");
        device=st.st_dev;
        free=info.f_bavail*info.f_frsize;
    }
    uint64_t allocated(uint64_t size) const {
        if (size>96*mib) throw std::runtime_error("oversized installation object");
        return ((std::max<uint64_t>(1,size)-1)/info.f_frsize+1)*info.f_frsize;
    }
    bool usable(size_t inodes) const {
        return !(info.f_flag&ST_RDONLY) && (!info.f_files || info.f_favail>=inodes);
    }
};
}
string stable_uuid(const string &args) {
    string uuid;
    std::istringstream tokens(args);
    unsigned roots=0;
    for (string token;tokens>>token;) {
        if (token.starts_with("eaidk_ota_") || token=="--" || token.contains('$') || token.contains('"') || token.contains('\''))
            throw std::runtime_error("unsafe stable APPEND");
        if (!token.starts_with("root=")) continue;
        if (!token.starts_with("root=UUID=") || token.size()!=46) throw std::runtime_error("expected root UUID");
        for (size_t i=0;i<36;++i) {
            bool dash=i==8 || i==13 || i==18 || i==23;
            char c=token[i+10];
            if (!(dash?c=='-':std::string_view("0123456789abcdefABCDEF").contains(c)))
                throw std::runtime_error("malformed root UUID");
        }
        uuid=token.substr(10);
        ++roots;
    }
    if (roots!=1) throw std::runtime_error("ambiguous root UUID");
    return uuid;
}

InstallPlan install_plan(const Path &boot,const Path &modules,const Path &root,const string &id,
                         const storage::Payload &payload,const string &digest,const string *prior_menu) {
    Volume b(boot),m(modules);
    auto menu=storage::parse_menu(prior_menu?*prior_menu:read_file(storage::checked(boot,"extlinux/extlinux.conf"),65536));
    string label="rockchip-kernel-"+id,append;
    auto labels=json::array();
    for (auto &[name,fields]:menu.entries) {
        if (name==label) throw Conflict("candidate label already present");
        if (name==menu.selected) append=fields.at("APPEND");
        labels.push_back(name);
    }
    stable_uuid(append);
    labels.push_back(label);
    json entry={{"label",label},{"APPEND",append},{"note","APPEND inherited verbatim from the current default entry"}};
    json targets,sizes;
    uint64_t need=mib,root_need=4*mib;
    auto add=[&](const char *key,const char *field,const string &src){
        auto rel=src.substr(5);
        auto dst=storage::checked(boot,rel);
        auto size=fs::file_size(root/src);
        if (fs::exists(dst)) {
            if (!fs::is_regular_file(dst) || fs::file_size(dst)!=size || sha256(dst,96*mib)!=payload.hashes.at(src))
                throw Conflict("conflicting boot destination");
        } else need+=b.allocated(size);
        targets[key]=dst.string();
        sizes[key]=size;
        entry[field]="/"+rel;
    };
    add("image","LINUX",payload.image);
    add("uinitrd","INITRD",payload.initrd);
    add("dtb","FDT",payload.dtb);
    size_t inodes=4;
    // A retry after rename still needs the reserves, but not a second tree.
    string verified;
    if (fs::exists(fs::symlink_status(modules/id))) {
        verified=install_modules(modules,root,payload,id,digest,true);
    } else for (auto &item:fs::recursive_directory_iterator(root/payload.modules)) {
        struct stat st{};
        if (++inodes>20004 || interrupted() || lstat(item.path().c_str(),&st) ||
            (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode)) || st.st_size<0)
            throw std::runtime_error("unsafe module tree");
        root_need+=m.allocated(static_cast<uint64_t>(st.st_size));
    }
    bool shared=b.device==m.device;
    bool ok=b.usable(8) && m.usable(inodes+(shared?8:0)) &&
        (shared?std::min(b.free,m.free)>=need+root_need:b.free>=need && m.free>=root_need);
    return {json{{"would_install",targets},{"sizes_bytes",sizes},{"required_boot_mib",(need+mib-1)/mib},
        {"available_boot_mib",b.free/mib},{"extlinux_entry",entry},{"current_default",menu.selected},
        {"default_will_change",false},{"labels_after",labels},{"rollback_backend","RAW_REDUNDANT"},
        {"required_boot_bytes",need},{"available_boot_bytes",b.free},{"required_rootfs_bytes",root_need},
        {"available_rootfs_bytes",m.free},{"module_count",payload.module_count},{"required_module_inodes",inodes},
        {"shared_filesystem",shared},{"space_ok",ok}},verified};
}

int plan_query(const Path &dir,const Path &boot,const Path &modules,const string &id,bool machine) {
    auto path=storage::checked(dir,"locks/eaidk-ota.lock");
    Fd lockfd(open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK));
    struct stat st{};
    if (fstat(lockfd.get(),&st) || !S_ISREG(st.st_mode) || st.st_nlink!=1 || flock(lockfd.get(),LOCK_SH|LOCK_NB))
        throw std::runtime_error("unsafe or busy OTA lock");
    auto state=snapshot(dir);
    auto payload=staged_payload(dir,state,id);
    json p;
    try { p=install_plan(boot,modules,dir/"staging"/id,id,payload,state.at("bundle_sha256").get<string>()).details; }
    catch (const Conflict &e) { log_error(e.what()); return 5; }
    bool ok=p.at("space_ok");
    if (machine) print_json(p);
    else {
        std::cout<<"Would install:\n";
        for (auto k:{"image","uinitrd","dtb"})
            std::cout<<"  "<<p["would_install"][k].get<string>()<<"  ("<<p["sizes_bytes"][k]<<" bytes)\n";
        std::cout<<"Would append extlinux entry:\n";
        for (auto k:{"label","LINUX","FDT","INITRD","APPEND","note"})
            std::cout<<"  "<<std::left<<std::setw(8)<<k<<' '<<p["extlinux_entry"][k].get<string>()<<'\n';
        std::cout<<"Current default: "<<p["current_default"].get<string>()<<" (unchanged)\nCandidate:       "<<id
                 <<"\nRollback backend: RAW_REDUNDANT\nBoot space: need "<<p["required_boot_mib"]<<" MiB, available "
                 <<p["available_boot_mib"]<<" MiB\nModule filesystem: need "<<p["required_rootfs_bytes"]
                 <<" bytes, available "<<p["available_rootfs_bytes"]<<" bytes\nSpace: "<<(ok?"OK":"INSUFFICIENT")<<'\n';
    }
    return std::cout.flush() && ok?0:1;
}
}
