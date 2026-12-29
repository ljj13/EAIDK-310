#pragma once
#include "raw.h"
#include <nlohmann/json_fwd.hpp>
namespace eaidk {
nlohmann::json raw_description(const raw_snapshot &snapshot);
}
