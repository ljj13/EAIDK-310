#include <algorithm>
#include <bit>
#include <chrono>
#include <concepts>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <print>
#include <ranges>
#include <span>
#include <string_view>
#include <variant>

struct Guard {
    bool &done;
    ~Guard() { done = true; }
};

template <std::unsigned_integral T>
std::expected<T, std::string_view> swap_word(T value) {
    if (value == 0) return std::unexpected("zero");
    return std::byteswap(value);
}

int main() {
    static_assert(std::endian::native == std::endian::little);
    bool done = false;
    {
        Guard guard{done};
        std::uint32_t words[]{2, 1};
        auto reversed = std::span{words} | std::views::reverse;
        std::optional<std::variant<unsigned, bool>> first{reversed.front()};
        auto result = swap_word(std::get<unsigned>(*first));
        if (result != 0x01000000u || swap_word(0u).has_value()) return 1;
        if (!std::filesystem::exists(".") || std::chrono::steady_clock::now().time_since_epoch().count() <= 0)
            return 2;
        std::println("{}", std::format("C++23 swapped={:08x}", *result));
    }
    return done ? 0 : 3;
}
