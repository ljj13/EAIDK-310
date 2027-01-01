#include "io.hpp"
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <openssl/evp.h>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

namespace eaidk {
[[noreturn]] static void fail(const char *op) {
    throw std::system_error(errno, std::generic_category(), op);
}
Fd::Fd(int value) : fd(value) { if (fd < 0) fail("open"); }
Fd::~Fd() { if (fd >= 0) ::close(fd); }
void Fd::close_checked() {
    // Linux releases the descriptor even on a late I/O error. Never retry it.
    if (::close(std::exchange(fd, -1))) fail("close");
}
void require_root() {
    if (getuid() != 0 || geteuid() != 0) throw std::runtime_error("root required");
}
static void regular(int fd) {
    struct stat s{};
    if (fstat(fd, &s)) fail("fstat");
    if (!S_ISREG(s.st_mode)) throw std::runtime_error("not regular");
}
Fd lock(const Path &path) {
    Fd f(open(path.c_str(), O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC|O_RDWR|O_CREAT, 0600));
    regular(f.get());
    if (flock(f.get(), LOCK_EX|LOCK_NB)) fail("lock");
    return f;
}
static void stream(const Path &path, uint64_t remaining, auto consume) {
    Fd f(open(path.c_str(), O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC|O_RDONLY));
    regular(f.get());
    std::array<char, 16384> buf;
    for (;;) {
        auto n = read(f.get(), buf.data(), buf.size());
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) fail("read");
        if (!n) return;
        auto len = static_cast<size_t>(n);
        if (len > remaining) throw std::length_error("file limit exceeded");
        remaining -= len;
        consume(buf.data(), len);
    }
}
std::string read_file(const Path &path, size_t limit) {
    std::string out;
    stream(path, limit, [&](const char *p, size_t n) { out.append(p, n); });
    return out;
}
Sha256::Sha256() {
    if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1)
        throw std::runtime_error("SHA256 init");
}
void Sha256::update(const char *p, size_t n) {
    if (!ctx || EVP_DigestUpdate(ctx.get(), p, n) != 1) throw std::runtime_error("SHA256 update");
}
std::string Sha256::finish() {
    std::array<unsigned char, 32> digest;
    if (!ctx || EVP_DigestFinal_ex(ctx.get(), digest.data(), nullptr) != 1) throw std::runtime_error("SHA256 final");
    ctx.reset();
    constexpr auto hex = "0123456789abcdef";
    std::string out;
    for (auto b : digest) { out += hex[b >> 4]; out += hex[b & 15]; }
    return out;
}
std::string sha256(const Path &path, uint64_t limit) {
    Sha256 digest;
    stream(path, limit, [&](const char *p, size_t n) { digest.update(p,n); });
    return digest.finish();
}
void replace_file(const Path &path, std::string_view data) {
    Fd parent(open(path.has_parent_path() ? path.parent_path().c_str() : ".", O_CLOEXEC|O_DIRECTORY|O_NOFOLLOW));
    const auto name = path.filename();
    struct stat s{};
    if (fstatat(parent.get(), name.c_str(), &s, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISREG(s.st_mode) || s.st_nlink != 1) throw std::runtime_error("unsafe destination");
    } else if (errno != ENOENT) fail("destination");
    uint64_t nonce;
    if (getrandom(&nonce, sizeof nonce, GRND_NONBLOCK) != sizeof nonce) throw std::runtime_error("getrandom");
    auto tmp = ".eaidk-" + std::to_string(nonce);
    Fd f(openat(parent.get(), tmp.c_str(), O_WRONLY|O_CLOEXEC|O_CREAT|O_EXCL, 0600));
    try {
        while (!data.empty()) {
            auto n = write(f.get(), data.data(), data.size());
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) fail("write");
            if (!n) throw std::runtime_error("zero write");
            data.remove_prefix(static_cast<size_t>(n));
        }
        if (fsync(f.get())) fail("file sync");
        f.close_checked();
        if (renameat(parent.get(), tmp.c_str(), parent.get(), name.c_str())) fail("rename");
    } catch (...) {
        unlinkat(parent.get(), tmp.c_str(), 0);
        throw;
    }
    if (fsync(parent.get())) fail("directory sync");
}
}
