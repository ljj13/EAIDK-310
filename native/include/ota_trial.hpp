#pragma once
#include "ota_bundle.hpp"
#include "raw.h"

namespace eaidk::update {
// Evidence only: neither a health verdict nor authorization to clear RAW.
enum class Route { unknown, trial, fallback };
// Only arm_prepared may write RAW, and only from an existing durable intent.
enum class Preparation { preview, persist, cancel_unarmed, arm_prepared };
json known_good_prepare(const Settings &opts,const Path &dir,const Path &boot,const Path &modules,
                        const Path &file,const Path &scratch,const std::string &pin,Preparation action);
// Supply an independently revalidated menu identity, not a field from state.
Route known_good_route(const json &verified,const json &state,const raw_snapshot &disk,
                       const std::string &boot_id,const std::string &kernel,
                       const std::string &cmdline,const std::string &mounted);
raw_snapshot inspect_pair(int fd);
bool unwritten_arm(const json &state,const raw_snapshot &before);
Fd trial_disk(const Path &boot,const Path &modules,const std::string &append);
std::string running_cmdline();
bool active_platform(const Path &boot);
int commit(const Settings &opts,const Path &dir,const Path &boot,const Path &modules,bool recover=false);
struct KnownBundle;
int rollback(const Settings &opts,const Path &dir,const Path &boot,const Path &modules,const KnownBundle *known=nullptr);
Route boot_route(const json &state,const raw_snapshot &disk,const std::string &boot_id,
                 const std::string &kernel,const std::string &cmdline,const std::string &mounted);
}
