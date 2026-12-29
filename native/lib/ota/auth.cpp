#include "ota_auth.hpp"
#include "boot_files.hpp"
#include <ctime>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

namespace eaidk::update {
namespace {
using std::string;
constexpr int64_t ttl=900;
void check(bool pass) {
    if (!pass) throw std::runtime_error("invalid local authorization");
}
string iso(int64_t t) {
    std::tm tm{};
    char buf[40];
    check(gmtime_r(&t,&tm) && std::strftime(buf,sizeof buf,"%Y-%m-%dT%H:%M:%S+00:00",&tm));
    return buf;
}
json binding(const string &id,const string &hash,const string &stable) {
    check(storage::kernel_id(id) && hash.size()==64 && hash.find_first_not_of("0123456789abcdef")==hash.npos &&
          !stable.empty() && stable.size()<=255 && stable.find_first_not_of(
          "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._+-")==stable.npos);
    return {{"candidate",id},{"bundle_sha256",hash},{"stable",stable},{"backend","RAW_REDUNDANT"}};
}
Path directory(const Settings &opts,bool run,bool create=false) {
    auto key=run?"--run-dir":"--config-dir";
    Path dir=opts.contains(key)?opts.at(key):(run?"/run/eaidk-ota":"/etc/eaidk-ota");
    check(dir.is_absolute() && dir!="/" && dir==dir.lexically_normal());
    Path p;
    for (auto &part:dir) {
        p/=part;
        if (create && p==dir && mkdir(p.c_str(),0700)) check(errno==EEXIST);
        struct stat st{};
        check(!lstat(p.c_str(),&st) && S_ISDIR(st.st_mode) &&
              (st.st_uid==geteuid() || (!st.st_uid && p!=dir)) &&
              (!(st.st_mode&0022) || (p!=dir && !st.st_uid && (st.st_mode&S_ISVTX))));
    }
    return dir;
}
void regular(const Path &p,bool secret) {
    struct stat st{};
    check(!lstat(p.c_str(),&st) && S_ISREG(st.st_mode) && st.st_uid==geteuid() && st.st_nlink==1 &&
          (secret?(st.st_mode&07777)==0600:!(st.st_mode&0022)));
}
}

int authorize_local(const Settings &opts,Args args) {
    auto fields=parse(args,{}, {"--candidate","--bundle-sha256","--stable"});
    if (!fields.positional.empty()) throw UsageError("unexpected authorization argument");
    auto &v=fields.named;
    if (!v.empty() && (v.size()!=3 || v.at("--candidate").empty() || v.at("--bundle-sha256").empty() ||
        v.at("--stable").empty())) { log_error("partial authorization binding"); return 1; }
    try {
        auto tty=physical_console();
        check(tty=="/dev/ttyS2" || tty=="/dev/tty1");
        auto now=current_epoch();
        json token={{"issued",iso(now.wall)},{"expires",iso(now.wall+ttl)},{"ttl_seconds",ttl},{"tty",tty},
                    {"boot_id",now.boot},{"issued_epoch",now.wall},{"issued_boottime",now.uptime}};
        if (!v.empty()) token["binding"]=binding(v.at("--candidate"),v.at("--bundle-sha256"),v.at("--stable"));
        auto dir=directory(opts,true,true);
        auto guard=lock(dir/".auth.lock");
        auto path=dir/"local-authorization";
        replace_file(path,token.dump(2)+"\n");
        regular(path,true);
        check(document(path,4096)==token);
        std::cout<<"local authorization granted until "<<token.at("expires").get<string>()<<'\n';
        if (!v.empty()) std::cout<<"binding: "<<token.at("binding").dump()<<'\n';
        return std::cout.flush()?0:1;
    } catch (const std::exception &) { log_error("authorization refused: require trusted physical ttyS2/tty1 and local storage"); return 3; }
}

bool authorized(const Settings &opts,const json &state,const string &stable,bool committing) {
    try {
        auto now=current_epoch();
        regular(directory(opts,false)/"allow-boot-mutation",false);
        auto dir=directory(opts,true);
        auto guard=lock(dir/".auth.lock");
        auto path=dir/"local-authorization";
        regular(path,true);
        auto token=document(path,4096);
        auto number=[&](const char *key) {
            const auto &n=token.at(key);
            check(n.is_number_integer() && n>=0 && n<INT64_MAX-ttl);
            return n.get<int64_t>();
        };
        auto wall=number("issued_epoch"),up=number("issued_boottime");
        check(number("ttl_seconds")==ttl && token.at("boot_id")==now.boot && now.wall>=wall && now.wall-wall<ttl &&
              now.uptime>=up && now.uptime-up<ttl && token.at("issued")==iso(wall) && token.at("expires")==iso(wall+ttl) &&
              (token.at("tty")=="/dev/ttyS2" || token.at("tty")=="/dev/tty1"));
        auto id=state.at("release").get<string>(),hash=state.at("bundle_sha256").get<string>();
        bool promoted=committing && stable=="rockchip-kernel-"+id;
        if (state.contains("candidate_identity") && !state.at("candidate_identity").is_null()) {
            auto old=state.at("candidate_identity").at("stable_default").get<string>();
            check(old==stable || promoted);
            if (promoted && (!state.contains("health_boot_id") || state.at("health_boot_id")==now.boot) &&
                token.at("binding")==binding(id,hash,old)) return true;
        }
        return token.at("binding")==binding(id,hash,stable);
    } catch (const std::exception &) { return false; }
}
}
