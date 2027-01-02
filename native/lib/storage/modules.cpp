#include "boot_files.hpp"
#include "runtime.hpp"
#include <fcntl.h>
#include <linux/openat2.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <set>
#include <sstream>

namespace eaidk::storage {
// Production installers require root. Unprivileged tests own their private trees.
bool trusted_install_node(const Path &path,bool directory) {
    struct stat st{};
    if (lstat(path.c_str(),&st) || st.st_uid!=geteuid() || st.st_gid!=(geteuid()?getegid():0) ||
        (st.st_mode&07022) || !(directory?S_ISDIR(st.st_mode):S_ISREG(st.st_mode) && st.st_nlink==1)) return false;
    auto absent=[&](const char *key) {
        return lgetxattr(path.c_str(),key,nullptr,0)<0 && errno==ENODATA;
    };
    return absent("system.posix_acl_access") && (!directory || absent("system.posix_acl_default"));
}

static void validate_name(std::string_view name) {
    constexpr auto allowed="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_+.@/-";
    if (name.empty() || name.size()>4095 || name.find_first_not_of(allowed)!=name.npos ||
        name.starts_with('/') || name.ends_with('/') || name.contains("//") || name=="." || name==".." ||
        name.starts_with("./") || name.starts_with("../") || name.ends_with("/.") || name.ends_with("/..") ||
        name.contains("/./") || name.contains("/../"))
        throw std::runtime_error("unsafe relative path");
}
Path checked(const Path &root,std::string_view name) {
    validate_name(name);
    if (std::filesystem::is_symlink(root)) throw std::runtime_error("unsafe root");
    Path result=root;
    for (const auto &part:Path(name)) {
        if (std::filesystem::is_symlink(result/=part))
            throw std::runtime_error("unsafe path component");
    }
    return result;
}

static bool nonempty_module(int root,const Path &tree,const std::string &name) {
    validate_name(name);
    // Resolve all components without links in one lookup; stat the pinned inode.
    constexpr open_how how{O_PATH|O_CLOEXEC,0,RESOLVE_BENEATH|RESOLVE_NO_SYMLINKS};
    const auto fd=static_cast<int>(syscall(SYS_openat2,root,name.c_str(),&how,sizeof how));
    if (fd<0 && errno==ENOSYS) { // e.g. older qemu-user
        auto path=checked(tree,name);
        return std::filesystem::is_regular_file(path) && std::filesystem::file_size(path)>0;
    }
    Fd file(fd);
    struct stat info{};
    return !fstat(file.get(),&info) && S_ISREG(info.st_mode) && info.st_size>0;
}

size_t audit_modules(const Path &tree) {
    Fd root(open(tree.c_str(),O_PATH|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
    if (root.get()<0) throw std::runtime_error("invalid module root");
    std::istringstream lines(read_file(checked(tree,"modules.dep"),8*1024*1024));
    std::set<std::string,std::less<>> names,required;
    std::string line;
    while (std::getline(lines,line)) {
        if (interrupted()) throw std::runtime_error("module audit cancelled");
        auto colon=line.find(':');
        if (colon==line.npos || colon==0 || colon>4095 || line.size()>65536 || line.contains('\0'))
            throw std::runtime_error("malformed modules.dep");
        auto name=line.substr(0,colon);
        if (!(name.ends_with(".ko") || name.ends_with(".ko.xz") || name.ends_with(".ko.gz") ||
              name.ends_with(".ko.zst")) || !names.insert(name).second || names.size()>32768)
            throw std::runtime_error("invalid module name or duplicate");
        if (!nonempty_module(root.get(),tree,name))
            throw std::runtime_error("empty or missing module: "+name);
        std::istringstream refs(line.substr(colon+1));
        for (std::string dep;refs>>dep;) {
            required.insert(dep);
            if (required.size()>32768) throw std::runtime_error("module dependency limit");
        }
    }
    if (names.empty()) throw std::runtime_error("empty modules.dep");
    for (const auto &dep:required)
        if (!names.contains(dep)) throw std::runtime_error("unindexed module dependency: "+dep);
    return names.size();
}
}
