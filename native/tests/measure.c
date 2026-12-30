// A small parent avoids inheriting Python's RSS high-water mark across exec.
#define _GNU_SOURCE
#include <spawn.h>
#include <stdio.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static long long micros(struct timeval t) {
    return t.tv_sec * 1000000LL + t.tv_usec;
}

int main(int argc, char **argv) {
    struct timespec start, end;
    struct rusage usage;
    pid_t pid;
    int status;
    if (argc < 2 || clock_gettime(CLOCK_MONOTONIC, &start) ||
        posix_spawn(&pid, argv[1], nullptr, nullptr, argv + 1, environ) ||
        wait4(pid, &status, 0, &usage) != pid || clock_gettime(CLOCK_MONOTONIC, &end) ||
        !WIFEXITED(status) || WEXITSTATUS(status)) return 1;
    const long long nanos = (end.tv_sec - start.tv_sec) * 1000000000LL + end.tv_nsec - start.tv_nsec;
    fprintf(stderr, "%lld %lld %ld %ld %ld\n", nanos / 1000,
            micros(usage.ru_utime) + micros(usage.ru_stime), usage.ru_maxrss,
            usage.ru_inblock, usage.ru_oublock);
    return 0;
}
