// GCC's combined runtime can send UBSan diagnostics directly to stderr,
// which a negative-test subprocess may capture. Leave independent evidence.
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

void __ubsan_on_report(void) {
    const char *path = getenv("EAIDK_UBSAN_MARKER");
    if (path) {
        int fd = open(path, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
        if (fd >= 0) close(fd);
    }
}
