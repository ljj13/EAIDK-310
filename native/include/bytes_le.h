#ifndef EAIDK_BYTES_LE_H
#define EAIDK_BYTES_LE_H
#include <stdint.h>

static inline uint32_t eaidk_load_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void eaidk_store_le32(uint8_t *p, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(value >> (8 * i));
}
#endif
