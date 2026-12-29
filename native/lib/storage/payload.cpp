#include "bundle.hpp"
#include "boot_files.hpp"
#include <bit>
#include <cstring>
#include <nlohmann/json.hpp>
#include <zlib.h>

namespace eaidk::storage {
namespace {
using namespace std::string_view_literals;
using View=std::string_view;
using Json=nlohmann::json;
constexpr size_t mib=1024*1024;
void require(bool ok,const char *message) {
    if (!ok) throw std::runtime_error(message);
}
Json document(const Path &file) {
    std::vector<std::set<std::string>> keys;
    size_t events=0;
    using E=Json::parse_event_t;
    return Json::parse(read_file(file,4*mib),[&](int depth,E event,Json &v){
        require(depth<24 && ++events<=200000,"oversized bundle metadata");
        if (event==E::object_start) keys.emplace_back();
        if (event==E::object_end) keys.pop_back();
        if (event==E::key) require(keys.back().insert(v.get<std::string>()).second,"duplicate metadata key");
        return true;
    });
}
uint32_t be(View data,size_t pos) {
    require(pos<=data.size() && data.size()-pos>=4,"short big-endian field");
    uint32_t value;
    std::memcpy(&value,data.data()+pos,4);
    if constexpr (std::endian::native==std::endian::little) return std::byteswap(value);
    return value;
}
// Check the actual root property rather than accepting markers anywhere in the blob.
void board(View blob) {
    require(blob.size()>=56 && be(blob,0)==0xd00dfeed && be(blob,4)==blob.size() && be(blob,20)==17,"DTB header");
    size_t start=be(blob,8),strings=be(blob,12),length=be(blob,36),names=be(blob,32);
    require(start>=56 && start%4==0 && start+length<=strings && strings+names<=blob.size(),"DTB bounds");
    auto tree=blob.substr(start,length),pool=blob.substr(strings,names);
    require(be(tree,0)==1 && be(tree,4)==0,"DTB root node");
    bool found=false;
    size_t pos=8;
    while (be(tree,pos)==3) {
        size_t n=be(tree,pos+4),key=be(tree,pos+8);
        pos+=12;
        require(pos+n<=length && key<names,"DTB property bounds");
        if (pool.substr(key).starts_with("compatible\0"sv)) {
            require(!found && tree.substr(pos,n)=="openailab,eaidk-310\0rockchip,rk3328\0"sv,"wrong board");
            found=true;
        }
        pos+=(n+3)&~size_t{3};
    }
    require(found && be(tree,pos)==1 && length>=8 && be(tree,length-4)==9,"DTB root compatibility");
}
uint32_t checksum(View bytes) {
    return static_cast<uint32_t>(crc32_z(0,reinterpret_cast<const Bytef *>(bytes.data()),bytes.size()));
}
void ramdisk(View data,const std::string &suffix) {
    require(data.size()>5*mib && data.size()<64*mib && be(data,0)==0x27051956 &&
            be(data,12)==data.size()-64 && be(data,28)==0x05160300,"invalid ARM64 ramdisk");
    std::string header(data.substr(0,64));
    header.replace(4,4,4,'\0');
    require(checksum(header)==be(data,4) && checksum(data.substr(64))==be(data,24),"uInitrd CRC mismatch");
    auto name="initramfs-"+suffix;
    name.resize(32,'\0');
    require(data.substr(32,32)==name,"uInitrd release mismatch");
}
void module(View data,const std::string &release) {
    require(data.starts_with("\x7f" "ELF\x02\x01"sv) && data.substr(16,4)=="\x01\0\xb7\0"sv &&
            data.contains("vermagic="+release+" "),"module architecture or vermagic");
}
}
Payload verify_payload(const BundleTree &archive) {
    const auto &id=archive.release;
    auto sep=id.find("-eaidk310-");
    require(kernel_id(id) && sep!=id.npos,"kernel release");
    auto version=id.substr(0,sep),variant=id.substr(sep+10);
    require(!variant.empty() && variant.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789")==variant.npos,"kernel variant");
    auto suffix=version+"-"+variant;
    Payload result;
    result.image="boot/Image-"+id;
    result.initrd="boot/uInitrd-"+id;
    result.modules="root/lib/modules/"+id;
    result.dtb="boot/dtb/rockchip/rk3328-eaidk-310-"+(variant=="zramfix1"?version:suffix)+".dtb";
    const auto &root=archive.root;
    auto manifest=document(root/"manifest.json");
    const auto &meta=manifest.at("metadata"),&files=manifest.at("files");
    require(manifest.at("schema_version").is_number_unsigned() && manifest.at("schema_version")==1 &&
            meta.at("kernel_release")==id && meta.at("deployment_enabled")==true,"manifest identity or policy");
    require(files.is_array() && files.size()+1==archive.files.size(),"manifest coverage");
    for (const auto &entry:files) {
        require(!interrupted(),"bundle verification interrupted");
        auto path=entry.at("path").get<std::string>();
        require(archive.files.contains(path) && path!="manifest.json" && !result.hashes.contains(path),"manifest member mismatch");
        auto file=checked(root,path);
        const auto &size=entry.at("size");
        require(size.is_number_unsigned() && size==std::filesystem::file_size(file),"payload size");
        auto hash=sha256(file,96*mib);
        require(entry.at("sha256")==hash,"payload SHA256");
        result.hashes.emplace(path,hash);
        if (path.starts_with(result.modules+"/")) {
            if (path.ends_with(".ko")) {
                module(read_file(file,32*mib),id);
                ++result.module_count;
            } else require(path.substr(result.modules.size()+1).starts_with("modules.") &&
                           path.find('/',result.modules.size()+1)==path.npos,"unexpected module tree file");
        } else if (path==result.image) {
            auto image=read_file(file,64*mib);
            require(image.size()>5*mib && image.size()<64*mib && image.substr(56,4)=="ARMd" &&
                    image.contains("Linux version "+id+" "),"Image architecture or release");
        } else if (path==result.initrd) ramdisk(read_file(file,64*mib),suffix);
        else if (path==result.dtb) board(read_file(file,2*mib));
        else {
            require(path=="verification-report.json" || path.starts_with("deploy/"),"unexpected payload path");
            require(!read_file(file,4*mib).contains("/home/Fog/eaidk310-kernel"),"build path leak");
        }
    }
    require(result.hashes.contains("verification-report.json"),"missing verification report");
    auto report=document(root/"verification-report.json");
    require(report.at("gate")=="PASS" && report.at("kernel_release")==id && report.at("deployment_enabled")==true,"build report gate");
    require(report.at("image_sha256")==result.hashes.at(result.image) &&
            report.at("uinitrd_sha256")==result.hashes.at(result.initrd) &&
            report.at("dtb_sha256")==result.hashes.at(result.dtb),"build report hash mismatch");
    require(result.module_count && report.at("module_files").is_number_unsigned() &&
            report.at("module_files")==result.module_count && audit_modules(root/result.modules)==result.module_count,
            "module coverage");
    return result;
}
}
