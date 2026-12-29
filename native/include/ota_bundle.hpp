#pragma once
#include "runtime.hpp"
#include "bundle.hpp"
#include "ota_store.hpp"

namespace eaidk::update {
json verify_bundle(const Path &file,const storage::Archive &archive,std::string_view expected={},storage::Payload *payload=nullptr);
int stage(const Path &dir,const Path &file);
int bundle_query(Args args,bool machine);
}
