// Independent ELF store. Never invoke code or load configuration from a slot.
#include "io.hpp"
#include <cstring>
#include <elf.h>
#include <fcntl.h>
#include <iostream>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace eaidk;
using std::string;
namespace fs=std::filesystem;
constexpr size_t limit=64*1024*1024;
void check(bool ok,const char *why) {
    if (!ok) throw std::runtime_error(why);
}
bool pin(const string &id) {
    return id.size()==64 && id.find_first_not_of("0123456789abcdef")==string::npos;
}
string hash(std::string_view bytes) {
    Sha256 h;
    h.update(bytes.data(),bytes.size());
    return h.finish();
}
void trusted(const Path &path,mode_t mode=0) {
    struct stat st{};
    check(!lstat(path.c_str(),&st) && st.st_uid==geteuid() && !(st.st_mode&0022) &&
          (mode ? S_ISREG(st.st_mode) && st.st_nlink==1 && (st.st_mode&07777)==mode : S_ISDIR(st.st_mode)),
          "unsafe store object");
}
Fd directory(const Path &path) {
    trusted(path);
    return Fd(open(path.c_str(),O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
}
void durable(const Fd &fd) { check(!fsync(fd.get()),"sync failed"); }
void verify(const Path &dir,const string &id) {
    check(pin(id),"invalid pin");
    trusted(dir);
    trusted(dir/"manifest",0600);
    trusted(dir/"eaidk",0755);
    check(read_file(dir/"manifest",65)==id+"\n" && sha256(dir/"eaidk",limit)==id,"slot mismatch");
}
void install(const Path &root,const Path &source,const string &id) {
    auto data=read_file(source,limit);
    Elf64_Ehdr header{};
    check(data.size()>=sizeof header && hash(data)==id,"bad candidate pin");
    std::memcpy(&header,data.data(),sizeof header);
#ifdef __aarch64__
    constexpr auto machine=EM_AARCH64;
#else
    constexpr auto machine=EM_X86_64;
#endif
    check(!std::memcmp(header.e_ident,ELFMAG,SELFMAG) && header.e_ident[EI_CLASS]==ELFCLASS64 &&
          header.e_ident[EI_DATA]==ELFDATA2LSB && header.e_machine==machine &&
          (header.e_type==ET_EXEC || header.e_type==ET_DYN) && header.e_entry,"wrong ELF");
    auto tmp=root/".install";
    if (mkdir(tmp.c_str(),0755)) check(errno==EEXIST,"mkdir failed");
    auto dir=directory(tmp);
    check(!fchmod(dir.get(),0755),"slot mode");
    replace_file(tmp/"eaidk",data);
    Fd file(open((tmp/"eaidk").c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC));
    check(!fchmod(file.get(),0755),"executable mode");
    durable(file);
    file.close_checked();
    replace_file(tmp/"manifest",id+"\n");
    verify(tmp,id);
    durable(dir);
    check(!renameat2(AT_FDCWD,tmp.c_str(),AT_FDCWD,(root/id).c_str(),RENAME_NOREPLACE),"slot publish failed");
}
struct State {
    string current="-",previous="-";
    string encode() const {
        auto body=current+"\n"+previous+"\n";
        return body+hash(body)+"\n";
    }
};
State load(const Path &file) {
    if (fs::symlink_status(file).type()==fs::file_type::not_found) return {};
    trusted(file,0600);
    auto text=read_file(file,195);
    State s{text.substr(0,64),text.substr(65,text.find('\n',65)-65)};
    check(pin(s.current) && (s.previous=="-" || pin(s.previous)) && s.current!=s.previous &&
          s.encode()==text,"invalid selection");
    return s;
}
void remove_slot(const Path &dir) {
    auto fd=directory(dir);
    for (auto name:{"eaidk","manifest"}) {
        if (unlinkat(fd.get(),name,0)) check(errno==ENOENT,"slot cleanup failed");
    }
    durable(fd);
    check(!rmdir(dir.c_str()),"unexpected slot contents");
}
}

int main(int argc,char **argv) try {
    check(argc>=3 && argc<=5 && geteuid()==getuid() && getegid()==getgid(),"expected STORE ACTION [SOURCE] [SHA256]");
    Path root(argv[1]);
    check(root.is_absolute() && root!="/" && root==fs::canonical(root),"invalid store path");
    if (!geteuid()) for (auto p=root.parent_path();;p=p.parent_path()) {
        trusted(p);
        if (p=="/") break;
    }
    auto guard=directory(root);
    check(!flock(guard.get(),LOCK_EX|LOCK_NB),"store busy");
    umask(0022);
    auto selection=root/"selection",link=root/"eaidk";
    auto state=load(selection);
    string op=argv[2],id=argc>=4?argv[argc-1]:"";
    if (argc>=4) check(pin(id),"invalid SHA256");
    auto linked=[&]{return fs::is_symlink(link) && fs::read_symlink(link)==Path(state.current)/"eaidk";};
    if (op=="list" && argc==3) {
        std::cout<<"current="<<state.current<<"\nprevious="<<state.previous<<"\nlinked="<<linked()<<'\n';
        for (auto &entry:fs::directory_iterator(root)) {
            auto name=entry.path().filename().string();
            if (pin(name) && fs::is_directory(entry.symlink_status())) std::cout<<"installed="<<name<<'\n';
        }
    } else if (op=="install" && argc==5) {
        install(root,argv[3],id);
    } else if (op=="verify" && argc==4) {
        verify(root/id,id);
    } else if (op=="check" && argc==3) {
        check(linked(),"activation link mismatch");
        verify(root/state.current,state.current);
        if (state.previous!="-") verify(root/state.previous,state.previous);
    } else if (op=="remove" && argc==4) {
        check(linked() && id!=state.current && id!=state.previous,"protected slot or pending activation");
        verify(root/state.current,state.current);
        remove_slot(root/id);
    } else if ((op=="activate" || op=="rollback" || op=="repair") && argc==4) {
        verify(root/id,id);
        auto type=fs::symlink_status(link).type();
        check(type==fs::file_type::symlink || type==fs::file_type::not_found,"not an activation link");
        if (op=="activate") {
            if (state.current!="-") {
                check(linked() && id!=state.current,"repair first or already active");
                verify(root/state.current,state.current);
            } else check(type==fs::file_type::not_found,"missing selection");
            state={id,state.current};
        } else if (op=="rollback") {
            check(id==state.previous,"not previous");
            state={id,"-"}; // Never nominate the broken slot as a fallback.
        } else check(id==state.current,"not selected");
        // Selection is durable first. A crash before rename requires explicit repair.
        auto next=root/".next";
        if (fs::is_symlink(next)) fs::remove(next);
        fs::create_symlink(Path(id)/"eaidk",next);
        if (op!="repair") replace_file(selection,state.encode());
        check(!rename(next.c_str(),link.c_str()),"activation rename failed");
        durable(guard);
        check(linked(),"activation readback");
    } else throw std::runtime_error("invalid operation");
    durable(guard);
    return std::cout.flush()?0:1;
} catch (const std::exception &e) {
    std::cerr<<"eaidk-versions: "<<e.what()<<'\n';
    return 1;
}
