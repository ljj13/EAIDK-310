#pragma once
#include "io.hpp"

namespace eaidk::update {
// Caller holds the OTA lock, trusts the parent chain and authenticates the
// original manifest against a durable intent before each destructive attempt.
std::string tree_manifest(const Path &tree);
void erase_tree(const Path &tree,std::string_view manifest);
}
