#include "io.hpp"
#include <nlohmann/json.hpp>
#include <cstdlib>
using namespace eaidk;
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
    std::filesystem::remove_all(dir);
}
