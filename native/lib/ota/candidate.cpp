#include "ota_bundle.hpp"
#include "boot_files.hpp"
#include <sys/stat.h>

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
