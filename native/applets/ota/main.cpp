#include "boot_files.hpp"
#include "ota_bundle.hpp"
#include "ota_store.hpp"
#include "ota_auth.hpp"
#include "ota_feeder.hpp"
#include "ota_health.hpp"
#include "ota_trial.hpp"
#include "ota_retire.hpp"
#include "raw_json.hpp"
#include "runtime.hpp"
#include <algorithm>
#include <cstdlib>
#include <iostream>

namespace eaidk::update {
namespace fs = std::filesystem;
namespace {
using std::string;
using std::string_view;
bool absent(const Path &path) {
    return fs::symlink_status(path).type() == fs::file_type::not_found;
}
std::vector<Path> children(const Path &root) {
    std::vector<Path> paths;
    if (absent(root)) return paths;
    if (!fs::is_directory(fs::symlink_status(root))) throw std::runtime_error("unsafe OTA directory");
    for (const auto &e: fs::directory_iterator(root)) {
        if (paths.size() >= 8192) throw std::length_error("OTA directory limit");
        paths.push_back(e.path());
    }
    std::ranges::sort(paths);
    return paths;
}
string text(const json &row,const char *key,const string &fallback="None") {
    if (!row.contains(key)) return fallback;
    const auto &v=row.at(key);
    if (v.is_null()) return "None";
    string result=v.is_string()?v.get<string>():v.dump();
    for (auto &c:result) if (static_cast<unsigned char>(c)<32 || c==127) c='?';
    return result;
}
void history(const Path &dir,bool machine) {
    if (!absent(dir/".metadata-intent")) throw std::runtime_error("OTA metadata transaction pending");
    json rows=json::array();
    size_t remaining=8*1024*1024;
    for (auto &file:children(dir/"history")) {
        if (file.extension()!=".json") continue;
        try {
            auto event=document(file,std::min(remaining,size_t{1024*1024}));
            if (!event.is_object()) throw std::runtime_error("invalid history object");
            auto size=event.dump().size();
            if (size>remaining) throw std::length_error("history size limit");
            remaining-=size;
            rows.push_back(std::move(event));
        } catch (const json::parse_error &) {
            log_error("skipping malformed history JSON");
        }
    }
    if (machine) return print_json(rows);
    for (size_t i=rows.size()>20?rows.size()-20:0;i<rows.size();++i) {
        auto &r=rows.at(i);
        std::cout<<text(r,"at")<<"  "<<text(r,"from")<<" -> "<<text(r,"to")
                 <<"  release="<<text(r,"release","-")<<'\n';
    }
}
bool installed(const Path &boot) {
    try {
        auto dir=boot/"eaidk-ota";
        if (!fs::is_directory(fs::symlink_status(dir))) return false;
        auto marker=read_file(dir/"BACKEND",22);
        return marker=="RawBootstateBackend 1" || marker=="RawBootstateBackend 1\n";
    } catch (const std::exception &) { return false; }
}
void status(const Path &dir,const Path &boot,string_view backend,const Path &device,bool machine) {
    auto state=snapshot(dir);
    auto staged=json::array();
    for (auto &p:children(dir/"staging")) {
        if (!fs::is_directory(fs::symlink_status(p))) throw std::runtime_error("unsafe staging entry");
        const auto file=p/".bundle.sha256";
        json hash=nullptr;
        if (!absent(file)) {
            string s=read_file(file,256);
            s.erase(0,s.find_first_not_of(" \t\n\r"));
            s.erase(s.find_last_not_of(" \t\n\r")+1);
            hash=s;
        }
        staged.push_back({{"release",p.filename().string()},{"bundle_sha256",hash}});
    }
    bool available=backend!="none" && installed(boot);
    auto name=available || backend=="raw"?"RawBootstateBackend":"NoBackend";
    json raw=nullptr;
    if (available) {
        raw_request request{device.c_str(),RAW_INSPECT,true,false,nullptr,0};
        raw_snapshot pair{};
        if (raw_execute(&request,&pair))
            raw={{"state","unreadable"},{"bootcount",0},{"upgrade_available",0},{"fail_closed",true}};
        else raw=raw_description(pair);
    }
    if (machine) {
        print_json({{"state",state["state"]},{"updated",state["updated"]},{"release",state["release"]},
            {"bundle_sha256",state["bundle_sha256"]},{"staged",staged},{"failsafe_boot_backend","RAW_REDUNDANT"},
            {"active_backend",name},{"backend_available",available},{"bootstate",raw},{"tool_version",EAIDK_VERSION}});
        return;
    }
    std::cout<<"state:      "<<text(state,"state")<<"\nrelease:    "<<text(state,"release")
             <<"\nupdated:    "<<text(state,"updated")<<"\nbackend:    RAW_REDUNDANT (active: "<<name
             <<", available: "<<(available?"True":"False")<<")\n";
    if (!raw.is_null()) std::cout<<"bootstate:  bootcount="<<text(raw,"bootcount")
        <<" upgrade_available="<<text(raw,"upgrade_available")<<" ("<<text(raw,"state")<<")\n";
    for (auto &row:staged) {
        auto &hash=row.at("bundle_sha256");
        std::cout<<"staged:     "<<text(row,"release")<<" ("
                 <<(hash.is_null() || hash==""?"?":text(row,"bundle_sha256").substr(0,16))<<"…)\n";
    }
}
Path query_path(const Settings &opts,const char *key,const char *env,const char *fallback) {
    if (opts.contains(key)) return opts.at(key);
    const char *value=secure_getenv(env);
    return value && *value?value:fallback;
}
}
}

namespace eaidk {
int ota(Args args) {
    using namespace update;
    size_t n=0;
    while (n<args.size() && args[n].starts_with('-')) {
        auto arg=args[n++];
        if (arg=="--help" || arg=="-h") {
            std::puts("Installed kernels: [--modules-dir DIR] inventory | audit");
            std::puts("Staging cleanup: prune-staging [--keep N] [--yes] (default preview)");
            std::puts("Retirement: prune-kernels [RELEASE [--yes]] (default: preview)");
            std::puts("Trial: arm | try | commit | rollback (bound local authorization; does not reboot)");
            std::puts("Interrupted promotion: recover-commit (promoted DEFAULT after altboot only; reauthorize on this boot; rechecks health; never edits menu)");
            std::puts("Same release: --backend raw known-good preview|prepare|cancel-unarmed|arm|health|commit|rollback --bundle-sha256 HASH");
            std::puts("Requires state-dir/known-good-HASH.tar.zst; prepare before arm; no promotion or reboot.");
            std::puts("Health: health [--expected-release ID] [--network-retries N] [--network-retry-wait SECONDS]");
            std::puts("Infrastructure: eaidk-ota install-trial-feed (root; enable only, never start)");
            std::puts("Usage: eaidk-ota [--json] [--state-dir DIR] [--boot-dir DIR] [--backend auto|none|raw] [--raw-device PATH] status|history|audit-offline ROOT|inspect BUNDLE|verify BUNDLE [--release RELEASE]|stage BUNDLE|plan-install RELEASE|install-candidate|install-candidate-hang-test|authorize-local [--candidate ID --bundle-sha256 HASH --stable LABEL]");
            return 0;
        }
        if (arg!="--json" && !arg.contains('=') && n<args.size()) ++n;
    }
    auto opts=parse(args.first(n),{"--json"},{"--state-dir","--boot-dir","--modules-dir","--trial-feed-bin",
        "--trial-feed-unit","--watchdog-dev","--config-dir","--run-dir","--backend","--bootstate-tool","--raw-device"}).named;
    auto backend=opts.contains("--backend")?opts.at("--backend"):"auto";
    if (backend!="auto" && backend!="none" && backend!="raw") throw UsageError("invalid OTA backend");
    args=args.subspan(n);
    if (args.empty()) throw UsageError("missing OTA command");
    auto cmd=args.front();
    bool machine=opts.contains("--json");
    if (cmd=="authorize-local") return authorize_local(opts,args.subspan(1));
    if (cmd=="inspect" || cmd=="verify") return bundle_query(args,machine);
    if (cmd=="audit-offline" && args.size()==2 && !args[1].starts_with('-')) {
        print_json(storage::offline(args[1]));
        return 0;
    }
    auto dir=query_path(opts,"--state-dir","EAIDK_OTA_STATE","/var/lib/eaidk-ota");
    if (cmd=="known-good") {
        if (args.size()!=4 || args[2]!="--bundle-sha256" || args[3].size()!=64 ||
            args[3].find_first_not_of("0123456789abcdef")!=string::npos) throw UsageError("expected action --bundle-sha256 HASH");
        auto action=args[1];
        if (action!="preview" && action!="prepare" && action!="cancel-unarmed" && action!="arm" &&
            action!="health" && action!="commit" && action!="rollback") throw UsageError("invalid known-good action");
        if (backend!="raw" || opts.contains("--raw-device") || opts.contains("--bootstate-tool") ||
            opts.contains("--trial-feed-bin") || opts.contains("--trial-feed-unit") || opts.contains("--watchdog-dev")) return 3;
        auto boot=query_path(opts,"--boot-dir","EAIDK_OTA_BOOT","/boot");
        auto modules=query_path(opts,"--modules-dir","EAIDK_OTA_MODULES","/lib/modules");
        try { if (!arm_platform(opts,dir,boot,modules)) return 3; }
        catch (const std::exception &) { return 3; }
        string pin(args[3]);
        KnownBundle known{dir/("known-good-"+pin+".tar.zst"),dir,pin};
        if (action=="health") return ota_health(opts,dir,boot,modules,{},&known);
        if (action=="commit") return known_commit(opts,dir,boot,modules,known);
        if (action=="rollback") return rollback(opts,dir,boot,modules,&known);
        auto mode=action=="arm"?Preparation::arm_prepared:action=="cancel-unarmed"?Preparation::cancel_unarmed:
                  action=="prepare"?Preparation::persist:Preparation::preview;
        auto result=known_good_prepare(opts,dir,boot,modules,known.file,known.scratch,pin,mode);
        print_json({{"action",action},{"bundle_sha256",pin},{"arm_boot_id",result.value("arm_boot_id",string{})},
                    {"state",result.value("state",string("PREVIEW"))}});
        return 0;
    }
    if (cmd=="prune-staging") return prune_staging(dir,query_path(opts,"--boot-dir","EAIDK_OTA_BOOT","/boot"),
        query_path(opts,"--modules-dir","EAIDK_OTA_MODULES","/lib/modules"),args.subspan(1),machine);
    if (cmd=="inventory" || cmd=="audit" || cmd=="prune-kernels") {
        if (cmd=="prune-kernels" && args.size()==3 && (args[1]=="--yes" || args[2]=="--yes")) {
            auto id=args[1]=="--yes"?args[2]:args[1];
            if (id.starts_with('-')) throw UsageError("explicit release required");
            if (backend=="none" || (opts.contains("--raw-device") && opts.at("--raw-device")!="/dev/mmcblk2") ||
                opts.contains("--bootstate-tool") || opts.contains("--trial-feed-bin") ||
                opts.contains("--trial-feed-unit") || opts.contains("--watchdog-dev")) return 3;
            try {
                print_json(retire(opts,dir,query_path(opts,"--boot-dir","EAIDK_OTA_BOOT","/boot"),
                    query_path(opts,"--modules-dir","EAIDK_OTA_MODULES","/lib/modules"),string(id)));
                return 0;
            } catch (const std::exception &e) {
                print_json({{"ok",false},{"error",e.what()}});
                return 1;
            }
        }
        bool preview=cmd=="prune-kernels" && args.size()==2 && !args[1].starts_with('-');
        if (args.size()!=1 && !preview) throw UsageError("unexpected inventory arguments");
        json graph;
        try {
            auto state=snapshot(dir);
            if (!fs::is_regular_file(fs::symlink_status(dir/"state.json")))
                throw std::runtime_error("missing or unsafe OTA state");
            auto boot=query_path(opts,"--boot-dir","EAIDK_OTA_BOOT","/boot");
            auto modules=query_path(opts,"--modules-dir","EAIDK_OTA_MODULES","/lib/modules");
            graph=storage::live_inventory(boot,modules,state,live_checks().kernel);
            if (preview) {
                string id(args[1]);
                auto plan=retirement_plan(graph,id,read_file(storage::checked(boot,"extlinux/extlinux.conf"),65536),modules);
                graph=json{{"release",id},{"unlink",plan.unlink},{"modules",(modules/id).string()},
                           {"protected",graph.at("protected")},{"dry_run",true}};
            }
            if (absent(dir/"state.json") || snapshot(dir)!=state) throw std::runtime_error("OTA state changed");
        } catch (const std::exception &e) {
            print_json({{"ok",false},{"error",e.what()}});
            return 1;
        }
        print_json(graph);
        return 0;
    }
    if (cmd=="plan-install" && args.size()==2 && !args[1].starts_with('-'))
        return plan_query(dir,query_path(opts,"--boot-dir","EAIDK_OTA_BOOT","/boot"),
            query_path(opts,"--modules-dir","EAIDK_OTA_MODULES","/lib/modules"),string(args[1]),machine);
    if (cmd=="stage" && args.size()==2 && !args[1].starts_with('-')) return stage(dir,args[1]);
    if (cmd=="health") {
        if (backend=="none" || (opts.contains("--raw-device") && opts.at("--raw-device")!="/dev/mmcblk2") ||
            opts.contains("--bootstate-tool") || opts.contains("--trial-feed-bin") ||
            opts.contains("--trial-feed-unit") || opts.contains("--watchdog-dev")) return 3;
        return ota_health(opts,dir,query_path(opts,"--boot-dir","EAIDK_OTA_BOOT","/boot"),
            query_path(opts,"--modules-dir","EAIDK_OTA_MODULES","/lib/modules"),args.subspan(1));
    }
    if (args.size()!=1) throw UsageError("invalid OTA arguments");
    if (cmd=="install-trial-feed") return install_feeder();
    if (cmd=="arm" || cmd=="try" || cmd=="commit" || cmd=="recover-commit" || cmd=="rollback") {
        if (backend=="none" || (opts.contains("--raw-device") && opts.at("--raw-device")!="/dev/mmcblk2") ||
            opts.contains("--bootstate-tool") || opts.contains("--trial-feed-bin") ||
            opts.contains("--trial-feed-unit") || opts.contains("--watchdog-dev")) return 3;
        auto boot=query_path(opts,"--boot-dir","EAIDK_OTA_BOOT","/boot");
        auto modules=query_path(opts,"--modules-dir","EAIDK_OTA_MODULES","/lib/modules");
        if (cmd=="rollback") return rollback(opts,dir,boot,modules);
        if (cmd=="commit" || cmd=="recover-commit") return commit(opts,dir,boot,modules,cmd=="recover-commit");
        return arm(opts,dir,boot,modules);
    }
    if (cmd=="install-candidate" || cmd=="install-candidate-hang-test") {
        if (backend=="none" || (opts.contains("--raw-device") && opts.at("--raw-device")!="/dev/mmcblk2")) return 3;
        return install_candidate(opts,dir,query_path(opts,"--boot-dir","EAIDK_OTA_BOOT","/boot"),
            query_path(opts,"--modules-dir","EAIDK_OTA_MODULES","/lib/modules"),cmd!="install-candidate");
    }
    if (cmd=="history") history(dir,machine);
    else if (cmd=="status") status(dir,query_path(opts,"--boot-dir","EAIDK_OTA_BOOT","/boot"),backend,
        opts.contains("--raw-device")?opts.at("--raw-device"):"/dev/mmcblk2",machine);
    else throw UsageError("unknown OTA command");
    return std::cout.flush()?0:1;
}
}
