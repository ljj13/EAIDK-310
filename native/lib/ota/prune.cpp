#include "ota_retire.hpp"
#include "ota_health.hpp"
#include "boot_files.hpp"
#include <algorithm>
#include <charconv>
#include <fcntl.h>
#include <iostream>
#include <sys/stat.h>

namespace eaidk::update {
namespace {
namespace fs=std::filesystem;
using std::string;
void check(bool ok) {
    if (!ok || interrupted()) throw std::runtime_error("unsafe staging inventory or cancelled");
}
auto mount(const Path &p) {
    struct statx info{};
    check(!statx(AT_FDCWD,p.c_str(),AT_SYMLINK_NOFOLLOW,STATX_MNT_ID,&info) && (info.stx_mask&STATX_MNT_ID));
    return info.stx_mnt_id;
}
string trim(string value) {
    constexpr auto spaces=" \t\r\n\v\f";
    value.erase(0,value.find_first_not_of(spaces));
    value.erase(value.find_last_not_of(spaces)+1);
    return value;
}
uint64_t bytes(const Path &tree,size_t &budget) {
    uint64_t total=0;
    auto volume=mount(tree);
    for (fs::recursive_directory_iterator it(tree),end;it!=end;++it) {
        check(budget && it.depth()<64 && !it->is_symlink() && mount(it->path())==volume);
        --budget;
        if (it->is_directory()) continue;
        check(it->is_regular_file() && it->hard_link_count()==1);
        auto size=it->file_size();
        check(size<=2ULL*1024*1024*1024-total);
        total+=size;
    }
    return total;
}
json inventory_for(const json &state,const Path &boot,const Path &modules) {
    if (state.at("state")!="COMMITTED") return nullptr;
    check(state.contains("release") && !state.at("release").get<string>().empty());
    if (!state.contains("commit_boot_id") || state.at("commit_boot_id").is_null() || state.at("commit_boot_id")=="")
        return nullptr;
    auto graph=storage::live_inventory(boot,modules,state,live_checks().kernel);
    check(graph.at("stable")==state.at("release") && graph.at("running")==graph.at("stable"));
    graph.erase("available_bytes");
    return graph;
}
bool stale_previous(const json &state,const json &graph) {
    if (graph.is_null() || !state.contains("previous_release") || state.at("previous_release").is_null()) return false;
    auto prior=state.at("commit_boot_id").get<string>();
    auto now=trim(read_file("/proc/sys/kernel/random/boot_id",64));
    auto valid=[](const string &v){return v.size()==36 && v.find_first_not_of("0123456789abcdef-")==v.npos;};
    if (!valid(prior) || !valid(now) || prior==now) return false;
    for (auto &name:graph.at("installed")) if (name==state.at("previous_release")) return false;
    for (auto &roles:graph.at("protected")) for (auto &role:roles) if (role=="PREVIOUS") return true;
    return false;
}
json preview(const Path &root,const json &state,const json &graph,size_t keep) {
    auto reasons=json::object(),kept=json::array(),protected_names=json::array(),plan=json::array();
    auto stale=stale_previous(state,graph);
    std::vector<std::pair<fs::file_time_type,string>> candidates;
    size_t visited=0,budget=262144;
    if (fs::exists(root)) {
        auto volume=mount(root.parent_path());
        check(mount(root)==volume && fs::is_directory(root));
        for (auto &entry:fs::directory_iterator(root)) {
            const auto &p=entry.path();
            auto name=p.filename().string();
            check(++visited<=4096 && !entry.is_symlink() && mount(p)==volume);
            if (!entry.is_directory() || name.starts_with('.')) continue;
            check(storage::checked(root,name)==p);
            auto why=json::array();
            for (auto key:{"release","previous_release","candidate_label"}) {
                if (stale && std::string_view(key)=="previous_release") continue;
                if (state.contains(key) && state.at(key)==name) why.push_back(string("state.")+key);
            }
            if (!graph.is_null() && graph.at("protected").contains(name))
                for (auto &role:graph.at("protected").at(name))
                    if (!role.get_ref<const string &>().starts_with("STATE:")) why.push_back(role);
            auto marker=storage::checked(p,".bundle.sha256");
            if (fs::exists(marker)) {
                check(fs::is_regular_file(marker) && mount(marker)==volume);
                auto hash=trim(read_file(marker,128));
                if (state.contains("bundle_sha256") && state.at("bundle_sha256")==hash) why.push_back("state.bundle_sha256");
            }
            if (!why.empty()) reasons[name]=why;
            else candidates.emplace_back(entry.last_write_time(),name);
        }
    }
    for (auto &item:reasons.items()) protected_names.push_back(item.key());
    std::ranges::sort(candidates,std::greater<>{});
    for (auto &[time,name]:candidates) {
        if (kept.size()<keep) kept.push_back(name);
        else plan.push_back({{"release",name},{"bytes",bytes(root/name,budget)}});
    }
    return {{"state",state.at("state")},{"status",plan.empty()?"PASS":"DRYRUN"},{"kept",kept},
            {"protected",protected_names},{"protection_reasons",reasons},{"planned_removals",plan},
            {"executed",false},{"removed",0},{"freed_bytes",0}};
}
void show(const json &plan,size_t keep) {
    std::cout<<"state: "<<plan.at("state").get<string>()<<"; keep "<<keep<<" newest staging bundle(s)\n";
    for (auto &[name,reasons]:plan.at("protection_reasons").items()) {
        std::cout<<"  protected: "<<name<<" (";
        for (size_t i=0;i<reasons.size();++i) std::cout<<(i?", ":"")<<reasons.at(i).get<string>();
        std::cout<<")\n";
    }
    for (auto &name:plan.at("kept")) std::cout<<"  kept: "<<name.get<string>()<<" (--keep)\n";
    auto &items=plan.at("planned_removals");
    for (auto &item:items) std::cout<<"  would remove: "<<item.at("release").get<string>()<<" ("<<item.at("bytes")<<" bytes)\n";
    if (!items.empty()) std::cout<<"PRUNE_STAGING=DRYRUN planned="<<items.size()<<" re-run with --yes to execute\n";
    else std::cout<<"PRUNE_STAGING=PASS removed=0 freed_bytes=0\n";
}
}
int prune_staging(const Path &dir,const Path &boot,const Path &modules,Args args,bool machine) {
    auto opts=parse(args,{}, {"--keep"});
    if (!opts.positional.empty()) throw UsageError("unexpected staging argument");
    size_t keep=1;
    if (opts.named.contains("--keep")) {
        auto &s=opts.named.at("--keep");
        if (s.starts_with('-')) return 1;
        auto end=s.data()+s.size();
        auto [ptr,ec]=std::from_chars(s.data(),end,keep);
        if (ptr!=end || ec!=std::errc{}) throw UsageError("invalid retention count");
    }
    try {
        check(dir.is_absolute() && dir!="/" && dir==fs::weakly_canonical(dir));
        auto root=dir/"staging";
        for (auto &p:{root,dir/"history",dir/"state.json"}) check(!fs::is_symlink(p));
        auto missing=!fs::exists(dir/"state.json");
        check(!missing || !fs::exists(root));
        auto state=snapshot(dir);
        if (state.at("state")!="COMMITTED" && state.at("state")!="IDLE") return 5;
        auto graph=inventory_for(state,boot,modules);
        auto plan=preview(root,state,graph,keep);
        check(missing?(!fs::exists(dir/"state.json") && !fs::exists(root)):snapshot(dir)==state);
        if (machine) print_json(plan); else show(plan,keep);
        return std::cout.flush()?0:1;
    } catch (const std::exception &e) {log_error(e.what()); return 1;}
}
}
