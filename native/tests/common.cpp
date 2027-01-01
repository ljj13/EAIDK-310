#include "io.hpp"
#include <nlohmann/json.hpp>
#include <cstdlib>
#include <cerrno>
#include <fcntl.h>
using namespace eaidk;
static bool inject_close;
extern "C" int __real_close(int);
extern "C" int __wrap_close(int fd) {
    const bool inject = inject_close && (fcntl(fd, F_GETFL) & O_ACCMODE) == O_WRONLY;
    const int rc = __real_close(fd);
    if (!inject || rc != 0) return rc;
    inject_close = false;
    errno = EIO;
    return -1;
}
static void rejects(auto fn) {
    try { fn(); } catch (const std::exception &) { return; }
    throw std::runtime_error("unexpected acceptance");
}
int main() {
    char tmp[] = "/tmp/eaidk-test-XXXXXX";
    if (!mkdtemp(tmp)) return 1;
    Path dir(tmp);
    auto state = dir / "state";
    replace_file(state, "abc");
    if (sha256(state, 3) != "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") return 2;
    rejects([&]{ read_file(state, 2); });
    rejects([&]{ sha256(state, 2); });
    {
        auto guard = lock(dir/"lock");
        rejects([&]{ lock(dir/"lock"); });
    }
    auto guard = lock(dir/"lock");
    auto link = dir/"link";
    std::filesystem::create_symlink(state, link);
    rejects([&]{ read_file(link); });
    rejects([&]{ replace_file(link, "bad"); });
    rejects([&]{ lock(link); });
    if (read_file(state) != "abc") return 3;
    nlohmann::json j{{"number", 7}, {"quoted", "x\"\n"}};
    replace_file(state, j.dump());
    if (nlohmann::json::parse(read_file(state)) != j) return 4;
    inject_close = true;
    bool failed = false;
    try { replace_file(state, "uncommitted"); }
    catch (const std::system_error &e) { failed = e.code().value() == EIO; }
    const bool preserved = read_file(state) == j.dump();
    const auto count = std::distance(std::filesystem::directory_iterator(dir), std::filesystem::directory_iterator{});
    std::filesystem::remove_all(dir);
    if (inject_close || !failed || !preserved || count != 3) return 5;
}
