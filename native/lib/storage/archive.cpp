#include "bundle.hpp"
#include "boot_files.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zstd.h>

namespace eaidk::storage {
namespace {
using namespace std::string_view_literals;
using View=std::string_view;
constexpr size_t mib=1024*1024;
void check(bool ok,const char *reason) {
    if (!ok) throw std::runtime_error(reason);
}
// Exactly one frame. The digest covers the very bytes given to the decoder.
class Stream {
    Fd file;
    Sha256 hash;
    std::unique_ptr<ZSTD_DCtx,decltype(&ZSTD_freeDCtx)> ctx{ZSTD_createDCtx(),ZSTD_freeDCtx};
    std::array<char,65536> compressed{},plain{};
    ZSTD_inBuffer input{compressed.data(),0,0};
    View pending;
    size_t remaining=384*mib,bytes=0;
    bool done=false;
    bool fill() {
        while (pending.empty() && !done) {
            if (input.pos==input.size) {
                auto n=read(file.get(),compressed.data(),compressed.size());
                if (n<0 && errno==EINTR) continue;
                check(n>0,"short zstd input");
                input.size=static_cast<size_t>(n);
                input.pos=0;
                bytes+=input.size;
                check(bytes<=128*mib,"compressed size limit");
                hash.update(compressed.data(),input.size);
            }
            ZSTD_outBuffer out{plain.data(),plain.size(),0};
            auto before=input.pos;
            auto rc=ZSTD_decompressStream(ctx.get(),&out,&input);
            check(!ZSTD_isError(rc) && (out.pos || input.pos>before || !rc),"invalid zstd frame");
            done=!rc;
            check(out.pos<=remaining,"tar size limit");
            remaining-=out.pos;
            pending={plain.data(),out.pos};
        }
        return !pending.empty();
    }
public:
    explicit Stream(const Path &path):file(open(path.c_str(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC)) {
        struct stat st{};
        check(!fstat(file.get(),&st) && S_ISREG(st.st_mode) && st.st_size>0 && st.st_size<=128*1024*1024,"invalid archive file");
        check(ctx && !ZSTD_isError(ZSTD_DCtx_setParameter(ctx.get(),ZSTD_d_windowLogMax,25)),"zstd window limit");
    }
    void take(size_t size,auto consume) {
        while (size) {
            check(fill(),"truncated tar");
            auto part=pending.substr(0,size);
            consume(part);
            pending.remove_prefix(part.size());
            size-=part.size();
        }
    }
    std::string block() {
        std::string data;
        take(512,[&](View part){data+=part;});
        return data;
    }
    std::string finish() {
        size_t padding=0;
        while (fill()) {
            padding+=pending.size();
            check(padding<=mib && pending.find_first_not_of('\0')==View::npos,"nonzero tar trailer");
            pending={};
        }
        char byte;
        check(padding>=512 && padding%512==0 && input.pos==input.size && read(file.get(),&byte,1)==0,"invalid archive trailer");
        return hash.finish();
    }
};
size_t octal(View field) {
    auto end=field.find_first_of("\0 "sv);
    check(end!=View::npos && field.find_first_not_of("\0 "sv,end)==View::npos,"tar numeric suffix");
    size_t result{};
    auto r=std::from_chars(field.data(),field.data()+end,result,8);
    check(r.ec==std::errc{} && r.ptr==field.data()+end,"invalid tar number");
    return result;
}
void write_chunk(int fd,View data) {
    while (!data.empty()) {
        auto n=write(fd,data.data(),data.size());
        if (n<0 && errno==EINTR) continue;
        check(n>0,"archive file write failed");
        data.remove_prefix(static_cast<size_t>(n));
    }
}
void validate(View name) {
    check(!name.empty() && name.size()<=512 && name.find_first_not_of(
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789/._+-@")==View::npos,"unsafe archive name");
    unsigned depth=0;
    for (;;) {
        auto pos=name.find('/');
        auto part=name.substr(0,pos);
        check(++depth<=40 && !part.empty() && part!="." && part!=".." && part.size()<=255,"unsafe archive component");
        if (pos==View::npos) return;
        name.remove_prefix(pos+1);
    }
}
}
// Deliberately only the project GNU tar dialect: explicit directories, regular
// files and GNU long names. No links, PAX overrides, sparse files or devices.
void Archive::extract(const Path &file) {
    Stream stream(file);
    constexpr auto prefix="eaidk310-linux-"sv;
    std::string top,longname;
    for (unsigned count=0;;++count) {
        check(count<20000,"too many tar headers");
        auto block=stream.block();
        if (block.find_first_not_of('\0')==block.npos) break;
        View h=block;
        check(h.substr(257,8)=="ustar  \0"sv && h.substr(157,100).find_first_not_of('\0')==h.npos &&
              h.substr(345).find_first_not_of('\0')==h.npos,"unsupported tar dialect");
        size_t sum=0;
        for (size_t i=0;i<512;++i) sum+=(i>=148 && i<156)?32u:static_cast<unsigned char>(h[i]);
        check(sum==octal(h.substr(148,8)),"tar checksum mismatch");
        auto size=octal(h.substr(124,12));
        auto type=h[156];
        auto name=block.substr(0,100);
        if (auto pos=name.find('\0');pos!=name.npos) {
            check(name.find_first_not_of('\0',pos)==name.npos,"tar name suffix");
            name.resize(pos);
        }
        auto padding=[&]{stream.take((512-size%512)%512,[](View data){
            check(data.find_first_not_of('\0')==data.npos,"tar file padding");
        });};
        if (type=='L') {
            check(longname.empty() && name=="././@LongLink" && size>101 && size<=514,"invalid long name");
            stream.take(size,[&](View data){longname+=data;});
            check(longname.back()=='\0',"unterminated long name");
            longname.pop_back();
            padding();
            continue;
        }
        if (!longname.empty()) {
            check(name==longname.substr(0,100),"long name mismatch");
            name=std::exchange(longname,{});
        }
        bool dir=type=='5';
        check(dir?(!size && name.ends_with('/')):(type=='0' && size<=96*mib),"unsupported tar member");
        if (dir) name.pop_back();
        validate(name);
        ++members;
        if (top.empty()) {
            check(dir && name.starts_with(prefix) && name.find('/')==name.npos,"invalid bundle root");
            release=name.substr(prefix.size());
            check(kernel_id(release),"invalid bundle release");
            top=name+"/";
            root=scratch/name;
        } else check(name.starts_with(top),"multiple bundle roots");
        auto path=scratch/name;
        if (dir) check(!mkdir(path.c_str(),0700),"missing parent or duplicate directory");
        else {
            Fd fd(open(path.c_str(),O_WRONLY|O_CLOEXEC|O_EXCL|O_CREAT|O_NOFOLLOW,0600));
            stream.take(size,[&](View data){write_chunk(fd.get(),data);});
            padding();
            files.insert(name.substr(top.size()));
        }
    }
    check(longname.empty() && files.contains("manifest.json"),"missing manifest or dangling long name");
    digest=stream.finish();
    auto sidecar=Path(file.string()+".sha256");
    if (std::filesystem::symlink_status(sidecar).type()!=std::filesystem::file_type::not_found) {
        auto text=read_file(sidecar,4096);
        check(text.substr(0,text.find_first_of(" \t\r\n"))==digest,"bundle sidecar mismatch");
        sidecar_verified=true;
    }
}
Archive::Archive(const Path &file,const Path &parent) {
    auto pattern=(parent/".eaidk-bundle-XXXXXX").string();
    check(mkdtemp(pattern.data())!=nullptr,"cannot create private bundle directory");
    scratch=pattern;
    try { extract(file); }
    catch (...) { std::filesystem::remove_all(scratch); throw; }
}
Archive::~Archive() {
    std::error_code ec;
    std::filesystem::remove_all(scratch,ec);
}
}
