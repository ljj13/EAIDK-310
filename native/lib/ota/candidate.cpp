#include "ota_bundle.hpp"
#include "boot_files.hpp"
#include <fcntl.h>
#include <sstream>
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

static Candidate render_menu(const Path &boot,const json &plan,const string &id,const string &digest,
                             const string &running_uuid,bool hang) {
    const auto &entry=plan.at("extlinux_entry");
    auto stable=plan.at("current_default").get<string>();
    auto append=entry.at("APPEND").get<string>();
    auto dtb=entry.at("FDT").get<string>();
    auto label="rockchip-kernel-"+id+"-test";
    auto image="/Image-"+id,initrd="/uInitrd-"+id;
    check(storage::kernel_id(id) && digest.size()==64 && digest.find_first_not_of("0123456789abcdef")==digest.npos &&
          entry.at("LINUX")==image && entry.at("INITRD")==initrd && entry.at("label")=="rockchip-kernel-"+id &&
          !stable.empty() && stable!=label && stable_uuid(append)==running_uuid &&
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

Candidate candidate(const Path &boot,const json &plan,const string &id,const string &digest,
                    const string &running_uuid,bool hang) {
    check(plan.at("current_default")!="rockchip-kernel-"+id);
    return render_menu(boot,plan,id,digest,running_uuid,hang);
}

json known_good_menu(const Path &boot,const json &plan,const string &id,const string &digest,
                     const string &running_uuid,const string &original) {
    const auto path=storage::checked(boot,"extlinux/extlinux.conf");
    check(read_file(path,65536)==original);
    const auto menu=storage::parse_menu(original);
    check(menu.selected=="rockchip-kernel-"+id && plan.at("current_default")==menu.selected);
    auto expected=plan.at("extlinux_entry");
    expected.erase("label");
    expected.erase("note"); // informational, not a sysboot directive
    bool found=false;
    for (const auto &[label,fields]:menu.entries) {
        check(label!=menu.selected+"-test");
        if (label!=menu.selected) continue;
        check(!found && fields.size()==4 && json(fields)==expected);
        found=true;
    }
    check(found);
    const auto trial=render_menu(boot,plan,id,digest,running_uuid,false);
    trial.verify();
    check(read_file(path,65536)==original && !interrupted());
    return trial.identity;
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
static Candidate checked_install(const Path &dir,const Path &boot,const Path &modules,const json &state,
                                 const string &running_uuid,const string *prior_menu) {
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
    const auto plan=install_plan(boot,modules,root,id,payload,prior_menu);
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
Candidate verify_installed(const Path &dir,const Path &boot,const Path &modules,const json &state,
                           const string &running_uuid) {
    return checked_install(dir,boot,modules,state,running_uuid,nullptr);
}

// Reconstruct the exact candidate from the pre-promotion menu without ever
// restoring it to disk. The live menu must still be one of two exact images.
CommitFiles commit_files(const Path &dir,const Path &boot,const Path &modules,const json &state,
                         const string &running_uuid,const string &before) {
    check(state.at("state")=="HEALTHY" || state.at("state")=="COMMITTING");
    auto staged=state;
    staged["state"]="STAGED";
    auto trial=checked_install(dir,boot,modules,staged,running_uuid,&before);
    check(trial.identity==state.at("arm_candidate"));
    auto menu=promotion(trial,before);
    auto actual=read_file(menu.path,65536);
    check(actual==before || (state.at("state")=="COMMITTING" && actual==menu.after));
    auto graph=storage::inventory(boot,modules);
    auto old=storage::parse_menu(before);
    string last;
    for (const auto &[name,fields]:old.entries) {
        auto image=fields.at("LINUX");
        if (image.starts_with("/Image-") && name=="rockchip-kernel-"+image.substr(7)) last=name;
    }
    check(last==old.selected && read_file(menu.path,65536)==actual && !interrupted());
    trial.verify();
    // The candidate menu references all three promoted files even before
    // DEFAULT flips, so these maps must be invariant across the rename.
    auto evidence=json::array({graph.at("boot_sha256"),graph.at("module_counts")}).dump();
    Sha256 hash;
    hash.update(evidence.data(),evidence.size());
    return {std::move(trial),std::move(menu),hash.finish()};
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

Promotion promotion(const Candidate &trial,const string &original) {
    trial.verify();
    const auto &identity=trial.identity;
    auto id=identity.at("release").get<string>();
    auto label="rockchip-kernel-"+id;
    const auto &parsed=identity.at("parsed");
    auto menu=storage::parse_menu(original);
    check(storage::kernel_id(id) && identity.at("stable_default")==menu.selected &&
          parsed.at("label")==label+"-test" && parsed.at("linux")=="/Image-"+id &&
          parsed.at("initrd")=="/uInitrd-"+id);
    string base;
    for (const auto &[name,fields]:menu.entries) {
        check(name!=label && name!=label+"-test" && fields.size()==4);
        if (name==menu.selected) base=fields.at("APPEND");
    }
    stable_uuid(base);
    check(parsed.at("append")==base+" "+identity.at("marker").get<string>());
    auto dtb=parsed.at("fdt").get<string>();
    auto boot=trial.path.parent_path().parent_path();
    for (const string &path:{"/Image-"+id,"/uInitrd-"+id,dtb}) {
        auto file=storage::checked(boot,path.substr(1));
        check(std::filesystem::is_regular_file(file) && std::filesystem::file_size(file)>0);
    }
    // Preserve existing labels, ordering, comments and directives verbatim.
    // Do not guess the FDT from a glob: variants may share a version prefix.
    string text=original;
    size_t offset=0;
    std::istringstream lines(original);
    bool changed=false;
    for (string line;std::getline(lines,line);offset+=line.size()+1) {
        auto pos=line.find_first_not_of(" \t\r");
        if (pos==line.npos) continue;
        auto key=line.substr(pos,line.find_first_of(" \t",pos)-pos);
        for (char &c:key) if (c>='a' && c<='z') c=static_cast<char>(c-32);
        if (key!="DEFAULT") continue;
        auto value=line.find_first_not_of(" \t",pos+key.size());
        check(line.substr(value,menu.selected.size())==menu.selected);
        text.replace(offset+value,menu.selected.size(),label);
        changed=true;
        break;
    }
    check(changed);
    text.erase(text.find_last_not_of('\n')+1);
    text+="\n\n\nlabel "+label+"\n    LINUX /Image-"+id+"\n    FDT "+dtb+
          "\n    INITRD /uInitrd-"+id+"\n    APPEND "+base+"\n";
    auto result=storage::parse_menu(text);
    menu.entries.emplace_back(label,Settings{{"LINUX","/Image-"+id},{"FDT",dtb},{"INITRD","/uInitrd-"+id},{"APPEND",base}});
    check(result.selected==label && result.entries==menu.entries);
    return {storage::checked(boot,"extlinux/extlinux.conf"),original,text,label};
}

void Promotion::publish() const {
    struct stat st{};
    check(!interrupted() && !lstat(path.c_str(),&st) && S_ISREG(st.st_mode) &&
          st.st_uid==geteuid() && st.st_nlink==1 && !(st.st_mode&0022));
    auto current=read_file(path,65536);
    if (current==before) replace_file(path,after);
    else if (current==after) {
        // A retry after rename may still owe the parent directory sync.
        Fd parent(open(path.parent_path().c_str(),O_DIRECTORY|O_NOFOLLOW|O_RDONLY|O_CLOEXEC));
        check(!fsync(parent.get()));
    } else throw Conflict("stable menu diverged from promotion intent");
    auto actual=read_file(path,65536);
    check(actual==after && storage::parse_menu(actual).selected==label && !interrupted());
}
}
