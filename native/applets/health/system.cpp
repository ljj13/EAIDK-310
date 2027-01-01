#include "health.hpp"
#include <charconv>
#include <cmath>
#include <ctime>
#include <sstream>
#include <sys/utsname.h>
#include <unistd.h>

namespace eaidk::monitor {
using namespace std::string_literals;
string trim(std::string_view s) {
    constexpr auto ws = " \t\r\n\f\v";
    auto i = s.find_first_not_of(ws);
    return i == s.npos ? "" : string(s.substr(i,s.find_last_not_of(ws)-i+1));
}
Words lines(const string &s) {
    Words result;
    std::istringstream stream(s);
    for (string line; std::getline(stream,line);) result.push_back(line);
    return result;
}
Words split(const string &s) {
    Words result;
    std::istringstream stream(s);
    for (string word; stream >> word;) result.push_back(word);
    return result;
}
Json integer(std::string_view s) {
    int64_t n{};
    auto end = s.data()+s.size();
    auto [p,ec] = std::from_chars(s.data(),end,n);
    if (ec != std::errc{} || p != end) return nullptr;
    return n;
}
Json nullable(const string &s) { return s.empty() ? Json(nullptr) : Json(s); }
static Json decimal(std::string_view s) {
    double v{};
    auto end = s.data()+s.size();
    auto [p,ec] = std::from_chars(s.data(), end, v);
    if (ec != std::errc{} || p != end || !std::isfinite(v)) return nullptr;
    return v;
}
string Source::text(const string &path) const {
    try { return trim(read_file(prefix+path)); }
    catch (const std::system_error &) { return {}; }
    catch (const std::runtime_error &) { return {}; }
    catch (const std::length_error &) { return {}; }
}
Words Source::entries(const string &dir, std::string_view starts) const {
    std::error_code ec;
    Words result;
    for (std::filesystem::directory_iterator it(prefix+dir,ec); !ec && it!=std::filesystem::directory_iterator{}; it.increment(ec)) {
        auto name = it->path().filename().string();
        if (name.starts_with(starts)) result.push_back(name);
        if (result.size()>=4096) break;
    }
    std::ranges::sort(result);
    return result;
}
Json Source::identity() const {
    utsname u{};
    if (uname(&u)) throw std::runtime_error("uname failed");
    Json uptime, load;
    auto up = split(text("/proc/uptime"));
    if (!up.empty()) {
        auto v = decimal(up.front());
        if (v.is_number()) uptime = std::nearbyint(v.get<double>()*10)/10;
    }
    for (auto &part : split(text("/proc/loadavg"))) {
        if (load.size()==3) break;
        auto v = decimal(part);
        if (!v.is_number()) { load = nullptr; break; }
        load.push_back(std::nearbyint(v.get<double>()*100)/100);
    }
    return {{"hostname",nullable(text("/etc/hostname"))},{"kernel",u.release},{"arch",u.machine},
            {"uptime_seconds",uptime},{"loadavg_1_5_15",load},{"boot_id",nullable(text("/proc/sys/kernel/random/boot_id"))}};
}
static Json cpu(const Source &src) {
    const string pol = "/sys/devices/system/cpu/cpu0/cpufreq";
    Json model, freqs;
    for (auto &line : lines(src.text("/proc/cpuinfo"))) {
        auto pos = line.find(": ");
        if (line.starts_with("model name") && pos!=string::npos) { model=trim(line.substr(pos+2)); break; }
    }
    for (auto &part : split(src.text(pol+"/scaling_available_frequencies"))) {
        auto n = integer(part);
        if (n.is_null()) { freqs=nullptr; break; }
        freqs.push_back(n);
    }
    return {{"model",model},{"cores",sysconf(_SC_NPROCESSORS_ONLN)},
            {"governor",nullable(src.text(pol+"/scaling_governor"))},{"current_freq_khz",integer(src.text(pol+"/scaling_cur_freq"))},
            {"available_freqs_khz",freqs},{"cpufreq_policy",pol}};
}
static Json memory(const Source &src) {
    Json data = Json::object();
    auto rows = lines(src.text("/proc/meminfo"));
    for (auto [key,name] : std::initializer_list<std::pair<string,string>>{
        {"MemTotal","mem_total_kib"},{"MemAvailable","mem_available_kib"},{"MemFree","mem_free_kib"},
        {"SwapTotal","swap_total_kib"},{"SwapFree","swap_free_kib"},{"SwapCached","swap_cached_kib"}}) {
        data[name] = nullptr;
        for (auto &row : rows) if (row.starts_with(key+":")) {
            auto parts = split(row.substr(key.size()+1));
            if (!parts.empty()) data[name]=integer(parts[0]);
        }
    }
    return data;
}
static Json zram(const Source &src) {
    Json data = {{"device",nullptr},{"disksize_bytes",nullptr},{"algorithm",nullptr},{"streams",nullptr},{"usage",nullptr}};
    auto names = src.entries("/sys/block","zram");
    if (names.empty()) return data;
    data["device"]=names.front();
    string base="/sys/block/"+names.front()+"/";
    auto size=src.text(base+"queue/disksize");
    data["disksize_bytes"]=integer(size.empty()?src.text(base+"disksize"):size);
    auto algo=src.text(base+"comp_algorithm");
    if (!algo.empty()) {
        auto i=algo.find('['), j=algo.find(']',i);
        data["algorithm"] = j!=string::npos && j>i+1 ? algo.substr(i+1,j-i-1) : split(algo).front();
    }
    data["streams"]=integer(src.text(base+"max_comp_streams"));
    auto parts=split(src.text(base+"mm_stat"));
    if (parts.size()<4) return data;
    Json usage=Json::object();
    size_t i=0;
    for (auto key : {"data_bytes","compr_bytes","mem_used_bytes","disksize_used_bytes"}) {
        auto n=integer(parts[i++]);
        if (n.is_null()) return data;
        usage[key]=n;
    }
    double divisor=usage["compr_bytes"].get<double>();
    usage["compression_ratio"]=nullptr;
    if (divisor!=0) usage["compression_ratio"]=std::nearbyint(usage["data_bytes"].get<double>()/divisor*100)/100;
    data["usage"]=usage;
    return data;
}
Json Source::thermal() const {
    Json zones=Json::array();
    for (auto &name : entries("/sys/class/thermal","thermal_zone")) {
        auto base="/sys/class/thermal/"+name+"/";
        zones.push_back({{"zone",name},{"type",nullable(text(base+"type"))},{"temp_mC",integer(text(base+"temp"))}});
    }
    return zones;
}
Json Source::failed() const {
    Words units;
    auto r=cmd({"systemctl","list-units","--failed","--no-legend","--plain"});
    if (!r.ok()) return {{"count",nullptr},{"units",units}};
    for (auto &line : lines(r.out)) {
        auto fields=split(line);
        if (!fields.empty()) units.push_back(fields.front());
    }
    return {{"count",units.size()},{"units",units}};
}
Json Source::disk() const {
    auto data=Json::object();
    auto r=cmd({"df","-k","/","/boot"});
    if (!r.ok()) return data;
    bool header=true;
    for (auto &line : lines(r.out)) {
        if (header) { header=false; continue; }
        auto fields=split(line);
        if (fields.size()<6) continue;
        if (fields[4].ends_with('%')) fields[4].pop_back();
        data[fields[5]]={{"total_kib",integer(fields[1])},{"used_kib",integer(fields[2])},
                         {"avail_kib",integer(fields[3])},{"use_percent",integer(fields[4])}};
    }
    return data;
}
Json Source::status() const {
    // One snapshot: failed is an active state; running is a substate.
    auto r=cmd({"systemctl","list-units","--state=running,failed","--full","--no-legend","--plain"});
    Words units;
    size_t running=0;
    bool valid=r.ok() && !r.out.contains('\0');
    if (valid) for (auto &line:lines(r.out)) {
        auto fields=split(line);
        if (fields.empty()) continue;
        if (fields.size()<4) { valid=false; break; }
        if (fields[2]=="failed") units.push_back(fields[0]);
        else if (fields[3]!="running") { valid=false; break; }
        if (fields[3]=="running" && fields[0].ends_with(".service")) ++running;
    }
    Json failures={{"count",nullptr},{"units",Words{}}},count=nullptr;
    if (valid) {
        failures["count"]=units.size();
        failures["units"]=std::move(units);
        count=running;
    }
    return {{"identity",identity()},{"cpu",cpu(*this)},{"memory",memory(*this)},{"zram",zram(*this)},
            {"thermal",thermal()},{"failed_units",failures},{"disk",disk()},{"running_services",count}};
}
static Json timing(const Source &src) {
    Json data={{"firmware_s",nullptr},{"analyze",nullptr},{"multi_user_s",nullptr},{"userspace_detail",nullptr}};
    auto r=src.cmd({"systemd-analyze"});
    auto start=r.out.find("Startup finished in ");
    if (r.ok() && start!=string::npos) {
        auto w=split(r.out.substr(start+20));
        auto seconds=[&](size_t i)->Json {
            if (i>=w.size() || !w[i].ends_with('s')) return nullptr;
            return decimal(w[i].substr(0,w[i].size()-1));
        };
        size_t u=w.size()>4 && w[4]=="(initrd)" ? 6 : 3;
        if (w.size()>u+1 && w[1]=="(kernel)" && w[u+1]=="(userspace)" && seconds(0).is_number() && seconds(u).is_number()) {
            auto total=seconds(u+3);
            Json initrd=u==6 ? seconds(3) : Json(nullptr);
            if (total.is_null()) total=std::nearbyint((seconds(0).get<double>()+seconds(u).get<double>()+
                (initrd.is_number()?initrd.get<double>():0))*1000)/1000;
            data["analyze"]={{"kernel_s",seconds(0)},{"initrd_s",initrd},{"userspace_s",seconds(u)},{"total_s",total}};
        }
    }
    r=src.cmd({"systemd-analyze","time","--quiet"});
    auto pos=r.out.find('=',r.out.find("firmware setup"));
    if (r.ok() && pos!=string::npos) {
        auto end=r.out.find('s',pos);
        if (end!=string::npos) data["firmware_s"]=decimal(trim(r.out.substr(pos+1,end-pos-1)));
    }
    r=src.cmd({"systemd-analyze","critical-chain","--quiet","multi-user.target"});
    if (r.ok() && !trim(r.out).empty()) data["userspace_detail"]=lines(trim(r.out));
    return data;
}
static Json previous(const Source &src) {
    auto r=src.cmd({"journalctl","--list-boots","--no-pager","-q","--boot=-1"},30);
    Json data={{"previous_boot_end",nullptr},{"reboot_evidence",nullptr},{"previous_kernel",nullptr},{"journal_readable",r.ok()}};
    auto line=trim(r.out);
    auto w=split(line);
    if (r.ok() && w.size()>2 && !line.contains('\n') && integer(w[0]).is_number())
        data["previous_boot_end"]=trim(line.substr(line.find(w[1],w[0].size())+w[1].size()));
    r=src.cmd({"journalctl","--boot=-1","-n","12","--no-pager","-q","--output=short-iso"},30);
    if (r.ok() && !trim(r.out).empty()) { data["journal_readable"]=true; data["reboot_evidence"]=lines(trim(r.out)); }
    r=src.cmd({"journalctl","--boot=-1","-q","--no-pager","-n","1","--output=cat","-k","-g","Linux version"},30);
    auto i=r.out.find("Linux version ");
    if (r.ok() && i!=string::npos) {
        auto fields=split(r.out.substr(i+14));
        if (!fields.empty()) data["previous_kernel"]=fields[0];
    }
    return data;
}
static Json ota(const Source &src) {
    auto raw=src.text("/var/lib/eaidk-ota/state.json");
    if (raw.empty()) return {{"present",false}};
    auto state=Json::parse(raw,[](int depth,auto,auto &){return depth<=32;},false);
    if (!state.is_object()) return {{"present",true},{"parse_error",true}};
    auto diag=state["bootstate"];
    if (!diag.is_object()) diag=Json::object();
    Json result={{"present",true},{"backend",state["backend"]},{"boot_action",diag["action"]},{"boot_bootcount",diag["bootcount"]}};
    for (auto key : {"stable","candidate","role","updated_at","stage"}) if (state.contains(key)) result[key]=state[key];
    for (auto key : {"upgrade_available","result"}) if (diag.contains(key)) result["diag_"s+key]=diag[key];
    return result;
}
Json Source::boot() const {
    auto devices=Json::array();
    for (auto &name : entries("/sys/class/watchdog","watchdog")) {
        Json device={{"device",name}};
        for (auto key : {"identity","state","timeout","bootstatus","options"}) {
            auto value=text("/sys/class/watchdog/"+name+"/"+key);
            if (!value.empty()) device[key]=value;
        }
        devices.push_back(device);
    }
    auto r=cmd({"systemctl","is-active","eaidk-ota-trial-feed"});
    auto feed=nullable(trim(r.out));
    if (feed.is_null() && r.code==3) feed="inactive";
    return {{"identity",identity()},{"timing",timing(*this)},{"previous_boot",previous(*this)},{"ota",ota(*this)},
            {"watchdog",{{"devices",devices},{"trial_feed",feed}}},{"failed_units",failed()},{"thermal",thermal()}};
}
static Json usb(const Source &src) {
    namespace fs = std::filesystem;
    std::error_code ec;
    auto controller = [&](const string &name, bool dual) {
        auto path="/sys/bus/platform/devices/"+name;
        bool present=fs::is_directory(src.prefix+path,ec);
        Json info={{"present",present},{"driver",nullptr}};
        if (present) {
            auto link=fs::read_symlink(src.prefix+path+"/driver",ec);
            if (!ec) info["driver"]=link.filename().string();
        }
        if (dual) {
            auto mode=src.text(path+"/of_node/dr_mode");
            std::erase(mode,'\0');
            info["dr_mode"]=nullable(trim(mode));
        }
        return info;
    };
    auto xhci=controller("xhci-hcd.0.auto",false);
    Json power={{"regulator","vcc_host_5v"},{"state",nullptr}};
    for (auto &reg : src.entries("/sys/class/regulator","")) {
        auto path="/sys/class/regulator/"+reg;
        if (src.text(path+"/name")!="vcc_host_5v") continue;
        auto state=src.text(path+"/state");
        power["state"]=state.empty()?"enabled":state;
        break;
    }
    auto hubs=Json::array(), devices=Json::array();
    Json onboard={{"present",false},{"device",nullptr}};
    bool fast=false;
    for (auto &id : src.entries("/sys/bus/usb/devices","")) {
        auto path="/sys/bus/usb/devices/"+id;
        bool hub=id.starts_with("usb") && id.size()>3 && id.find_first_not_of("0123456789",3)==string::npos;
        if (!hub && !fs::is_regular_file(src.prefix+path+"/idVendor",ec)) continue;
        auto speed=src.text(path+"/speed");
        auto mbps=speed.find_first_not_of("0123456789")==string::npos ? integer(speed) : Json(nullptr);
        auto product=nullable(src.text(path+"/product"));
        if (hub) {
            fast |= mbps==5000;
            Json info={{"name",id},{"speed_mbps",mbps},{"version",nullable(src.text(path+"/version"))},{"product",product}};
            if (id=="usb2") {
                info["usb3_lpm_permit"]=nullptr;
                for (auto &child : src.entries(path,"")) {
                    auto key=path+"/"+child+"/usb2-port1/usb3_lpm_permit";
                    if (!fs::exists(src.prefix+key,ec)) continue;
                    info["usb3_lpm_permit"]=nullable(src.text(key));
                    break;
                }
            }
            hubs.push_back(std::move(info));
        } else {
            auto vid=src.text(path+"/idVendor"), pid=src.text(path+"/idProduct");
            Json info={{"dev",id},{"idVendor",nullable(vid)},{"idProduct",nullable(pid)},{"speed_mbps",mbps},{"product",product}};
            if (vid=="05e3" && pid=="0608") onboard={{"present",true},{"device",info}};
            else devices.push_back(std::move(info));
        }
    }
    bool available=false;
    for (auto &release : src.entries("/lib/modules","")) {
        if (!src.entries("/lib/modules/"+release+"/kernel/drivers/usb/storage","uas.ko").empty()) {
            available=true;
            break;
        }
    }
    auto drivers=src.prefix+"/sys/bus/usb/drivers/";
    Json storage={{"usb_storage",fs::is_directory(drivers+"usb-storage",ec)},{"uas_module_available",available},
                  {"uas_module_loaded",fs::is_directory(drivers+"uas",ec)}};
    auto verdict=!fast || xhci["present"]!=true ? "XHCI_NOT_READY" :
                 devices.empty() ? "READY_FOR_PHYSICAL_VALIDATION" : "DEVICE_ACTIVE";
    return {{"xhci",xhci},{"dwc3",controller("ff600000.usb",true)},{"root_hubs",hubs},{"onboard_hub",onboard},
            {"vbus_power",power},{"storage",storage},{"connected_devices",devices},{"verdict",verdict}};
}
Json Source::collect(std::string_view view) const {
    auto now=std::time(nullptr);
    std::tm t{};
    char buf[32]{};
    if (!gmtime_r(&now,&t) || !std::strftime(buf,sizeof buf,"%Y-%m-%dT%H:%M:%SZ",&t)) throw std::runtime_error("clock");
    Json data={{"collected_at",buf}};
    if (view=="status") data.update(status());
    else if (view=="boot") data.update(boot());
    else if (view=="storage") data.update(storage());
    else if (view=="network") data.update(network());
    else if (view=="wireguard") data.update(wireguard());
    else if (view=="usb") data.update(Json{{"identity",identity()},{"usb",usb(*this)}});
    else throw UsageError("unknown health view");
    return data;
}
}
