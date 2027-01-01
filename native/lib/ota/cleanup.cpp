#include "ota_cleanup.hpp"
#include "runtime.hpp"
#include <array>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace eaidk::update {
namespace {
using std::string;
using Records=std::map<string,string>;
constexpr size_t limit=8*1024*1024;
void check(bool ok) {
    if (!ok || interrupted()) throw std::runtime_error("unsafe cleanup tree, changed object or IO failure");
}
struct Directory { void operator()(DIR *p) const {closedir(p);} };
auto mount(int fd) {
    struct statx st{};
    check(!statx(fd,"",AT_EMPTY_PATH,STATX_MNT_ID,&st) && (st.stx_mask&STATX_MNT_ID));
    return st.stx_mnt_id;
}
struct Walk {
    size_t budget=limit,count=0;
    uint64_t bytes=2ULL*1024*1024*1024;
    Records found;
    const Records *expected=nullptr;
    bool deleting=false;
    void visit(int parent,const string &name,const string &rel,unsigned depth) {
        check(++count<=65536 && depth<=64 && rel.size()<4096 && name!="." && name!=".." &&
              !name.empty() && name.find_first_of("/\r\n\t")==name.npos && !name.contains('\0'));
        struct stat st{};
        if (fstatat(parent,name.c_str(),&st,AT_SYMLINK_NOFOLLOW)) {
            check(errno==ENOENT && !depth && expected);
            return;
        }
        bool dir=S_ISDIR(st.st_mode);
        check(st.st_uid==geteuid() && !(st.st_mode&0022) &&
              (dir || (depth && S_ISREG(st.st_mode) && st.st_nlink==1)));
        Fd fd(openat(parent,name.c_str(),O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOFOLLOW));
        check(mount(fd.get())==mount(parent));
        struct stat actual{};
        check(!fstat(fd.get(),&actual) && actual.st_dev==st.st_dev && actual.st_ino==st.st_ino);
        string record=std::to_string(st.st_ino)+":";
        if (dir) record+="D";
        else {
            Sha256 hash;
            std::array<char,16384> buf;
            for (;;) {
                auto n=read(fd.get(),buf.data(),buf.size());
                if (!n) break;
                check(n>0 && static_cast<uint64_t>(n)<=bytes);
                bytes-=static_cast<uint64_t>(n);
                hash.update(buf.data(),static_cast<size_t>(n));
            }
            record+=hash.finish();
        }
        auto size=record.size()+rel.size()+2;
        check(size<=budget);
        budget-=size;
        if (expected) check(expected->at(rel)==record);
        else check(found.emplace(rel,record).second);
        if (dir) {
            int copy=dup(fd.get());
            // check() can throw on a signal; first transfer ownership to DIR.
            if (copy<0) throw std::runtime_error("cleanup directory dup failed");
            std::unique_ptr<DIR,Directory> stream(fdopendir(copy));
            if (!stream) close(copy);
            check(bool(stream));
            std::vector<string> entries;
            size_t names=0;
            for (;;) {
                errno=0;
                auto *entry=readdir(stream.get());
                if (!entry) {check(!errno);break;}
                string child=entry->d_name;
                if (child=="." || child=="..") continue;
                names+=child.size()+1;
                check(entries.size()<65536 && names<=budget);
                entries.push_back(child);
            }
            for (auto &child:entries) visit(fd.get(),child,rel+"/"+child,depth+1);
            if (deleting) check(!fsync(fd.get()));
        }
        if (deleting) {
            check(!fstatat(parent,name.c_str(),&actual,AT_SYMLINK_NOFOLLOW) &&
                  actual.st_dev==st.st_dev && actual.st_ino==st.st_ino);
            check(!unlinkat(parent,name.c_str(),dir?AT_REMOVEDIR:0));
        }
    }
};
Fd directory(const Path &tree) {
    Fd fd(open(tree.parent_path().c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
    struct stat st{};
    check(!fstat(fd.get(),&st) && st.st_uid==geteuid() && !(st.st_mode&0022));
    return fd;
}
}
std::string tree_manifest(const Path &tree) {
    auto parent=directory(tree);
    Walk walk;
    walk.visit(parent.get(),tree.filename().string(),".",0);
    string result;
    for (auto &[path,value]:walk.found) result+=path+"\t"+value+"\n";
    return result;
}
void erase_tree(const Path &tree,std::string_view manifest) {
    check(manifest.size()<=limit);
    Records expected;
    while (!manifest.empty()) {
        auto end=manifest.find('\n'),sep=manifest.find('\t');
        check(end!=manifest.npos && sep<end && expected.size()<65536 &&
              expected.emplace(manifest.substr(0,sep),manifest.substr(sep+1,end-sep-1)).second);
        manifest.remove_prefix(end+1);
    }
    check(expected.at(".").ends_with(":D"));
    auto parent=directory(tree);
    // First reject drift anywhere in the surviving subset, then recheck each
    // object immediately before removing it. Missing entries allow resumption.
    for (bool deleting:{false,true}) {
        Walk walk;
        walk.expected=&expected;
        walk.deleting=deleting;
        walk.visit(parent.get(),tree.filename().string(),".",0);
    }
    check(!fsync(parent.get()));
}
}
