#pragma once
#include <nlohmann/json.hpp>
#include <string_view>

namespace eaidk::update {
inline constexpr size_t state_limit=1024*1024;
// Read-only grammar shared by the transaction store and offline Rescue.
nlohmann::json parse_document(std::string_view text);
void validate_state(const nlohmann::json &data);
}
