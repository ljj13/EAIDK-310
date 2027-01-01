// Compile the actual implementation into this test TU for private identity checks.
#define _GNU_SOURCE
#include <fcntl.h>
#include <sys/stat.h>
#include <string.h>
static char image_path[] = "/tmp/eaidk-img-XXXXXX";
static const char *fixture_path(const char *path) {
    return !strcmp(path,"/dev/mmcblk2") ? image_path : path;
}
#define open(path,flags) open(fixture_path(path),flags)
#define lstat(path,st) lstat(fixture_path(path),st)
#include "../lib/raw/media.c"
#undef lstat
#undef open
#include <stdlib.h>
#include <sys/wait.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); exit(1); } } while (0)
static enum { NONE, SHORT_READ, SHORT_WRITE, TORN, SYNC, WRONG, STOP, SECOND } fault;
static unsigned writes;
static struct raw_request req = {.path = image_path, .action = RAW_CLEAR};
static struct raw_snapshot s;
ssize_t __real_pread(int, void *, size_t, off_t);
ssize_t __real_pwrite(int, const void *, size_t, off_t);
int __real_fsync(int);
ssize_t __wrap_pread(int fd, void *buf, size_t n, off_t pos) {
    if (fault == SHORT_READ) return __real_pread(fd, buf, n-1, pos);
    ssize_t got = __real_pread(fd, buf, n, pos);
    if (fault == WRONG && writes && got > 0) ((uint8_t *)buf)[0] ^= 1;
    return got;
}
ssize_t __wrap_pwrite(int fd, const void *buf, size_t n, off_t pos) {
    ++writes;
    if (fault == STOP && writes == 2) _exit(42);
    if (fault == SECOND && writes == 2) { errno = EIO; return -1; }
    if (fault == SHORT_WRITE) return 0;
    if (fault == TORN) return __real_pwrite(fd, buf, 32, pos);
    return __real_pwrite(fd,buf,n,pos);
}
int __wrap_fsync(int fd) {
    if (fault == SYNC) { errno = EIO; return -1; }
    return __real_fsync(fd);
}
static void reset(int fd, bool armed) {
    writes = 0;
    fault = NONE;
    req = (struct raw_request){.path=image_path,.action=RAW_CLEAR};
    uint8_t bytes[RAW_SIZE];
    raw_encode(bytes, &(struct raw_record){.sequence=77,.upgrade=armed});
    CHECK(__real_pwrite(fd, bytes, RAW_SIZE, offsets[0]) == RAW_SIZE);
    raw_encode(bytes, &(struct raw_record){.sequence=76,.count=1,.upgrade=1});
    CHECK(__real_pwrite(fd, bytes, RAW_SIZE, offsets[1]) == RAW_SIZE);
}
static void committed(void) {
    CHECK(s.selection == RAW_OK);
    for (int i = 0; i < 2; ++i) {
        CHECK(!s.pair.errors[i]);
        CHECK(!s.pair.records[i].count && !s.pair.records[i].upgrade);
    }
}
static void transaction(int fd) {
    reset(fd,false);
    req.device = true;
    CHECK(raw_execute(&req,&s) == RAW_DENIED && !writes);
    req.allow_block_write = true;
    // A device inspection must never confirm release from an image at the eMMC node.
    struct raw_request probe = {.path="/dev/mmcblk2",.device=true,.action=RAW_INSPECT};
    CHECK(raw_execute(&probe,&s)==RAW_IDENTITY && !writes);
    CHECK(raw_execute(&req,&s) == RAW_OK && writes == 1);
    committed();
    CHECK(s.pair.records[0].sequence == 77 && s.pair.records[1].sequence == 78);
    uint8_t original[RAW_SIZE];
    memcpy(original,s.sectors[1],RAW_SIZE);
    req.action = RAW_ARM;
    CHECK(raw_execute(&req,&s) == RAW_OK && writes == 2);
    CHECK(!memcmp(original,s.sectors[1],RAW_SIZE));
    CHECK(raw_execute(&req,&s) == RAW_ARMED && writes == 2);
    req.action = RAW_CLEAR;
    CHECK(raw_execute(&req,&s) == RAW_OK && writes == 4);
    committed();
    CHECK(s.pair.records[0].sequence == 81 && s.pair.records[1].sequence == 80);
}
static void failure(int fd) {
    for (int i = SHORT_READ; i <= SECOND; ++i) {
        if (i == STOP) continue;
        reset(fd,true);
        fault = i;
        CHECK(raw_execute(&req,&s) == (i == WRONG ? RAW_READBACK : RAW_IO));
        fault = NONE;
        if (i == TORN) {
            CHECK(raw_execute(&req,&s) == RAW_INVALID && writes == 1);
            CHECK(s.pair.errors[1] == RAW_CHECKSUM);
        } else {
            CHECK(raw_execute(&req,&s) == RAW_OK);
            committed();
        }
    }
}
static void power(int fd) {
    reset(fd,true);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) { fault = STOP; raw_execute(&req,&s); _exit(3); }
    int status;
    CHECK(waitpid(pid,&status,0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 42);
    req.action = RAW_INSPECT;
    CHECK(raw_execute(&req,&s) == RAW_OK && s.pair.selected == 1);
    CHECK(s.pair.records[0].upgrade && !s.pair.records[1].upgrade);
    req.action = RAW_CLEAR;
    CHECK(raw_execute(&req,&s) == RAW_OK && writes == 1);
    committed();
}
static void conditional(int fd) {
    reset(fd,false);
    struct raw_snapshot before, armed;
    req.action=RAW_INSPECT;
    CHECK(raw_execute(&req,&before)==RAW_OK);
    CHECK(raw_execute_if(&req,&before,&s)==RAW_INVALID);
    req.action=RAW_ARM;
    CHECK(raw_execute_if(&req,nullptr,&s)==RAW_INVALID);
    CHECK(raw_execute_if(&req,&before,&before)==RAW_INVALID);
    CHECK(raw_execute_if(&req,&before,&s)==RAW_ARMED && !writes);
    req.action=RAW_CLEAR;
    CHECK(raw_execute_if(&req,&before,&s)==RAW_OK && writes==1);
    committed();
    before=s;
    writes=0;
    req.action=RAW_ARM;
    req.device=true;
    CHECK(raw_execute_if(&req,&before,&s)==RAW_DENIED);
    req.allow_block_write=true;
    CHECK(raw_execute_if(&req,&before,&s)==RAW_IDENTITY);
    req.device=false;
    CHECK(!flock(fd,LOCK_EX));
    CHECK(raw_execute_if(&req,&before,&s)==RAW_BUSY);
    CHECK(!flock(fd,LOCK_UN));
    for (int i=0;i<2;++i) {
        uint8_t bytes[RAW_SIZE];
        struct raw_record other=before.pair.records[i];
        other.label[0]='x'; // valid CRC, same sequence, same count and upgrade
        raw_encode(bytes,&other);
        CHECK(__real_pwrite(fd,bytes,RAW_SIZE,offsets[i])==RAW_SIZE);
        CHECK(raw_execute_if(&req,&before,&s)==RAW_CONFLICT && !writes);
        CHECK(!memcmp(s.sectors[i],bytes,RAW_SIZE));
        CHECK(__real_pwrite(fd,before.sectors[i],RAW_SIZE,offsets[i])==RAW_SIZE);
    }
    CHECK(raw_execute_if(&req,&before,&armed)==RAW_OK && writes==1);
    CHECK(armed.pair.selected==0 && armed.pair.records[0].sequence==79);
    CHECK(raw_execute_if(&req,&before,&s)==RAW_CONFLICT && writes==1);
    req.action=RAW_CLEAR;
    CHECK(raw_execute_if(&req,&before,&s)==RAW_CONFLICT && writes==1);
    writes=0;
    fault=SECOND;
    CHECK(raw_execute_if(&req,&armed,&s)==RAW_IO && writes==2);
    fault=NONE;
    CHECK(raw_execute_if(&req,&armed,&s)==RAW_CONFLICT && writes==2);
    req.action=RAW_INSPECT;
    CHECK(raw_execute(&req,&before)==RAW_OK && before.pair.selected==1);
    CHECK(before.pair.records[0].upgrade && !before.pair.records[1].upgrade);
    req.action=RAW_CLEAR;
    CHECK(raw_execute_if(&req,&before,&s)==RAW_OK && writes==3);
    committed();
    CHECK(raw_execute_if(&req,&armed,&s)==RAW_CONFLICT && writes==3);
}
static void race(int fd) {
    conditional(fd);
    reset(fd,false);
    char alias[128];
    snprintf(alias,sizeof alias,"%s.alias",image_path);
    CHECK(!link(image_path,alias));
    req.path = alias;
    CHECK(!flock(fd,LOCK_EX));
    CHECK(raw_execute(&req,&s) == RAW_BUSY && !writes);
    CHECK(!flock(fd,LOCK_UN));
    req.action = RAW_ARM;
    int wins = 0;
    for (int i=0;i<8;++i) {
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (!pid) {
            if (i%2) req.path = image_path;
            enum raw_error rc = raw_execute(&req,&s);
            _exit(rc == RAW_OK ? 0 : (rc == RAW_BUSY || rc == RAW_ARMED) ? 1 : 2);
        }
    }
    for (int i=0;i<8;++i) {
        int status;
        CHECK(wait(&status)>0 && WIFEXITED(status) && WEXITSTATUS(status)<=1);
        wins += WEXITSTATUS(status) == 0;
    }
    CHECK(wins == 1 && !unlink(alias));
    req.path = image_path;
    req.action = RAW_INSPECT;
    CHECK(raw_execute(&req,&s) == RAW_OK && s.pair.records[1].sequence == 78 && s.pair.records[1].upgrade);
}
static void put(int dir, const char *key, const char *value) {
    int fd = openat(dir,key,O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW,0600);
    CHECK(fd >= 0 && write(fd,value,strlen(value)) == (ssize_t)strlen(value));
    CHECK(!close(fd));
}
static void sysfs_fixture(void) {
    char path[] = "/tmp/eaidk-sys-XXXXXX";
    CHECK(mkdtemp(path));
    int dir = open(path,O_DIRECTORY|O_RDONLY);
    CHECK(dir >= 0 && !mkdirat(dir,"device",0700) && !mkdirat(dir,"queue",0700));
    const char *keys[] = {"dev","device/type","device/name","device/manfid","queue/logical_block_size","size"};
    const char *values[] = {"179:0\n","MMC\n","HBD08G\n","0x0000d6\n","512\n","16777216\n"};
    const dev_t dev = makedev(179,0);
    const off_t cap = 1LL<<33;
    for (int i=0;i<6;++i) put(dir,keys[i],values[i]);
    CHECK(attributes(dir,dev,cap));
    CHECK(!attributes(dir,dev,0x1d2000000LL-1));
    CHECK(!attributes(dir,dev,cap+1));
    for (int i=0;i<6;++i) {
        put(dir,keys[i],"wrong\n");
        CHECK(!attributes(dir,dev,cap));
        put(dir,keys[i],values[i]);
    }
    CHECK(attributes(dir,dev,cap));
    put(dir,"BACKEND","RawBootstateBackend 1\n");
    CHECK(matches(dir,"BACKEND","RawBootstateBackend 1"));
    CHECK(!symlinkat("BACKEND",dir,"alias"));
    CHECK(!matches(dir,"alias","RawBootstateBackend 1"));
    CHECK(!unlinkat(dir,"alias",0) && !unlinkat(dir,"BACKEND",0));
    for (int i=0;i<6;++i) CHECK(!unlinkat(dir,keys[i],0));
    CHECK(!unlinkat(dir,"device",AT_REMOVEDIR) && !unlinkat(dir,"queue",AT_REMOVEDIR));
    CHECK(!close(dir) && !rmdir(path));
}
int main(int argc,char **argv) {
    CHECK(argc == 2);
    int fd = mkstemp(image_path);
    CHECK(fd >= 0);
    if (!strcmp(argv[1],"transaction")) transaction(fd);
    else if (!strcmp(argv[1],"race")) race(fd);
    else if (!strcmp(argv[1],"failure")) failure(fd);
    else if (!strcmp(argv[1],"power")) power(fd);
    else if (!strcmp(argv[1],"identity")) {
        CHECK(raw_execute(&req,&s) == RAW_IDENTITY && !writes);
        sysfs_fixture();
        req.path = "/dev/null";
        CHECK(raw_execute(&req,&s) == RAW_IDENTITY && !writes);
    } else return 2;
    CHECK(!close(fd) && !unlink(image_path));
    return 0;
}
