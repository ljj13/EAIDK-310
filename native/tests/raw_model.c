#include "raw.h"
#include <stdio.h>

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    struct raw_request r = {.path = argv[1]};
    struct raw_snapshot s;
    if (raw_execute(&r, &s)) return 1;
    int selected = s.pair.selected;
    struct raw_boot b = raw_simulate(&s.pair, RAW_BOOTLIMIT);
    if (b.stored) raw_encode(s.sectors[s.pair.selected], &s.pair.records[s.pair.selected]);
    printf("%d %d %d %u\n", selected, b.route, b.stored, b.attempted);
    return fwrite(s.sectors, RAW_SIZE, 2, stdout) == 2 ? 0 : 1;
}
