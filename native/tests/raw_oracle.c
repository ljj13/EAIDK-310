#include "raw.h"
#include <stdio.h>

// Fixed-width test stream, no device or path access.
int main(void) {
    uint8_t pair[2 * RAW_SIZE];
    while (fread(pair, 1, sizeof pair, stdin) == sizeof pair) {
        struct raw_pair p;
        raw_select(&p, pair, RAW_SIZE, pair + RAW_SIZE, RAW_SIZE);
        putchar(p.selected + 1);
        for (int i = 0; i < 2; ++i) putchar(p.errors[i] == RAW_OK);
        for (enum raw_action act = RAW_ARM; act <= RAW_CLEAR; ++act) {
            struct raw_step step;
            raw_plan(&step, pair, pair + RAW_SIZE, act, nullptr, 0);
            putchar(step.target + 1);
            putchar((int)step.writes);
            if (fwrite(step.bytes, 1, RAW_SIZE, stdout) != RAW_SIZE) return 1;
        }
    }
    return ferror(stdin) || fflush(stdout);
}
