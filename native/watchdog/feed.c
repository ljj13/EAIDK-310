#define _POSIX_C_SOURCE 200809L
#include "raw.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/watchdog.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#define PREFIX "eaidk_ota_trial="
#define HANG "eaidk_ota_hang_test=1"
#define SPACE " \r\n\t"

static bool load(const char *path, char *buf, size_t capacity) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return false;
    size_t n = 0;
    while (n < capacity) {
        ssize_t got = read(fd, buf+n, capacity-n);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) { close(fd); return false; }
        if (!got) break;
        n += (size_t)got;
    }
    if (close(fd) || !n || n == capacity || memchr(buf, 0, n)) return false;
    buf[n] = 0;
    return true;
}

// The OTA renderer creates exactly one candidate stanza. Do not accept a
// commented marker, another stanza's APPEND, or duplicate trial identities.
static bool matches(char *conf, const char *marker, const char *release, bool hang) {
    const char *def = nullptr, *label = nullptr, *image = nullptr, *trial = nullptr;
    bool append = false, requested = false;
    char *lines = nullptr;
    for (char *line = strtok_r(conf, "\n", &lines); line; line = strtok_r(nullptr, "\n", &lines)) {
        char *rest = nullptr;
        char *key = strtok_r(line, SPACE, &rest);
        if (!key || *key == '#') continue;
        if (!strcasecmp(key, "append")) {
            if (!label || append) return false;
            append = true;
            for (char *v; (v = strtok_r(nullptr, SPACE, &rest));) {
                if (*v == '#') break;
                if (!strcmp(v,HANG)) {
                    if (requested) return false;
                    requested = true;
                }
                if (!strncmp(v, PREFIX, sizeof PREFIX-1)) {
                    if (trial) return false;
                    trial = v;
                }
            }
            continue;
        }
        const char **field;
        if (!strcasecmp(key, "default")) field = &def;
        else if (!strcasecmp(key, "label")) field = &label;
        else if (!strcasecmp(key, "linux") && label) field = &image;
        else continue;
        if (*field || !(*field = strtok_r(nullptr, SPACE, &rest)) || strtok_r(nullptr, SPACE, &rest)) return false;
    }
    return def && label && !strcmp(def,label) && image && !strncmp(image,"/Image-",7) &&
        !strcmp(image+7,release) && trial && !strcmp(marker,trial) && requested==hang;
}

static int identify(bool *hang) {
    char cmd[8192], conf[16384], *rest = nullptr;
    if (!load("/proc/cmdline",cmd,sizeof cmd)) return 1;
    const char *trial = nullptr;
    for (char *v = strtok_r(cmd, SPACE, &rest); v; v = strtok_r(nullptr, SPACE, &rest)) {
        if (!strcmp(v,HANG)) {
            if (*hang) return 3;
            *hang = true;
        }
        if (strncmp(v,PREFIX,sizeof PREFIX-1)) continue;
        if (trial) return 3;
        trial = v;
    }
    if (!trial) return 0;
    struct utsname sys;
    if (uname(&sys)) return 1;
    const char *value = trial + sizeof PREFIX - 1;
    size_t n = strlen(sys.release);
    if (!n || strncmp(value,sys.release,n) || value[n]!='@' || strlen(value+n+1)!=12 ||
        strspn(value+n+1,"0123456789abcdef")!=12 ||
        !load("/boot/extlinux/extlinux-candidate.conf",conf,sizeof conf) ||
        !matches(conf,trial,sys.release,*hang)) return 3;
    return -1;
}

// Never treat a synthesized fail-closed zero or an interrupted two-step
// clear as confirmation. Read under the same nonblocking locks as the CLI.
static bool cleared(void) {
    const struct raw_request req = {.path="/dev/mmcblk2", .device=true, .action=RAW_INSPECT};
    struct raw_snapshot s;
    if (raw_execute(&req,&s) || s.selection || s.pair.selected<0) return false;
    for (int i=0; i<2; ++i) {
        const struct raw_record *r = &s.pair.records[i];
        if (s.pair.errors[i] || r->count || r->upgrade) return false;
    }
    uint32_t a=s.pair.records[0].sequence, b=s.pair.records[1].sequence;
    return (a>b ? a-b : b-a) < 0x80000000U;
}

static int feed(int fd) {
    if (write(fd,"x",1)!=1) return 1;
    int timeout=0;
    if (ioctl(fd,WDIOC_GETTIMEOUT,&timeout) || timeout<=0) return 1;
    const long ms = timeout>=20 ? 10000L : timeout*500L;
    fprintf(stderr,"eaidk-trial-feed: watchdog ownership taken; timeout=%ds interval=%ldms\n",timeout,ms);
    for (;;) {
        struct timespec deadline;
        if (clock_gettime(CLOCK_MONOTONIC,&deadline)) return 1;
        deadline.tv_nsec += (ms%1000)*1000000L;
        deadline.tv_sec += ms/1000 + deadline.tv_nsec/1000000000L;
        deadline.tv_nsec %= 1000000000L;
        int rc;
        do rc=clock_nanosleep(CLOCK_MONOTONIC,TIMER_ABSTIME,&deadline,nullptr); while (rc==EINTR);
        if (rc) return 1;
        if (cleared()) return write(fd,"V",1)==1 ? 0 : 1;
        if (write(fd,"x",1)!=1) return 1;
    }
}

int trial_feed(void) {
    bool hang=false;
    int rc=identify(&hang);
    if (rc>=0) {
        if (rc) fputs("eaidk-trial-feed: cannot establish candidate identity\n",stderr);
        return rc;
    }
    if (getuid() || geteuid()) return 1;
    int fd=open("/dev/watchdog0",O_WRONLY|O_CLOEXEC|O_NOFOLLOW);
    if (fd<0) return 1;
    // Default termination signals intentionally leave the device armed.
    if (hang) {
        rc=1;
        if (write(fd,"x",1)==1) {
            fputs("eaidk-trial-feed: HANG TEST engaged\n",stderr);
            for (;;) pause();
        }
    } else rc=feed(fd);
    if (close(fd)) rc=1;
    if (!rc) fputs("eaidk-trial-feed: watchdog released (magic V)\n",stderr);
    else fputs("eaidk-trial-feed: watchdog I/O or timer failure\n",stderr);
    return rc;
}
