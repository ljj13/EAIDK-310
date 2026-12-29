#include "rescue.hpp"
#include "boot_files.hpp"
#include "raw.h"
#include <algorithm>
#include <nlohmann/json.hpp>
#include <set>
#include <sstream>
#include <unistd.h>

namespace eaidk::recovery {
namespace {
using storage::checked;
using namespace std::string_view_literals;
void require(bool ok) {
    if (!ok) throw std::runtime_error("invalid offline metadata");
}
std::string menu_text(const Path &target) {
    auto text=read_file(checked(target,"boot/extlinux/extlinux.conf"),65536);
    auto menu=storage::parse_menu(text);
    std::ostringstream out;
    out<<"default "<<menu.selected<<'\n';
    for (const auto &[label,fields]:menu.entries) {
        require(fields.size()==4);
        out<<"label "<<label<<'\n';
        for (const auto *key:{"LINUX","FDT","INITRD","APPEND"}) out<<key<<' '<<fields.at(key)<<'\n';
    }
    auto result=out.str();
    for (auto c:result) require(c=='\n' || c=='\t' || (c>=32 && c<=126));
    return result;
}
std::string ota_text(const Path &target) {
    auto base=checked(target,"var/lib/eaidk-ota");
    auto data=nlohmann::json::parse(read_file(checked(base,"state.json"),65536),
        [](int depth,auto,auto &){require(depth<32); return true;});
    constexpr std::string_view states[]={"IDLE","VERIFIED","STAGED","ARMED","BOOTING","HEALTH_PENDING",
        "HEALTHY","COMMITTED","ROLLBACK_PENDING","ROLLED_BACK","FAILED"};
    auto state=data.at("state").get<std::string>();
    require(std::ranges::contains(states,state));
    auto field=[&](const char *key) {
        if (!data.contains(key) || data.at(key).is_null()) return std::string("None");
        auto value=data.at(key).get<std::string>();
        if (key=="release"sv) require(storage::kernel_id(value));
        else require(!value.empty() && value.size()<=64 && value.find_first_not_of("0123456789T:.+-Z ")==value.npos);
        return value;
    };
    return "state:      "+state+"\nrelease:    "+field("release")+"\nupdated:    "+field("updated")+"\n";
}
void staged(const Path &target,std::ostream &out) {
    auto path=checked(target,"var/lib/eaidk-ota/staging");
    if (!std::filesystem::exists(path)) return;
    std::set<std::string> names;
    for (auto &entry:std::filesystem::directory_iterator(path)) {
        auto name=entry.path().filename().string();
        require(names.size()<128 && storage::kernel_id(name));
        names.insert(name);
    }
    unsigned count=0;
    for (const auto &name:names) {
        auto marker=checked(path,name+"/.bundle.sha256");
        auto hash=read_file(marker,128);
        if (hash.ends_with('\n')) hash.pop_back();
        require(hash.size()==64 && hash.find_first_not_of("0123456789abcdef")==hash.npos);
        if (++count<=3) out<<"staged:     "<<name<<" ("<<hash.substr(0,16)<<"…)\n";
    }
}
}
int overview(const Path &target,int disk,std::ostream &out) {
    int rc=0;
    out<<"\n== extlinux\n";
    try { out<<menu_text(target); }
    catch (const std::exception &) { out<<"(extlinux.conf missing or invalid — that is the repair target)\n"; rc=1; }
    out<<"\n== OTA state\n";
    try { out<<ota_text(target); }
    catch (const std::exception &) { out<<"state:      unreadable\n"; rc=1; }
    // Read from the existing locked descriptor, not a second open of the device.
    uint8_t a[RAW_SIZE]{},b[RAW_SIZE]{};
    raw_pair pair{};
    bool valid=pread(disk,a,sizeof a,RAW_LBA_A*512)==RAW_SIZE && pread(disk,b,sizeof b,RAW_LBA_B*512)==RAW_SIZE &&
        raw_select(&pair,a,sizeof a,b,sizeof b)==RAW_OK && pair.errors[0]==RAW_OK && pair.errors[1]==RAW_OK &&
        (pair.selected==0 || pair.selected==1);
    for (const auto &r:pair.records) valid=valid && r.upgrade<=1 && (r.upgrade || !r.count);
    out<<"backend:    RAW_REDUNDANT (active: raw, available: "<<(valid?"True":"False")<<")\n";
    if (valid) {
        const auto &r=pair.records[pair.selected];
        out<<"bootstate:  bootcount="<<+r.count<<" upgrade_available="<<+r.upgrade
           <<(r.upgrade?" (armed)":" (committed)")<<" seq="<<r.sequence<<'\n';
        if (!r.upgrade && pair.records[1-pair.selected].upgrade) {
            out<<"warning: stale armed copy\n";
            rc=1;
        }
    } else { out<<"bootstate:  unreadable or degraded\n"; rc=1; }
    try { staged(target,out); }
    catch (const std::exception &) { out<<"staged:     unreadable\n"; rc=1; }
    return rc;
}
}
