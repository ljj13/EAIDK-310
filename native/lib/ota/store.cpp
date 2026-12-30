#include "ota_store.hpp"
#include <algorithm>
#include <ctime>
#include <fcntl.h>
#include <set>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

namespace eaidk::update {
namespace {
constexpr size_t cap = 1024*1024;
constexpr auto pending = ".metadata-intent";
void check(bool ok, const char *why) {
    if (!ok) throw std::runtime_error(why);
}
bool present(const Path &p) {
    return std::filesystem::symlink_status(p).type() != std::filesystem::file_type::not_found;
}
void sync_dir(const Path &p) {
    Fd fd(open(p.c_str(), O_NOFOLLOW|O_DIRECTORY|O_CLOEXEC));
    if (fsync(fd.get())) throw std::system_error(errno, std::generic_category(), "OTA directory sync");
}
void trusted(const Path &p, bool directory) {
    struct stat st{};
    check(!lstat(p.c_str(), &st) && st.st_uid == geteuid() && !(st.st_mode & 0022) &&
          (directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode) && st.st_nlink == 1),
          "unsafe OTA metadata ownership or type");
}
Fd acquire(const Path &root) {
    check(root.is_absolute() && root != "/" && root == std::filesystem::weakly_canonical(root),
          "unsafe OTA directory");
    for (const auto &p : {root, root/"locks", root/"history"}) {
        if (!present(p) && mkdir(p.c_str(), 0755))
            throw std::system_error(errno, std::generic_category(), "create OTA directory");
        trusted(p, true);
        sync_dir(p.parent_path());
    }
    const auto path = root/"locks/eaidk-ota.lock";
    auto fd = eaidk::lock(path);
    trusted(path, false);
    if (present(root/"state.json")) trusted(root/"state.json", false);
    return fd;
}
std::string digest(std::string_view bytes) {
    Sha256 hash;
    hash.update(bytes.data(), bytes.size());
    return hash.finish();
}
void validate(const json &data) {
    static constexpr std::string_view names[]{"IDLE", "VERIFIED", "STAGED", "ARMING", "ARMED", "BOOTING",
        "HEALTH_PENDING", "HEALTHY", "COMMITTING", "COMMITTED", "RETIRING", "ROLLBACK_PENDING", "ROLLED_BACK", "FAILED"};
    check(data.is_object() && std::ranges::contains(names, data.at("state").get<std::string>()),
          "invalid OTA state");
    for (auto key : {"release", "previous_release", "candidate_label", "bundle_sha256", "updated"})
        if (data.contains(key) && !data.at(key).is_null())
            check(data.at(key).is_string(), "invalid OTA state field");
}
std::string fingerprint(const Path &p) {
    return present(p) ? sha256(p, cap) : "absent";
}
std::string stamp(bool compact) {
    std::time_t t = std::time(nullptr);
    std::tm now{};
    char buf[48];
    check(gmtime_r(&t, &now) && (compact ? std::strftime(buf, sizeof buf, "%Y%m%dT%H%M%S", &now)
        : std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S+00:00", &now)), "invalid clock");
    return buf;
}
}

std::string utc() { return stamp(false); }

static json parse_document(const std::string &text) {
    check(!text.contains('\0'), "NUL in JSON");
    std::vector<std::set<std::string>> keys;
    size_t tokens = 0;
    return json::parse(text, [&](int depth, json::parse_event_t kind, json &node) {
        using enum json::parse_event_t;
        check(depth <= 32 && ++tokens <= 100000, "JSON complexity limit");
        if (kind == object_start) keys.emplace_back();
        if (kind == key) check(keys.back().insert(node.get<std::string>()).second, "duplicate JSON key");
        if (kind == object_end) keys.pop_back();
        return true;
    });
}

json document(const Path &path, size_t limit) { return parse_document(read_file(path, limit)); }

json snapshot(const Path &dir) {
    check(!present(dir/pending), "OTA metadata transaction pending");
    auto path = dir/"state.json";
    if (!present(path)) return {{"state", "IDLE"}, {"updated", utc()}, {"history", json::array()}};
    auto data = document(path);
    validate(data);
    return data;
}

Store::Store(const Path &root,Mode mode) : dir(root), guard(acquire(root)) {
    if (present(dir/".prune-intent")) {
        check(mode==Mode::prune && !present(dir/pending),"resume pending prune-staging first");
        trusted(dir/".prune-intent",false);
    }
    if (present(dir/pending)) finish();
    (void)read();
}

void Store::publish(json next, json event) {
    auto previous = read().at("state");
    validate(next);
    check(event.is_object(), "invalid history event");
    auto at = utc();
    next["previous_state"] = event["from"] = previous;
    next["updated"] = event["at"] = at;
    event["to"] = next.at("state");
    uint64_t nonce;
    check(getrandom(&nonce, sizeof nonce, GRND_NONBLOCK) == sizeof nonce, "transaction nonce");
    timespec ts{};
    check(!clock_gettime(CLOCK_REALTIME, &ts), "history clock");
    auto id = stamp(true) + "-" + std::to_string(1000000000L + ts.tv_nsec) + "Z-" + std::to_string(nonce) + ".json";
    check(!present(dir/"history"/id), "history collision");
    json intent{{"before", fingerprint(dir/"state.json")}, {"id", id}, {"next", next}, {"event", event}};
    check(next.dump().size() < cap && event.dump().size() < cap, "oversized OTA metadata");
    auto bytes = intent.dump();
    (void)parse_document(bytes);
    auto envelope = json{{"body", bytes}, {"sha256", digest(bytes)}}.dump();
    check(envelope.size() <= 5*cap, "oversized intent");
    replace_file(dir/pending, envelope);
    finish();
}

void Store::finish() {
    const auto journal = dir/pending;
    trusted(journal, false);
    auto envelope = document(journal, 5*cap);
    auto bytes = envelope.at("body").get<std::string>();
    check(digest(bytes) == envelope.at("sha256").get<std::string>(), "damaged OTA intent");
    auto intent = parse_document(bytes);
    auto id = intent.at("id").get<std::string>();
    check(id.ends_with(".json") && id.size() > 22 && id.size() < 64 &&
          id.substr(0,id.size()-5).find_first_not_of("0123456789TZ-") == id.npos, "bad history name");
    const auto &next = intent.at("next"), &event = intent.at("event");
    validate(next);
    check(event.at("to") == next.at("state") && event.at("from") == next.at("previous_state") &&
          event.at("at") == next.at("updated"), "inconsistent OTA event");
    const auto state = dir/"state.json", entry = dir/"history"/id;
    const auto payload = next.dump()+"\n", record = event.dump()+"\n";
    auto current = fingerprint(state);
    check(current == intent.at("before").get<std::string>() || current == digest(payload), "OTA state diverged");
    if (present(entry)) {
        trusted(entry, false);
        check(read_file(entry) == record, "conflicting history");
    }
    // Even after a failed directory fsync the visible rename may not be durable.
    sync_dir(dir);
    if (current != digest(payload)) replace_file(state, payload);
    if (!present(entry)) replace_file(entry, record);
    sync_dir(dir/"history");
    check(read_file(state) == payload && read_file(entry) == record, "OTA readback failed");
    check(!unlink(journal.c_str()), "remove metadata intent");
    sync_dir(dir);
}
}
