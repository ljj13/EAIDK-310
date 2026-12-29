#pragma once
#include "io.hpp"
namespace eaidk::storage {
Path checked(const Path &root,std::string_view name);
size_t audit_modules(const Path &tree);
}
