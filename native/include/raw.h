#ifndef EAIDK_RAW_H
#define EAIDK_RAW_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { RAW_SIZE = 512, RAW_CRC = 508, RAW_SEQ = 12, RAW_LBA_A = 0x6400,
       RAW_LBA_B = 0x7800, RAW_LBA_DIAG = 0x6c00, RAW_BOOTLIMIT = 1 };
enum raw_error { RAW_OK, RAW_LENGTH, RAW_MAGIC, RAW_VERSION, RAW_CHECKSUM,
                 RAW_CONFLICT, RAW_INVALID, RAW_EXHAUSTED, RAW_ARMED };
struct raw_record {
    uint32_t sequence;
    uint8_t count, upgrade, slot, label[16];
};
struct raw_pair {
    struct raw_record records[2];
    enum raw_error errors[2];
    int selected;
};
enum raw_action { RAW_ARM = 1, RAW_CLEAR = 2 };
struct raw_step { int target; unsigned writes; uint8_t bytes[RAW_SIZE]; };
void raw_encode(uint8_t *out, const struct raw_record *record);
enum raw_error raw_decode(struct raw_record *out, const uint8_t *bytes, size_t size);
enum raw_error raw_select(struct raw_pair *out, const uint8_t *a, size_t na,
                          const uint8_t *b, size_t nb);
// Pure planning. Re-read both copies and re-plan after every durable step.
enum raw_error raw_plan(struct raw_step *step, const uint8_t *a, const uint8_t *b,
                        enum raw_action action, const uint8_t *label, size_t length);
#ifdef __cplusplus
}
#endif
#endif
