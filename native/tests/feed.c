#define _POSIX_C_SOURCE 200809L
#include "raw.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/watchdog.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"failed line %d: %s\n",__LINE__,#x); abort(); } } while(0)
#define MARK "eaidk_ota_trial=6.18.71-test@abcd12345678"
#define HEADER "default demo\nlabel demo\n LINUX /Image-6.18.71-test\n"
#define MENU HEADER " APPEND root=UUID=fake " MARK "\n"
int trial_feed(void);
static const char *cmd=MARK, *menu=MENU, *input;
static int opened, closed, ticks, timeout=28, probes, fault, nw;
static char trace[32];
static jmp_buf held;
static bool interrupt_read;
enum { NO_OPEN=1, NO_IOCTL, NO_FIRST, NO_FEED, NO_MAGIC, NO_CLOSE, NO_CLOCK, NO_SLEEP, USER };

uid_t __wrap_getuid(void) { return fault==USER ? 1000U : 0U; }
uid_t __wrap_geteuid(void) { return 0; }
int __wrap_uname(struct utsname *u) { strcpy(u->release,"6.18.71-test"); return 0; }
int __wrap_open(const char *path,int flags,...) {
    CHECK(flags&O_NOFOLLOW);
    if (!strcmp(path,"/proc/cmdline")) input=cmd;
    else if (!strcmp(path,"/boot/extlinux/extlinux-candidate.conf")) input=menu;
    else {
        CHECK(!strcmp(path,"/dev/watchdog0") && (flags&O_WRONLY));
        ++opened;
        return fault==NO_OPEN ? -1 : 42;
    }
    return input ? 41 : -1;
}
ssize_t __wrap_read(int fd,void *out,size_t cap) {
    CHECK(fd==41);
    if (interrupt_read) { interrupt_read=false; errno=EINTR; return -1; }
    size_t n=strlen(input);
    if (n>7) n=7;
    if (n>cap) n=cap;
    memcpy(out,input,n); input+=n;
    return (ssize_t)n;
}
int __wrap_close(int fd) {
    CHECK(fd==41 || fd==42);
    if (fd==42) { ++closed; if (fault==NO_CLOSE) return -1; }
    return 0;
}
ssize_t __wrap_write(int fd,const void *buf,size_t n) {
    CHECK(fd==42 && n==1 && nw<31 && !closed);
    char c=*(const char*)buf;
    if ((fault==NO_FIRST && !nw) || (fault==NO_FEED && nw) || (fault==NO_MAGIC && c=='V')) return 0;
    trace[nw++]=c;
    return 1;
}
int __wrap_ioctl(int fd,unsigned long request,...) {
    CHECK(fd==42 && request==WDIOC_GETTIMEOUT);
    va_list ap;
    va_start(ap,request);
    *va_arg(ap,int*)=timeout;
    va_end(ap);
    return fault==NO_IOCTL ? -1 : 0;
}
int __wrap_clock_gettime(clockid_t id,struct timespec *t) {
    CHECK(id==CLOCK_MONOTONIC);
    *t=(struct timespec){100,900000000};
    return fault==NO_CLOCK ? -1 : 0;
}
int __wrap_clock_nanosleep(clockid_t id,int flags,const struct timespec *t,struct timespec *rem) {
    CHECK(id==CLOCK_MONOTONIC && flags==TIMER_ABSTIME && !rem);
    CHECK(t->tv_sec*1000+t->tv_nsec/1000000==100900+(timeout>=20 ? 10000 : timeout*500));
    CHECK(t->tv_nsec<1000000000);
    if (fault==NO_SLEEP) return EINVAL;
    return ticks++==0 ? EINTR : 0;
}
enum raw_error __wrap_raw_execute(const struct raw_request *r,struct raw_snapshot *s) {
    CHECK(!strcmp(r->path,"/dev/mmcblk2") && r->action==RAW_INSPECT && r->device && !r->allow_block_write);
    *s=(struct raw_snapshot){};
    struct raw_record a={.sequence=77}, b={.sequence=78};
    switch (++probes) {
    case 1: a.upgrade=b.upgrade=1; b.count=1; break;
    case 2: return RAW_BUSY;
    case 3: return RAW_IO;
    case 4: return RAW_IDENTITY;
    case 5: s->selection=RAW_INVALID; s->pair.selected=-1; return RAW_OK;
    case 6: a.upgrade=1; a.count=1; break;
    case 7: b.sequence=a.sequence; a.upgrade=1; break;
    case 8: b.sequence=0xffffffffU; break;
    case 9: a.count=1; break;
    case 10: case 11: break;
    default: abort();
    }
    raw_encode(s->sectors[0],&a); raw_encode(s->sectors[1],&b);
    if (probes==10) s->sectors[0][17]^=1;
    s->selection=raw_select(&s->pair,s->sectors[0],512,s->sectors[1],512);
    return RAW_OK;
}
int __wrap_pause(void) { longjmp(held,1); }

static void reset(void) {
    opened=closed=ticks=probes=fault=nw=0;
    memset(trace,0,sizeof trace);
}
int main(int argc,char **argv) {
    CHECK(argc==2);
    if (!strcmp(argv[1],"identity")) {
        cmd="root=demo no_" MARK; CHECK(trial_feed()==0);
        cmd=MARK " " MARK; CHECK(trial_feed()==3);
        cmd="eaidk_ota_trial=bad@abcd12345678"; CHECK(trial_feed()==3);
        cmd="eaidk_ota_trial=6.18.71-test@xyz"; CHECK(trial_feed()==3);
        cmd=MARK;
        const char *bad[]={nullptr,HEADER "# APPEND " MARK,MENU MENU,HEADER "APPEND " MARK " " MARK,
            HEADER "APPEND " MARK "x","default a\nlabel b\nLINUX /Image-6.18.71-test\nAPPEND " MARK,
            "default a\nlabel a\nLINUX /Image-other\nAPPEND " MARK};
        for (size_t i=0;i<sizeof bad/sizeof *bad;++i) { menu=bad[i]; CHECK(trial_feed()==3); }
        CHECK(!opened);
    } else if (!strcmp(argv[1],"lifecycle")) {
        cmd=MARK " eaidk_ota_hang_test=10";
        for (timeout=28;timeout>0;timeout-=3) {
            reset(); interrupt_read=true; CHECK(!trial_feed() && !interrupt_read);
            CHECK(!strcmp(trace,"xxxxxxxxxxxV") && opened==1 && closed==1 && ticks==12);
        }
    } else if (!strcmp(argv[1],"faults")) {
        for (int i=1;i<=USER;++i) {
            reset(); fault=i; CHECK(trial_feed()==1);
            CHECK(closed==(i!=NO_OPEN && i!=USER));
            CHECK((strchr(trace,'V')!=nullptr)==(i==NO_CLOSE));
            reset(); CHECK(!trial_feed() && closed==1);
        }
        reset(); timeout=0; CHECK(trial_feed()==1 && !strcmp(trace,"x"));
    } else if (!strcmp(argv[1],"hang")) {
        cmd=MARK " eaidk_ota_hang_test=1";
        menu=HEADER " APPEND eaidk_ota_hang_test=1 eaidk_ota_hang_test=1 " MARK "\n";
        if (!setjmp(held)) CHECK(trial_feed()==3);
        CHECK(!opened);
        menu=MENU;
        if (!setjmp(held)) CHECK(trial_feed()==3);
        CHECK(!opened);
        menu=HEADER " APPEND root=UUID=fake eaidk_ota_hang_test=1 " MARK "\n";
        cmd=MARK;
        CHECK(trial_feed()==3 && !opened);
        cmd=MARK " eaidk_ota_hang_test=1 eaidk_ota_hang_test=1";
        if (!setjmp(held)) CHECK(trial_feed()==3);
        CHECK(!opened);
        cmd=MARK " eaidk_ota_hang_test=1";
        if (!setjmp(held)) { trial_feed(); abort(); }
        CHECK(!strcmp(trace,"x") && !closed && !probes && !ticks);
    } else abort();
}
