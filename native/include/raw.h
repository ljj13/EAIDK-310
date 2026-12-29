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
                 RAW_CONFLICT, RAW_INVALID, RAW_EXHAUSTED, RAW_ARMED,
                 RAW_IO, RAW_DENIED, RAW_BUSY, RAW_READBACK, RAW_IDENTITY };
struct raw_record {
    uint32_t sequence;
    uint8_t count, upgrade, slot, label[16];
};
struct raw_pair {
    struct raw_record records[2];
    enum raw_error errors[2];
    int selected;
};
enum raw_action { RAW_INSPECT = 0, RAW_ARM = 1, RAW_CLEAR = 2 };
struct raw_snapshot {
    uint8_t sectors[2][RAW_SIZE], diag[RAW_SIZE];
    struct raw_pair pair;
    enum raw_error selection;
};
struct raw_request {
    const char *path;
    enum raw_action action;
    bool device, allow_block_write;
    const uint8_t *label;
    size_t length;
};
// The OTA caller owns candidate/local authorization. Inspect returns RAW_OK
// on complete reads; selection and pair.errors report damaged media separately.
enum raw_error raw_execute(const struct raw_request *request, struct raw_snapshot *out);
// OTA writes only: compare both exact preflight sectors under the exclusive lock.
// Device mode requires actual eMMC. Image mode is for isolated fixtures.
// As with raw_execute, the caller must first establish local authorization.
enum raw_error raw_execute_if(const struct raw_request *request, const struct raw_snapshot *expected,
                              struct raw_snapshot *out);
// Validate an already open whole eMMC device, never a regular image.
bool raw_emmc_fd(int fd);
enum raw_route { RAW_STABLE, RAW_CANDIDATE, RAW_ALTBOOT };
struct raw_boot { unsigned attempted; bool stored; enum raw_route route; };
// Model one successful firmware I/O cycle; mutate memory only.
struct raw_boot raw_simulate(struct raw_pair *p, unsigned limit);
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
