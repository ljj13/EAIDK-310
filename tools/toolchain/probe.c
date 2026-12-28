#include <assert.h>
#include <stdint.h>
#include <stdckdint.h>
#include <stdio.h>
#include <stdbit.h>

[[nodiscard]] static bool overflow(uint32_t v) {
    typeof(v) result;
    return ckd_add(&result, v, 1u);
}

int main(void) {
    constexpr uint32_t mask = 0b1010u;
    static_assert(sizeof(mask) == 4 && __STDC_VERSION__ >= 202311L);
    const void *ptr = nullptr;
    if (ptr != nullptr || overflow(mask) || !overflow(UINT32_MAX) || stdc_count_ones(mask) != 2)
        return 1;
    puts("C23 checked arithmetic and stdbit OK");
    return 0;
}
