#define _GNU_SOURCE
#include "raw.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#define SYS "/sys/class/block/mmcblk2/"
#define LOCKDIR "/run/eaidk-bootstate"
static const off_t offsets[] = {RAW_LBA_A * RAW_SIZE, RAW_LBA_B * RAW_SIZE};

static bool matches(int dir, const char *name, const char *expected) {
    int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return false;
    struct stat st;
    char buf[80];
    ssize_t n = -1;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode)) {
        n = read(fd, buf, sizeof buf);
        char extra;
        if (n <= 0 || read(fd, &extra, 1) != 0) n = -1;
    }
    if (close(fd) || n < 1) return false;
    if (buf[n-1] == '\n') --n;
    return (size_t)n == strlen(expected) && !memcmp(buf, expected, (size_t)n);
}

static bool attributes(int dir, dev_t dev, off_t capacity) {
    if (capacity < 0x1d2000000LL || capacity % RAW_SIZE) return false;
    char number[48], sectors[48];
    snprintf(number, sizeof number, "%u:%u", major(dev), minor(dev));
    snprintf(sectors, sizeof sectors, "%lld", (long long)(capacity / RAW_SIZE));
    return matches(dir, "dev", number) && matches(dir, "device/type", "MMC") &&
           matches(dir, "device/name", "HBD08G") &&
           (matches(dir, "device/manfid", "0x0000d6") || matches(dir, "device/manfid", "0xd6")) &&
           matches(dir, "queue/logical_block_size", "512") && matches(dir, "size", sectors);
}

static bool identity(dev_t dev, off_t capacity) {
    int dir = open(SYS, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    if (dir < 0) return false;
    bool ok = attributes(dir, dev, capacity);
    return !close(dir) && ok;
}

bool raw_emmc_fd(int fd) {
    struct stat st;
    return !fstat(fd, &st) && S_ISBLK(st.st_mode) && identity(st.st_rdev, lseek(fd, 0, SEEK_END));
}

static bool marker(void) {
    int dir = open("/boot/eaidk-ota", O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0) return false;
    bool ok = matches(dir, "BACKEND", "RawBootstateBackend 1");
    return !close(dir) && ok;
}

static int compat_lock(void) {
    if (mkdir(LOCKDIR, 0700) && errno != EEXIST) return -1;
    int dir = open(LOCKDIR, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0) return -1;
    struct stat st;
    int fd = -1;
    if (!fstat(dir, &st) && !st.st_uid && !(st.st_mode & 0022))
        fd = openat(dir, "mmcblk2.rawlock", O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
    close(dir);
    if (fd < 0) return -1;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid || st.st_nlink != 1 || flock(fd, LOCK_EX|LOCK_NB)) {
        close(fd);
        return -1;
    }
    return fd;
}

static enum raw_error snapshot(int fd, struct raw_snapshot *s) {
    for (int i = 0; i < 2; ++i)
        if (pread(fd, s->sectors[i], RAW_SIZE, offsets[i]) != RAW_SIZE) return RAW_IO;
    if (pread(fd, s->diag, RAW_SIZE, RAW_LBA_DIAG * RAW_SIZE) != RAW_SIZE) return RAW_IO;
    s->selection = raw_select(&s->pair, s->sectors[0], RAW_SIZE, s->sectors[1], RAW_SIZE);
    return RAW_OK;
}

static enum raw_error transact(int fd, const struct raw_request *r, struct raw_snapshot *s,
                               const struct raw_snapshot *expected) {
    enum raw_error err = snapshot(fd, s);
    if (err || r->action == RAW_INSPECT) return err;
    if (expected) {
        if (memcmp(expected->sectors, s->sectors, sizeof s->sectors)) return RAW_CONFLICT;
        if (s->selection || s->pair.errors[0] || s->pair.errors[1]) return RAW_INVALID;
        // Do not arm over a historical trial, even on the non-authoritative side.
        if (r->action == RAW_ARM && (s->pair.records[0].upgrade || s->pair.records[1].upgrade))
            return RAW_ARMED;
    }
    for (unsigned pass = 0; pass < 2; ++pass) {
        struct raw_step step;
        err = raw_plan(&step, s->sectors[0], s->sectors[1], r->action, r->label, r->length);
        if (err) return err;
        if (pass && step.writes != 1) return RAW_INVALID;
        // A short write is a failed atomic sector, never resume at a byte offset.
        if (pwrite(fd, step.bytes, RAW_SIZE, offsets[step.target]) != RAW_SIZE || fsync(fd)) return RAW_IO;
        struct raw_snapshot after;
        err = snapshot(fd, &after);
        if (err) return err;
        int other = 1 - step.target;
        if (after.selection || after.pair.selected != step.target ||
            memcmp(after.sectors[step.target], step.bytes, RAW_SIZE) ||
            memcmp(after.sectors[other], s->sectors[other], RAW_SIZE)) return RAW_READBACK;
        *s = after;
        if (step.writes == 1) return RAW_OK;
    }
    return RAW_INVALID;
}

static enum raw_error execute_request(const struct raw_request *r, struct raw_snapshot *out,
                                      const struct raw_snapshot *expected) {
    if (!out || !r || !r->path) return RAW_INVALID;
    *out = (struct raw_snapshot){.pair.selected = -1, .selection = RAW_INVALID};
    bool write = r->action != RAW_INSPECT;
    if (write && r->device && !r->allow_block_write) return RAW_DENIED;
    struct stat before, st;
    if (lstat(r->path, &before)) return RAW_IO;
    bool block = S_ISBLK(before.st_mode);
    // Legacy callers may pass test images as devices, but the production
    // node must always pass block identity checks, even for feeder reads.
    if (!block && !strcmp(r->path,"/dev/mmcblk2")) return RAW_IDENTITY;
    if (expected && r->device != block) return RAW_IDENTITY;
    if (block) {
        if (!r->device || strcmp(r->path, "/dev/mmcblk2") || (write && (getuid() || geteuid())))
            return RAW_DENIED;
    } else if (!S_ISREG(before.st_mode)) return RAW_IDENTITY;
    int fd = open(r->path, (write ? O_RDWR | O_SYNC : O_RDONLY) | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return RAW_IO;
    int lock = -1;
    enum raw_error result = RAW_IDENTITY;
    if (fstat(fd, &st) || st.st_dev != before.st_dev || st.st_ino != before.st_ino ||
        (block ? !S_ISBLK(st.st_mode) : !S_ISREG(st.st_mode))) goto done;
    if (flock(fd, (write ? LOCK_EX : LOCK_SH) | LOCK_NB)) { result = RAW_BUSY; goto done; }
    off_t capacity = lseek(fd, 0, SEEK_END);
    if (capacity < (RAW_LBA_B + 1) * RAW_SIZE) goto done;
    if (block) {
        if (!identity(st.st_rdev, capacity)) goto done;
        lock = compat_lock();
        if (lock < 0) { result = RAW_BUSY; goto done; }
        if (write && !marker()) { result = RAW_DENIED; goto done; }
    }
    result = transact(fd, r, out, expected);
done:
    if (lock >= 0 && close(lock)) result = RAW_IO;
    if (close(fd)) result = RAW_IO;
    return result;
}

enum raw_error raw_execute(const struct raw_request *r, struct raw_snapshot *out) {
    return execute_request(r, out, nullptr);
}

enum raw_error raw_execute_if(const struct raw_request *r, const struct raw_snapshot *expected,
                              struct raw_snapshot *out) {
    if (!r || !expected || expected == out || (r->action != RAW_ARM && r->action != RAW_CLEAR))
        return RAW_INVALID;
    return execute_request(r, out, expected);
}
