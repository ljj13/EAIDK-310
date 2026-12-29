#pragma once
#include "ota_bundle.hpp"
#include "raw.h"

namespace eaidk::update {
// Evidence only: neither a health verdict nor authorization to clear RAW.
enum class Route { unknown, trial, fallback };
Route boot_route(const json &state,const raw_snapshot &disk,const std::string &boot_id,
                 const std::string &kernel,const std::string &cmdline,const std::string &mounted);
}
