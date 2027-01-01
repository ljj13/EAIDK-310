#pragma once
#include <filesystem>
#include <memory>
#include <openssl/evp.h>
#include <string_view>
#include <utility>

namespace eaidk {
using Path = std::filesystem::path;
class Fd {
    int fd;
public:
    explicit Fd(int value);
    ~Fd();
    Fd(const Fd &) = delete;
    Fd &operator=(const Fd &) = delete;
    Fd(Fd &&other) noexcept : fd(std::exchange(other.fd, -1)) {}
    int get() const noexcept { return fd; }
    void close_checked();
};
Fd lock(const Path &path);
std::string read_file(const Path &path, size_t limit = 1024*1024);
std::string sha256(const Path &path, uint64_t limit);
class Sha256 {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx{EVP_MD_CTX_new(), EVP_MD_CTX_free};
public:
    Sha256();
    void update(const char *p, size_t n);
    std::string finish();
};
// Caller owns a trusted parent directory. A sync error after rename means
// the new file is visible but durability is unknown; always re-read on retry.
void replace_file(const Path &path, std::string_view data);
void require_root();
}
