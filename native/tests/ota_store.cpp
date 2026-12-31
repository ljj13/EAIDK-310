#include "ota_store.hpp"
#include <iostream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace eaidk::update;
namespace fs = std::filesystem;
using eaidk::Path;
static int step, target, fault;
static bool inject() {
    if (!target || ++step != target) return false;
    if (!fault) _exit(86);
    errno = fault;
    return true;
}
extern "C" {
ssize_t __real_write(int,const void *,size_t);
int __real_fsync(int);
int __real_renameat(int,const char *,int,const char *);
int __real_unlink(const char *);
ssize_t __wrap_write(int fd,const void *buf,size_t n) {
    return inject() ? -1 : __real_write(fd,buf,n);
}
int __wrap_fsync(int fd) { return inject() ? -1 : __real_fsync(fd); }
int __wrap_renameat(int a,const char *b,int c,const char *d) {
    return inject() ? -1 : __real_renameat(a,b,c,d);
}
int __wrap_unlink(const char *p) { return inject() ? -1 : __real_unlink(p); }
}
static void require(bool ok) { if (!ok) throw std::runtime_error("OTA store invariant failed"); }
static void private_metadata(const Path &file) {
    struct stat st{};
    require(lstat(file.c_str(), &st)==0 && S_ISREG(st.st_mode) && st.st_nlink==1 &&
            st.st_uid==geteuid() && (st.st_mode & 07777)==0600);
}
static void rejects(auto fn) {
    try { fn(); } catch (const std::exception &) { return; }
    throw std::runtime_error("expected refusal");
}
static void child(const Path &dir, int index, int error) {
    pid_t pid = fork();
    require(pid >= 0);
    if (!pid) {
        Store store(dir);
        target = index;
        fault = error;
        try { store.publish({{"state","STAGED"}}, {{"action","stage"}}); }
        catch (const std::exception &) { _exit(step == index ? 87 : 88); }
        _exit(89);
    }
    int result = 0;
    require(waitpid(pid,&result,0) == pid && WIFEXITED(result) && WEXITSTATUS(result) == (error ? 87 : 86));
}
int main() {
    char name[] = "/tmp/ota-store-XXXXXX";
    require(mkdtemp(name) != nullptr);
    Path root(name), dir = root/"state";
    try {
        for (int error : {0,EIO,ENOSPC}) {
            // 3 atomic files x (write, sync, rename, parent sync), two durability
            // barriers, unlink, final sync. Crash before each syscall in turn.
            for (int i=1;i<=16;++i) {
                child(dir,i,error);
                bool durable_intent = i >= 4;
                if (fs::exists(dir/".metadata-intent")) rejects([&]{ snapshot(dir); });
                for (int pass=0;pass<2;++pass) {
                    Store store(dir);
                    require(store.read().at("state") == (durable_intent ? "STAGED" : "IDLE"));
                    if (durable_intent) private_metadata(dir/"state.json");
                    int count = 0;
                    for (auto &file : fs::directory_iterator(dir/"history")) {
                        if (file.path().extension() != ".json") continue;
                        ++count;
                        private_metadata(file.path());
                        auto e = document(file.path());
                        require(e.at("from")=="IDLE" && e.at("to")=="STAGED" && e.at("action")=="stage");
                    }
                    require(count == int(durable_intent));
                }
                fs::remove_all(dir);
            }
        }
        {
            Store store(dir);
            rejects([&]{ Store concurrent(dir); });
            for (int i=0;i<10;++i) store.publish({{"state","STAGED"}}, {{"n",i}});
            require(std::distance(fs::directory_iterator(dir/"history"),fs::directory_iterator{})==10);
            // A legacy readable snapshot must not dictate the next transaction's mode.
            require(chmod((dir/"state.json").c_str(),0644)==0);
            const auto mask=umask(0);
            store.publish({{"state","COMMITTED"}}, {{"action","commit"}});
            umask(mask);
            private_metadata(dir/"state.json");
            require(store.read().at("state")=="COMMITTED");
            for (auto &file : fs::directory_iterator(dir/"history")) private_metadata(file.path());
            rejects([&]{ store.publish({{"state","INVALID"}},json::object()); });
        }
        for (auto text : {"{", "{\"state\":\"IDLE\",\"state\":\"ARMED\"}", "[]", "{\"state\":1}"}) {
            eaidk::replace_file(dir/"state.json",text);
            rejects([&]{ Store bad(dir); });
        }
        fs::remove_all(dir);
        child(dir,4,0);
        eaidk::replace_file(dir/"state.json", R"({"state":"COMMITTED"})");
        rejects([&]{ Store divergent(dir); });
        fs::remove(dir/"state.json");
        eaidk::replace_file(dir/".metadata-intent",R"({"body":"{}","sha256":"x"})");
        rejects([&]{ Store damaged(dir); });
        fs::remove_all(dir);
        fs::create_directory_symlink(root,dir);
        rejects([&]{ Store link(dir); });
        fs::remove_all(root);
        std::cout << "48 metadata faults, double recovery, lock and integrity checks passed\n";
    } catch (...) { fs::remove_all(root); throw; }
}
