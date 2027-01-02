#include "rescue.hpp"
#include "boot_files.hpp"
#include "bundle.hpp"
#include <fcntl.h>
#include <iostream>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace eaidk::recovery {
namespace {
namespace fs=std::filesystem;
using storage::Archive;
using storage::Payload;
constexpr uint64_t mib=1024*1024;
void ensure(bool ok,const char *why) {
    if (!ok) throw std::runtime_error(why);
}
void flush(const Path &dir) {
    Fd fd(open(dir.c_str(),O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
    ensure(!fsync(fd.get()),"directory sync failed");
}
Path directory(Path parent,const Path &name) {
    for (const auto &part:name) {
        auto child=parent/part;
        if (fs::create_directory(child)) {
            ensure(!chmod(child.c_str(),0755),"deployment directory permissions");
            flush(parent);
        }
        ensure(!geteuid() && storage::trusted_install_node(child,true),
               "unsafe deployment directory");
        parent=child;
    }
    return parent;
}
void space(const Path &dir,uint64_t bytes,size_t count) {
    struct statvfs st{};
    ensure(!statvfs(dir.c_str(),&st) && !(st.f_flag&ST_RDONLY) && st.f_frsize &&
           st.f_bavail>bytes/st.f_frsize+count*2 && st.f_favail>count*2,"read-only or insufficient space");
}
struct Staging {
    Path path;
    bool retain=false;
    explicit Staging(const Path &parent) {
        auto name=(parent/".eaidk-recovery-XXXXXX").string();
        ensure(mkdtemp(name.data()),"cannot stage recovery");
        path=name;
    }
    ~Staging() {
        std::error_code ec;
        if (!retain) fs::remove_all(path,ec);
    }
    void publish(const Path &file,const Path &dest) {
        ensure(!interrupted(),"recovery interrupted");
        bool exists=fs::exists(dest);
        ensure(!renameat2(AT_FDCWD,file.c_str(),AT_FDCWD,dest.c_str(),exists?RENAME_EXCHANGE:RENAME_NOREPLACE),
               "recovery rename failed");
        if (exists) {
            retain=true;
            std::cerr<<"previous object preserved: "<<file<<'\n';
        }
        flush(dest.parent_path());
        flush(path);
    }
};
void deploy(const Path &root,const Archive &a,const Payload &p) {
    auto prefix=p.modules+"/";
    auto bootfiles={p.dtb,p.initrd,p.image};
    uint64_t total=4*mib,boot=1*mib;
    for (auto &[name,hash]:p.hashes)
        if (name.starts_with(prefix)) total+=fs::file_size(a.root/name);
    for (auto &name:bootfiles) boot+=fs::file_size(a.root/name);
    space(root,total,p.hashes.size());
    space(root/"boot",boot,4);
    auto lib=root/"lib";
    bool merged=fs::is_symlink(lib);
    ensure(!merged || fs::read_symlink(lib)=="usr/lib","unsafe usr merge");
    auto modules=directory(root,merged?"usr/lib/modules":"lib/modules");
    auto tree=storage::checked(modules,a.release);
    ensure(!fs::exists(tree) || fs::is_directory(tree),"invalid module destination");
    directory(root,"boot/dtb/rockchip");
    for (auto &name:bootfiles) {
        auto dest=storage::checked(root,name);
        ensure(!fs::exists(dest) || (fs::is_regular_file(dest) && fs::hard_link_count(dest)==1),"unsafe boot destination");
    }
    Staging modstage(modules),bootstage(root/"boot");
    flush(modules);
    flush(root/"boot");
    auto staged=directory(modstage.path,a.release);
    auto verify=[&](const std::string &name,const Path &path) {
        ensure(!interrupted() && storage::trusted_install_node(path,false) &&
               sha256(path,96*mib)==p.hashes.at(name),"recovery readback failed");
    };
    auto copy=[&](const std::string &name,const Path &dest) {
        ensure(!interrupted(),"recovery cancelled");
        ensure(fs::copy_file(a.root/name,dest),"recovery copy failed");
        Fd fd(open(dest.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW));
        ensure(!fchmod(fd.get(),0644) && !fsync(fd.get()),"recovery file sync failed");
        verify(name,dest);
    };
    for (auto &[name,hash]:p.hashes) if (name.starts_with(prefix)) {
        auto rel=Path(name.substr(prefix.size()));
        directory(staged,rel.parent_path());
        copy(name,staged/rel);
    }
    for (auto &entry:fs::recursive_directory_iterator(staged)) if (entry.is_directory()) flush(entry.path());
    flush(staged);
    ensure(storage::audit_modules(staged)==p.module_count,"staged module count mismatch");
    for (auto &name:bootfiles) copy(name,bootstage.path/Path(name).filename());
    flush(bootstage.path);
    flush(modstage.path);
    // Per-object atomicity only. Never edit the menu, and retain displaced objects on error.
    modstage.publish(staged,tree);
    for (auto &name:bootfiles) {
        auto dest=root/name;
        if (!fs::exists(dest) || !storage::trusted_install_node(dest,false) || sha256(dest,96*mib)!=p.hashes.at(name))
            bootstage.publish(bootstage.path/dest.filename(),dest);
    }
    for (auto &[name,hash]:p.hashes) if (name.starts_with(prefix)) verify(name,tree/name.substr(prefix.size()));
    ensure(storage::audit_modules(tree)==p.module_count,"installed module count mismatch");
    for (auto &name:bootfiles) verify(name,root/name);
}
}
void Volumes::install(Args args) const {
    auto opts=parse(args,{"--yes"},{});
    if (opts.positional.size()!=1) throw UsageError("kernel-install BUNDLE.tar.zst [--yes]");
    Archive bundle(Path(opts.positional.front()),"/var/tmp");
    auto payload=storage::verify_payload(bundle);
    const auto &id=bundle.release;
    std::cout<<"bundle kernel : "<<id<<"\ntarget        : /dev/mmcblk2 p1=/boot p2=/\nwould install : "
             <<payload.image<<' '<<payload.initrd<<' '<<payload.dtb<<"\n                lib/modules/"<<id<<'\n';
    if (!opts.named.contains("--yes")) {
        std::cout<<"DRY RUN — re-run with --yes to install\n";
        return;
    }
    // Regenerate in memory with rescue kmod, never execute binaries from the target.
    auto result=run({"/usr/sbin/depmod","-n","-b",bundle.root/"root",id},std::chrono::minutes(2),16*mib);
    ensure(result.ok() && result.err.empty() && result.out.starts_with(read_file(bundle.root/payload.modules/"modules.dep",8*mib)),
           "depmod disagrees with bundle");
    bool owned=prepare_write();
    try { deploy(target,bundle,payload); }
    catch (...) {
        if (owned) detach();
        throw;
    }
    if (owned) detach();
    std::cout<<"KERNEL_INSTALL=PASS release="<<id<<"\nadd/point an extlinux label at /Image-"<<id<<" to boot it\n";
}
}
