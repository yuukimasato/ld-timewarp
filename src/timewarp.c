/*
 * timewarp.c - user-space time dilation for Linux processes (LD_PRELOAD)
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Semantics:
 *   - clock reads  -> virtual time:  virt = anchor + scale * (real - anchor)
 *   - sleeps/waits -> duration / scale
 * Both are scaled together so the process keeps a consistent internal timeline
 * while real time passes faster (scale > 1) or slower (scale < 1).
 *
 * Environment:
 *   TIMEWARP_SCALE=<double>          initial scale, default 1.0 (0.01..1000)
 *   TIMEWARP_SCALE_REALTIME=1        also scale CLOCK_REALTIME (off by default:
 *                                    scaling wall-clock time can break TLS
 *                                    certificate checks and request signatures)
 *   TIMEWARP_CTL=<file>              optional control file: its value replaces
 *                                    the scale at runtime (polled every 0.5s)
 *   TIMEWARP_LOG=<file>              optional startup log (pid/comm/scale)
 *   TIMEWARP_SKIP_CHROMIUM=1         do not scale Chromium/Electron helper
 *                                    processes (cmdline contains "--type=")
 *
 * Example:
 *   LD_PRELOAD=./libtimewarp.so TIMEWARP_SCALE=10 ./your_program
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/poll.h>
#include <sys/select.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

/* ---- configuration ---- */
static volatile double g_scale = 1.0;  /* time scale: >1 faster, <1 slower */
static int    g_scale_rt = 0;          /* also scale CLOCK_REALTIME? */

/* Runtime scale control: if TIMEWARP_CTL points to a file, its value is
   applied (polled at most every 0.5s per process). No restart needed. */
static int    g_lock_scale = 0;        /* locked to 1x (skipped child process) */
static char   g_ctl_path[256] = "";
static double g_last_refresh = -1e9;

static void refresh_scale(void) {
    if (g_lock_scale || !g_ctl_path[0]) return;
    struct timespec ts;
    if (syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &ts) != 0) return;
    double now = (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
    if (now - g_last_refresh < 0.5) return;
    g_last_refresh = now;
    int fd = open(g_ctl_path, O_RDONLY);
    if (fd < 0) return;
    char buf[32] = {0};
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return;
    double v = atof(buf);
    if (v < 0.01) v = 0.01;
    if (v > 1000.0) v = 1000.0;
    g_scale = v;
}

/* ---- real function pointers (resolved via dlsym) ---- */
static int  (*real_clock_gettime)(clockid_t, struct timespec *);
static int  (*real_gettimeofday)(struct timeval *, void *);
static time_t (*real_time)(time_t *);
static int  (*real_nanosleep)(const struct timespec *, struct timespec *);
static int  (*real_clock_nanosleep)(clockid_t, int, const struct timespec *, struct timespec *);
static unsigned int (*real_sleep)(unsigned int);
static int  (*real_usleep)(useconds_t);
static int  (*real_poll)(struct pollfd *, nfds_t, int);
static int  (*real_ppoll)(struct pollfd *, nfds_t, const struct timespec *, const sigset_t *);
static int  (*real_epoll_wait)(int, struct epoll_event *, int, int);
static int  (*real_epoll_pwait)(int, struct epoll_event *, int, int, const sigset_t *);
static int  (*real_select)(int, fd_set *, fd_set *, fd_set *, struct timeval *);
static int  (*real_pselect)(int, fd_set *, fd_set *, fd_set *, const struct timespec *, const sigset_t *);
static int  (*real_timerfd_create)(int, int);
static int  (*real_timerfd_settime)(int, int, const struct itimerspec *, struct itimerspec *);
static int  (*real_pthread_cond_timedwait)(pthread_cond_t *, pthread_mutex_t *, const struct timespec *);
static int  (*real_sem_timedwait)(sem_t *, const struct timespec *);

static void resolve_all(void) {
    if (!real_clock_gettime) real_clock_gettime = (int (*)(clockid_t, struct timespec *))dlsym(RTLD_NEXT, "clock_gettime");
    if (!real_gettimeofday) real_gettimeofday = (int (*)(struct timeval *, void *))dlsym(RTLD_NEXT, "gettimeofday");
    if (!real_time) real_time = (time_t (*)(time_t *))dlsym(RTLD_NEXT, "time");
    if (!real_nanosleep) real_nanosleep = (int (*)(const struct timespec *, struct timespec *))dlsym(RTLD_NEXT, "nanosleep");
    if (!real_clock_nanosleep) real_clock_nanosleep = (int (*)(clockid_t, int, const struct timespec *, struct timespec *))dlsym(RTLD_NEXT, "clock_nanosleep");
    if (!real_sleep) real_sleep = (unsigned int (*)(unsigned int))dlsym(RTLD_NEXT, "sleep");
    if (!real_usleep) real_usleep = (int (*)(useconds_t))dlsym(RTLD_NEXT, "usleep");
    if (!real_poll) real_poll = (int (*)(struct pollfd *, nfds_t, int))dlsym(RTLD_NEXT, "poll");
    if (!real_ppoll) real_ppoll = (int (*)(struct pollfd *, nfds_t, const struct timespec *, const sigset_t *))dlsym(RTLD_NEXT, "ppoll");
    if (!real_epoll_wait) real_epoll_wait = (int (*)(int, struct epoll_event *, int, int))dlsym(RTLD_NEXT, "epoll_wait");
    if (!real_epoll_pwait) real_epoll_pwait = (int (*)(int, struct epoll_event *, int, int, const sigset_t *))dlsym(RTLD_NEXT, "epoll_pwait");
    if (!real_select) real_select = (int (*)(int, fd_set *, fd_set *, fd_set *, struct timeval *))dlsym(RTLD_NEXT, "select");
    if (!real_pselect) real_pselect = (int (*)(int, fd_set *, fd_set *, fd_set *, const struct timespec *, const sigset_t *))dlsym(RTLD_NEXT, "pselect");
    if (!real_timerfd_create) real_timerfd_create = (int (*)(int, int))dlsym(RTLD_NEXT, "timerfd_create");
    if (!real_timerfd_settime) real_timerfd_settime = (int (*)(int, int, const struct itimerspec *, struct itimerspec *))dlsym(RTLD_NEXT, "timerfd_settime");
    if (!real_pthread_cond_timedwait) real_pthread_cond_timedwait = (int (*)(pthread_cond_t *, pthread_mutex_t *, const struct timespec *))dlsym(RTLD_NEXT, "pthread_cond_timedwait");
    if (!real_sem_timedwait) real_sem_timedwait = (int (*)(sem_t *, const struct timespec *))dlsym(RTLD_NEXT, "sem_timedwait");
}

__attribute__((constructor)) static void ts2_init(void) {
    resolve_all();
    refresh_scale();
    const char *s = getenv("TIMEWARP_SCALE");
    if (s && *s) { double v = atof(s); if (v >= 0.01 && v <= 1000.0) g_scale = v; }
    const char *ctlp = getenv("TIMEWARP_CTL");
    if (ctlp && *ctlp) { strncpy(g_ctl_path, ctlp, sizeof(g_ctl_path) - 1); }
    const char *rt = getenv("TIMEWARP_SCALE_REALTIME");
    if (rt && *rt == '1') g_scale_rt = 1;

    /* Optional: skip Chromium/Electron helper processes ("--type=..."), which
       only render UI/GPU work; scaling them usually just makes the UI laggy.
       Opt-in via TIMEWARP_SKIP_CHROMIUM=1. */
    const char *skip_env = getenv("TIMEWARP_SKIP_CHROMIUM");
    int skip_ui = (skip_env && *skip_env == '1');
    if (skip_ui && g_scale != 1.0) {
        char cmd[4096] = {0};
        int fd = open("/proc/self/cmdline", O_RDONLY);
        if (fd >= 0) { ssize_t n = read(fd, cmd, sizeof(cmd) - 1); close(fd); (void)n; }
        if (strstr(cmd, "--type=")) { g_scale = 1.0; g_lock_scale = 1; }  /* lock child to 1x */
    }

    const char *logpath = getenv("TIMEWARP_LOG");
    if (logpath && *logpath && g_scale != 1.0) {
        char comm[64] = {0};
        int fd = open("/proc/self/comm", O_RDONLY);
        if (fd >= 0) { ssize_t n = read(fd, comm, sizeof(comm) - 1); close(fd); if (n > 0 && comm[n-1] == '\n') comm[n-1] = 0; }
        char line[256];
        int len = snprintf(line, sizeof(line), "timewarp pid=%d comm=%s scale=%.2f realtime=%d\n",
                           (int)getpid(), comm, g_scale, g_scale_rt);
        int lf = open(logpath, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (lf >= 0) { ssize_t w = write(lf, line, (size_t)len); (void)w; close(lf); }
    }
}

/* ---- clock handling ---- */
#define MAX_CLOCKS 32
struct anchor { int inited; double factor; struct timespec real, virt; };
static struct anchor g_anchors[MAX_CLOCKS];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static int is_mono(clockid_t c) {
    return c == CLOCK_MONOTONIC || c == CLOCK_MONOTONIC_RAW ||
           c == CLOCK_MONOTONIC_COARSE || c == CLOCK_BOOTTIME;
}
static int is_real(clockid_t c) {
    return c == CLOCK_REALTIME || c == CLOCK_REALTIME_COARSE;
}

static void virt_now(clockid_t clk, struct timespec *out) {
    struct timespec real;
    if (real_clock_gettime) {
        if (real_clock_gettime(clk, &real) != 0) { out->tv_sec = 0; out->tv_nsec = 0; return; }
    } else if (syscall(SYS_clock_gettime, clk, &real) != 0) {
        out->tv_sec = 0; out->tv_nsec = 0; return;
    }
    if (g_scale == 1.0 || (!is_mono(clk) && !(is_real(clk) && g_scale_rt))) { *out = real; return; }

    long long idx = ((long long)clk) & (MAX_CLOCKS - 1);
    struct anchor *a = &g_anchors[idx];
    pthread_mutex_lock(&g_lock);
    if (!a->inited) {
        a->real = real; a->virt = real; a->factor = g_scale; a->inited = 1;
    } else if (a->factor != g_scale) {
        /* Scale changed at runtime: advance the virtual clock with the old scale, then switch to the new one (keeps the virtual timeline continuous). */
        double d0 = (double)(real.tv_sec - a->real.tv_sec) +
                    (double)(real.tv_nsec - a->real.tv_nsec) / 1e9;
        double v0 = (double)a->virt.tv_sec + (double)a->virt.tv_nsec / 1e9 + a->factor * d0;
        a->virt.tv_sec = (time_t)v0;
        a->virt.tv_nsec = (long)((v0 - (double)a->virt.tv_sec) * 1e9);
        if (a->virt.tv_nsec < 0) a->virt.tv_nsec = 0;
        if (a->virt.tv_nsec > 999999999L) a->virt.tv_nsec = 999999999L;
        a->real = real;
        a->factor = g_scale;
    }
    struct timespec br = a->real, bv = a->virt;
    pthread_mutex_unlock(&g_lock);

    double d = (double)(real.tv_sec - br.tv_sec) + (double)(real.tv_nsec - br.tv_nsec) / 1e9;
    double v = (double)bv.tv_sec + (double)bv.tv_nsec / 1e9 + g_scale * d;
    out->tv_sec = (time_t)v;
    out->tv_nsec = (long)((v - (double)out->tv_sec) * 1e9);
    if (out->tv_nsec < 0) out->tv_nsec = 0;
    if (out->tv_nsec > 999999999L) out->tv_nsec = 999999999L;
}

static struct timespec div_dur(struct timespec t) {
    struct timespec r = {0, 0};
    double ns = (double)t.tv_sec * 1e9 + (double)t.tv_nsec;
    ns /= g_scale;
    if (ns < 1.0 && (t.tv_sec > 0 || t.tv_nsec > 0)) ns = 1.0;
    r.tv_sec = (time_t)(ns / 1e9);
    r.tv_nsec = (long)(ns - (double)r.tv_sec * 1e9);
    return r;
}

static struct timespec diff_ts(struct timespec a, struct timespec b) {
    struct timespec r = {a.tv_sec - b.tv_sec, a.tv_nsec - b.tv_nsec};
    if (r.tv_nsec < 0) { r.tv_nsec += 1000000000L; r.tv_sec -= 1; }
    return r;
}

/* ---- clock reads ---- */
int clock_gettime(clockid_t clk, struct timespec *tp) {
    resolve_all();
    refresh_scale();
    virt_now(clk, tp);
    return 0;
}

int clock_getres(clockid_t clk, struct timespec *res) {
    resolve_all();
    refresh_scale();
    static int (*real_fn)(clockid_t, struct timespec *);
    if (!real_fn) real_fn = (int (*)(clockid_t, struct timespec *))dlsym(RTLD_NEXT, "clock_getres");
    return real_fn ? real_fn(clk, res) : syscall(SYS_clock_getres, clk, res);
}

int gettimeofday(struct timeval *tv, void *tz) {
    (void)tz;
    resolve_all();
    refresh_scale();
    struct timespec ts;
    virt_now(CLOCK_REALTIME, &ts);
    tv->tv_sec = ts.tv_sec;
    tv->tv_usec = ts.tv_nsec / 1000;
    return 0;
}

time_t time(time_t *tloc) {
    resolve_all();
    refresh_scale();
    struct timespec ts;
    virt_now(CLOCK_REALTIME, &ts);
    if (tloc) *tloc = ts.tv_sec;
    return ts.tv_sec;
}

/* ---- sleeps and waits ---- */
int nanosleep(const struct timespec *req, struct timespec *rem) {
    resolve_all();
    refresh_scale();
    if (g_scale == 1.0 || !req) return real_nanosleep ? real_nanosleep(req, rem) : syscall(SYS_nanosleep, req, rem);
    struct timespec r = div_dur(*req);
    return real_nanosleep ? real_nanosleep(&r, rem) : syscall(SYS_nanosleep, &r, rem);
}

int clock_nanosleep(clockid_t clk, int flags, const struct timespec *req, struct timespec *rem) {
    resolve_all();
    refresh_scale();
    if (g_scale == 1.0 || !req || !(flags & TIMER_ABSTIME)) {
        struct timespec r = (req && g_scale != 1.0) ? div_dur(*req) : *req;
        if (real_clock_nanosleep) return real_clock_nanosleep(clk, flags, &r, rem);
        return syscall(SYS_clock_nanosleep, clk, flags, &r, rem);
    }
    struct timespec vnow;
    virt_now(clk, &vnow);
    struct timespec rel = diff_ts(*req, vnow);
    if (rel.tv_sec < 0) return 0;
    struct timespec r = div_dur(rel);
    int rc = real_nanosleep ? real_nanosleep(&r, NULL) : syscall(SYS_nanosleep, &r, NULL);
    return rc == 0 ? 0 : errno;
}

unsigned int sleep(unsigned int seconds) {
    resolve_all();
    refresh_scale();
    if (g_scale == 1.0) return real_sleep ? real_sleep(seconds) : 0;
    struct timespec req = {(time_t)seconds, 0};
    struct timespec r = div_dur(req);
    if (real_nanosleep) return real_nanosleep(&r, NULL) == 0 ? 0 : 1;
    return syscall(SYS_nanosleep, &r, NULL) == 0 ? 0 : 1;
}

int usleep(useconds_t usec) {
    resolve_all();
    refresh_scale();
    if (g_scale == 1.0) return real_usleep ? real_usleep(usec) : 0;
    struct timespec req = {(time_t)(usec / 1000000), (long)(usec % 1000000) * 1000L};
    struct timespec r = div_dur(req);
    return real_nanosleep ? real_nanosleep(&r, NULL) : syscall(SYS_nanosleep, &r, NULL);
}

int poll(struct pollfd *fds, nfds_t nfds, int timeout) {
    resolve_all();
    refresh_scale();
    if (!real_poll) return syscall(SYS_poll, fds, nfds, timeout);
    if (g_scale == 1.0 || timeout <= 0) return real_poll(fds, nfds, timeout);
    int t = (int)((double)timeout / g_scale);
    return real_poll(fds, nfds, t < 1 ? 1 : t);
}

int ppoll(struct pollfd *fds, nfds_t nfds, const struct timespec *tmo, const sigset_t *sigmask) {
    resolve_all();
    refresh_scale();
    if (!real_ppoll) return syscall(SYS_ppoll, fds, nfds, tmo, sigmask, 8);
    if (g_scale == 1.0 || !tmo) return real_ppoll(fds, nfds, tmo, sigmask);
    struct timespec r = div_dur(*tmo);
    return real_ppoll(fds, nfds, &r, sigmask);
}

int epoll_wait(int epfd, struct epoll_event *events, int maxevents, int timeout) {
    resolve_all();
    refresh_scale();
    if (!real_epoll_wait) return syscall(SYS_epoll_wait, epfd, events, maxevents, timeout);
    if (g_scale == 1.0 || timeout <= 0) return real_epoll_wait(epfd, events, maxevents, timeout);
    int t = (int)((double)timeout / g_scale);
    return real_epoll_wait(epfd, events, maxevents, t < 1 ? 1 : t);
}

int epoll_pwait(int epfd, struct epoll_event *events, int maxevents, int timeout, const sigset_t *sigmask) {
    resolve_all();
    refresh_scale();
    if (!real_epoll_pwait) return syscall(SYS_epoll_pwait, epfd, events, maxevents, timeout, sigmask, 8);
    if (g_scale == 1.0 || timeout <= 0) return real_epoll_pwait(epfd, events, maxevents, timeout, sigmask);
    int t = (int)((double)timeout / g_scale);
    return real_epoll_pwait(epfd, events, maxevents, t < 1 ? 1 : t, sigmask);
}

int select(int nfds, fd_set *r, fd_set *w, fd_set *e, struct timeval *tv) {
    resolve_all();
    refresh_scale();
    if (!real_select) return -1;
    if (g_scale == 1.0 || !tv) return real_select(nfds, r, w, e, tv);
    double us = (double)tv->tv_sec * 1e6 + (double)tv->tv_usec;
    us /= g_scale;
    if (us < 1.0) us = 1.0;
    struct timeval st = {(time_t)(us / 1e6), (suseconds_t)((long long)us % 1000000)};
    return real_select(nfds, r, w, e, &st);
}

int pselect(int nfds, fd_set *r, fd_set *w, fd_set *e, const struct timespec *ts, const sigset_t *mask) {
    resolve_all();
    refresh_scale();
    if (!real_pselect) return -1;
    if (g_scale == 1.0 || !ts) return real_pselect(nfds, r, w, e, ts, mask);
    struct timespec s = div_dur(*ts);
    return real_pselect(nfds, r, w, e, &s, mask);
}

/* timerfd: remember each fd clock type so absolute timers can be converted */
#define MAX_TFD 4096
static signed char g_tfd_clock[MAX_TFD];

int timerfd_create(int clockid, int flags) {
    resolve_all();
    refresh_scale();
    if (!real_timerfd_create) return syscall(SYS_timerfd_create, clockid, flags);
    int fd = real_timerfd_create(clockid, flags);
    if (fd >= 0 && fd < MAX_TFD) {
        signed char c = is_mono(clockid) ? 1 : (is_real(clockid) ? 2 : 0);
        g_tfd_clock[fd] = c;
    }
    return fd;
}

int timerfd_settime(int fd, int flags, const struct itimerspec *nv, struct itimerspec *old) {
    resolve_all();
    refresh_scale();
    if (!real_timerfd_settime) return syscall(SYS_timerfd_settime, fd, flags, nv, old);
    if (g_scale == 1.0 || !nv || fd < 0 || fd >= MAX_TFD) return real_timerfd_settime(fd, flags, nv, old);

    signed char kind = g_tfd_clock[fd];
    int mono = (kind == 1);
    int real = (kind != 1);  /* unknown fd: treat as realtime (conservative) */
    if (real && !g_scale_rt) return real_timerfd_settime(fd, flags, nv, old);

    struct itimerspec out = *nv;
    out.it_interval = (nv->it_interval.tv_sec || nv->it_interval.tv_nsec) ? div_dur(nv->it_interval) : nv->it_interval;

    if (flags & TFD_TIMER_ABSTIME) {
        clockid_t clk = mono ? CLOCK_MONOTONIC : CLOCK_REALTIME;
        struct timespec vnow;
        virt_now(clk, &vnow);
        struct timespec rel = diff_ts(nv->it_value, vnow);
        if (rel.tv_sec < 0) { rel.tv_sec = 0; rel.tv_nsec = 0; }
        out.it_value = div_dur(rel);
        return real_timerfd_settime(fd, flags & ~TFD_TIMER_ABSTIME, &out, old);
    }
    out.it_value = div_dur(nv->it_value);
    return real_timerfd_settime(fd, flags, &out, old);
}

/* absolute-timeout cond/sem: convert virtual remaining -> real remaining */
int pthread_cond_timedwait(pthread_cond_t *cond, pthread_mutex_t *mutex, const struct timespec *abstime) {
    resolve_all();
    refresh_scale();
    if (!real_pthread_cond_timedwait) return ETIMEDOUT;
    if (g_scale == 1.0) return real_pthread_cond_timedwait(cond, mutex, abstime);
    struct timespec vnow;
    virt_now(CLOCK_REALTIME, &vnow);
    struct timespec rel = diff_ts(*abstime, vnow);
    if (rel.tv_sec < 0) return real_pthread_cond_timedwait(cond, mutex, abstime);
    struct timespec wait = div_dur(rel);
    struct timespec real_now;
    if (real_clock_gettime) { if (real_clock_gettime(CLOCK_REALTIME, &real_now) != 0) return real_pthread_cond_timedwait(cond, mutex, abstime); }
    else return real_pthread_cond_timedwait(cond, mutex, abstime);
    struct timespec abs = {real_now.tv_sec + wait.tv_sec, real_now.tv_nsec + wait.tv_nsec};
    if (abs.tv_nsec >= 1000000000L) { abs.tv_nsec -= 1000000000L; abs.tv_sec += 1; }
    return real_pthread_cond_timedwait(cond, mutex, &abs);
}

int sem_timedwait(sem_t *sem, const struct timespec *abstime) {
    resolve_all();
    refresh_scale();
    if (!real_sem_timedwait) return -1;
    if (g_scale == 1.0) return real_sem_timedwait(sem, abstime);
    struct timespec vnow;
    virt_now(CLOCK_REALTIME, &vnow);
    struct timespec rel = diff_ts(*abstime, vnow);
    if (rel.tv_sec < 0) return real_sem_timedwait(sem, abstime);
    struct timespec wait = div_dur(rel);
    struct timespec real_now;
    if (!real_clock_gettime || real_clock_gettime(CLOCK_REALTIME, &real_now) != 0) return real_sem_timedwait(sem, abstime);
    struct timespec abs = {real_now.tv_sec + wait.tv_sec, real_now.tv_nsec + wait.tv_nsec};
    if (abs.tv_nsec >= 1000000000L) { abs.tv_nsec -= 1000000000L; abs.tv_sec += 1; }
    return real_sem_timedwait(sem, &abs);
}
