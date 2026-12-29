#include "boot_files.hpp"
#include "runtime.hpp"
#include <set>
#include <sstream>

namespace eaidk::storage {
Path checked(const Path &root,std::string_view name) {
    constexpr auto allowed="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_+.@/-";
    if (name.empty() || name.size()>4095 || name.find_first_not_of(allowed)!=name.npos ||
        name.starts_with('/') || name.ends_with('/') || name.contains("//") || std::filesystem::is_symlink(root))
        throw std::runtime_error("unsafe relative path");
    Path result=root;
    for (const auto &part:Path(name)) {
        if (part=="." || part==".." || std::filesystem::is_symlink(result/=part))
            throw std::runtime_error("unsafe path component");
    }
    return result;
}

size_t audit_modules(const Path &tree) {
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
        auto path=checked(tree,name);
        if (!std::filesystem::is_regular_file(path) || !std::filesystem::file_size(path))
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
