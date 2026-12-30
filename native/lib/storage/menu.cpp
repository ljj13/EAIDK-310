#include "boot_files.hpp"
#include <algorithm>
#include <cctype>
#include <nlohmann/json.hpp>
#include <set>
#include <sstream>

namespace eaidk::storage {
namespace fs=std::filesystem;
using nlohmann::json;
static void ensure(bool ok,const char *why) {
    if (!ok) throw std::runtime_error(why);
}
Menu parse_menu(std::string_view text) {
    ensure(text.size()<=65536 && !text.contains('\0'),"invalid menu size or NUL");
    Menu menu;
    std::set<std::string> labels;
    std::istringstream lines{std::string(text)};
    for (std::string line;std::getline(lines,line);) {
        auto first=line.find_first_not_of(" \t\r");
        if (first==line.npos || line[first]=='#') continue;
        auto end=line.find_first_of(" \t",first);
        auto pos=line.find_first_not_of(" \t",end);
        auto last=line.find_last_not_of(" \t\r");
        ensure(pos<=last && line.size()<=4096,"missing or oversized menu directive");
        auto key=line.substr(first,end-first),value=line.substr(pos,last-pos+1);
        for (char &c:key) c=static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (key=="DEFAULT") {
            ensure(menu.selected.empty(),"duplicate DEFAULT");
            menu.selected=value;
        } else if (key=="LABEL") {
            ensure(labels.size()<64 && labels.insert(value).second,"duplicate or excessive labels");
            menu.entries.emplace_back(value,Settings{});
        } else if (key=="LINUX" || key=="INITRD" || key=="FDT" || key=="APPEND") {
            ensure(!menu.entries.empty() && menu.entries.back().second.emplace(key,value).second,
                   "duplicate or misplaced field");
        } else ensure(key=="TIMEOUT" || key=="MENU","unsupported menu directive");
    }
    ensure(labels.contains(menu.selected),"unresolved DEFAULT");
    return menu;
}

bool kernel_id(std::string_view name) {
    if (!name.starts_with("6.") || name.size()>255) return false;
    name.remove_prefix(2);
    for (std::string_view sep:{".","-eaidk310-"}) {
        auto n=name.find_first_not_of("0123456789");
        if (!n || n==name.npos || !name.substr(n).starts_with(sep)) return false;
        name.remove_prefix(n+sep.size());
    }
    return !name.empty() && !std::string_view("._+-").contains(name.front()) &&
        name.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ._+-")==name.npos;
}

json offline(const Path &root) {
    auto boot=checked(root,"boot");
    auto lib=root/"lib";
    if (fs::is_symlink(lib)) {
        ensure(fs::read_symlink(lib)=="usr/lib","unsafe merged usr");
        lib=checked(root,"usr/lib");
    }
    return inventory(boot,checked(lib,"modules"));
}

json live_inventory(const Path &boot,const Path &modules,const json &state,const std::string &running) {
    ensure(kernel_id(running),"invalid running kernel");
    auto graph=inventory(boot,modules);
    auto &roles=graph.at("protected");
    auto &counts=graph.at("module_counts");
    if (!counts.contains(running)) counts[running]=audit_modules(checked(modules,running));
    // State-only releases can be staged rather than installed. Preserve Python reason order.
    for (auto field:{"previous_release","release"}) {
        if (!state.contains(field) || state.at(field).is_null()) continue;
        auto id=state.at(field).get<std::string>();
        ensure(kernel_id(id),"invalid OTA release");
        if (!roles.contains(id)) roles[id]=json::array();
        auto &why=roles.at(id);
        why.insert(why.begin(),std::string("STATE:")+field);
    }
    if (!roles.contains(running)) roles[running]=json::array();
    auto &why=roles.at(running);
    why.insert(why.begin(),"RUNNING");
    if (state.at("state")=="ARMED") {
        auto &candidate=roles.at(state.at("release").get<std::string>());
        ensure(std::find(candidate.begin(),candidate.end(),"CANDIDATE")!=candidate.end(),"armed candidate mismatch");
        candidate.push_back("ARMED");
    }
    graph["running"]=running;
    graph["state"]=state.at("state");
    return graph;
}

json inventory(const Path &boot,const Path &modules) {
    auto dir=checked(boot,"extlinux");
    std::set<std::string> menus{"extlinux.conf"},installed;
    size_t visited=0;
    for (auto &item:fs::directory_iterator(dir)) {
        ensure(++visited<=4096,"too many menu directory entries");
        auto name=item.path().filename().string();
        if (name.ends_with(".conf")) menus.insert(name);
    }
    ensure(menus.size()<=32,"too many boot menus");
    json roles=json::object(),files=json::object(),counts=json::object(),entries=json::array();
    std::vector<std::string> canonical;
    std::string stable;
    bool independent=false;
    for (auto &name:menus) {
        auto path=checked(dir,name);
        ensure(fs::is_regular_file(path),"missing boot menu");
        auto menu=parse_menu(read_file(path,65536));
        bool main=name=="extlinux.conf";
        for (auto &[label,fields]:menu.entries) {
            ensure(fields.size()==4 && entries.size()<256,"incomplete or excessive boot entries");
            auto &image=fields.at("LINUX"),&initrd=fields.at("INITRD"),&dtb=fields.at("FDT");
            bool rescue=image.starts_with("/rescue/");
            ensure(rescue || image.starts_with("/Image-"),"invalid kernel path");
            auto id=rescue?image.substr(8,image.find('/',8)-8):image.substr(7);
            ensure(kernel_id(id),"invalid kernel identity");
            auto &why=roles[id];
            why.push_back(name+":"+label);
            if (rescue) {
                auto prefix="/rescue/"+id+"/";
                ensure(image==prefix+"Image" && initrd==prefix+"uInitrd" && dtb.starts_with(prefix),
                       "non-independent rescue entry");
                why.push_back("RESCUE");
                independent|=main;
            } else ensure(initrd=="/uInitrd-"+id,"initrd mismatch");
            if (main) {
                if (label==menu.selected) { stable=id; why.push_back("STABLE"); }
                if (!rescue && label=="rockchip-kernel-"+id) canonical.push_back(id);
            } else if (name=="extlinux-candidate.conf" && label==menu.selected) why.push_back("CANDIDATE");
            std::vector<std::string> refs{image,initrd,dtb};
            for (auto &ref:refs) {
                if (files.contains(ref)) continue;
                ensure(ref.starts_with('/') && !interrupted(),"invalid reference or cancelled");
                auto file=checked(boot,std::string_view(ref).substr(1));
                ensure(fs::is_regular_file(file) && fs::file_size(file)>0,"empty or missing boot file");
                files[ref]=sha256(file,256*1024*1024);
            }
            entries.push_back({{"menu",name},{"label",label},{"release",id},{"refs",refs}});
        }
    }
    ensure(independent,"missing rescue in main menu");
    auto it=std::ranges::find(canonical,stable);
    if (it!=canonical.end() && it!=canonical.begin()) roles[*std::prev(it)].push_back("PREVIOUS");
    for (auto &id:roles.items()) counts[id.key()]=audit_modules(checked(modules,id.key()));
    visited=0;
    for (auto &item:fs::directory_iterator(modules)) {
        ensure(++visited<=4096,"too many modules directory entries");
        auto name=item.path().filename().string();
        if (kernel_id(name)) installed.insert(name);
    }
    return {{"ok",true},{"running",nullptr},{"stable",stable},{"state","OFFLINE"},
            {"installed",installed},{"protected",roles},{"entries",entries},{"boot_sha256",files},
            {"module_counts",counts},{"available_bytes",{{"boot",fs::space(boot).available},
            {"modules",fs::space(modules).available}}}};
}
}
