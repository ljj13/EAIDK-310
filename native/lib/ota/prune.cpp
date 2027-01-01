#include "ota_retire.hpp"
#include "ota_cleanup.hpp"
#include "ota_metadata.hpp"
#include <unistd.h>
#include <optional>
#include <sys/random.h>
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
void barrier(const Path &p) {
    Fd fd(open(p.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
    check(!fsync(fd.get()));
}
string digest(const string &data) {
    Sha256 hash;
    hash.update(data.data(),data.size());
    return hash.finish();
}
void parents(const Path &dir,const Path &boot,const Path &modules) {
    if (dir=="/var/lib/eaidk-ota") {
        require_root();
        check(boot=="/boot" && modules=="/lib/modules");
    }
    for (auto p=dir.parent_path();p!="/";p=p.parent_path()) {
        struct stat st{};
        check(!lstat(p.c_str(),&st) && S_ISDIR(st.st_mode) && (st.st_uid==0 || st.st_uid==geteuid()) &&
              (!(st.st_mode&0022) || (st.st_mode&S_ISVTX)));
    }
}
// The state file itself is never rewritten. The exclusive Store lock protects
// initial selection; the intent freezes it across crashes (mtime changes on unlink).
json execute(const Path &dir,const Path &boot,const Path &modules,const json &state,const json &graph,size_t keep) {
    constexpr size_t cap=24*1024*1024;
    auto path=dir/".prune-intent",root=dir/"staging";
    auto binding=digest(json::array({state,graph,keep,boot.string(),modules.string()}).dump());
    if (!fs::exists(path)) {
        auto plan=preview(root,state,graph,keep);
        plan["executed"]=true;
        plan["status"]="PASS";
        if (plan.at("planned_removals").empty()) return plan;
        if (dir=="/var/lib/eaidk-ota") check(!graph.is_null());
        json trees=json::object();
        size_t budget=16*1024*1024;
        for (auto &item:plan.at("planned_removals")) {
            auto name=item.at("release").get<string>();
            auto tree=tree_manifest(root/name);
            check(tree.size()<=budget);
            budget-=tree.size();
            trees[name]=std::move(tree);
        }
        uint64_t nonce;
        check(getrandom(&nonce,sizeof nonce,GRND_NONBLOCK)==sizeof nonce);
        json record{{"binding",binding},{"plan",plan},{"trees",std::move(trees)},{"at",utc()},{"nonce",nonce}};
        auto body=record.dump();
        check(body.size()<=cap);
        (void)parse_document(body);
        replace_file(path,digest(body)+"\n"+body);
    }
    barrier(dir);
    auto data=read_file(path,cap+65);
    check(data.size()>65 && data[64]=='\n' && digest(data.substr(65))==data.substr(0,64));
    auto record=parse_document(std::string_view(data).substr(65));
    check(record.at("binding")==binding);
    auto plan=record.at("plan");
    auto current=preview(root,state,graph,0);
    check(current.at("protection_reasons")==plan.at("protection_reasons"));
    std::set<string> surviving;
    for (auto &item:current.at("planned_removals")) surviving.insert(item.at("release").get<string>());
    for (auto &name:plan.at("kept")) check(surviving.erase(name.get<string>())==1);
    for (auto &name:surviving) check(record.at("trees").contains(name));
    auto verify=[&]{check(snapshot(dir)==state && inventory_for(state,boot,modules)==graph);};
    verify();
    auto names=json::array();
    uint64_t freed=0;
    for (auto &item:plan.at("planned_removals")) {
        auto name=item.at("release").get<string>();
        check(!name.empty() && !name.starts_with('.') && name==Path(name).filename() && !name.contains('\0'));
        erase_tree(root/name,record.at("trees").at(name).get_ref<const string &>());
        names.push_back(name);
        freed+=item.at("bytes").get<uint64_t>();
    }
    verify();
    json event{{"at",record.at("at")},{"from",state.at("state")},{"to",state.at("state")},
               {"action","prune-staging"},{"removed",names},{"freed_bytes",freed}};
    auto stamp=record.at("at").get<string>();
    check(stamp.size()==25 && stamp.find_first_not_of("0123456789T:+-")==stamp.npos);
    stamp.erase(19);
    std::erase(stamp,'-');
    std::erase(stamp,':');
    auto entry=dir/"history"/(stamp+"Z-"+data.substr(0,24)+"-prune-staging.json");
    auto text=event.dump()+"\n";
    if (fs::symlink_status(entry).type()==fs::file_type::not_found) replace_file(entry,text);
    check(read_file(entry)==text);
    barrier(dir/"history");
    check(!unlink(path.c_str()));
    barrier(dir);
    plan["removed"]=names.size();
    plan["freed_bytes"]=freed;
    return plan;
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
    for (auto &item:items) std::cout<<(plan.at("executed")==true?"  planned: ":"  would remove: ")<<item.at("release").get<string>()<<" ("<<item.at("bytes")<<" bytes)\n";
    if (plan.at("status")=="DRYRUN") std::cout<<"PRUNE_STAGING=DRYRUN planned="<<items.size()<<" re-run with --yes to execute\n";
    else std::cout<<"PRUNE_STAGING=PASS removed="<<plan.at("removed")<<" freed_bytes="<<plan.at("freed_bytes")<<"\n";
}
}
int prune_staging(const Path &dir,const Path &boot,const Path &modules,Args args,bool machine) {
    auto opts=parse(args,{"--yes"}, {"--keep"});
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
        check(dir.is_absolute() && dir.has_filename() && dir==fs::weakly_canonical(dir));
        std::optional<Store> store;
        if (opts.named.contains("--yes")) {
            parents(dir,boot,modules);
            store.emplace(dir,Store::Mode::prune);
        } else check(!fs::exists(dir/".prune-intent"));
        auto root=dir/"staging";
        for (auto &p:{root,dir/"history",dir/"state.json"}) check(!fs::is_symlink(p));
        auto missing=!fs::exists(dir/"state.json");
        check(!missing || !fs::exists(root));
        auto state=snapshot(dir);
        if (state.at("state")!="COMMITTED" && state.at("state")!="IDLE") return 5;
        auto graph=inventory_for(state,boot,modules);
        auto plan=store?execute(dir,boot,modules,state,graph,keep):preview(root,state,graph,keep);
        check(missing?(!fs::exists(dir/"state.json") && !fs::exists(root)):snapshot(dir)==state);
        if (machine) print_json(plan); else show(plan,keep);
        return std::cout.flush()?0:1;
    } catch (const std::exception &e) {log_error(e.what()); return 1;}
}
}
