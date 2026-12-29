#include "health.hpp"
#include <charconv>
#include <cmath>

namespace eaidk::monitor {
namespace fs = std::filesystem;
namespace {
Json emmc(const Source &s) {
    Json data={{"device",nullptr},{"cid",nullptr},{"csd",nullptr},{"health",Json::object()},{"sectors",nullptr}};
    std::error_code ec;
    for (auto &host : s.entries("/sys/class/mmc_host","mmc")) {
        auto base="/sys/class/mmc_host/"+host;
        for (auto &dev : s.entries(base,"mmc")) {
            auto dir=base+"/"+dev+"/";
            if (s.text(dir+"pre_eol_info").empty()) continue;
            data["device"]=dev;
            data["cid"]=nullable(s.text(dir+"cid"));
            data["name"]=nullable(s.text(dir+"name"));
            for (auto field : {"pre_eol_info","device_life_time_est_typ_a","device_life_time_est_typ_b","life_time"}) {
                auto v=s.text(dir+field);
                if (!v.empty()) data["health"][field]=v;
            }
            for (auto &blk : s.entries("/sys/block","mmcblk")) {
                // boot0/boot1 and rpmb may share the same device symlink.
                if (blk.size()==6 || blk.find_first_not_of("0123456789",6)!=string::npos) continue;
                auto path="/sys/block/"+blk;
                if (fs::read_symlink(s.prefix+path+"/device",ec).filename()!=dev) continue;
                data["sectors"]=integer(s.text(path+"/size"));
                data["block_dev"]="/dev/"+blk;
                break;
            }
            return data;
        }
    }
    return data;
}

Json extcsd(const Source &s) {
    auto r=s.cmd({"mmc","extcsd","read","/dev/mmcblk2"},30);
    if (!r.ok() || r.out.empty()) return {{"available",false}};
    Json data={{"available",true}};
    for (auto &line : lines(r.out)) {
        auto after=[&](std::string_view marker) {
            auto i=line.find(marker);
            return i==string::npos ? string{} : trim(line.substr(i+marker.size()));
        };
        auto peak=split(after("PeakWriteTime:"));
        if (!peak.empty()) data["peak_write_time_ms"]=peak.front();
        auto cache=split(after("Cache Size [CACHE_SIZE] is "));
        if (cache.size()>=2 && cache[1]=="KiB" && integer(cache[0]).is_number()) data["cache_kib"]=integer(cache[0]);
        for (auto [label,key] : std::initializer_list<std::pair<const char*,const char*>>{
                {"Secure Removal Type [","secure_removal_type"},{"Pre EOL information [","pre_eol_info_extcsd"},
                {"Life Time Estimation A [","life_est_type_a"},{"Life Time Estimation B [","life_est_type_b"}}) {
            if (!line.contains(label)) continue;
            auto words=split(after("]:"));
            if (!words.empty()) data[key]=words.front();
        }
        auto count=after("Sector Count [SEC_COUNT");
        if (count.starts_with(':')) count=trim(count.substr(1));
        auto end=count.find(']');
        if (end==string::npos) continue;
        count.resize(end);
        bool hex=count.starts_with("0x") || count.starts_with("0X");
        uint64_t sectors{};
        auto [p,err]=std::from_chars(count.data()+(hex?2:0),count.data()+end,sectors,hex?16:10);
        if (err==std::errc{} && p==count.data()+end) data["sector_count"]=sectors;
    }
    return data;
}

Json sources(const Source &s) {
    Json result=Json::object();
    for (auto [key,path] : std::initializer_list<std::pair<const char*,const char*>>{
            {"journal","/var/log/journal"},{"var_log","/var/log"},{"apt_cache","/var/cache/apt"},
            {"coredump","/var/lib/systemd/coredump"},{"var_tmp","/var/tmp"},{"eaidk_ota_state","/var/lib/eaidk-ota"},
            {"sysstat","/var/log/sysstat"},{"unattended_upgrades","/var/log/unattended-upgrades"}}) {
        result[key]=nullptr;
        std::error_code ec;
        auto target=s.prefix+path;
        if (!fs::exists(target,ec)) continue;
        auto r=s.cmd({"du","-sk",target},60);
        auto words=split(r.out);
        if (r.ok() && !words.empty()) result[key]=integer(words.front());
    }
    return result;
}

Json journal(const Source &s) {
    Json data={{"disk_usage",nullptr},{"config",Json::object()}};
    auto r=s.cmd({"journalctl","--disk-usage"},30);
    auto pos=r.out.find("take up ");
    if (r.ok() && pos!=string::npos) {
        auto amount=trim(r.out.substr(pos+8));
        double n{};
        auto [p,err]=std::from_chars(amount.data(),amount.data()+amount.size(),n);
        auto suffix=trim(amount.substr(static_cast<size_t>(p-amount.data())));
        constexpr std::string_view units="KMGT";
        auto i=suffix.empty()?units.npos:units.find(suffix.front());
        if (i!=units.npos) n*=static_cast<double>(uint64_t{1}<<(10*(i+1)));
        if (err==std::errc{} && n>=0 && n<0x1p63) data["disk_usage"]=static_cast<int64_t>(n);
    }
    const string conf="/etc/systemd/journald.conf";
    Words files{conf};
    for (auto &name : s.entries(conf+".d",""))
        if (!name.starts_with('.') && name.ends_with(".conf")) files.push_back(conf+".d/"+name);
    for (auto &path : files) for (auto &raw : lines(s.text(path))) {
        auto line=trim(raw);
        auto eq=line.find('=');
        if (eq==string::npos || line.starts_with('#') || line.starts_with('[')) continue;
        data["config"][trim(line.substr(0,eq))]=trim(line.substr(eq+1));
    }
    return data;
}

Json trim_status(const Source &s) {
    auto timer=s.cmd({"systemctl","is-enabled","fstrim.timer"});
    auto log=s.cmd({"journalctl","-u","fstrim.service","--no-pager","-q","-n","3","--output=short-iso"},30);
    Json data={{"fstrim_timer",nullptr},{"last_trim",nullptr}};
    if (timer.code==0 || timer.code==1) data["fstrim_timer"]=trim(timer.out);
    auto rows=lines(trim(log.out));
    if (log.ok() && !rows.empty()) data["last_trim"]=rows.back();
    return data;
}
}
Json Source::storage() const {
    return {{"emmc_sysfs",emmc(*this)},{"emmc_extcsd",extcsd(*this)},{"disk",disk()},
            {"write_sources_kib",sources(*this)},{"journal",journal(*this)},{"trim",trim_status(*this)}};
}
}
