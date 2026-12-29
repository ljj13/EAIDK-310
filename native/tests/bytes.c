#include "bytes_le.h"
#include <string.h>
static_assert(__STDC_VERSION__ >= 202311L);
int main(void) {
    constexpr uint8_t expected[] = {0, 0x01, 0x89, 0xab, 0xff, 0};
    uint8_t buf[sizeof expected] = {};
    eaidk_store_le32(buf + 1, 0xffab8901u);
    return memcmp(buf, expected, sizeof buf) || eaidk_load_le32(buf + 1) != 0xffab8901u;
}
