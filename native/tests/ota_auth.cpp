#include "ota_auth.hpp"
#include <sys/stat.h>

namespace eaidk::update {
static Epoch sample{"fixture-only",1700000000,120};
Epoch current_epoch() { return sample; }
std::string physical_console() { return "/dev/ttyS2"; }
}
int main() {
    using namespace eaidk;
    using namespace eaidk::update;
    namespace fs=std::filesystem;
    auto check=[](bool ok){ if (!ok) throw std::runtime_error("authorization assertion"); };
    char temp[]="/tmp/eaidk-auth-XXXXXX";
    check(mkdtemp(temp)!=nullptr);
    Path root=temp,run=root/"run",flag=root/"allow-boot-mutation",file=run/"local-authorization";
    Settings opts{{"--run-dir",run.string()},{"--config-dir",root.string()}};
    std::string id="6.18.71-eaidk310-wifi3",digest(64,'a'),stable="rockchip-kernel-6.18.55-eaidk310-wifi3";
    std::string_view args[]{"--candidate",id,"--bundle-sha256",digest,"--stable",stable};
    json state={{"release",id},{"bundle_sha256",digest},{"candidate_identity",{{"stable_default",stable}}}};
    auto valid=[&]{return authorized(opts,state,stable);};
    check(!authorize_local(opts,args) && !valid());
    replace_file(flag,"");
    check(valid() && !authorized(opts,state,"other"));
    auto promoted="rockchip-kernel-"+id;
    check(!authorized(opts,state,promoted) && authorized(opts,state,promoted,true));
    auto start=sample;
    sample.wall+=899; sample.uptime+=899; check(valid());
    ++sample.wall; check(!valid());
    sample=start; sample.uptime+=900; check(!valid());
    sample=start; --sample.wall; check(!valid());
    sample=start; sample.boot="different"; check(!valid());
    sample=start;
    auto original=document(file);
    for (auto key:{"backend","candidate","bundle_sha256","stable"}) {
        auto bad=original;
        bad["binding"][key]="wrong";
        replace_file(file,bad.dump()); check(!valid());
    }
    for (auto key:{"issued_epoch","issued_boottime","boot_id","ttl_seconds","expires","issued","tty","binding"}) {
        auto bad=original;
        bad.erase(key); replace_file(file,bad.dump()); check(!valid());
    }
    replace_file(file,original.dump()); check(valid());
    check(!chmod(file.c_str(),0644) && !valid());
    check(!chmod(file.c_str(),0600) && valid());
    fs::create_hard_link(file,root/"link"); check(!valid()); fs::remove(root/"link");
    { auto held=lock(run/".auth.lock"); check(!valid() && authorize_local(opts,args)==3); }
    check(valid() && authorize_local(opts,{})==0 && !valid());
    auto same=state;
    same["candidate_identity"]["stable_default"]=promoted;
    auto bound=[&]{return authorized(opts,same,promoted);}; // never use the promotion exception
    check(!bound() && !authorize_local(opts,args) && !bound());
    args[5]=promoted;
    check(!authorize_local(opts,args) && bound() && !authorized(opts,state,promoted));
    sample.boot="new-boot";
    check(!bound() && !authorize_local(opts,args) && bound());
    sample.uptime+=900;
    check(!bound());
    fs::remove(file); fs::create_symlink(flag,file);
    check(!valid() && authorize_local(opts,args)==3 && read_file(flag).empty());
    fs::remove_all(root);
}
