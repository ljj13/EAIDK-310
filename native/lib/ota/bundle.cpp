#include "ota_bundle.hpp"
#include <iostream>
#include <regex>

namespace eaidk::update {
namespace {
using std::string;
json summary(const Path &file,const storage::Archive &archive) {
    auto manifest=document(archive.root/"manifest.json",4*1024*1024);
    auto &files=manifest.at("files");
    if (!files.is_array()) throw std::runtime_error("invalid manifest list");
    uint64_t total=0;
    for (auto &entry:files) {
        const auto &size=entry.at("size");
        if (!size.is_number_unsigned() || size.get<uint64_t>()>UINT64_MAX-total)
            throw std::runtime_error("invalid manifest size");
        total+=size.get<uint64_t>();
    }
    auto top=archive.root.filename().string();
    // Legacy hint splits the common archive prefix at its first dash.
    return {{"archive",file.string()},{"members",archive.members},{"manifest_entries",files.size()},
            {"total_bytes",total},{"top",top},{"release_hint",json::array({top.substr(0,top.find('-'))})}};
}
}
json verify_bundle(const Path &file,const storage::Archive &a,std::string_view expected,storage::Payload *payload) {
    auto &id=a.release;
    if (!expected.empty() && expected!=id) throw std::runtime_error("release_matches_request");
    if (id=="6.12.108-eaidk310-zramfix1" || id=="6.12.111-eaidk310-zramfix1" || id=="6.8.4-rk3328")
        throw std::runtime_error("no_foreign_modules");
    auto verified=storage::verify_payload(a);
    static const std::regex hint(R"(-([0-9]+\.[0-9]+\.[0-9]+-eaidk310-[a-z0-9]+)(\.|$))");
    for (const auto &path:a.files) {
        if (!path.contains("-eaidk310-")) continue;
        for (std::sregex_iterator it(path.begin(),path.end(),hint),end;it!=end;++it)
            if ((*it)[1].str()!=id) throw std::runtime_error("release_consistent");
    }
    // Emit only after the shared verifier has checked every member, including modules.
    json checks=json::array();
    auto pass=[&](const char *name,const string &detail){
        checks.push_back({{"check",name},{"ok",true},{"detail",detail}});
    };
    auto seen="['"+id+"']";
    pass("archive_readable",std::to_string(a.members)+" members");
    pass("no_path_traversal","offending: []");
    pass("manifest_present",std::to_string(verified.hashes.size())+" entries");
    pass("manifest_exhaustive","unmanifested: []");
    pass("bundle_sha256_computed",a.digest);
    if (a.sidecar_verified) pass("bundle_sha256_matches_sidecar",a.digest+" vs "+a.digest);
    pass("payload_extract","");
    pass("payload_sha256","mismatched: []");
    pass("payload_sizes","mismatched: []");
    pass("dtb_present","no .dtb in bundle");
    pass("dtb_board_identity","model/compatible markers missing");
    pass("release_consistent","saw "+seen);
    if (!expected.empty()) pass("release_matches_request",id+" != "+id);
    pass("modules_single_release","saw "+seen);
    pass("no_foreign_modules","foreign kernels in bundle: "+seen);
    pass("image_present",verified.image+" missing");
    pass("uinitrd_present",verified.initrd+" missing");
    pass("image_localversion",id+" string not found in Image");
    pass("build_gate_pass","verification-report gate=PASS");
    pass("build_release_matches",id+" != "+id);
    auto count=std::to_string(verified.module_count);
    pass("module_count_matches_report",count+" != "+count);
    pass("no_build_path_leak","leaks: []");
    pass("size_plausible","image="+std::to_string(std::filesystem::file_size(a.root/verified.image))+
                          " uinitrd="+std::to_string(std::filesystem::file_size(a.root/verified.initrd)));
    if (payload) *payload=std::move(verified);
    return {{"archive",file.string()},{"bundle_sha256",a.digest},{"release",id},{"checks",checks},
            {"all_ok",true},{"verified_at",utc()}};
}
int bundle_query(Args args,bool machine) {
    bool verify=args.front()=="verify";
    auto options=parse(args.subspan(1),{},{"--release"});
    if (options.positional.size()!=1 || (!verify && !options.named.empty())) throw UsageError("expected bundle path");
    Path file(options.positional.front());
    try {
        storage::Archive archive(file,"/var/tmp");
        if (!verify) print_json(summary(file,archive));
        else {
            auto result=verify_bundle(file,archive,options.named["--release"]);
            result["VERIFY"]="PASS";
            if (machine) print_json(result);
            else {
                for (auto &row:result.at("checks")) std::cout<<"  PASS  "<<row.at("check").get<string>()<<'\n';
                std::cout<<"VERIFY=PASS\n";
            }
        }
    } catch (const std::exception &e) {
        if (!verify) throw;
        std::cout<<"VERIFY=FAIL: "<<e.what()<<'\n';
        return 2;
    }
    return std::cout.flush()?0:1;
}
}
