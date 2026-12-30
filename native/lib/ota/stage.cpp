#include "ota_bundle.hpp"
#include "boot_files.hpp"
#include <array>
#include <fcntl.h>
#include <iostream>
#include <optional>
#include <sys/stat.h>
#include <unistd.h>

namespace eaidk::update {
namespace {
namespace fs=std::filesystem;
void check(bool ok,const char *why) {
    if (!ok) throw std::runtime_error(why);
}
bool present(const Path &p) { return fs::symlink_status(p).type()!=fs::file_type::not_found; }
void trusted(const Path &p,bool directory) {
    struct stat st{};
    check(!lstat(p.c_str(),&st) && st.st_uid==geteuid() && !(st.st_mode&0022) &&
          (directory?S_ISDIR(st.st_mode):S_ISREG(st.st_mode) && st.st_nlink==1),"unsafe staged object");
}
void barrier(const Path &p,bool directory=true) {
    Fd fd(open(p.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK|(directory?O_DIRECTORY:0)));
    if (fsync(fd.get())) throw std::system_error(errno,std::generic_category(),"stage sync");
}
void prepare(const Path &p) {
    if (!present(p)) check(!mkdir(p.c_str(),0700),"create staging directory");
    trusted(p,true);
    barrier(p.parent_path());
}
void check_parents(const Path &dir) {
    check(dir.is_absolute() && dir==dir.lexically_normal(),"noncanonical state directory");
    for (auto p=dir.parent_path();p!="/";p=p.parent_path()) {
        struct stat st{};
        check(!lstat(p.c_str(),&st) && S_ISDIR(st.st_mode) &&
              (st.st_uid==0 || st.st_uid==geteuid()) &&
              (!(st.st_mode&0022) || (st.st_mode&S_ISVTX)),"unsafe state parent");
    }
}
// Dedicated extraction area, never enumerated as a candidate by status or prune.
void recover(const Path &work) {
    for (auto &entry:fs::directory_iterator(work)) {
        auto name=entry.path().filename().string();
        constexpr std::string_view prefix=".eaidk-bundle-";
        check(name.starts_with(prefix) && name.size()==prefix.size()+6,"unexpected stage scratch entry");
        trusted(entry.path(),true);
        fs::remove_all(entry.path());
    }
    barrier(work);
}
void verify_tree(const Path &root,const storage::Payload &payload,bool sync) {
    trusted(root,true);
    std::vector<Path> dirs{root};
    size_t count=0;
    for (fs::recursive_directory_iterator it(root),end;it!=end;++it) {
        check(!interrupted() && it.depth()<40 && dirs.size()+count<=20000,"stage interrupted or oversized");
        const auto &path=it->path();
        bool directory=fs::is_directory(it->symlink_status());
        trusted(path,directory);
        if (directory) { dirs.push_back(path); continue; }
        auto name=path.lexically_relative(root).string();
        if (sync) barrier(path,false);
        check(payload.hashes.contains(name) && sha256(path,96*1024*1024)==payload.hashes.at(name),"stage digest mismatch");
        ++count;
    }
    check(count==payload.hashes.size(),"stage incomplete");
    if (sync) for (auto i=dirs.rbegin();i!=dirs.rend();++i) barrier(*i);
}
}

storage::Payload staged_payload(const Path &dir,const json &state,const std::string &id) {
    check_parents(dir);
    trusted(dir,true);
    trusted(dir/"state.json",false);
    trusted(dir/"staging",true);
    check(storage::kernel_id(id) && state.at("state")=="STAGED" && state.at("release")==id,"not the staged release");
    auto root=dir/"staging"/id;
    trusted(root,true);
    check(state.contains("bundle_sha256") && state.at("bundle_sha256").is_string(),"missing or invalid bundle binding");
    auto hash=state.at("bundle_sha256").get<std::string>();
    check(hash.size()==64 && hash.find_first_not_of("0123456789abcdef")==hash.npos &&
          read_file(root/".bundle.sha256",128)==hash+"\n","invalid bundle binding");
    check(state.contains("manifest_sha256"),"legacy STAGED state lacks manifest_sha256; run stage with the original verified bundle");
    check(state.at("manifest_sha256").is_string() && sha256(root/"manifest.json",4*1024*1024)==state.at("manifest_sha256").get<std::string>(),"invalid or changed manifest binding");
    storage::BundleTree tree{root,id,{}};
    size_t count=0;
    for (fs::recursive_directory_iterator it(root),end;it!=end;++it) {
        check(!interrupted() && it.depth()<40 && ++count<=20000,"oversized or interrupted staging scan");
        auto &p=it->path();
        bool directory=fs::is_directory(it->symlink_status());
        trusted(p,directory);
        if (!directory && p!=root/".bundle.sha256") tree.files.insert(p.lexically_relative(root).string());
    }
    return storage::verify_payload(tree);
}

json known_good_files(const Path &boot,const Path &modules,const Path &file,const Path &scratch,
                      const json &state,const std::string &pin,const std::string &append,const std::string &uuid) {
    const auto id=state.at("release").get<std::string>();
    check(state.at("state")=="COMMITTED" && storage::kernel_id(id) && pin.size()==64 &&
          state.at("bundle_sha256")==pin && stable_uuid(append)==uuid,"invalid known-good binding");
    check_parents(scratch);
    trusted(scratch,true);
    storage::Archive archive(file,scratch);
    check(archive.digest==pin,"known-good archive mismatch");
    storage::Payload payload;
    (void)verify_bundle(file,archive,id,&payload);
    (void)install_boot(boot,archive.root,payload,true);
    auto index=install_modules(modules,archive.root,payload,id,pin,true);
    const auto &record=state.at("installed");
    check(record.is_object() && record.size()==5 && record.at((modules/id).string())==index,"module record mismatch");
    const auto label="rockchip-kernel-"+id;
    json entry={{"label",label},{"APPEND",append}};
    auto bind=[&](const char *key,const std::string &name) {
        const auto &hash=payload.hashes.at(name);
        const auto &saved=record.at((boot/name.substr(5)).string());
        check(saved==hash || saved==hash+" (unchanged)","boot record mismatch");
        entry[key]=name.substr(4);
    };
    bind("LINUX",payload.image);
    bind("INITRD",payload.initrd);
    bind("FDT",payload.dtb);
    const auto stable=boot/"extlinux/extlinux.conf",trial=boot/"extlinux/extlinux-candidate.conf";
    trusted(stable,false);
    trusted(trial,false);
    auto original=read_file(stable,65536);
    auto identity=known_good_menu(boot,{{"current_default",label},{"extlinux_entry",entry}},id,pin,uuid,original);
    check(record.at(trial.string())==identity.at("conf_sha256"),"trial record mismatch");
    return identity;
}

json install_boot(const Path &boot,const Path &root,const storage::Payload &payload,bool verify_only) {
    check_parents(boot);
    for (auto &dir:{boot,boot/"dtb",boot/"dtb/rockchip",boot/"extlinux"}) trusted(dir,true);
    json installed=json::object();
    auto files={payload.image,payload.initrd,payload.dtb};
    auto verify=[&](const Path &file,const std::string &digest) {
        trusted(file,false);
        if (sha256(file,96*1024*1024)!=digest) throw Conflict("boot file digest mismatch");
    };
    // Check all conflicts before publishing even the first object.
    for (auto &name:files) {
        check(name.starts_with("boot/"),"invalid payload prefix");
        auto dst=storage::checked(boot,name.substr(5));
        auto digest=payload.hashes.at(name);
        bool exists=present(dst);
        if (exists || verify_only) verify(dst,digest);
        installed[dst.string()]=digest+(exists?" (unchanged)":"");
    }
    if (verify_only) return installed;
    for (auto &name:files) {
        auto dst=storage::checked(boot,name.substr(5));
        auto digest=payload.hashes.at(name);
        auto parent=dst.parent_path();
        check(!interrupted(),"boot publication cancelled");
        if (!present(dst)) {
            auto src=storage::checked(root,name);
            trusted(src,false);
            Fd input(open(src.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK));
            // ext4 anonymous inode: no named partial files left on process death.
            Fd tmp(open(parent.c_str(),O_TMPFILE|O_RDWR|O_CLOEXEC|O_NOFOLLOW,0644));
            std::array<char,65536> buf;
            size_t total=0;
            for (;;) {
                check(!interrupted(),"boot copy cancelled");
                auto n=read(input.get(),buf.data(),buf.size());
                if (n<0 && errno==EINTR) continue;
                check(n>=0,"boot input failed");
                if (!n) break;
                total+=static_cast<size_t>(n);
                check(total<=96*1024*1024,"oversized boot input");
                for (ssize_t pos=0;pos<n;) {
                    auto written=write(tmp.get(),buf.data()+pos,static_cast<size_t>(n-pos));
                    if (written<0 && errno==EINTR) continue;
                    check(written>0,"boot copy failed");
                    pos+=written;
                }
            }
            check(!fsync(tmp.get()) && lseek(tmp.get(),0,SEEK_SET)==0,"boot copy sync failed");
            Sha256 hash;
            while (total) {
                auto n=read(tmp.get(),buf.data(),buf.size());
                check(n>0 && static_cast<size_t>(n)<=total && !interrupted(),"boot readback failed");
                hash.update(buf.data(),static_cast<size_t>(n));
                total-=static_cast<size_t>(n);
            }
            check(hash.finish()==digest,"boot copy digest mismatch");
            auto fdpath="/proc/self/fd/"+std::to_string(tmp.get());
            check(!linkat(AT_FDCWD,fdpath.c_str(),AT_FDCWD,dst.c_str(),AT_SYMLINK_FOLLOW),"boot publication failed");
        }
        barrier(parent);
        verify(dst,digest);
    }
    return installed;
}

std::string install_modules(const Path &modules,const Path &root,const storage::Payload &payload,
                            const std::string &id,const std::string &digest,bool verify_only) {
    check(storage::kernel_id(id) && digest.size()==64 && digest.find_first_not_of("0123456789abcdef")==digest.npos &&
          payload.modules=="root/lib/modules/"+id && payload.module_count,"invalid module binding");
    // Resolve Debian's one standard usr-merge link, not arbitrary user-provided aliases.
    auto parent=modules;
    if (parent=="/lib/modules" && fs::is_symlink("/lib") && fs::read_symlink("/lib")=="usr/lib") parent="/usr/lib/modules";
    check_parents(parent);
    trusted(parent,true);
    auto dest=parent/id,work=parent/(".eaidk-install-"+digest);
    auto prefix=payload.modules+"/";
    storage::Payload expected;
    for (auto &[name,hash]:payload.hashes) if (name.starts_with(prefix)) {
        auto rel=name.substr(prefix.size());
        storage::checked(root/payload.modules,rel);
        expected.hashes.emplace(rel,hash);
    }
    auto marker="release="+id+"\nbundle="+digest+"\n";
    constexpr auto identity=".eaidk-ota-installed";
    Sha256 hash;
    hash.update(marker.data(),marker.size());
    check(expected.hashes.emplace(identity,hash.finish()).second,"unexpected module marker");
    auto result=expected.hashes.at("modules.dep")+" ("+std::to_string(payload.module_count)+" modules)";
    auto verify=[&](const Path &path,bool sync) {
        verify_tree(path,expected,sync);
        check(storage::audit_modules(path)==payload.module_count,"installed module count mismatch");
    };
    if (!present(dest)) {
        check(!verify_only,"missing installed modules");
        // Private per-bundle scratch only. Never exchange or replace a release directory.
        if (present(work)) {
            trusted(work,true);
            auto device=[](const Path &path) {
                struct stat st{};
                check(!lstat(path.c_str(),&st),"cannot identify module filesystem");
                return st.st_dev;
            };
            auto dev=device(parent);
            check(device(work)==dev,"foreign module work directory");
            size_t count=0;
            for (fs::recursive_directory_iterator it(work),end;it!=end;++it) {
                check(++count<=20002 && it.depth()<40 && !interrupted() && device(it->path())==dev,"invalid interrupted install");
                trusted(it->path(),fs::is_directory(it->symlink_status()));
            }
            fs::remove_all(work);
        }
        check(!mkdir(work.c_str(),0700),"module scratch creation failed");
        for (auto &[rel,sum]:expected.hashes) {
            check(!interrupted(),"module install interrupted");
            if (rel==identity) continue;
            auto path=work/rel;
            fs::create_directories(path.parent_path());
            check(fs::copy_file(root/payload.modules/rel,path) && !chmod(path.c_str(),0644),"module copy failed");
        }
        replace_file(work/identity,marker);
        for (auto &entry:fs::recursive_directory_iterator(work)) if (entry.is_directory())
            check(!chmod(entry.path().c_str(),0755),"module directory permissions");
        check(!chmod(work.c_str(),0755),"module tree permissions");
        verify(work,true);
        check(!interrupted() && !renameat2(AT_FDCWD,work.c_str(),AT_FDCWD,dest.c_str(),RENAME_NOREPLACE),
              "module tree publication failed");
    } else {
        trusted(dest,true);
        auto file=dest/identity;
        if (!present(file)) throw Conflict("unmanaged module destination");
        trusted(file,false);
        if (read_file(file,512)!=marker) throw Conflict("conflicting module destination");
    }
    if (!verify_only) barrier(parent); // Also retry a failed post-rename sync.
    verify(dest,false);
    return result;
}

int stage(const Path &dir,const Path &file) {
    if (!fs::is_regular_file(fs::symlink_status(file))) throw std::runtime_error("expected regular bundle");
    // As in the original CLI, unprivileged users may stage in their own private store.
    if (dir=="/var/lib/eaidk-ota") require_root();
    check_parents(dir);
    Store store(dir);
    auto state=store.read();
    auto phase=state.at("state");
    if (phase=="FAILED" && (state.contains("candidate_identity") || state.contains("installed"))) return 5;
    if (phase!="IDLE" && phase!="STAGED" && phase!="COMMITTED" && phase!="ROLLED_BACK" && phase!="FAILED")
        return 5;
    auto work=dir/".stage-work",staging=dir/"staging";
    prepare(work);
    prepare(staging);
    recover(work);
    std::optional<storage::Archive> input;
    storage::Payload payload;
    try {
        input.emplace(file,work);
        verify_bundle(file,*input,{},&payload);
    } catch (const std::exception &e) {
        log_error(std::string("VERIFY=FAIL: ")+e.what());
        return 2; // Never replace live state with FAILED on bad input.
    }
    const auto &a=*input;
    auto target=staging/a.release;
    bool existing=present(target);
    bool same=state.contains("release") && state.at("release")==a.release;
    if (same && state.contains("bundle_sha256") && state.at("bundle_sha256")!=a.digest) return 5;
    if ((phase=="STAGED" && (!same || !state.contains("bundle_sha256"))) || (phase=="COMMITTED" && same)) return 5;
    auto hash=a.digest+"\n";
    auto manifest=sha256(a.root/"manifest.json",4*1024*1024);
    if (same && state.contains("manifest_sha256") && state.at("manifest_sha256")!=manifest) return 5;
    payload.hashes.emplace("manifest.json",manifest);
    Sha256 marker;
    marker.update(hash.data(),hash.size());
    payload.hashes.emplace(".bundle.sha256",marker.finish());
    if (existing) {
        trusted(target,true);
        auto path=target/".bundle.sha256";
        if (!present(path) || read_file(path,128)!=hash) return 5;
    } else {
        replace_file(a.root/".bundle.sha256",hash);
        verify_tree(a.root,payload,true);
        check(!interrupted(),"stage interrupted");
        if (renameat2(AT_FDCWD,a.root.c_str(),AT_FDCWD,target.c_str(),RENAME_NOREPLACE))
            throw std::system_error(errno,std::generic_category(),"publish staging tree");
        barrier(a.root.parent_path());
    }
    barrier(staging);
    verify_tree(target,payload,existing);
    // A crash between the tree rename and metadata intent leaves only an inert
    // complete directory. Retry revalidates it against the fresh archive above.
    if (!(same && phase=="STAGED" && state.value("manifest_sha256","")==manifest && state.contains("bundle_sha256"))) {
        json event{{"release",a.release},{"bundle_sha256",a.digest}};
        auto next=event;
        next["manifest_sha256"]=manifest;
        next["state"]="STAGED";
        next["history"]=json::array();
        if (phase=="COMMITTED" && state.contains("release")) next["previous_release"]=state.at("release");
        if (same && phase=="STAGED") {
            next=state;
            next.update(event);
            next["manifest_sha256"]=manifest;
        }
        store.publish(next,event);
    }
    if (existing) std::cout<<"STAGE=PASS (already staged, idempotent) release="<<a.release<<'\n';
    else std::cout<<"STAGE=PASS release="<<a.release<<" at "<<target.string()<<'\n';
    return std::cout.flush()?0:1;
}
}
