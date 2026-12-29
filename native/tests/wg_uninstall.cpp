#include "guard.hpp"
#include <sstream>
#include <iostream>
using namespace eaidk;
using namespace eaidk::gateway;
namespace fs=std::filesystem;
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while(false)
static void exercise(bool board,bool reset) {
    char tmp[]="/tmp/wg-remove-XXXXXX";
    CHECK(mkdtemp(tmp));
    Path root(tmp);
    auto write=[&](const Path &name,std::string_view data="keep") {
        fs::create_directories((root/name).parent_path());
        replace_file(root/name,data);
    };
    fs::create_directory(root/"run");
    write("etc/eaidk-wg/role",board?"board":"server");
    auto config=board?"etc/eaidk-wg/board.env":"etc/eaidk-wg/server.env";
    write(config); write("etc/wireguard/wg-eaidk.conf"); write("etc/wireguard/wg-eaidk.key");
    auto unit=board?"etc/systemd/system/wg-eaidk-policy.timer":"etc/systemd/system/wg-eaidk-firewall.service";
    write(unit);
    write("usr/local/bin/eaidk"); write("usr/local/bin/wstunnel");
    write("var/lib/eaidk-wg/other"); write("usr/local/lib/eaidk-wg/other");
    write("etc/wireguard/another.conf"); write("etc/eaidk-wg/pki/keep");
    write("var/backups/eaidk-wg/backup");
    auto marker="var/lib/eaidk-wg/ip_forward_before";
    if (!board) write(marker,"bad");
    fs::create_directories(root/"usr/local/sbin");
    auto alias=root/"usr/local/sbin/eaidk-wg";
    fs::create_symlink("../bin/eaidk",alias);
    Certificate cert{"","","","",board};
    Settings env;
    int calls=0,restored=0;
    bool fail=true,reload=true;
    Command stopped;
    Monitor m{env,cert,[&](const Command &cmd,auto timeout) -> Result {
        ++calls;
        if (cmd.front()=="/usr/bin/systemctl") {
            if (cmd[1]=="show") return {0,Stop::exited,cmd.back().contains("proxy")?"not-found\n":"loaded\n",""};
            if (cmd[1]=="daemon-reload") return {reload?0:1,Stop::exited,"",""};
            CHECK(cmd[1]=="disable" && cmd[2]=="--now" && !cmd.back().contains("proxy"));
            stopped.push_back(cmd.back());
            return {fail?1:0,Stop::exited,"",""};
        }
        CHECK(cmd.front()=="/usr/sbin/ip" || cmd.front()=="/usr/sbin/nft" || cmd.front()=="/usr/sbin/sysctl");
        if (cmd.front()=="/usr/sbin/sysctl") {CHECK(!board && reset); ++restored;}
        return run(cmd,timeout);
    },{}};
    std::ostringstream out;
    std::string_view yes[]={"--yes"},extra[]={"--yes","x"};
    auto remove=[&]{return uninstall(m,yes,root,out);};
    CHECK(uninstall(m,{},root,out)==1 && uninstall(m,extra,root,out)==1 && !calls);
    if (!board) {CHECK(remove()==1 && !calls); write(marker,reset?"0\n":"1\n");}
    fs::rename(root/"etc/wireguard",root/"saved");
    fs::create_directory_symlink("../saved",root/"etc/wireguard");
    bool refused=false;
    try {remove();} catch (const std::runtime_error &) {refused=true;}
    CHECK(refused && !calls && fs::exists(root/"saved/wg-eaidk.key"));
    fs::remove(root/"etc/wireguard"); fs::rename(root/"saved",root/"etc/wireguard");
    CHECK(remove()==1 && fs::exists(root/unit) && fs::exists(root/config));
    CHECK(stopped.front()==(board?"wg-eaidk-policy.timer":"wg-eaidk-firewall.service"));
    fail=false; reload=false;
    auto table=board?"wg_eaidk_policy":"wg_eaidk";
    CHECK(run({"/usr/sbin/nft","add","table","inet",table}).ok());
    CHECK(remove()==1 && fs::exists(root/config) && fs::exists(alias) && out.str().empty());
    reload=true;
    CHECK(remove()==0 && out.str().starts_with("P11 removed") && stopped.back()=="wg-quick@wg-eaidk.service");
    CHECK(!run({"/usr/sbin/nft","list","table","inet",table}).ok());
    CHECK(restored==(reset?1:0));
    for (auto path:{unit,config,"etc/eaidk-wg/role","etc/wireguard/wg-eaidk.conf","etc/wireguard/wg-eaidk.key",marker})
        CHECK(!fs::exists(root/path));
    CHECK(!fs::is_symlink(alias));
    for (auto path:{"usr/local/bin/eaidk","usr/local/bin/wstunnel","etc/wireguard/another.conf","etc/eaidk-wg/pki/keep",
                    "var/backups/eaidk-wg/backup","var/lib/eaidk-wg/other","usr/local/lib/eaidk-wg/other"})
        CHECK(read_file(root/path)=="keep");
    fs::remove_all(root);
}
int main() {
    CHECK(!fs::equivalent("/proc/self/ns/net","/proc/1/ns/net"));
    CHECK(run({"/usr/sbin/nft","add","table","inet","unrelated"}).ok());
    exercise(true,false); exercise(false,false); exercise(false,true);
    CHECK(run({"/usr/sbin/nft","list","table","inet","unrelated"}).ok());
    std::cout<<"both roles: confirmation, confinement, disable failure, reload retry and preservation passed\n";
}
