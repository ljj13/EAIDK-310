#pragma once
#include "runtime.hpp"
#include "bundle.hpp"
#include "ota_store.hpp"

namespace eaidk::update {
json verify_bundle(const Path &file,const storage::Archive &archive,std::string_view expected={},storage::Payload *payload=nullptr);
int stage(const Path &dir,const Path &file);
storage::Payload staged_payload(const Path &dir,const json &state,const std::string &id);
struct Conflict : std::runtime_error { using std::runtime_error::runtime_error; };
json install_plan(const Path &boot,const Path &modules,const Path &root,const std::string &id,const storage::Payload &payload);
int plan_query(const Path &dir,const Path &boot,const Path &modules,const std::string &id,bool machine);
int bundle_query(Args args,bool machine);
}
