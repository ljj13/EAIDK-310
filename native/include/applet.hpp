#pragma once
#include <span>
#include <string_view>
namespace eaidk {
using Args = std::span<const std::string_view>;
struct Applet {
    std::string_view name;
    int (*run)(Args);
};
}
