#include "raw.h"
#include "bytes_le.h"
#include <string.h>
#include <zlib.h>

static uint32_t checksum(const uint8_t *data) {
    return (uint32_t)crc32(0, data, RAW_CRC);
}
void raw_encode(uint8_t *out, const struct raw_record *record) {
    memset(out, 0, RAW_SIZE);
    memcpy(out, "EA310BS1", 8);
    out[8] = 1;
    out[9] = record->count;
    out[10] = record->upgrade;
    out[11] = record->slot;
    eaidk_store_le32(out + RAW_SEQ, record->sequence);
    memcpy(out + 16, record->label, sizeof record->label);
    eaidk_store_le32(out + RAW_CRC, checksum(out));
}
enum raw_error raw_decode(struct raw_record *out, const uint8_t *bytes, size_t size) {
    *out = (struct raw_record){};
    if (!bytes || size != RAW_SIZE) return RAW_LENGTH;
    if (memcmp(bytes, "EA310BS1", 8)) return RAW_MAGIC;
    if (bytes[8] != 1) return RAW_VERSION;
    if (eaidk_load_le32(bytes + RAW_CRC) != checksum(bytes)) return RAW_CHECKSUM;
    out->sequence = eaidk_load_le32(bytes + RAW_SEQ);
    out->count = bytes[9];
    out->upgrade = bytes[10];
    out->slot = bytes[11];
    memcpy(out->label, bytes + 16, sizeof out->label);
    return RAW_OK;
}
enum raw_error raw_select(struct raw_pair *out, const uint8_t *a, size_t na,
                          const uint8_t *b, size_t nb) {
    out->selected = -1;
    out->errors[0] = raw_decode(&out->records[0], a, na);
    out->errors[1] = raw_decode(&out->records[1], b, nb);
    if (out->errors[0] && out->errors[1]) return RAW_INVALID;
    if (out->errors[0] || out->errors[1]) out->selected = out->errors[0] ? 1 : 0;
    else {
        uint32_t delta = out->records[1].sequence - out->records[0].sequence;
        if (!delta && memcmp(a, b, RAW_CRC)) return RAW_CONFLICT;
        out->selected = delta && delta < 0x80000000u;
    }
    return RAW_OK;
}
enum raw_error raw_plan(struct raw_step *step, const uint8_t *a, const uint8_t *b,
                        enum raw_action action, const uint8_t *label, size_t length) {
    *step = (struct raw_step){.target = -1};
    if ((action != RAW_ARM && action != RAW_CLEAR) || length > 16 ||
        (length && (!label || action != RAW_ARM))) return RAW_INVALID;
    struct raw_pair p;
    enum raw_error err = raw_select(&p, a, RAW_SIZE, b, RAW_SIZE);
    if (err) return err;
    for (int i = 0; i < 2; ++i) {
        const struct raw_record *r = &p.records[i];
        if (p.errors[i] || r->upgrade > 1 || (!r->upgrade && r->count)) return RAW_INVALID;
    }
    const struct raw_record *current = &p.records[p.selected];
    if (current->sequence - p.records[1-p.selected].sequence >= 0x80000000u) return RAW_INVALID;
    if (current->sequence < p.records[1-p.selected].sequence) return RAW_INVALID;
    if (action == RAW_ARM && current->upgrade) return RAW_ARMED;
    unsigned writes = action == RAW_CLEAR && current->upgrade ? 2u : 1u;
    if (current->sequence > UINT32_MAX - (action == RAW_ARM ? 5u : writes)) return RAW_EXHAUSTED;
    struct raw_record next = {.sequence = current->sequence + 1, .upgrade = action == RAW_ARM};
    if (length) memcpy(next.label, label, length);
    step->target = 1 - p.selected;
    step->writes = writes;
    raw_encode(step->bytes, &next);
    return RAW_OK;
}

struct raw_boot raw_simulate(struct raw_pair *p, unsigned limit) {
    struct raw_boot boot = {.attempted = 1, .route = RAW_STABLE};
    if (p->selected != 0 && p->selected != 1) return boot;
    struct raw_record current = p->records[p->selected];
    if (!current.upgrade) return boot;
    boot.attempted += current.count;
    if (current.sequence != UINT32_MAX) {
        ++current.sequence;
        current.count = (uint8_t)boot.attempted;
        p->selected = 1 - p->selected;
        p->records[p->selected] = current;
        p->errors[p->selected] = RAW_OK;
        boot.stored = true;
        boot.route = RAW_CANDIDATE;
    }
    if (limit && boot.attempted > limit) boot.route = RAW_ALTBOOT;
    return boot;
}
