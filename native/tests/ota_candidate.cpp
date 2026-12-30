#include "ota_bundle.hpp"
#include <unistd.h>
using namespace eaidk;
using namespace eaidk::update;
static int step,fail;
static bool fault() {
    if (!fail || ++step!=std::abs(fail)) return false;
    if (fail<0) _exit(77);
    errno=step==1?ENOSPC:EIO;
    return true;
}
extern "C" ssize_t __real_write(int,const void *,size_t);
extern "C" int __real_fsync(int);
extern "C" int __real_renameat(int,const char *,int,const char *);
extern "C" ssize_t __wrap_write(int fd,const void *p,size_t n) {return fault()?-1:__real_write(fd,p,n);}
extern "C" int __wrap_fsync(int fd) {return fault()?-1:__real_fsync(fd);}
extern "C" int __wrap_renameat(int a,const char *b,int c,const char *d) {return fault()?-1:__real_renameat(a,b,c,d);}
int main(int argc,char **argv) {
    if (argc!=3) return 2;
    try {
        Path boot=argv[1];
        auto request=document(boot/"plan");
        auto action=std::string_view(argv[2]);
        if (action=="files") {
            auto base=boot.parent_path();
            print_json(known_good_files(boot,base/"modules",base/"bundle.tar.zst",base/"scratch",
                                        request.at("state"),request.at("pin"),request.at("append"),request.at("uuid")));
            return 0;
        }
        if (action=="known-good") {
            print_json(known_good_menu(boot,request,request.at("id"),request.at("hash"),request.at("uuid"),
                                       read_file(boot/"original")));
            return 0;
        }
        auto c=candidate(boot,request,request.at("id"),request.at("hash"),request.at("uuid"),request.at("hang"));
        if (action.starts_with("promote:")) {
            auto plan=promotion(c,read_file(boot/"original"));
            fail=std::stoi(std::string(action.substr(8)));
            plan.publish();
            fail=0;
        } else if (action=="verify") c.verify();
        else {
            fail=std::stoi(argv[2]);
            c.publish();
            fail=0;
        }
        print_json(c.identity);
        return 0;
    } catch (const std::exception &) {return 1;}
}
