#include "raw.h"
#include <string.h>
#define CHECK(test) do { if (!(test)) return __LINE__; } while (0)
int main(void) {
    uint8_t a[RAW_SIZE], b[RAW_SIZE];
    struct raw_pair p;
    struct raw_step s;
    raw_encode(a, &(struct raw_record){.sequence = 77});
    raw_encode(b, &(struct raw_record){.sequence = 76, .count = 1, .upgrade = 1});
    CHECK(raw_plan(&s,a,b,RAW_CLEAR,nullptr,0) == RAW_OK && s.target == 1 && s.writes == 1);
    memcpy(b,s.bytes,RAW_SIZE);
    CHECK(raw_select(&p,a,512,b,512) == RAW_OK && p.selected == 1);
    CHECK(p.records[1].sequence == 78 && !p.records[1].upgrade && !p.records[1].count);
    CHECK(raw_plan(&s,a,b,RAW_ARM,(const uint8_t *)"test",4) == RAW_OK && !s.target);
    memcpy(a,s.bytes,RAW_SIZE);
    CHECK(raw_plan(&s,a,b,RAW_ARM,nullptr,0) == RAW_ARMED && s.target == -1);
    CHECK(raw_plan(&s,a,b,RAW_CLEAR,nullptr,0) == RAW_OK && s.writes == 2 && s.target == 1);
    memcpy(b,s.bytes,RAW_SIZE);
    CHECK(raw_plan(&s,a,b,RAW_CLEAR,nullptr,0) == RAW_OK && s.writes == 1 && !s.target);
    CHECK(raw_select(&p,a,511,b,511) == RAW_INVALID && p.selected == -1);
    b[77] ^= 1;
    CHECK(raw_select(&p,a,512,b,512) == RAW_OK && p.selected == 0 && p.errors[1] == RAW_CHECKSUM);
    CHECK(raw_plan(&s,a,b,RAW_CLEAR,nullptr,0) == RAW_INVALID);
    raw_encode(b, &(struct raw_record){.sequence = 79});
    CHECK(raw_select(&p,a,512,b,512) == RAW_CONFLICT && p.selected == -1);
    raw_encode(a, &(struct raw_record){.sequence = UINT32_MAX-4});
    CHECK(raw_plan(&s,a,a,RAW_ARM,nullptr,0) == RAW_EXHAUSTED);
    CHECK(raw_plan(&s,a,b,RAW_CLEAR,nullptr,0) == RAW_INVALID);
    return 0;
}
