#include "ota_metadata.hpp"
#include <algorithm>
#include <set>

namespace eaidk::update {
using nlohmann::json;
static void check(bool ok,const char *why) {
    if (!ok) throw std::runtime_error(why);
}

void validate_state(const json &data) {
    static constexpr std::string_view names[]{"IDLE", "VERIFIED", "STAGED", "ARMING", "ARMED", "BOOTING",
        "HEALTH_PENDING", "HEALTHY", "COMMITTING", "COMMITTED", "RETIRING", "ROLLBACK_PENDING", "ROLLED_BACK", "FAILED"};
    check(data.is_object() && std::ranges::contains(names, data.at("state").get<std::string>()),
          "invalid OTA state");
    for (auto key : {"release", "previous_release", "candidate_label", "bundle_sha256", "updated"})
        if (data.contains(key) && !data.at(key).is_null())
            check(data.at(key).is_string(), "invalid OTA state field");
}

json parse_document(std::string_view text) {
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
}
