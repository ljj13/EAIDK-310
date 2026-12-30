#include "ota_retire.hpp"
#include "ota_auth.hpp"
#include "ota_health.hpp"
#include "ota_trial.hpp"
#include "boot_files.hpp"
#include <algorithm>
#include <cctype>
#include <fcntl.h>
#include <sstream>
#include <sys/stat.h>

namespace eaidk::update {
namespace {
using std::string;
namespace fs=std::filesystem;
void require(bool condition,const char *why) {
    if (!condition) throw std::runtime_error(why);
}
auto mount_id(const Path &path) {
    struct statx st{};
    require(!statx(AT_FDCWD,path.c_str(),AT_SYMLINK_NOFOLLOW,STATX_MNT_ID,&st) &&
            (st.stx_mask&STATX_MNT_ID),"cannot verify mount identity");
    return st.stx_mnt_id;
}
void managed(const Path &modules,const string &id) {
    auto tree=storage::checked(modules,id);
    auto device=mount_id(modules);
    require(mount_id(tree)==device,"mounted module tree");
    auto marker=read_file(storage::checked(tree,".eaidk-ota-installed"),512);
    for (auto pos=marker.find("\\n");pos!=string::npos;pos=marker.find("\\n")) marker.replace(pos,2,1,'\n');
    if (marker.ends_with('\n')) marker.pop_back();
    auto prefix="release="+id+"\nbundle=";
    require(marker.starts_with(prefix) && marker.size()==prefix.size()+64 &&
            marker.find_first_not_of("0123456789abcdef",prefix.size())==string::npos,"invalid installation marker");
    std::set<string> index;
    std::istringstream lines(read_file(storage::checked(tree,"modules.dep"),8*1024*1024));
    for (string line;std::getline(lines,line);) {
        require(index.size()<32768,"module index limit");
        index.insert(line.substr(0,line.find(':')));
    }
    size_t count=0;
    for (fs::recursive_directory_iterator it(tree),end;it!=end;++it) {
        auto &p=it->path();
        require(++count<=65536 && it.depth()<64 && !interrupted() && !it->is_symlink() &&
                mount_id(p)==device,"unsafe module path or cancelled");
        if (it->is_directory()) continue;
        require(it->is_regular_file() && fs::hard_link_count(p)==1,"unexpected module file type or link");
        auto rel=p.lexically_relative(tree).string();
        require(index.contains(rel) || rel==".eaidk-ota-installed" ||
                (rel.starts_with("modules.") && rel.size()>8 &&
                 rel.find_first_not_of("abcdefghijklmnopqrstuvwxyz.",8)==string::npos),"unmanaged module file");
    }
}
string without(const string &original,const string &label,storage::Menu expected) {
    string result;
    bool skip=false;
    for (size_t pos=0;pos<original.size();) {
        auto end=original.find('\n',pos);
        auto line=original.substr(pos,end==string::npos?end:end-pos+1);
        pos+=line.size();
        std::istringstream words(line);
        string key,value;
        words>>key>>value;
        for (auto &c:key) c=static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (key=="LABEL") skip=value==label;
        if (skip && (key=="LABEL" || key=="LINUX" || key=="INITRD" || key=="FDT" || key=="APPEND")) continue;
        result+=line;
    }
    auto after=storage::parse_menu(result);
    require(std::erase_if(expected.entries,[&](auto &e){return e.first==label;})==1 &&
            after.selected==expected.selected && after.entries==expected.entries,"unexpected menu change");
    return result;
}
}

Fd retirement_gate(const Settings &opts,const Path &dir,const Path &boot,const Path &modules,const json &state) {
    require(arm_platform(opts,dir,boot,modules),"not local OTA storage");
    auto epoch=current_epoch().boot;
    auto committed=state.at("commit_boot_id").get<string>();
    auto id=state.at("release").get<string>();
    auto menu=storage::parse_menu(read_file(storage::checked(boot,"extlinux/extlinux.conf"),65536));
    require(state.at("state")=="COMMITTED" && !epoch.empty() && !committed.empty() && committed!=epoch &&
            storage::kernel_id(id) && live_checks().kernel==id && menu.selected=="rockchip-kernel-"+id &&
            state.at("promoted_default")==menu.selected,"normal post-commit boot required");
    string append;
    for (auto &[label,fields]:menu.entries) if (label==menu.selected) append=fields.at("APPEND");
    require(stable_uuid(running_cmdline())==stable_uuid(append),"running root UUID mismatch");
    auto disk=install_disk(boot,modules,append);
    auto snapshot=inspect_pair(disk.get());
    for (auto &record:snapshot.pair.records) require(!record.upgrade && !record.count,"RAW not normalized");
    // After promotion the old trial's stable_default must never authorize retirement.
    const json binding={{"release",id},{"bundle_sha256",state.at("bundle_sha256")}};
    require(!interrupted() && idle_platform(boot) && current_epoch().boot==epoch &&
            authorized(opts,binding,menu.selected),"retirement not authorized or feeder not idle");
    return disk;
}

Retirement retirement_plan(const json &graph,const string &id,const string &original,const Path &modules) {
    auto label="rockchip-kernel-"+id;
    const auto &roles=graph.at("protected");
    require(storage::kernel_id(id) && roles.at(id)==json::array({"extlinux.conf:"+label}),"protected kernel");
    auto menu=storage::parse_menu(original);
    auto stable=graph.at("stable").get<string>();
    auto has=[&](const string &r,const char *role) {
        auto &why=roles.at(r);
        return std::find(why.begin(),why.end(),role)!=why.end();
    };
    require(graph.at("state")=="COMMITTED" && graph.at("running")==stable &&
            menu.selected=="rockchip-kernel-"+stable && has(stable,"STABLE") && has(stable,"STATE:release") &&
            has(stable,"CANDIDATE"),"committed kernel mismatch");
    std::vector<string> order,refs;
    std::set<string> retained,rescue;
    for (auto &entry:graph.at("entries")) {
        auto r=entry.at("release").get<string>();
        auto paths=entry.at("refs").get<std::vector<string>>();
        if (entry.at("menu")=="extlinux.conf") {
            if (paths.at(0).starts_with("/rescue/")) rescue.insert(r);
            if (entry.at("label")=="rockchip-kernel-"+r) order.push_back(r);
        }
        if (r==id) refs=paths;
        else retained.insert(paths.begin(),paths.end());
    }
    require(order.size()>=3 && order.back()==stable && has(order[order.size()-2],"PREVIOUS") &&
            std::find(order.begin(),order.end()-2,id)!=order.end()-2 && !rescue.empty() &&
            !rescue.contains(stable) && !rescue.contains(order[order.size()-2]),"unsafe rotation order or rescue");
    auto sep=id.find("-eaidk310-");
    auto version=id.substr(0,sep),variant=id.substr(sep+string("-eaidk310-").size());
    auto &dtb=refs.at(2);
    bool owned=retained.contains(dtb);
    for (auto &suffix:{id,version,version+"-"+variant}) owned|=dtb=="/dtb/rockchip/rk3328-eaidk-310-"+suffix+".dtb";
    require(owned,"unknown DTB ownership");
    managed(modules,id);
    Retirement plan{without(original,label,menu),{}};
    for (auto &ref:refs) if (!retained.contains(ref)) plan.unlink.insert(ref);
    return plan;
}
}
