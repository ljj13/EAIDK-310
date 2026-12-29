#include "runtime.hpp"
#include "raw_json.hpp"
#include "bytes_le.h"
#include <nlohmann/json.hpp>
#include <zlib.h>
#include <charconv>
#include <format>
#include <iostream>

namespace eaidk {
namespace {
using nlohmann::json;
using std::string;
using std::string_view;

string ascii(const uint8_t *data,size_t n) {
    string result;
    for (size_t i=0;i<n && data[i];++i) {
        if (data[i]<128) result+=static_cast<char>(data[i]);
        else result+="\xef\xbf\xbd";
    }
    return result;
}
string quoted_label(const string &label) {
    char quote=label.contains('\'') && !label.contains('"')?'"':'\'';
    string s(1,quote);
    for (char c:label) {
        if (c==quote || c=='\\') s+='\\';
        if (c=='\n') s+="\\n";
        else if (c=='\t') s+="\\t";
        else if (c=='\r') s+="\\r";
        else if (static_cast<unsigned char>(c)<32 || c==127) s+=std::format("\\x{:02x}",static_cast<unsigned char>(c));
        else s+=c;
    }
    return s+quote;
}
json diagnostic(const uint8_t *d) {
    if (std::memcmp(d,"EA310BDG",8)) return nullptr;
    if (eaidk_load_le32(d+RAW_CRC)!=crc32(0,d,RAW_CRC)) return {{"present",true},{"corrupt",true}};
    constexpr const char *codes[]={"device-not-found","identity-mismatch","read-error","no-usable-record",
        "committed","armed","store-write-error","store-refused","store-ok","seq-exhausted"};
    auto capacity=(uint64_t{eaidk_load_le32(d+28)}<<32)|eaidk_load_le32(d+24);
    return {{"present",true},{"stage",d[9]<2?json(d[9]?"store":"load"):json(d[9])},
        {"result",d[10]<std::size(codes)?json(codes[d[10]]):json(d[10])},{"device_present",bool(d[11])},
        {"manfid",d[12]},{"name",ascii(d+16,8)},{"capacity",capacity},{"selected_seq",eaidk_load_le32(d+32)},
        {"selected_copy",d[36]},{"upgrade_available",d[37]},{"bootcount",d[38]},{"bootcount_stored",bool(d[39])}};
}
}
json raw_description(const raw_snapshot &s) {
    auto &p=s.pair;
    json j={{"lba_a",RAW_LBA_A},{"lba_b",RAW_LBA_B},{"records",json::array()},{"selected",p.selected},
            {"bootcount",0},{"upgrade_available",0},{"fail_closed",p.selected<0}};
    for (int i=0;i<2;++i) {
        auto &r=p.records[i];
        json rec={{"usable",p.errors[i]==RAW_OK}};
        if (!p.errors[i]) {
            json fields={{"sequence",r.sequence},{"bootcount",r.count},{"upgrade_available",r.upgrade},
                         {"candidate_slot",r.slot},{"candidate_label",ascii(r.label,16)}};
            rec.update(fields);
            if (i==p.selected) j.update(fields);
        } else if (p.errors[i]==RAW_CHECKSUM) {
            auto d=s.sectors[i];
            rec["reason"]=std::format("crc mismatch (stored {:#010x} != {:#010x})",eaidk_load_le32(d+RAW_CRC),crc32(0,d,RAW_CRC));
        } else rec["reason"]=p.errors[i]==RAW_MAGIC?"magic mismatch":"version mismatch";
        j["records"].push_back(rec);
    }
    if (s.selection==RAW_CONFLICT) j["conflict"]=true;
    auto diag=diagnostic(s.diag);
    if (!diag.is_null()) j["diag"]=diag;
    return j;
}
namespace {
int numeric(const Settings &opts,const string &key) {
    if (!opts.contains(key)) return 1;
    auto &v=opts.at(key);
    int n{};
    auto end=v.data()+v.size();
    auto [p,ec]=std::from_chars(v.data(),end,n);
    if (ec!=std::errc{} || p!=end) throw UsageError("invalid simulation integer");
    return n;
}
json simulate(raw_pair p,const json &initial,int limit,int boots) {
    if (boots>4096) throw UsageError("at most 4096 simulated boots");
    json steps=json::array();
    for (int i=0;i<boots;++i) {
        auto b=raw_simulate(&p,limit>0?static_cast<unsigned>(limit):0U);
        auto r=p.selected<0?raw_record{}:p.records[p.selected];
        auto route=b.route==RAW_ALTBOOT?"altbootcmd(stable)":b.route==RAW_CANDIDATE?"bootcmd(candidate)":"bootcmd(stable)";
        steps.push_back({{"route",route},{"env",{{"bootcount",b.attempted},{"upgrade_available",r.upgrade},
            {"bootcount_stored",int(b.stored)}}},{"file_after",{{"bootcount",r.count},{"upgrade_available",r.upgrade},
            {"sequence",p.selected<0?-1:int64_t{r.sequence}}}}});
    }
    return {{"initial",initial},{"bootlimit",limit},{"boots",std::move(steps)}};
}
void human(const json &j) {
    if (j.contains("boots")) {
        std::cout<<"bootlimit: "<<j.at("bootlimit")<<'\n';
        int i=0;
        for (auto &step:j.at("boots")) {
            auto &fa=step.at("file_after");
            std::cout<<"boot "<<++i<<": seq="<<fa.at("sequence")<<" (bootcount="<<fa.at("bootcount")
                <<", upgrade_available="<<fa.at("upgrade_available")<<") -> "<<step.at("route").get<string>()<<'\n';
        }
        auto &a=j.at("initial");
        std::cout<<"initial: selected copy = "<<a.at("selected")<<" (bootcount="<<a.at("bootcount")
            <<", upgrade_available="<<a.at("upgrade_available")<<", fail_closed="<<(a.at("fail_closed")==true?"True":"False")<<")\n";
        return;
    }
    if (j.contains("action")) std::cout<<"action:           "<<j.at("action").get<string>()<<'\n';
    std::cout<<"backend:          raw (A@"<<j.at("lba_a")<<", B@"<<j.at("lba_b")<<")\nselected:         copy "<<j.at("selected")<<'\n';
    char tag='A';
    for (auto &r:j.at("records")) {
        std::cout<<"record "<<tag++<<":      ";
        if (r.at("usable")==true) std::cout<<"usable seq="<<r.at("sequence")<<" bootcount="<<r.at("bootcount")
            <<" upgrade_available="<<r.at("upgrade_available")<<" slot="<<r.at("candidate_slot")
            <<" label="<<quoted_label(r.at("candidate_label").get<string>())<<'\n';
        else std::cout<<"unusable ("<<r.at("reason").get<string>()<<")\n";
    }
    if (j.at("fail_closed")==true) std::cout<<"u-boot behavior:  fail closed -> stable boot, no writes\n";
    if (j.contains("conflict")) std::cout<<"conflict:         equal sequence with different payload -> both rejected\n";
}
}

int bootstate(Args args) {
    for (auto a:args) if (a=="--help" || a=="-h") {
        std::puts("Usage: eaidk-bootstate {inspect,arm,clear,simulate} --backend raw (--raw-image FILE | --raw-device DEVICE) [--json]\n"
                  "inspect: [--strict]   arm: [--label ASCII]   arm/clear: [--allow-block-write]\nsimulate: [--boots N (max 4096)] [--bootlimit N]");
        return 0;
    }
    bool global=!args.empty() && args.front()=="--json";
    if (global) args=args.subspan(1);
    if (args.empty()) throw UsageError("missing bootstate command");
    auto cmd=args.front(); args=args.subspan(1);
    Options opts;
    if (cmd=="inspect") opts=parse(args,{"--json","--strict"},{"--backend","--raw-image","--raw-device"});
    else if (cmd=="arm") opts=parse(args,{"--json","--allow-block-write"},{"--backend","--raw-image","--raw-device","--label"});
    else if (cmd=="clear") opts=parse(args,{"--json","--allow-block-write"},{"--backend","--raw-image","--raw-device"});
    else if (cmd=="simulate") opts=parse(args,{"--json"},{"--backend","--raw-image","--raw-device","--boots","--bootlimit"});
    else throw UsageError("unknown bootstate command");
    auto &o=opts.named;
    bool dev=o.contains("--raw-device");
    if (!opts.positional.empty() || o["--backend"]!="raw" || dev==o.contains("--raw-image"))
        throw UsageError("require --backend raw and exactly one image/device");
    auto &label=o["--label"];
    if (label.size()>16 || std::ranges::any_of(label,[](unsigned char c){return c>127;}))
        throw std::runtime_error("candidate label must be ASCII and at most 16 bytes");
    raw_request req{o.at(dev?"--raw-device":"--raw-image").c_str(),cmd=="arm"?RAW_ARM:cmd=="clear"?RAW_CLEAR:RAW_INSPECT,
        dev,o.contains("--allow-block-write"),reinterpret_cast<const uint8_t *>(label.data()),label.size()};
    raw_snapshot s{};
    auto err=raw_execute(&req,&s);
    if (err) {
        constexpr const char *errors[]={"ok","length","magic","version","checksum","conflicting records","invalid pair",
            "sequence exhausted","already armed","I/O failure","write or device permission denied","lock busy","readback failed","media identity mismatch"};
        throw std::runtime_error(errors[err]);
    }
    auto result=raw_description(s);
    if (cmd=="simulate") result=simulate(s.pair,result,numeric(o,"--bootlimit"),numeric(o,"--boots"));
    if (req.action!=RAW_INSPECT) result["action"]=cmd;
    if (global || o.contains("--json")) std::cout<<result.dump(2,' ',true)<<'\n';
    else human(result);
    return o.contains("--strict") && (s.selection || s.pair.errors[0] || s.pair.errors[1])?2:0;
}
}
