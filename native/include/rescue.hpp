#pragma once
#include "io.hpp"
#include "runtime.hpp"
namespace eaidk::recovery {
bool tf_source(std::string_view source);
void require_tf();
void check_gpt(int fd);
Fd emmc(bool writable);
}
