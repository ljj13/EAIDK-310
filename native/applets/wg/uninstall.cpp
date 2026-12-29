#include "guard.hpp"
#include <ostream>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

namespace eaidk::gateway {
namespace {
using namespace std::chrono_literals;
// Only root-controlled parents. Final symlinks are unlinked, never followed.
void trusted(const Path &dir) {
    struct stat st{};
    if (lstat(dir.c_str(),&st)==0) {
        if (!S_ISDIR(st.st_mode) || st.st_uid || (st.st_mode&0022))
            throw std::runtime_error("unsafe WG uninstall directory");
    } else if (errno!=ENOENT) throw std::system_error(errno,std::generic_category(),"lstat");
}
bool stop(const Monitor &m,const std::string &unit) {
    auto state=m.exec({"/usr/bin/systemctl","show","-p","LoadState","--value",unit},5s);
    if (!state.ok()) return false;
    if (state.out=="not-found\n") return true;
    if (state.out!="loaded\n") return false;
    return m.exec({"/usr/bin/systemctl","disable","--now",unit},30s).ok();
}
bool pinned(const Path &path) {
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(path))) return false;
    utsname host{};
    if (uname(&host)) return false;
    auto digest=sha256(path,128*1024*1024);
    std::string_view arch=host.machine;
    return (arch=="aarch64" && digest=="6f319279a5da12cf3158872e5ef408d1bfe3236e3a3cb3cd8467c95fbd8179d0") ||
           (arch=="x86_64" && digest=="c2f6198fde46a064e7b1a703fbe4be3cc774bd29bbc738782eb5855492d18717");
}
void erase_file(const Path &path) {
    if (unlink(path.c_str()) && errno!=ENOENT) throw std::system_error(errno,std::generic_category(),"unlink WG file");
}
}

int uninstall(const Monitor &m,Args args,const Path &root,std::ostream &out) {
    require_root();
    if (args.size()!=1 || args.front()!="--yes") {
        log_error("uninstall removes credentials and units; pass --yes");
        return 1;
    }
    auto iface=m.iface();
    const bool board=m.cert.board;
    trusted(root); trusted(root/"run");
    auto quick="wg-quick@"+iface+".service";
    Command units=board?Command{"wg-eaidk-policy.timer","wg-eaidk-policy.service","wg-eaidk-policy-oneshot.service"}:
        Command{"wg-eaidk-ssh-proxy.socket","wg-eaidk-ssh-proxy.service","wg-eaidk-firewall.service"};
    units.push_back("wg-eaidk-wstunnel.service");
    Command files={"etc/wireguard/"+iface+".conf","etc/wireguard/wg-eaidk.key"};
    for (const auto &unit:units) files.push_back("etc/systemd/system/"+unit);
    auto wants="etc/systemd/system/"+quick+".wants";
    if (board) files.insert(files.end(),{wants+"/wg-eaidk-policy-oneshot.service",
        "usr/local/lib/eaidk-wg/nft-wg-policy.nft","usr/local/lib/eaidk-wg/wg-eaidk-policy.sh",
        "usr/local/sbin/wg-eaidk-policy.sh"});
    else files.insert(files.end(),{"usr/local/sbin/wg-eaidk-firewall.sh","etc/sysctl.d/99-wg-eaidk.conf",
        "var/lib/eaidk-wg/ip_forward_before"});
    Command last={"etc/eaidk-wg/board.env","etc/eaidk-wg/server.env","etc/eaidk-wg/role","usr/local/sbin/eaidk-wg"};
    auto check=[&](const Path &rel){
        auto dir=root;
        for (const auto &part:rel.parent_path()) trusted(dir/=part);
        auto type=std::filesystem::symlink_status(root/rel).type();
        using enum std::filesystem::file_type;
        return type==not_found || type==regular || type==symlink;
    };
    for (const auto &path:files) if (!check(path)) return 1;
    for (const auto &path:last) if (!check(path)) return 1;
    bool reset=false;
    if (!board) {
        auto before=root/"var/lib/eaidk-wg/ip_forward_before";
        if (std::filesystem::exists(std::filesystem::symlink_status(before))) {
            auto text=read_file(before,4);
            if (text.ends_with('\n')) text.pop_back();
            if (text!="0" && text!="1") return 1;
            reset=text=="0";
        }
        if (check("usr/local/bin/wstunnel") && pinned(root/"usr/local/bin/wstunnel")) files.push_back("usr/local/bin/wstunnel");
    }
    for (const auto &unit:units) if (!stop(m,unit)) return 1;
    if (!stop(m,quick)) return 1;
    auto dir=root/"run/eaidk-wg";
    if (board) {
        if (policy(m,"remove",dir,root/"usr/local/lib/eaidk-wg/nft-wg-policy.nft")) return 1;
    } else {
        if (server(m,"remove",dir,out)) return 1;
        if (reset && !m.exec({"/usr/sbin/sysctl","-q","-w","net.ipv4.ip_forward=0"},5s).ok()) return 1;
    }
    for (const auto &path:files) erase_file(root/path);
    if (board) rmdir((root/wants).c_str());
    rmdir((root/(board?"usr/local/lib/eaidk-wg":"var/lib/eaidk-wg")).c_str());
    if (!m.exec({"/usr/bin/systemctl","daemon-reload"},30s).ok()) return 1;
    for (const auto &path:last) erase_file(root/path);
    out<<"P11 removed; main routing and unrelated software were not changed. Root-only backups remain in /var/backups/eaidk-wg.\n";
    return 0;
}
}
