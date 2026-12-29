#include "ota_bundle.hpp"
#include "boot_files.hpp"
#include <sys/stat.h>
#include <unistd.h>

namespace eaidk::update {
using std::string;
namespace {
void check(bool pass) {
    if (!pass) throw std::runtime_error("invalid candidate boot contract");
}
}

// Do not trust the build host's APPEND, or even an obsolete stable menu.
string mounted_uuid(const string &append) {
    auto uuid=stable_uuid(append);
    struct stat root{},device{};
    check(!stat("/",&root) && !stat(("/dev/disk/by-uuid/"+uuid).c_str(),&device) &&
          S_ISBLK(device.st_mode) && device.st_rdev==root.st_dev);
    return uuid;
}

Candidate candidate(const Path &boot,const json &plan,const string &id,const string &digest,
                    const string &running_uuid,bool hang) {
    const auto &entry=plan.at("extlinux_entry");
    auto stable=plan.at("current_default").get<string>();
    auto append=entry.at("APPEND").get<string>();
    auto dtb=entry.at("FDT").get<string>();
    auto label="rockchip-kernel-"+id+"-test";
    auto image="/Image-"+id,initrd="/uInitrd-"+id;
    check(storage::kernel_id(id) && digest.size()==64 && digest.find_first_not_of("0123456789abcdef")==digest.npos &&
          entry.at("LINUX")==image && entry.at("INITRD")==initrd && entry.at("label")=="rockchip-kernel-"+id &&
          !stable.empty() && stable!=label && stable!="rockchip-kernel-"+id && stable_uuid(append)==running_uuid &&
          dtb.starts_with("/dtb/rockchip/") && dtb.ends_with(".dtb") && Path(dtb).parent_path()=="/dtb/rockchip");
    storage::checked(boot,dtb.substr(1));
    auto marker="eaidk_ota_trial="+id+"@"+digest.substr(0,12);
    if (hang) append+=" eaidk_ota_hang_test=1";
    append+=" "+marker;
    check(append.size()<2048 && append.find_first_of("\r\n")==append.npos);
    auto text="default "+label+"\ntimeout 5\nmenu title EAIDK-310 candidate trial ("+id+")\n\nlabel "+label+
        "\n    LINUX  "+image+"\n    FDT    "+dtb+"\n    INITRD "+initrd+"\n    APPEND "+append+"\n";
    auto path=storage::checked(boot,"extlinux/extlinux-candidate.conf");
    Sha256 hash;
    hash.update(text.data(),text.size());
    json parsed={{"label",label},{"linux",image},{"initrd",initrd},{"fdt",dtb},{"append",append},{"marker",marker}};
    return {path,text,{{"release",id},{"bundle_sha256",digest},{"backend","RAW_REDUNDANT"},{"marker",marker},
        {"conf",path.string()},{"conf_sha256",hash.finish()},{"stable_default",stable},{"parsed",parsed}}};
}

void Candidate::verify() const {
    auto data=read_file(path,65536);
    check(data==text);
    auto menu=storage::parse_menu(data);
    auto &parsed=identity.at("parsed");
    check(menu.entries.size()==1 && parsed.at("label")==menu.selected);
    auto &fields=menu.entries.front().second;
    check(parsed.at("linux")==fields.at("LINUX") && parsed.at("initrd")==fields.at("INITRD") &&
          parsed.at("fdt")==fields.at("FDT") && parsed.at("append")==fields.at("APPEND"));
}
Candidate verify_installed(const Path &dir,const Path &boot,const Path &modules,const json &state,
                           const string &running_uuid) {
    const auto id=state.at("release").get<string>();
    const auto digest=state.at("bundle_sha256").get<string>();
    const auto &record=state.at("installed");
    const auto &identity=state.at("candidate_identity");
    check(record.is_object() && record.size()==5 && identity.is_object());
    const auto payload=staged_payload(dir,state,id);
    const auto root=dir/"staging"/id;
    const auto menu=storage::checked(boot,"extlinux/extlinux.conf");
    auto trusted_menu=[](const Path &path) {
        struct stat st{};
        check(!lstat(path.c_str(),&st) && S_ISREG(st.st_mode) && st.st_uid==geteuid() &&
              !(st.st_mode&0022) && st.st_nlink==1);
    };
    trusted_menu(menu);
    const auto original=read_file(menu,65536);
    const auto plan=install_plan(boot,modules,root,id,payload);
    auto conf=candidate(boot,plan,id,digest,running_uuid,false);
    if (identity!=conf.identity) conf=candidate(boot,plan,id,digest,running_uuid,true);
    check(identity==conf.identity && record.at(conf.path.string())==conf.identity.at("conf_sha256"));
    trusted_menu(conf.path);
    conf.verify();
    // Installation output may annotate already-present files. Compare only
    // these two exact forms, never accept a digest prefix or arbitrary suffix.
    (void)install_boot(boot,root,payload,true);
    for (const auto &name:{payload.image,payload.initrd,payload.dtb}) {
        const auto &hash=payload.hashes.at(name);
        const auto &saved=record.at((boot/name.substr(5)).string());
        check(saved==hash || saved==hash+" (unchanged)");
    }
    check(record.at((modules/id).string())==install_modules(modules,root,payload,id,digest,true));
    trusted_menu(menu);
    trusted_menu(conf.path);
    check(!interrupted() && read_file(menu,65536)==original);
    conf.verify();
    return conf;
}
void Candidate::publish() const {
    auto menu=storage::parse_menu(read_file(path.parent_path()/"extlinux.conf",65536));
    check(identity.at("stable_default")==menu.selected && !interrupted());
    for (const auto &[name,fields]:menu.entries) if (name==menu.selected) {
        auto base=fields.at("APPEND");
        stable_uuid(base);
        auto marker=identity.at("marker").get<string>();
        const auto &args=identity.at("parsed").at("append");
        check(args==base+" "+marker || args==base+" eaidk_ota_hang_test=1 "+marker);
    }
    replace_file(path,text);
    verify();
}
}
