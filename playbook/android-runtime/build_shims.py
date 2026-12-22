#!/usr/bin/env python3
"""Build QNX ARMv7 shims, stubs, and helper binaries for running BB10's Android 4.3 runtime on PlayBook."""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PLAYBOOK_DIR = os.path.abspath(os.path.join(HERE, ".."))
UNRESOLVED_TXT = os.path.join(PLAYBOOK_DIR, "analysis/bb10rt/unresolved.txt")
QNX_TARGET = os.environ.get(
    "QNX_TARGET",
    os.path.join(PLAYBOOK_DIR, "sdk/psyden-gcc9/playbook-gcc9/qnx650"),
)
QNX_HOST = os.environ.get(
    "QNX_HOST",
    os.path.join(QNX_TARGET, "x86_64-linux"),
)
CC = os.path.join(QNX_TARGET, "bin/arm-blackberry-qnx8eabi-gcc")

OUT_SRC = os.path.join(HERE, "out", "gen-src")
OUT_LIB = os.path.join(HERE, "out", "shims")
OUT_BIN = os.path.join(HERE, "out", "bin")
os.makedirs(OUT_SRC, exist_ok=True)
os.makedirs(OUT_LIB, exist_ok=True)
os.makedirs(OUT_BIN, exist_ok=True)

CFLAGS = [
    "-march=armv7-a",
    "-mtune=cortex-a9",
    "-mfpu=neon",
    "-mfloat-abi=softfp",
    "-O2",
    "-fPIC",
    "-Wall",
    "-Wextra",
    "-Wno-unused-parameter",
]
LDFLAGS = ["-shared", "-static-libgcc"]

SLOG2_C = r"""
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct slog2_buf {
    char name[64];
    uint8_t verbosity;
} slog2_buf_t;

typedef slog2_buf_t *slog2_buffer_t;

typedef struct {
    const char *buffer_name;
    int num_pages;
} slog2_buffer_config_t;

typedef struct {
    int num_buffers;
    const char *buffer_set_name;
    uint8_t verbosity_level;
    slog2_buffer_config_t buffer_config[4];
} slog2_buffer_set_config_t;

static slog2_buf_t g_default_storage = { "default", 5 };
static slog2_buffer_t g_default_buf = &g_default_storage;
static slog2_buf_t g_pool[32];
static int g_pool_used = 0;

static void slog2_emit(slog2_buffer_t buf, uint16_t code, uint8_t severity, const char *msg) {
    char line[1024];
    const char *bname = (buf && buf->name[0]) ? buf->name : "slog2";
    int n = snprintf(line, sizeof(line), "[%d:%s:s%u:c%u] %s\n",
                     (int)getpid(), bname, (unsigned)severity, (unsigned)code,
                     msg ? msg : "(null)");
    if (n <= 0) return;
    if ((size_t)n >= sizeof(line)) n = (int)sizeof(line) - 1;

    const char *to_stderr = getenv("BB10RT_SLOG2_STDERR");
    if (to_stderr && to_stderr[0] == '1') {
        (void)write(2, line, (size_t)n);
    }
    const char *logpath = getenv("BB10RT_SLOG2_FILE");
    if (!logpath || !logpath[0]) logpath = "/var/bb10rt/logs/slog2.log";
    int fd = open(logpath, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd >= 0) {
        (void)write(fd, line, (size_t)n);
        close(fd);
    }
}

int slog2_register(slog2_buffer_set_config_t *config, slog2_buffer_t *handles, uint32_t flags) {
    if (!config || !handles || config->num_buffers <= 0) {
        errno = EINVAL;
        return -1;
    }
    int count = config->num_buffers;
    if (count > 4) count = 4;
    for (int i = 0; i < count; i++) {
        slog2_buf_t *b = &g_pool[g_pool_used++ & 31];
        const char *nm = config->buffer_config[i].buffer_name;
        if (!nm || !nm[0]) nm = config->buffer_set_name;
        if (!nm || !nm[0]) nm = "bb10";
        snprintf(b->name, sizeof(b->name), "%s", nm);
        b->verbosity = config->verbosity_level ? config->verbosity_level : 5;
        handles[i] = b;
    }
    return 0;
}

slog2_buffer_t slog2_set_default_buffer(slog2_buffer_t buffer) {
    slog2_buffer_t prev = g_default_buf;
    if (buffer) g_default_buf = buffer;
    return prev;
}

int slog2_reset(void) {
    g_default_buf = &g_default_storage;
    return 0;
}

int slog2_set_verbosity(slog2_buffer_t buffer, uint8_t verbosity) {
    slog2_buffer_t b = buffer ? buffer : g_default_buf;
    if (b) b->verbosity = verbosity;
    return 0;
}

uint8_t slog2_get_verbosity(slog2_buffer_t buffer) {
    slog2_buffer_t b = buffer ? buffer : g_default_buf;
    return b ? b->verbosity : 5;
}

int vslog2f(slog2_buffer_t buffer, uint16_t code, uint8_t severity, const char *format, va_list arglist) {
    char msg[768];
    if (format) {
        vsnprintf(msg, sizeof(msg), format, arglist);
    } else {
        msg[0] = '\0';
    }
    slog2_emit(buffer ? buffer : g_default_buf, code, severity, msg);
    return 0;
}

int slog2f(slog2_buffer_t buffer, uint16_t code, uint8_t severity, const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    int r = vslog2f(buffer, code, severity, format, ap);
    va_end(ap);
    return r;
}

int slog2c(slog2_buffer_t buffer, uint16_t code, uint8_t severity, const char *data) {
    slog2_emit(buffer ? buffer : g_default_buf, code, severity, data);
    return 0;
}
"""

COMPAT_C = r"""
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

static void compat_log(const char *fmt, ...) {
    typedef int (*vslog2f_fn)(void *, uint16_t, uint8_t, const char *, va_list);
    static vslog2f_fn fn = NULL;
    if (!fn) fn = (vslog2f_fn)dlsym(RTLD_DEFAULT, "vslog2f");
    if (!fn) return;
    va_list ap;
    va_start(ap, fmt);
    fn(NULL, 0, 4, fmt, ap);
    va_end(ap);
}

/* Optional SIGSEGV register/stack dumper when BB10RT_TRAP_SEGV=1 */
static void bb10_segv_handler(int sig, siginfo_t *si, void *uctx) {
    ucontext_t *uc = (ucontext_t *)uctx;
    fprintf(stderr, "\n=== BB10RT SIGSEGV sig=%d addr=%p ===\n", sig, si ? si->si_addr : NULL);
    if (uc) {
        unsigned int *g = uc->uc_mcontext.cpu.gpr;
        fprintf(stderr, "r0=%08x r1=%08x r2=%08x r3=%08x\n", g[0], g[1], g[2], g[3]);
        fprintf(stderr, "r4=%08x r5=%08x r6=%08x r7=%08x\n", g[4], g[5], g[6], g[7]);
        fprintf(stderr, "r8=%08x r9=%08x sl=%08x fp=%08x\n", g[8], g[9], g[10], g[11]);
        fprintf(stderr, "ip=%08x sp=%08x lr=%08x pc=%08x\n", g[12], g[13], g[14], g[15]);
        unsigned int *sp = (unsigned int *)g[13];
        fprintf(stderr, "stack (%08x):\n", g[13]);
        for (int i = 0; i < 32; i += 4) {
            fprintf(stderr, "  +%02x: %08x %08x %08x %08x\n",
                    i * 4, sp[i], sp[i + 1], sp[i + 2], sp[i + 3]);
        }
    }
    fflush(stderr);
    _exit(139);
}

__attribute__((constructor))
static void bb10_install_trap(void) {
    const char *t = getenv("BB10RT_TRAP_SEGV");
    if (!t || t[0] != '1') return;
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = bb10_segv_handler;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
}

/* Opt-in SIGILL PC/instruction logger (active only when /tmp/a43_debug_sigill exists). */
static void (*g_orig_sigill_action)(int, siginfo_t *, void *) = NULL;
static void (*g_orig_sigill_handler)(int) = NULL;
static int g_orig_sigill_is_info = 0;

static void bb10_sigill_diag(int sig, siginfo_t *si, void *uctx) {
    ucontext_t *uc = (ucontext_t *)uctx;
    if (uc) {
        unsigned int *g = uc->uc_mcontext.cpu.gpr;
        unsigned int pc = g[15];
        unsigned int cpsr = uc->uc_mcontext.cpu.spsr;
        unsigned int w0 = 0, w1 = 0, w2 = 0;
        if (pc >= 0x10000u) {
            unsigned int *p = (unsigned int *)(uintptr_t)(pc & ~3u);
            w0 = p[-1]; w1 = p[0]; w2 = p[1];
        }
        compat_log("bb10_compat SIGILL: code=%d addr=%p pc=%08x lr=%08x sp=%08x cpsr=%08x r0=%08x r1=%08x insn=%08x %08x %08x",
                   si ? si->si_code : -1, si ? si->si_addr : NULL,
                   pc, g[14], g[13], cpsr, g[0], g[1], w0, w1, w2);
    }
    if (g_orig_sigill_is_info && g_orig_sigill_action) {
        g_orig_sigill_action(sig, si, uctx);
    } else if (!g_orig_sigill_is_info && g_orig_sigill_handler &&
               g_orig_sigill_handler != SIG_DFL && g_orig_sigill_handler != SIG_IGN) {
        g_orig_sigill_handler(sig);
    }
}

int sigaction(int sig, const struct sigaction *act, struct sigaction *oact) {
    typedef int (*fn_t)(int, const struct sigaction *, struct sigaction *);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "sigaction");
    if (!real_fn) return -1;
    if (sig == SIGILL && act &&
        act->sa_handler != SIG_DFL && act->sa_handler != SIG_IGN &&
        access("/tmp/a43_debug_sigill", F_OK) == 0) {
        struct sigaction wrapped = *act;
        if (act->sa_flags & SA_SIGINFO) {
            g_orig_sigill_action = act->sa_sigaction;
            g_orig_sigill_is_info = 1;
        } else {
            g_orig_sigill_handler = act->sa_handler;
            g_orig_sigill_is_info = 0;
        }
        wrapped.sa_sigaction = bb10_sigill_diag;
        wrapped.sa_flags |= SA_SIGINFO;
        return real_fn(sig, &wrapped, oact);
    }
    return real_fn(sig, act, oact);
}

/* --- ARM EABI & QNX libc/forensics gaps found by LD_BIND_NOW on PlayBook --- */

int __aeabi_idiv0(int r) { return r; }
long long __aeabi_ldiv0(long long r) { return r; }

int slogf(int opcode, int severity, const char *fmt, ...) {
    typedef int (*vslog2f_fn)(void *, uint16_t, uint8_t, const char *, va_list);
    static vslog2f_fn fn = NULL;
    if (!fn) fn = (vslog2f_fn)dlsym(RTLD_DEFAULT, "vslog2f");
    if (!fn) return 0;
    va_list ap;
    va_start(ap, fmt);
    int r = fn(NULL, (uint16_t)opcode, (uint8_t)severity, fmt, ap);
    va_end(ap);
    return r;
}

int forensics_logworthy_async(void *a, void *b, void *c, void *d) { return 0; }

/* Optional root-retention helper for binder daemon if non-root dup_chid is denied */
int setreuid(uid_t ruid, uid_t euid) {
    const char *kr = getenv("BB10RT_KEEP_ROOT");
    if (kr && kr[0] == '1') return 0;
    typedef int (*fn_t)(uid_t, uid_t);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "setreuid");
    return real_fn ? real_fn(ruid, euid) : -1;
}

/*
 * BB10's init and installd run as android_root (UID 800 on PlayBook, mapped
 * to 0 by libbionic) rather than real QNX root, so chown() to Android app UIDs
 * fails with EPERM on QNX6FS. When chown fails with EPERM under android_root,
 * widen permissions (0777 for dirs, 0666 for files) so target Android app UIDs
 * (system=810, apps=1000x) can read/write their own /data/data/<pkg> dirs.
 */
static void relax_for_app_uid(const char *path) {
    struct stat st;
    if (!path || stat(path, &st) != 0) return;
    typedef int (*chmod_fn_t)(const char *, mode_t);
    static chmod_fn_t real_chmod = NULL;
    if (!real_chmod) real_chmod = (chmod_fn_t)dlsym(RTLD_NEXT, "chmod");
    if (!real_chmod) return;
    real_chmod(path, S_ISDIR(st.st_mode) ? 0777 : 0666);
}

int chown(const char *path, uid_t owner, gid_t group) {
    typedef int (*fn_t)(const char *, uid_t, gid_t);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "chown");
    int r = real_fn ? real_fn(path, owner, group) : -1;
    if (r != 0 && errno == EPERM && (geteuid() == 0 || geteuid() == 800)) {
        relax_for_app_uid(path);
        errno = 0;
        return 0;
    }
    return r;
}

int lchown(const char *path, uid_t owner, gid_t group) {
    typedef int (*fn_t)(const char *, uid_t, gid_t);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "lchown");
    int r = real_fn ? real_fn(path, owner, group) : -1;
    if (r != 0 && errno == EPERM && (geteuid() == 0 || geteuid() == 800)) {
        relax_for_app_uid(path);
        errno = 0;
        return 0;
    }
    return r;
}

int fchown(int fd, uid_t owner, gid_t group) {
    typedef int (*fn_t)(int, uid_t, gid_t);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "fchown");
    int r = real_fn ? real_fn(fd, owner, group) : -1;
    if (r != 0 && errno == EPERM && (geteuid() == 0 || geteuid() == 800)) {
        struct stat st;
        if (fstat(fd, &st) == 0) {
            typedef int (*fchmod_fn_t)(int, mode_t);
            static fchmod_fn_t real_fchmod = NULL;
            if (!real_fchmod) real_fchmod = (fchmod_fn_t)dlsym(RTLD_NEXT, "fchmod");
            if (real_fchmod) real_fchmod(fd, S_ISDIR(st.st_mode) ? 0777 : 0666);
        }
        errno = 0;
        return 0;
    }
    return r;
}

int chmod(const char *path, mode_t mode) {
    typedef int (*fn_t)(const char *, mode_t);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "chmod");
    if (path && (geteuid() == 0 || geteuid() == 800)) {
        if (strncmp(path, "/data/dalvik-cache/", 19) == 0) {
            mode |= 0666;
        } else if (strncmp(path, "/data/data/", 11) == 0 ||
                   strncmp(path, "/data/user/", 11) == 0 ||
                   strncmp(path, "/data/app", 9) == 0 ||
                   strcmp(path, "/data/dalvik-cache") == 0) {
            struct stat st;
            if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
                mode |= 0777;
            }
        }
    }
    int r = real_fn ? real_fn(path, mode) : -1;
    if (r != 0 && errno == EPERM && (geteuid() == 0 || geteuid() == 800)) { errno = 0; return 0; }
    return r;
}

int fchmod(int fd, mode_t mode) {
    typedef int (*fn_t)(int, mode_t);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "fchmod");
    if (geteuid() == 800) {
        struct stat st;
        if (fstat(fd, &st) == 0) {
            mode |= S_ISDIR(st.st_mode) ? 0777 : 0666;
        }
    }
    int r = real_fn ? real_fn(fd, mode) : -1;
    if (r != 0 && errno == EPERM && (geteuid() == 0 || geteuid() == 800)) { errno = 0; return 0; }
    return r;
}

/*
 * BB10's PPSInvokeUserDefaults (/pps/system/navigator/control) and
 * QNXInvokeMenuService (/pps/services/menu/control) send synchronous PPS
 * queries on every PackageManager resolveActivity() / queryIntentActivities()
 * call. PlayBook's 2012 sys.navigator does not implement BB10's invoke PPS
 * protocol (and /pps/services/menu/control does not exist), yet PPSSyncSubscriber
 * still sleeps 5.0 s per call waiting for a reply (stalling F-Droid
 * AppDetailsActivity for 40+ seconds -> ANR).
 *
 * Provide an instant in-process socketpair PPS responder for these two
 * BB10-only control objects so every request gets an immediate matching
 * "@control\nres::<msg>\nid::<id>\nerr::not_supported\n" reply in <1 ms.
 */
#define MAX_SYNTH_PPS 8
static pthread_mutex_t g_spps_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int g_spps_active = 0;
static struct {
    int client_fd;
    int peer_fd;
    int is_wait;
} g_spps[MAX_SYNTH_PPS] = {
    {-1,-1,0},{-1,-1,0},{-1,-1,0},{-1,-1,0},
    {-1,-1,0},{-1,-1,0},{-1,-1,0},{-1,-1,0}
};

static int match_synth_pps(const char *path, int *is_wait_out) {
    if (!path) return 0;
    if (strcmp(path, "/pps/system/navigator/control") == 0 ||
        strcmp(path, "/pps/services/menu/control") == 0) {
        if (is_wait_out) *is_wait_out = 0;
        return 1;
    }
    if (strncmp(path, "/pps/system/navigator/control?", 30) == 0 ||
        strncmp(path, "/pps/services/menu/control?", 27) == 0) {
        if (is_wait_out) *is_wait_out = 1;
        return 1;
    }
    return 0;
}

static int open_synth_pps(const char *path) {
    int is_wait = 0;
    if (!match_synth_pps(path, &is_wait)) return -2;
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return -1;
    pthread_mutex_lock(&g_spps_lock);
    int slot = -1;
    for (int i = 0; i < MAX_SYNTH_PPS; i++) {
        if (g_spps[i].client_fd < 0) { slot = i; break; }
    }
    if (slot < 0) {
        pthread_mutex_unlock(&g_spps_lock);
        typedef int (*close_fn_t)(int);
        static close_fn_t real_close = NULL;
        if (!real_close) real_close = (close_fn_t)dlsym(RTLD_NEXT, "close");
        if (real_close) { real_close(sv[0]); real_close(sv[1]); }
        errno = EMFILE;
        return -1;
    }
    g_spps[slot].client_fd = sv[0];
    g_spps[slot].peer_fd = sv[1];
    g_spps[slot].is_wait = is_wait;
    g_spps_active++;
    pthread_mutex_unlock(&g_spps_lock);
    return sv[0];
}

static int find_synth_pps_slot(int fd) {
    for (int i = 0; i < MAX_SYNTH_PPS; i++) {
        if (g_spps[i].client_fd == fd) return i;
    }
    return -1;
}

static void extract_pps_field(const char *buf, size_t len, const char *key,
                              char *out, size_t out_sz) {
    out[0] = '\0';
    size_t klen = strlen(key);
    size_t i = 0;
    while (i < len) {
        size_t line_start = i;
        while (i < len && buf[i] != '\n') i++;
        size_t line_len = i - line_start;
        if (i < len && buf[i] == '\n') i++;
        if (line_len > klen && strncmp(buf + line_start, key, klen) == 0) {
            const char *val = buf + line_start + klen;
            size_t vlen = line_len - klen;
            while (vlen > 0 && (val[vlen - 1] == '\r' || val[vlen - 1] == ' ')) vlen--;
            if (vlen >= out_sz) vlen = out_sz - 1;
            memcpy(out, val, vlen);
            out[vlen] = '\0';
            return;
        }
    }
}

int open(const char *path, int oflag, ...) {
    int sfd = open_synth_pps(path);
    if (sfd != -2) return sfd;
    typedef int (*fn_t)(const char *, int, ...);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "open");
    if (!real_fn) { errno = ENOSYS; return -1; }
    if (oflag & O_CREAT) {
        va_list ap;
        va_start(ap, oflag);
        mode_t mode = (mode_t)va_arg(ap, int);
        va_end(ap);
        return real_fn(path, oflag, mode);
    }
    return real_fn(path, oflag);
}

int open64(const char *path, int oflag, ...) {
    int sfd = open_synth_pps(path);
    if (sfd != -2) return sfd;
    typedef int (*fn_t)(const char *, int, ...);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "open64");
    if (!real_fn) { errno = ENOSYS; return -1; }
    if (oflag & O_CREAT) {
        va_list ap;
        va_start(ap, oflag);
        mode_t mode = (mode_t)va_arg(ap, int);
        va_end(ap);
        return real_fn(path, oflag, mode);
    }
    return real_fn(path, oflag);
}

ssize_t write(int fd, const void *buf, size_t count) {
    typedef ssize_t (*fn_t)(int, const void *, size_t);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "write");
    if (!real_fn) { errno = ENOSYS; return -1; }

    if (!g_spps_active) return real_fn(fd, buf, count);

    int matched = 0;
    int peers[MAX_SYNTH_PPS];
    int npeers = 0;
    pthread_mutex_lock(&g_spps_lock);
    int slot = find_synth_pps_slot(fd);
    if (slot >= 0) {
        matched = 1;
        for (int i = 0; i < MAX_SYNTH_PPS; i++) {
            if (g_spps[i].peer_fd >= 0 && (g_spps[i].is_wait || i == slot)) {
                peers[npeers++] = g_spps[i].peer_fd;
            }
        }
    }
    pthread_mutex_unlock(&g_spps_lock);

    if (matched && buf && count > 0) {
        char msg[64], id[64];
        extract_pps_field((const char *)buf, count, "msg::", msg, sizeof(msg));
        extract_pps_field((const char *)buf, count, "id::", id, sizeof(id));
        if (msg[0] && id[0]) {
            char reply[256];
            int rlen = snprintf(reply, sizeof(reply),
                                "@control\nres::%s\nid::%s\nerr::not_supported\n",
                                msg, id);
            if (rlen > 0) {
                for (int i = 0; i < npeers; i++) {
                    (void)real_fn(peers[i], reply, (size_t)rlen);
                }
            }
        }
        return (ssize_t)count;
    }
    return real_fn(fd, buf, count);
}

int close(int fd) {
    typedef int (*fn_t)(int);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "close");
    if (!real_fn) { errno = ENOSYS; return -1; }

    if (!g_spps_active) return real_fn(fd);

    int peer_to_close = -1;
    pthread_mutex_lock(&g_spps_lock);
    int slot = find_synth_pps_slot(fd);
    if (slot >= 0) {
        peer_to_close = g_spps[slot].peer_fd;
        g_spps[slot].client_fd = -1;
        g_spps[slot].peer_fd = -1;
        g_spps[slot].is_wait = 0;
        if (g_spps_active > 0) g_spps_active--;
    }
    pthread_mutex_unlock(&g_spps_lock);
    if (peer_to_close >= 0) real_fn(peer_to_close);
    return real_fn(fd);
}

/*
 * BB10 QNX 6.6 added advice=5 (POSIX_MADV_DISCARD), used by Dalvik's
 * dvmHeapBitmapZero() and dvmHeapSource to discard and zero-fill anonymous
 * pages. PlayBook's 2014 QNX 6.6.0 kernel returns EINVAL for advice=5, leaving
 * stale GC mark bits set across collections and crashing scanObject().
 * Emulate advice=5 via MAP_PRIVATE|MAP_ANON|MAP_FIXED on page-aligned interior
 * ranges (releases physical RAM and guarantees demand-zero) plus memset on any
 * unaligned edges. Must be loaded via LD_PRELOAD so it interposes before libc.
 */
int posix_madvise(void *addr, size_t len, int advice) {
    if (advice == 5) {
        if (!addr || len == 0) return 0;
        uintptr_t start = (uintptr_t)addr;
        uintptr_t end = start + len;
        uintptr_t p_start = (start + 4095u) & ~(uintptr_t)4095u;
        uintptr_t p_end = end & ~(uintptr_t)4095u;
        if (p_start < p_end) {
            if (p_start > start) memset((void *)start, 0, p_start - start);
            void *r = mmap((void *)p_start, p_end - p_start,
                           PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
            if (r == MAP_FAILED) {
                memset((void *)p_start, 0, p_end - p_start);
            }
            if (end > p_end) memset((void *)p_end, 0, end - p_end);
        } else {
            memset(addr, 0, len);
        }
        return 0;
    }
    typedef int (*fn_t)(void *, size_t, int);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "posix_madvise");
    return real_fn ? real_fn(addr, len, advice) : 0;
}

int flock(int fd, int operation) {
    typedef int (*fn_t)(int, int);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "flock");
    if (!real_fn) {
        errno = ENOSYS;
        return -1;
    }
    int r = real_fn(fd, operation);
    if (r == -1 && errno == EBADF && (operation & LOCK_EX)) {
        int acc = fcntl(fd, F_GETFL);
        if (acc >= 0 && (acc & O_ACCMODE) == O_RDONLY) {
            /* QNX 6.5 maps flock(LOCK_EX) to POSIX fcntl(F_WRLCK), which rejects
             * O_RDONLY descriptors with EBADF; Linux/BB10 allow LOCK_EX on O_RDONLY
             * (used by Dalvik dvmLockCachedDexFile during isDexOptNeeded). Downgrade
             * to LOCK_SH so read-only callers still take a real advisory lock instead
             * of forcing PackageManager to re-dexopt every APK on every boot. */
            int sh_op = (operation & ~LOCK_EX) | LOCK_SH;
            r = real_fn(fd, sh_op);
        }
    }
    return r;
}

/* --- QNX 6.6 libc / procmgr / nbutil / math compat --- */

int procmgr_timer_tolerance(pid_t pid, const uint64_t *ntime, uint64_t *otime) {
    if (otime) *otime = 0;
    return 0;
}

uint32_t arc4random(void) {
    uint32_t val = 0;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        ssize_t n = read(fd, &val, sizeof(val));
        close(fd);
        if (n == (ssize_t)sizeof(val)) return val;
    }
    static uint32_t state = 0;
    if (state == 0) state = (uint32_t)time(NULL) ^ ((uint32_t)getpid() << 16) ^ 0x9e3779b9u;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

/* Minimal pipe-backed inotify stub so FileObserver poll/select blocks cleanly */
static int g_inotify_wd = 1;
static int g_inotify_wfd[16];
static int g_inotify_rfd[16];
static int g_inotify_cnt = 0;

int inotify_init(void) {
    int p[2];
    if (pipe(p) != 0) return -1;
    fcntl(p[0], F_SETFD, FD_CLOEXEC);
    fcntl(p[1], F_SETFD, FD_CLOEXEC);
    if (g_inotify_cnt < 16) {
        g_inotify_rfd[g_inotify_cnt] = p[0];
        g_inotify_wfd[g_inotify_cnt] = p[1];
        g_inotify_cnt++;
    }
    return p[0];
}

int inotify_add_watch(int fd, const char *pathname, uint32_t mask) {
    if (fd < 0 || !pathname) {
        errno = EINVAL;
        return -1;
    }
    return g_inotify_wd++;
}

int inotify_rm_watch(int fd, int wd) { return 0; }

float _FSinx(float x, unsigned int qoff, int sm) {
    float r = (qoff & 1u) ? cosf(x) : sinf(x);
    if (qoff & 2u) r = -r;
    return r;
}

/* --- Newer libpps.so.1 helpers --- */

int pps_decoder_push_array(void *decoder, const char *name) {
    typedef int (*fn_t)(void *, const char *);
    static fn_t fn = NULL;
    if (!fn) fn = (fn_t)dlsym(RTLD_DEFAULT, "pps_decoder_push");
    return fn ? fn(decoder, name) : -1;
}

int pps_encoder_set_option(void *encoder, int opt, int val) { return 0; }
int pps_encoder_add_from_decoder(void *encoder, const char *name, void *decoder) { return 0; }

/* --- Newer QNX msgserver helpers (used by mediaserver / camera) --- */

void *msgserver_create(void *a, void *b, void *c) {
    compat_log("bb10_compat stub: msgserver_create");
    errno = ENOSYS;
    return NULL;
}

int msgserver_add(void *srv, void *a, void *b, void *c) {
    compat_log("bb10_compat stub: msgserver_add");
    errno = ENOSYS;
    return -1;
}

int msgserver_thread_loop(void *srv) {
    compat_log("bb10_compat stub: msgserver_thread_loop");
    errno = ENOSYS;
    return -1;
}

/* --- Missing libscreen.so.1 session/device/property helpers (Phase 2) --- */

/*
 * BB10's libframebuffer_screen.so queries SCREEN_PROPERTY_DPI (115 / 0x73),
 * which PlayBook's libscreen.so.1 rejects with ENOTSUP (48). Interpose and
 * return PlayBook's physical 7" 1024x600 density (170 DPI).
 */
int screen_get_display_property_iv(void *disp, int pname, int *param) {
    if (pname == 115 /* SCREEN_PROPERTY_DPI */) {
        if (param) *param = 170;
        return 0;
    }
    typedef int (*fn_t)(void *, int, int *);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "screen_get_display_property_iv");
    return real_fn ? real_fn(disp, pname, param) : -1;
}

/*
 * When BB10's libframebuffer_screen.so creates its SCREEN_CHILD_WINDOW (type=1),
 * join it into the visible host window group published in /tmp/android43_group
 * so SurfaceFlinger renders live on the PlayBook's physical 1024x600 LCD and
 * receives touch events directly. Also watch /tmp/android43_group so closing
 * and reopening the PlayBook Android 4.3 host app automatically reattaches the
 * running SurfaceFlinger child window without rebooting Android.
 */
static void *g_fb_win = NULL;
static void *g_fb_ctx = NULL;
static char g_fb_grp_token[160] = {0};
static time_t g_fb_grp_mtime = 0;
static ino_t g_fb_grp_ino = 0;
static int g_fb_watcher_started = 0;

static void try_join_host_group(int leave_first) {
    typedef int (*join_fn_t)(void *, const char *);
    typedef int (*leave_fn_t)(void *);
    typedef int (*flush_fn_t)(void *, int);
    static join_fn_t real_join = NULL;
    static leave_fn_t real_leave = NULL;
    static flush_fn_t real_flush = NULL;
    if (!real_join) real_join = (join_fn_t)dlsym(RTLD_DEFAULT, "screen_join_window_group");
    if (!real_leave) real_leave = (leave_fn_t)dlsym(RTLD_DEFAULT, "screen_leave_window_group");
    if (!real_flush) real_flush = (flush_fn_t)dlsym(RTLD_DEFAULT, "screen_flush_context");
    if (!g_fb_win || !real_join) return;

    struct stat st;
    if (stat("/tmp/android43_group", &st) != 0) return;

    char raw[160] = {0};
    for (int attempt = 0; attempt < 2; attempt++) {
        FILE *f = fopen("/tmp/android43_group", "r");
        if (!f) return;
        char *got = fgets(raw, sizeof(raw), f);
        fclose(f);
        if (got) {
            size_t rlen = strlen(raw);
            if (rlen > 0 && (raw[rlen - 1] == '\n' || rlen + 1 >= sizeof(raw))) break;
        }
        if (attempt == 0) usleep(20000);
    }

    size_t len = strlen(raw);
    while (len > 0 && (raw[len - 1] == '\n' || raw[len - 1] == '\r')) raw[--len] = '\0';
    if (len == 0) return;

    char grp[128] = {0};
    char pid_tok[32] = {0};
    int ntok = sscanf(raw, "%127s %31s", grp, pid_tok);
    if (ntok < 1 || !grp[0]) return;

    if (ntok >= 2) {
        /* Track exact "<group> <pid>" token so same-second host restarts still trigger re-join */
        if (strcmp(raw, g_fb_grp_token) == 0) return;
    } else {
        if (st.st_mtime == g_fb_grp_mtime && st.st_ino == g_fb_grp_ino &&
            strcmp(raw, g_fb_grp_token) == 0) return;
    }

    if (leave_first && real_leave) real_leave(g_fb_win);
    int jr = real_join(g_fb_win, grp);
    if (g_fb_ctx && real_flush) real_flush(g_fb_ctx, 0);
    compat_log("bb10_compat: screen_join_window_group(%s, token=%s, rejoin=%d) -> %d",
               grp, raw, leave_first, jr);
    if (jr == 0) {
        strncpy(g_fb_grp_token, raw, sizeof(g_fb_grp_token) - 1);
        g_fb_grp_token[sizeof(g_fb_grp_token) - 1] = '\0';
        g_fb_grp_mtime = st.st_mtime;
        g_fb_grp_ino = st.st_ino;
    }
}

static void *fb_group_watcher(void *arg) {
    (void)arg;
    for (;;) {
        sleep(1);
        try_join_host_group(1);
    }
    return NULL;
}

int screen_create_window_type(void **pwin, void *ctx, int type) {
    typedef int (*create_fn_t)(void **, void *, int);
    static create_fn_t real_create = NULL;
    if (!real_create) real_create = (create_fn_t)dlsym(RTLD_NEXT, "screen_create_window_type");
    int r = real_create ? real_create(pwin, ctx, type) : -1;
    if (r == 0 && type == 1 && pwin && *pwin) {
        g_fb_win = *pwin;
        g_fb_ctx = ctx;
        try_join_host_group(0);
        if (!g_fb_watcher_started) {
            g_fb_watcher_started = 1;
            pthread_t tid;
            pthread_attr_t attr;
            pthread_attr_init(&attr);
            pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
            (void)pthread_create(&tid, &attr, fb_group_watcher, NULL);
            pthread_attr_destroy(&attr);
        }
    }
    return r;
}

int screen_create_session_type(void **pses, void *ctx, int type) {
    compat_log("bb10_compat stub: screen_create_session_type(type=%d)", type);
    if (pses) *pses = NULL;
    errno = ENOSYS;
    return -1;
}

int screen_destroy_session(void *ses) { return 0; }

int screen_get_device_property_cv(void *dev, int pname, int len, char *param) {
    compat_log("bb10_compat stub: screen_get_device_property_cv(pname=%d)", pname);
    if (param && len > 0) param[0] = '\0';
    errno = ENOSYS;
    return -1;
}

/*
 * PlayBook's QNX 6.5 libscreen.so.1 does not implement QNX 6.6's screen_notify().
 * BB10's libinput.so calls screen_notify(ctx, 3 (SCREEN_NOTIFY_EVENT), NULL, &sigev)
 * once and then blocks in MsgReceive() waiting for the sigevent pulse before
 * draining events via screen_get_event(ctx, ev, 0).
 *
 * Emulate screen_notify() by spawning one blocking watcher thread that calls the
 * real screen_get_event(ctx, tmp, -1ULL) (0% CPU when idle), pushes the flat
 * 96-byte screen_event into a 64-entry ring buffer, and fires MsgSendPulse()
 * using the caller's struct sigevent. Interposed screen_get_event() pops from
 * that ring buffer for the watched context.
 */
#define SN_RING_SIZE 64
#define SN_EVENT_BYTES 96

typedef int (*scr_get_ev_fn_t)(void *, void *, uint64_t);
typedef int (*scr_create_ev_fn_t)(void **);
typedef int (*scr_destroy_ev_fn_t)(void *);

static pthread_mutex_t g_sn_mtx = PTHREAD_MUTEX_INITIALIZER;
static void *g_sn_ctx = NULL;
static int g_sn_started = 0;
static int g_sn_armed = 0;
static struct sigevent g_sn_sigev;
static unsigned char g_sn_ring[SN_RING_SIZE][SN_EVENT_BYTES];
static unsigned int g_sn_head = 0;
static unsigned int g_sn_tail = 0;
static unsigned int g_sn_count = 0;
static scr_get_ev_fn_t g_real_screen_get_event = NULL;

static void *screen_notify_watcher(void *arg) {
    void *ctx = arg;
    scr_create_ev_fn_t real_create = (scr_create_ev_fn_t)dlsym(RTLD_DEFAULT, "screen_create_event");
    scr_destroy_ev_fn_t real_destroy = (scr_destroy_ev_fn_t)dlsym(RTLD_DEFAULT, "screen_destroy_event");
    if (!real_create || !g_real_screen_get_event) return NULL;
    void *tmp_ev = NULL;
    if (real_create(&tmp_ev) != 0 || !tmp_ev) return NULL;
    compat_log("bb10_compat: screen_notify watcher started for ctx=%p", ctx);
    for (;;) {
        int r = g_real_screen_get_event(ctx, tmp_ev, (uint64_t)-1);
        if (r != 0) {
            usleep(10000);
            continue;
        }
        int ev_type = ((int *)tmp_ev)[3];
        if (ev_type == 0) continue; /* SCREEN_EVENT_NONE */
        if (ev_type == 7) { /* SCREEN_EVENT_KEYBOARD */
            typedef int (*scr_get_prop_fn_t)(void *, int, int *);
            static scr_get_prop_fn_t real_get_prop = NULL;
            static int sn_key_logs = 0;
            if (!real_get_prop) real_get_prop = (scr_get_prop_fn_t)dlsym(RTLD_DEFAULT, "screen_get_event_property_iv");
            if (real_get_prop && sn_key_logs < 20) {
                int fl = 0, sym = 0, cap = 0, scan = 0, mod = 0;
                real_get_prop(tmp_ev, 25, &fl);
                real_get_prop(tmp_ev, 28, &sym);
                real_get_prop(tmp_ev, 24, &cap);
                real_get_prop(tmp_ev, 27, &scan);
                real_get_prop(tmp_ev, 26, &mod);
                sn_key_logs++;
                compat_log("bb10_compat: SCREEN_KEY fl=0x%x sym=0x%x cap=0x%x scan=0x%x mod=0x%x",
                           fl, sym, cap, scan, mod);
            }
        }

        int send_pulse = 0;
        int coid = -1, prio = -1, code = 0, val = 0;
        pthread_mutex_lock(&g_sn_mtx);
        if (g_sn_count == SN_RING_SIZE) {
            /* Drop oldest to avoid blocking watcher if consumer pauses */
            g_sn_tail++;
            g_sn_count--;
        }
        memcpy(g_sn_ring[g_sn_head & (SN_RING_SIZE - 1)], tmp_ev, SN_EVENT_BYTES);
        int was_empty = (g_sn_count == 0);
        g_sn_head++;
        g_sn_count++;
        if (was_empty && g_sn_armed) {
            send_pulse = 1;
            coid = g_sn_sigev.sigev_coid;
            prio = g_sn_sigev.sigev_priority;
            code = g_sn_sigev.sigev_code;
            val = g_sn_sigev.sigev_value.sival_int;
        }
        pthread_mutex_unlock(&g_sn_mtx);

        if (send_pulse && coid >= 0) {
            MsgSendPulse(coid, prio, code, val);
        }
    }
    if (real_destroy) real_destroy(tmp_ev);
    return NULL;
}

int screen_notify(void *ctx, int type, void *obj, void *ev) {
    if (type != 3) return 0; /* Only emulate SCREEN_NOTIFY_EVENT (3) */
    pthread_mutex_lock(&g_sn_mtx);
    if (!g_real_screen_get_event) {
        g_real_screen_get_event = (scr_get_ev_fn_t)dlsym(RTLD_NEXT, "screen_get_event");
    }
    if (!ev) {
        g_sn_armed = 0;
        pthread_mutex_unlock(&g_sn_mtx);
        return 0;
    }
    memcpy(&g_sn_sigev, ev, sizeof(struct sigevent));
    g_sn_ctx = ctx;
    g_sn_armed = 1;
    int need_start = !g_sn_started;
    if (need_start) g_sn_started = 1;
    int has_queued = (g_sn_count > 0);
    int coid = g_sn_sigev.sigev_coid;
    int prio = g_sn_sigev.sigev_priority;
    int code = g_sn_sigev.sigev_code;
    int val = g_sn_sigev.sigev_value.sival_int;
    pthread_mutex_unlock(&g_sn_mtx);

    compat_log("bb10_compat: screen_notify(ctx=%p, type=%d, coid=%d, code=%d)", ctx, type, coid, code);
    if (need_start) {
        pthread_t tid;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&tid, &attr, screen_notify_watcher, ctx) != 0) {
            pthread_mutex_lock(&g_sn_mtx);
            g_sn_started = 0;
            pthread_mutex_unlock(&g_sn_mtx);
        }
        pthread_attr_destroy(&attr);
    } else if (has_queued && coid >= 0) {
        MsgSendPulse(coid, prio, code, val);
    }
    return 0;
}

int screen_get_event(void *ctx, void *ev, uint64_t timeout) {
    if (!g_real_screen_get_event) {
        g_real_screen_get_event = (scr_get_ev_fn_t)dlsym(RTLD_NEXT, "screen_get_event");
    }
    if (g_sn_started && ctx && ctx == g_sn_ctx) {
        pthread_mutex_lock(&g_sn_mtx);
        if (g_sn_count > 0) {
            memcpy(ev, g_sn_ring[g_sn_tail & (SN_RING_SIZE - 1)], SN_EVENT_BYTES);
            g_sn_tail++;
            g_sn_count--;
            pthread_mutex_unlock(&g_sn_mtx);
            return 0;
        }
        if (timeout == 0) {
            if (ev) ((int *)ev)[3] = 0; /* SCREEN_EVENT_NONE */
            pthread_mutex_unlock(&g_sn_mtx);
            return 0;
        }
        pthread_mutex_unlock(&g_sn_mtx);
    }
    return g_real_screen_get_event ? g_real_screen_get_event(ctx, ev, timeout) : -1;
}

int screen_set_session_property_iv(void *ses, int pname, const int *param) { return 0; }
int screen_set_session_property_pv(void *ses, int pname, void **param) { return 0; }

/* --- Missing libasound / libcamapi / libinput_client / libclipboard symbols --- */

/*
 * BB10's audio.primary.default.so opens PCM channels via snd_pcm_open_name(..., "default", mode).
 * PlayBook's /dev/snd/ exposes pcmPreferredp/pcmPreferredc rather than "default", so fall back
 * to PlayBook's snd_pcm_open_preferred() whenever snd_pcm_open_name() returns -ENOENT.
 */
static void *get_libasound_handle(void) {
    static void *h = NULL;
    if (!h) h = dlopen("/lib/libasound.so.2", RTLD_LAZY | RTLD_LOCAL);
    if (!h) h = dlopen("libasound.so.2", RTLD_LAZY | RTLD_LOCAL);
    return h;
}

int snd_pcm_open_name(void **handle, const char *name, int mode) {
    typedef int (*open_name_fn_t)(void **, const char *, int);
    typedef int (*open_pref_fn_t)(void **, int *, int *, int);
    static open_name_fn_t real_open_name = NULL;
    static open_pref_fn_t real_open_pref = NULL;
    if (!real_open_name || !real_open_pref) {
        void *h = get_libasound_handle();
        if (h) {
            if (!real_open_name) real_open_name = (open_name_fn_t)dlsym(h, "snd_pcm_open_name");
            if (!real_open_pref) real_open_pref = (open_pref_fn_t)dlsym(h, "snd_pcm_open_preferred");
        }
    }
    int r = real_open_name ? real_open_name(handle, name, mode) : -ENOENT;
    if (r == -ENOENT && real_open_pref) {
        int card = 0, dev = 0;
        r = real_open_pref(handle, &card, &dev, mode);
        compat_log("bb10_compat: snd_pcm_open_name(%s, mode=%d) -> preferred card=%d dev=%d r=%d",
                   name ? name : "null", mode, card, dev, r);
    } else {
        compat_log("bb10_compat: snd_pcm_open_name(%s, mode=%d) -> r=%d",
                   name ? name : "null", mode, r);
    }
    return r;
}

int snd_mixer_open_pcm(void **handle, void *pcm) {
    typedef int (*mixer_open_fn_t)(void **, int, int);
    static mixer_open_fn_t real_mixer_open = NULL;
    if (!real_mixer_open) {
        void *h = get_libasound_handle();
        if (h) real_mixer_open = (mixer_open_fn_t)dlsym(h, "snd_mixer_open");
    }
    if (!real_mixer_open) {
        errno = ENOSYS;
        return -ENOSYS;
    }
    int r = real_mixer_open(handle, 0, 0);
    compat_log("bb10_compat: snd_mixer_open_pcm(pcm=%p) -> snd_mixer_open(0, 0) r=%d", pcm, r);
    return r;
}

int snd_pcm_plugin_set_enable(void *handle, int plugin) { return 0; }

/*
 * PlayBook's omap4abe-wm8994 hardware PCM channel only accepts 48000 Hz in
 * snd_pcm_channel_params(), rejecting 44100 Hz (YouTube/ExoPlayer AAC, music
 * players) with -EINVAL / SND_PCM_PARAMS_BAD_RATE (5). BB10's audio.primary
 * already uses snd_pcm_plugin_setup()/snd_pcm_plugin_write(), so falling back
 * to snd_pcm_plugin_params() engages libasound's built-in rate converter.
 */
int snd_pcm_channel_params(void *handle, void *params) {
    typedef int (*params_fn_t)(void *, void *);
    static params_fn_t real_chan_params = NULL;
    static params_fn_t real_plug_params = NULL;
    if (!real_chan_params || !real_plug_params) {
        void *h = get_libasound_handle();
        if (h) {
            if (!real_chan_params) real_chan_params = (params_fn_t)dlsym(h, "snd_pcm_channel_params");
            if (!real_plug_params) real_plug_params = (params_fn_t)dlsym(h, "snd_pcm_plugin_params");
        }
    }
    int r = real_chan_params ? real_chan_params(handle, params) : -ENOSYS;
    if (r == -EINVAL && real_plug_params) {
        int pr = real_plug_params(handle, params);
        compat_log("bb10_compat: snd_pcm_channel_params -> -EINVAL, fallback snd_pcm_plugin_params -> %d", pr);
        return pr;
    }
    return r;
}

/*
 * PlayBook's SGX540 libIMGegl.so stalls for 1 second on cross-context
 * eglClientWaitSyncKHR() calls (notably Android 4.3 WebView's GL tile queue:
 * "BufferQueue: dequeueBuffer: timeout waiting for fence"). Flush commands and
 * cap the wait at 16 ms, treating EGL_TIMEOUT_EXPIRED_KHR (0x30F5) as
 * EGL_CONDITION_SATISFIED_KHR (0x30F6).
 */
int eglClientWaitSyncKHR(void *dpy, void *sync, int flags, uint64_t timeout) {
    typedef int (*fn_t)(void *, void *, int, uint64_t);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "eglClientWaitSyncKHR");
    if (!real_fn) {
        void *h = dlopen("libEGL.so", RTLD_LAZY | RTLD_LOCAL);
        if (!h) h = dlopen("/var/bb10rt/native/system/lib/libEGL.so", RTLD_LAZY | RTLD_LOCAL);
        if (h) real_fn = (fn_t)dlsym(h, "eglClientWaitSyncKHR");
    }
    if (!real_fn) return 0x30F6; /* EGL_CONDITION_SATISFIED_KHR */
    uint64_t capped = (timeout > 16000000ULL) ? 16000000ULL : timeout;
    int r = real_fn(dpy, sync, flags | 1 /* EGL_SYNC_FLUSH_COMMANDS_BIT_KHR */, capped);
    if (r == 0x30F5) return 0x30F6;
    return r;
}

/*
 * PlayBook's 2013 SGX540 libImgGLESv2.so dereferences NULL gc->psDrawParams
 * (+0x158) inside glDiscardFramebufferEXT() when Android 4.3 OpenGLRenderer
 * discards a framebuffer before draw params are bound (crashing VLC 3.7.1
 * MainActivity with SIGSEGV at libImgGLESv2.so+0x13c3c). Per GL_EXT_discard_framebuffer,
 * discard is an optional hint, so a no-op is spec-compliant.
 */
void glDiscardFramebufferEXT(unsigned int target, int numAttachments, const unsigned int *attachments) {
    (void)target;
    (void)numAttachments;
    (void)attachments;
}

void *eglGetProcAddress(const char *procname) {
    typedef void *(*fn_t)(const char *);
    static fn_t real_fn = NULL;
    if (procname && strcmp(procname, "glDiscardFramebufferEXT") == 0) {
        return (void *)&glDiscardFramebufferEXT;
    }
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "eglGetProcAddress");
    if (!real_fn) {
        void *h = dlopen("/var/bb10rt/native/system/lib/libEGL.so", RTLD_LAZY | RTLD_LOCAL);
        if (!h) h = dlopen("libEGL.so", RTLD_LAZY | RTLD_LOCAL);
        if (h) real_fn = (fn_t)dlsym(h, "eglGetProcAddress");
    }
    return real_fn ? real_fn(procname) : NULL;
}

/*
 * Android 4.3 ACodec::setComponentRole(), setupVideoDecoder(), and configureCodec()
 * omit "video/mpeg2", "video/wvc1", "video/x-ms-wmv", "video/x-vnd.on2.vp9", and
 * "audio/opus", returning ERROR_UNSUPPORTED (-1010) even when our PlayBook OMX
 * decoders are registered in media_codecs.xml. Bridge those MIME types to
 * Android 4.3's matching port-setup paths (mp4v-es / vp8 / vorbis).
 */
static int is_playbook_bridged_video_mime(const char *mime) {
    if (!mime) return 0;
    return strcasecmp(mime, "video/mpeg2") == 0 ||
           strcasecmp(mime, "video/wvc1") == 0 ||
           strcasecmp(mime, "video/x-ms-wmv") == 0;
}

static int is_playbook_vp9_mime(const char *mime) {
    return mime && strcasecmp(mime, "video/x-vnd.on2.vp9") == 0;
}

static int is_playbook_opus_mime(const char *mime) {
    return mime && strcasecmp(mime, "audio/opus") == 0;
}

int _ZN7android6ACodec16setComponentRoleEbPKc(void *self, int isEncoder, const char *mime) {
    typedef int (*fn_t)(void *, int, const char *);
    static fn_t real_fn = NULL;
    if (!isEncoder && (is_playbook_bridged_video_mime(mime) ||
                       is_playbook_vp9_mime(mime) ||
                       is_playbook_opus_mime(mime))) {
        return 0;
    }
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "_ZN7android6ACodec16setComponentRoleEbPKc");
    if (!real_fn) {
        void *h = dlopen("/var/bb10rt/native/system/lib/libstagefright.so", RTLD_LAZY | RTLD_LOCAL);
        if (!h) h = dlopen("libstagefright.so", RTLD_LAZY | RTLD_LOCAL);
        if (h) real_fn = (fn_t)dlsym(h, "_ZN7android6ACodec16setComponentRoleEbPKc");
    }
    return real_fn ? real_fn(self, isEncoder, mime) : -38;
}

int _ZN7android6ACodec17setupVideoDecoderEPKcii(void *self, const char *mime, int32_t width, int32_t height) {
    typedef int (*fn_t)(void *, const char *, int32_t, int32_t);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "_ZN7android6ACodec17setupVideoDecoderEPKcii");
    if (!real_fn) {
        void *h = dlopen("/var/bb10rt/native/system/lib/libstagefright.so", RTLD_LAZY | RTLD_LOCAL);
        if (!h) h = dlopen("libstagefright.so", RTLD_LAZY | RTLD_LOCAL);
        if (h) real_fn = (fn_t)dlsym(h, "_ZN7android6ACodec17setupVideoDecoderEPKcii");
    }
    if (!real_fn) return -38;
    if (is_playbook_bridged_video_mime(mime)) {
        return real_fn(self, "video/mp4v-es", width, height);
    }
    if (is_playbook_vp9_mime(mime)) {
        return real_fn(self, "video/x-vnd.on2.vp8", width, height);
    }
    return real_fn(self, mime, width, height);
}

int _ZN7android6ACodec14configureCodecEPKcRKNS_2spINS_8AMessageEEE(void *self, const char *mime, void *msg) {
    typedef int (*fn_t)(void *, const char *, void *);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "_ZN7android6ACodec14configureCodecEPKcRKNS_2spINS_8AMessageEEE");
    if (!real_fn) {
        void *h = dlopen("/var/bb10rt/native/system/lib/libstagefright.so", RTLD_LAZY | RTLD_LOCAL);
        if (!h) h = dlopen("libstagefright.so", RTLD_LAZY | RTLD_LOCAL);
        if (h) real_fn = (fn_t)dlsym(h, "_ZN7android6ACodec14configureCodecEPKcRKNS_2spINS_8AMessageEEE");
    }
    if (!real_fn) return -38;
    if (is_playbook_opus_mime(mime)) {
        return real_fn(self, "audio/vorbis", msg);
    }
    return real_fn(self, mime, msg);
}

/*
 * PlayBook's 2013 mm-renderer emits md_title_duration/bitrate/samplerate in
 * @metadata but omits BB10's md_title_seekable attribute. QNXMediaPlayerImpl::parsePpsObj()
 * only moves mPrepareState to PREPARED (5) and broadcasts mPrepareCond when
 * pps_decoder_get_string(dec, "md_title_seekable", &val) succeeds, causing
 * SoundRecorder playback (MediaPlayer.prepare()) to hang until ANR.
 */
int pps_decoder_get_string(void *dec, const char *name, const char **val) {
    typedef int (*fn_t)(void *, const char *, const char **);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "pps_decoder_get_string");
    if (!real_fn) {
        void *h = dlopen("/usr/lib/libpps.so.1", RTLD_LAZY | RTLD_LOCAL);
        if (!h) h = dlopen("/lib/libpps.so.1", RTLD_LAZY | RTLD_LOCAL);
        if (!h) h = dlopen("libpps.so.1", RTLD_LAZY | RTLD_LOCAL);
        if (h) real_fn = (fn_t)dlsym(h, "pps_decoder_get_string");
    }
    int r = real_fn ? real_fn(dec, name, val) : -1;
    if (r != 0 && name && strcmp(name, "md_title_seekable") == 0 && val) {
        *val = "1";
        compat_log("bb10_compat: pps_decoder_get_string(md_title_seekable) -> synthesized \"1\"");
        return 0;
    }
    return r;
}

/*
 * BB10's libchost.so host_socket() and host_socketpair() only accept raw
 * socket types 1..5 (SOCK_STREAM..SOCK_SEQPACKET) and return -1 -> EPROTONOSUPPORT
 * if Linux/Android SOCK_CLOEXEC (0x80000) or SOCK_NONBLOCK (0x800) bits are set.
 * Modern Android NDK binaries (such as VLC 3.7.1 / libvlc / GnuTLS) pass
 * SOCK_CLOEXEC | SOCK_NONBLOCK to socket(), breaking all HTTP/HTTPS streaming.
 *
 * QNX's ldqnx binds libchost.so's own GOT entries for host_socket/host_socketpair
 * to libchost.so itself even under LD_PRELOAD, and chost_iter() hands those GOT
 * pointers to Android's linker_helper. Interpose dlopen() so when libchost.so is
 * loaded we redirect its writable GOT slots (0x15870 / 0x15a50, verified against
 * dlsym(h, ...)) to our wrappers, which strip SOCK_CLOEXEC/SOCK_NONBLOCK and
 * apply QNX FD_CLOEXEC/O_NONBLOCK via fcntl(), matching libchost host_pipe2().
 */
typedef int (*host_socket_fn_t)(int, int, int);
typedef int (*host_socketpair_fn_t)(int, int, int, int[2]);
typedef ssize_t (*host_sendmsg_fn_t)(int, const void *, int);
typedef ssize_t (*host_recvmsg_fn_t)(int, void *, int);
typedef ssize_t (*host_sendto_fn_t)(int, const void *, size_t, int, const void *, unsigned int);
typedef ssize_t (*host_recvfrom_fn_t)(int, void *, size_t, int, void *, unsigned int *);
typedef void *(*host_mmap2_fn_t)(void *, size_t, int, int, int, unsigned long);
typedef int (*host_mprotect_fn_t)(void *, size_t, int);
typedef void *(*host_get_tls_fn_t)(void);

static host_socket_fn_t g_real_host_socket = NULL;
static host_socketpair_fn_t g_real_host_socketpair = NULL;
static host_sendmsg_fn_t g_real_host_sendmsg = NULL;
static host_recvmsg_fn_t g_real_host_recvmsg = NULL;
static host_sendto_fn_t g_real_host_sendto = NULL;
static host_recvfrom_fn_t g_real_host_recvfrom = NULL;
static host_mmap2_fn_t g_real_host_mmap2 = NULL;
static host_mprotect_fn_t g_real_host_mprotect = NULL;
static host_get_tls_fn_t g_host_get_tls = NULL;
static volatile int g_mozglue_loaded = 0;
static int patch_thumb_inline_cacheflush_region(void *addr, size_t len, const char *tag);

static void set_bionic_errno(int linux_err) {
    if (g_host_get_tls) {
        int *tls = (int *)g_host_get_tls();
        if (tls) tls[2] = linux_err;
    }
    errno = linux_err;
}

static void apply_android_sock_flags(int fd, int android_type) {
    if (fd < 0) return;
    if (android_type & 0x00080000 /* Android SOCK_CLOEXEC */) {
        int fdfl = fcntl(fd, F_GETFD, 0);
        if (fdfl >= 0) fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC);
    }
    if (android_type & 0x00000800 /* Android SOCK_NONBLOCK */) {
        int fl = fcntl(fd, F_GETFL, 0);
        if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    }
}

int host_socket(int domain, int type, int protocol) {
    static int log_cnt = 0;
    host_socket_fn_t real_fn = g_real_host_socket;
    if (!real_fn) {
        host_socket_fn_t f = (host_socket_fn_t)dlsym(RTLD_NEXT, "host_socket");
        if (f && f != &host_socket) real_fn = g_real_host_socket = f;
    }
    if (!real_fn) {
        errno = ENOSYS;
        return -1;
    }
    int flags = type & (0x00080000 | 0x00000800);
    int clean_type = type & ~(0x00080000 | 0x00000800);
    int fd = real_fn(domain, clean_type, protocol);
    if (fd >= 0 && flags) {
        apply_android_sock_flags(fd, flags);
        if (log_cnt < 5) {
            log_cnt++;
            compat_log("bb10_compat: host_socket(dom=%d, type=0x%x->%d, proto=%d) -> fd=%d",
                       domain, type, clean_type, protocol, fd);
        }
    }
    return fd;
}

int host_socketpair(int domain, int type, int protocol, int sv[2]) {
    host_socketpair_fn_t real_fn = g_real_host_socketpair;
    if (!real_fn) {
        host_socketpair_fn_t f = (host_socketpair_fn_t)dlsym(RTLD_NEXT, "host_socketpair");
        if (f && f != &host_socketpair) real_fn = g_real_host_socketpair = f;
    }
    if (!real_fn) {
        errno = ENOSYS;
        return -1;
    }
    int flags = type & (0x00080000 | 0x00000800);
    int clean_type = type & ~(0x00080000 | 0x00000800);
    int r = real_fn(domain, clean_type, protocol, sv);
    if (r == 0 && sv && flags) {
        apply_android_sock_flags(sv[0], flags);
        apply_android_sock_flags(sv[1], flags);
    }
    return r;
}

/*
 * BB10's libchost.so host_sendmsg/host_recvmsg/host_sendto/host_recvfrom return
 * EINVAL (22) for Linux flags they do not translate:
 *   - MSG_FASTOPEN (0x20000000): VLC 3.0's vlc_tls_ConnectWrite() expects
 *     EOPNOTSUPP (Linux 95) to fall back to connect() + sendmsg(). Returning
 *     EINVAL aborts every HTTP/1.1 and HTTPS/GnuTLS stream immediately.
 *   - MSG_MORE (0x8000), MSG_CMSG_CLOEXEC (0x40000000), and MSG_NOSIGNAL (0x4000)
 *     on recvmsg/recvfrom: safe to strip before forwarding to libchost.
 */
ssize_t host_sendmsg(int fd, const void *msg, int flags) {
    static int log_cnt = 0;
    if (flags & 0x20000000 /* Linux MSG_FASTOPEN */) {
        if (log_cnt < 5) {
            log_cnt++;
            compat_log("bb10_compat: host_sendmsg(fd=%d, flags=0x%x) MSG_FASTOPEN -> EOPNOTSUPP", fd, flags);
        }
        set_bionic_errno(95 /* Linux EOPNOTSUPP */);
        return -1;
    }
    int clean = flags & ~(0x00008000 | 0x40000000);
    if (clean != flags && log_cnt < 5) {
        log_cnt++;
        compat_log("bb10_compat: host_sendmsg(fd=%d, flags=0x%x->0x%x)", fd, flags, clean);
    }
    return g_real_host_sendmsg ? g_real_host_sendmsg(fd, msg, clean) : -1;
}

ssize_t host_recvmsg(int fd, void *msg, int flags) {
    static int log_cnt = 0;
    int clean = flags & ~(0x00004000 | 0x00008000 | 0x40000000);
    if (clean != flags && log_cnt < 5) {
        log_cnt++;
        compat_log("bb10_compat: host_recvmsg(fd=%d, flags=0x%x->0x%x)", fd, flags, clean);
    }
    return g_real_host_recvmsg ? g_real_host_recvmsg(fd, msg, clean) : -1;
}

ssize_t host_sendto(int fd, const void *buf, size_t len, int flags, const void *addr, unsigned int addrlen) {
    if (flags & 0x20000000 /* Linux MSG_FASTOPEN */) {
        set_bionic_errno(95 /* Linux EOPNOTSUPP */);
        return -1;
    }
    int clean = flags & ~(0x00008000 | 0x40000000);
    return g_real_host_sendto ? g_real_host_sendto(fd, buf, len, clean, addr, addrlen) : -1;
}

ssize_t host_recvfrom(int fd, void *buf, size_t len, int flags, void *addr, unsigned int *addrlen) {
    int clean = flags & ~(0x00004000 | 0x00008000 | 0x40000000);
    return g_real_host_recvfrom ? g_real_host_recvfrom(fd, buf, len, clean, addr, addrlen) : -1;
}

void *host___mmap2(void *addr, size_t len, int prot, int flags, int fd, unsigned long pgoff) {
    void *p = g_real_host_mmap2 ? g_real_host_mmap2(addr, len, prot, flags, fd, pgoff) : MAP_FAILED;
    /* Linux PROT_READ=1, PROT_WRITE=2, PROT_EXEC=4 (QNX headers use 0x100/0x200/0x400). */
    if (g_mozglue_loaded && p != MAP_FAILED && (uintptr_t)p >= 0x10000u &&
        len >= (1024u * 1024u) && (prot & 5) == 5 && !(prot & 2)) {
        size_t scan_len = len;
        if (fd >= 0) {
            struct stat st;
            if (fstat(fd, &st) == 0 && st.st_size > 0) {
                uint64_t off = (uint64_t)pgoff * 4096ULL;
                if (off < (uint64_t)st.st_size) {
                    uint64_t avail = (uint64_t)st.st_size - off;
                    if (avail < scan_len) scan_len = (size_t)avail;
                } else {
                    scan_len = 0;
                }
            }
        }
        if (scan_len >= 14u) {
            patch_thumb_inline_cacheflush_region(p, scan_len, "GeckoLinker-mmap");
        }
    }
    return p;
}

int host_mprotect(void *addr, size_t len, int prot) {
    int r = g_real_host_mprotect ? g_real_host_mprotect(addr, len, prot) : -1;
    if (g_mozglue_loaded && r == 0 && addr && (uintptr_t)addr >= 0x10000u &&
        len >= (1024u * 1024u) && (prot & 5) == 5 && !(prot & 2)) {
        patch_thumb_inline_cacheflush_region(addr, len, "GeckoLinker-mprotect");
    }
    return r;
}

static int patch_got_slot(void *base, size_t off, void *expected, void *replacement) {
    if (!base || !expected || expected == replacement) return 0;
    void **slot = (void **)((char *)base + off);
    if (*slot == expected) {
        *slot = replacement;
        return 1;
    }
    return 0;
}

static void hook_libchost_got(void *h) {
    static int hooked = 0;
    if (!h || hooked) return;
    void *real_hs = dlsym(h, "host_socket");
    void *real_hsp = dlsym(h, "host_socketpair");
    void *real_sm = dlsym(h, "host_sendmsg");
    void *real_rm = dlsym(h, "host_recvmsg");
    void *real_st = dlsym(h, "host_sendto");
    void *real_rf = dlsym(h, "host_recvfrom");
    void *real_mm = dlsym(h, "host___mmap2");
    void *real_mp = dlsym(h, "host_mprotect");
    void *tls_fn = dlsym(h, "host___get_tls");
    if (!real_hs || real_hs == (void *)&host_socket) return;
    Dl_info di;
    memset(&di, 0, sizeof(di));
    if (!dladdr(real_hs, &di) || !di.dli_fbase) return;

    g_real_host_socket = (host_socket_fn_t)real_hs;
    if (real_hsp && real_hsp != (void *)&host_socketpair) g_real_host_socketpair = (host_socketpair_fn_t)real_hsp;
    if (real_sm && real_sm != (void *)&host_sendmsg) g_real_host_sendmsg = (host_sendmsg_fn_t)real_sm;
    if (real_rm && real_rm != (void *)&host_recvmsg) g_real_host_recvmsg = (host_recvmsg_fn_t)real_rm;
    if (real_st && real_st != (void *)&host_sendto) g_real_host_sendto = (host_sendto_fn_t)real_st;
    if (real_rf && real_rf != (void *)&host_recvfrom) g_real_host_recvfrom = (host_recvfrom_fn_t)real_rf;
    if (real_mm && real_mm != (void *)&host___mmap2) g_real_host_mmap2 = (host_mmap2_fn_t)real_mm;
    if (real_mp && real_mp != (void *)&host_mprotect) g_real_host_mprotect = (host_mprotect_fn_t)real_mp;
    if (tls_fn) g_host_get_tls = (host_get_tls_fn_t)tls_fn;

    int patched = 0;
    if (patch_got_slot(di.dli_fbase, 0x15870, real_hs, (void *)&host_socket)) patched |= 0x01;
    if (patch_got_slot(di.dli_fbase, 0x15a50, real_hsp, (void *)&host_socketpair)) patched |= 0x02;
    if (patch_got_slot(di.dli_fbase, 0x15b24, real_sm, (void *)&host_sendmsg)) patched |= 0x04;
    if (patch_got_slot(di.dli_fbase, 0x15b18, real_rm, (void *)&host_recvmsg)) patched |= 0x08;
    if (patch_got_slot(di.dli_fbase, 0x15928, real_st, (void *)&host_sendto)) patched |= 0x10;
    if (patch_got_slot(di.dli_fbase, 0x15a34, real_rf, (void *)&host_recvfrom)) patched |= 0x20;
    if (patch_got_slot(di.dli_fbase, 0x159ec, real_mm, (void *)&host___mmap2)) patched |= 0x40;
    if (patch_got_slot(di.dli_fbase, 0x15a8c, real_mp, (void *)&host_mprotect)) patched |= 0x80;
    if (patched) {
        hooked = 1;
        compat_log("bb10_compat: hooked libchost.so GOT (mask=0x%x base=%p)", patched, di.dli_fbase);
    }
}

/*
 * BB10's libhwplatform.so checks confstr(_CS_MACHINE) for "London" (OMAP4470)
 * -> 0x1000 or "MSM*" (Qualcomm) -> 0x2000+, failing on PlayBook's
 * "OMAP4430_ES2.2_HS_Winchester_Rev:07". Returning 0x1000 (TI OMAP4) lets
 * libstagefrighthw.so load PlayBook's native TI Ducati libOMX_Core.so.1.
 */
int __bb10_get_platform(void) __asm__("_ZN7android12get_platformEv");
int __bb10_get_platform(void) {
    return 0x1000;
}

/*
 * BB10's retainMediaServerSystemCapabilities() locks down mediaserver's QNX
 * procmgr abilities (dropping abilities needed for dlopen on PlayBook's kernel),
 * causing dlopen(libstagefrighthw.so) and dlopen(libstagefright_soft_*.so) to
 * fail inside mediaserver. Keep the abilities granted by bb10_exec instead.
 */
int retainMediaServerSystemCapabilities(void) {
    return 0;
}

void _ZN7android10copy_frameEPhS0_jjjxxi(
    uint8_t *src, uint8_t *dst,
    uint32_t w, uint32_t h,
    uint32_t src_stride,
    int64_t uv_offset, int64_t uv_stride,
    int dst_stride);

static void hook_camera_got(void *h) {
    static int hooked = 0;
    if (!h || hooked) return;
    void *real_cf = dlsym(h, "_ZN7android10copy_frameEPhS0_jjjxxi");
    if (!real_cf || real_cf == (void *)&_ZN7android10copy_frameEPhS0_jjjxxi) return;
    Dl_info di;
    memset(&di, 0, sizeof(di));
    if (!dladdr(real_cf, &di) || !di.dli_fbase) return;
    void **slot = (void **)((char *)di.dli_fbase + 0x41748);
    void *cur = *slot;
    uintptr_t base = (uintptr_t)di.dli_fbase;
    if (cur == real_cf || ((uintptr_t)cur >= base + 0x14e00 && (uintptr_t)cur < base + 0x17000)) {
        *slot = (void *)&_ZN7android10copy_frameEPhS0_jjjxxi;
        hooked = 1;
        compat_log("bb10_compat: hooked camera.default.so copy_frame GOT (base=%p orig=%p)", di.dli_fbase, cur);
    }
    /* PlayBook is a landscape tablet (1024x600) with 0-degree mounted cameras,
     * not a portrait BB10 phone (90/270). Flip camera.default.so's landscape/square
     * flag at base+0x42360 (initialized from is_square_screen() in ctor 0x16e78,
     * right before screen_w at +0x42364 and screen_h at +0x42368) so getCameraOrientation
     * and getVFRotation report 0 degrees and Open Camera fills the full 16:9 viewfinder. */
    uint32_t cam_w = *(uint32_t *)((char *)di.dli_fbase + 0x42364);
    uint32_t cam_h = *(uint32_t *)((char *)di.dli_fbase + 0x42368);
    if (cam_w > cam_h && cam_w <= 4096 && cam_h >= 240) {
        *(uint8_t *)((char *)di.dli_fbase + 0x42360) = 1;
        compat_log("bb10_compat: enabled camera.default.so landscape orientation (%ux%u)", cam_w, cam_h);
    }
}

void *dlopen(const char *path, int mode) {
    typedef void *(*fn_t)(const char *, int);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "dlopen");
    if (!real_fn) return NULL;
    void *h = real_fn(path, mode);
    if (!h && path && path[0] != '/' && strchr(path, '/') == NULL) {
        static const char *dirs[] = {
            "/var/bb10rt/shims",
            "/var/bb10rt/native/system/lib",
            "/usr/lib",
            NULL
        };
        char full[256];
        for (int i = 0; dirs[i] && !h; i++) {
            snprintf(full, sizeof(full), "%s/%s", dirs[i], path);
            h = real_fn(full, mode);
        }
    }
    if (h && path && strstr(path, "libchost.so") != NULL) {
        hook_libchost_got(h);
    }
    if (h && path && strstr(path, "camera.default.so") != NULL) {
        hook_camera_got(h);
    }
    return h;
}

/*
 * Android 4.3's OpenSSL 1.0.1e (libssl.so) includes TLS 1.2, but Chromium
 * WebView (libchromium_net.so) and Java OpenSSLSocketImpl disable TLS 1.1/1.2
 * by default via SSL_OP_NO_TLSv1_1 (0x10000000) | SSL_OP_NO_TLSv1_2 (0x08000000).
 * Clear those two bits in SSL_ctrl / SSL_CTX_ctrl so modern HTTPS sites
 * (howsmyssl.com, Wikipedia, etc.) negotiate TLS 1.2 instead of failing on TLS 1.0.
 */
static void *get_bb10_libssl_handle(void) {
    static void *h = NULL;
    if (!h) h = dlopen("/var/bb10rt/native/system/lib/libssl.so", RTLD_LAZY | RTLD_LOCAL);
    if (!h) h = dlopen("libssl.so", RTLD_LAZY | RTLD_LOCAL);
    return h;
}

long SSL_ctrl(void *ssl, int cmd, long larg, void *parg) {
    typedef long (*fn_t)(void *, int, long, void *);
    static fn_t real_fn = NULL;
    static int log_cnt = 0;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "SSL_ctrl");
    if (!real_fn) {
        void *h = get_bb10_libssl_handle();
        if (h) real_fn = (fn_t)dlsym(h, "SSL_ctrl");
    }
    if (!real_fn) return 0;
    if (cmd == 32 /* SSL_CTRL_OPTIONS */) {
        const long no_tls11_12 = 0x18000000L;
        if ((larg & no_tls11_12) && log_cnt < 5) {
            log_cnt++;
            compat_log("bb10_compat: SSL_ctrl unlocking TLS 1.1/1.2 (orig opts=0x%lx)", (unsigned long)larg);
        }
        larg &= ~no_tls11_12;
        real_fn(ssl, 77 /* SSL_CTRL_CLEAR_OPTIONS */, no_tls11_12, NULL);
    }
    return real_fn(ssl, cmd, larg, parg);
}

long SSL_CTX_ctrl(void *ctx, int cmd, long larg, void *parg) {
    typedef long (*fn_t)(void *, int, long, void *);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "SSL_CTX_ctrl");
    if (!real_fn) {
        void *h = get_bb10_libssl_handle();
        if (h) real_fn = (fn_t)dlsym(h, "SSL_CTX_ctrl");
    }
    if (!real_fn) return 0;
    if (cmd == 32 /* SSL_CTRL_OPTIONS */) {
        const long no_tls11_12 = 0x18000000L;
        larg &= ~no_tls11_12;
        real_fn(ctx, 77 /* SSL_CTRL_CLEAR_OPTIONS */, no_tls11_12, NULL);
    }
    return real_fn(ctx, cmd, larg, parg);
}

/*
 * Android 4.3's Java NativeCrypto configures ciphers via SSL_set_cipher_lists
 * with a 2013 cipher list that omits TLS 1.2 ECDHE+AES-GCM suites (even though
 * OpenSSL 1.0.1e supports them). Prepend ECDHE AES-GCM suites while preserving
 * caller-requested ciphers as fallback so AEAD-only sites (Wikipedia, etc.) work.
 */
static const char *bb10_tls12_gcm_prefix =
    "ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256:"
    "ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-RSA-AES256-GCM-SHA384:";

static void *resolve_bb10_ssl_sym(const char *name) {
    void *fn = dlsym(RTLD_NEXT, name);
    if (!fn) {
        void *h = get_bb10_libssl_handle();
        if (h) fn = dlsym(h, name);
    }
    return fn;
}

int SSL_set_cipher_list(void *ssl, const char *str) {
    typedef int (*fn_t)(void *, const char *);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)resolve_bb10_ssl_sym("SSL_set_cipher_list");
    if (!real_fn) return 0;
    if (str && !strstr(str, "GCM")) {
        char buf[2048];
        if (snprintf(buf, sizeof(buf), "%s%s", bb10_tls12_gcm_prefix, str) < (int)sizeof(buf)) {
            int rc = real_fn(ssl, buf);
            if (rc) return rc;
        }
    }
    return real_fn(ssl, str);
}

int SSL_CTX_set_cipher_list(void *ctx, const char *str) {
    typedef int (*fn_t)(void *, const char *);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)resolve_bb10_ssl_sym("SSL_CTX_set_cipher_list");
    if (!real_fn) return 0;
    if (str && !strstr(str, "GCM")) {
        char buf[2048];
        if (snprintf(buf, sizeof(buf), "%s%s", bb10_tls12_gcm_prefix, str) < (int)sizeof(buf)) {
            int rc = real_fn(ctx, buf);
            if (rc) return rc;
        }
    }
    return real_fn(ctx, str);
}

int SSL_set_cipher_lists(void *ssl, void *sk) {
    typedef int (*ciphers_fn_t)(void *, void *);
    typedef const char *(*get_cipher_fn_t)(const void *, int);
    typedef int (*set_cipher_fn_t)(void *, const char *);
    static ciphers_fn_t real_fn = NULL;
    static get_cipher_fn_t get_cipher = NULL;
    static set_cipher_fn_t set_cipher_list = NULL;
    if (!real_fn) real_fn = (ciphers_fn_t)resolve_bb10_ssl_sym("SSL_set_cipher_lists");
    if (!real_fn) return 0;
    int rc = real_fn(ssl, sk);
    if (!rc || !ssl) return rc;
    if (!get_cipher) get_cipher = (get_cipher_fn_t)resolve_bb10_ssl_sym("SSL_get_cipher_list");
    if (!set_cipher_list) set_cipher_list = (set_cipher_fn_t)resolve_bb10_ssl_sym("SSL_set_cipher_list");
    if (!get_cipher || !set_cipher_list) return rc;
    char buf[2048];
    size_t pos = (size_t)snprintf(buf, sizeof(buf), "%s", bb10_tls12_gcm_prefix);
    int has_gcm = 0;
    int i;
    for (i = 0; i < 64; i++) {
        const char *c = get_cipher(ssl, i);
        if (!c) break;
        if (strstr(c, "GCM")) {
            has_gcm = 1;
            break;
        }
        size_t len = strlen(c);
        if (pos + len + 2 >= sizeof(buf)) break;
        if (i > 0) buf[pos++] = ':';
        memcpy(buf + pos, c, len);
        pos += len;
        buf[pos] = '\0';
    }
    if (!has_gcm && pos > strlen(bb10_tls12_gcm_prefix)) {
        (void)set_cipher_list(ssl, buf);
    }
    return rc;
}

/*
 * Android 4.3 org.apache.harmony.security.pkcs7.AuthenticatedAttributes passes
 * wire-encoded [0] IMPLICIT Attributes (leading tag 0xA0) verbatim to
 * Signature.update() instead of replacing 0xA0 with EXPLICIT SET OF (0x31) per
 * RFC 2315 s9.3 / RFC 5652 s5.4. OpenJDK 16+ jarsigner (JDK-8242068) emits
 * authenticatedAttributes (including CMSAlgorithmProtection) in JAR signatures
 * such as F-Droid's index-v1.jar, breaking JarUtils.verifySignature().
 * Fix the leading 0xA0 -> 0x31 strictly for complete DER [0] blobs containing
 * both PKCS#9 id-contentType and id-messageDigest OIDs.
 */
static void *get_bb10_libcrypto_handle(void) {
    static void *h = NULL;
    if (!h) h = dlopen("/var/bb10rt/native/system/lib/libcrypto.so", RTLD_LAZY | RTLD_LOCAL);
    if (!h) h = dlopen("libcrypto.so", RTLD_LAZY | RTLD_LOCAL);
    return h;
}

static int bb10_contains_bytes(const unsigned char *hay, size_t hlen,
                               const unsigned char *nee, size_t nlen) {
    size_t i;
    if (nlen == 0 || hlen < nlen) return 0;
    for (i = 0; i <= hlen - nlen; i++) {
        if (hay[i] == nee[0] && memcmp(hay + i, nee, nlen) == 0) return 1;
    }
    return 0;
}

static int bb10_is_pkcs7_implicit_auth_attrs(const unsigned char *buf, size_t cnt) {
    static const unsigned char OID_CONTENT_TYPE[] = {
        0x06, 0x09, 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x09, 0x03
    };
    static const unsigned char OID_MESSAGE_DIGEST[] = {
        0x06, 0x09, 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x09, 0x04
    };
    size_t hdr_len, body_len;

    if (!buf || cnt < 32 || cnt > 4096 || buf[0] != 0xA0) return 0;
    if (buf[1] < 0x80) {
        hdr_len = 2;
        body_len = buf[1];
    } else if (buf[1] == 0x81) {
        hdr_len = 3;
        body_len = buf[2];
    } else if (buf[1] == 0x82) {
        hdr_len = 4;
        body_len = ((size_t)buf[2] << 8) | buf[3];
    } else {
        return 0;
    }
    if (hdr_len + body_len != cnt) return 0;
    if (buf[hdr_len] != 0x30) return 0;
    if (!bb10_contains_bytes(buf + hdr_len, body_len, OID_CONTENT_TYPE, sizeof(OID_CONTENT_TYPE))) {
        return 0;
    }
    if (!bb10_contains_bytes(buf + hdr_len, body_len, OID_MESSAGE_DIGEST, sizeof(OID_MESSAGE_DIGEST))) {
        return 0;
    }
    return 1;
}

int EVP_DigestUpdate(void *ctx, const void *data, size_t cnt) {
    typedef int (*fn_t)(void *, const void *, size_t);
    static fn_t real_fn = NULL;
    if (!real_fn) {
        real_fn = (fn_t)dlsym(RTLD_NEXT, "EVP_DigestUpdate");
        if (!real_fn) {
            void *h = get_bb10_libcrypto_handle();
            if (h) real_fn = (fn_t)dlsym(h, "EVP_DigestUpdate");
        }
    }
    if (!real_fn) return 0;
    if (bb10_is_pkcs7_implicit_auth_attrs((const unsigned char *)data, cnt)) {
        unsigned char fixed[4096];
        memcpy(fixed, data, cnt);
        fixed[0] = 0x31;
        return real_fn(ctx, fixed, cnt);
    }
    return real_fn(ctx, data, cnt);
}

int ictrl_cursor_changed(void *a, void *b) { return 0; }

/*
 * Bridge Android 4.3 BlackBerryIME to PlayBook's native virtual keyboard.
 *
 * PlayBook's /lib/libinput_client.so.1 natively opens/hides PlayBook's virtual
 * keyboard (including URL/numeric layouts) on focus events from BlackBerryIME,
 * but its 2012 imf IPC drops BB10's 72-byte EVENT_TYPE_KEY structs in
 * ictrl_dispatch_event() while BlackBerryIME.onKeyDown() already consumed the
 * KeyEvent. Capture BlackBerryIME's own commitText (iface[2]) and sendKey
 * (iface[15]) callbacks during ictrl_open_session(), queue EVENT_TYPE_KEY into
 * a dedicated native worker thread, and invoke the callbacks from that thread.
 * (Calling them synchronously on Dalvik's main JNI thread triggers
 * "ERROR: detaching thread with interp frames" in JNIEnvWrapper::~JNIEnvWrapper.)
 */
typedef int (*ic_commit_text_fn_t)(void *session, void *imf_text, int new_cursor_pos);
typedef int (*ic_send_key_fn_t)(void *session, void *ev);

#define IC_KEY_RING_SIZE 64

typedef struct {
    void *ses;
    int32_t raw_ev[18]; /* 72-byte BB10 event_t */
} ic_key_item_t;

static pthread_mutex_t g_ic_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_ic_cv  = PTHREAD_COND_INITIALIZER;
static void *g_ic_session = NULL;
static ic_commit_text_fn_t g_ic_commit_text = NULL;
static ic_send_key_fn_t g_ic_send_key = NULL;
static int g_ic_worker_started = 0;
static ic_key_item_t g_ic_ring[IC_KEY_RING_SIZE];
static unsigned int g_ic_head = 0;
static unsigned int g_ic_tail = 0;
static unsigned int g_ic_count = 0;

static void *ictrl_key_worker(void *arg) {
    (void)arg;
    for (;;) {
        ic_key_item_t item;
        ic_commit_text_fn_t commit_fn;
        ic_send_key_fn_t send_key_fn;

        pthread_mutex_lock(&g_ic_mtx);
        while (g_ic_count == 0) {
            pthread_cond_wait(&g_ic_cv, &g_ic_mtx);
        }
        item = g_ic_ring[g_ic_tail & (IC_KEY_RING_SIZE - 1)];
        g_ic_tail++;
        g_ic_count--;
        commit_fn = g_ic_commit_text;
        send_key_fn = g_ic_send_key;
        if (!item.ses) item.ses = g_ic_session;
        pthread_mutex_unlock(&g_ic_mtx);

        if (!item.ses) continue;
        int32_t ev_id = item.raw_ev[0];
        uint32_t sym = (uint32_t)item.raw_ev[7];
        uint32_t cap = (uint32_t)item.raw_ev[8];
        uint32_t code = sym ? sym : cap;

        if ((code >= 0x20 && code <= 0x7e) || (code >= 0xA0 && code < 0xE000)) {
            if (ev_id == 1 && commit_fn) {
                uint32_t wch[2] = { code, 0 };
                struct {
                    uint32_t *text;
                    uint32_t len;
                    void *styles;
                    uint32_t style_count;
                } txt = { wch, 1, NULL, 0 };
                commit_fn(item.ses, &txt, 1);
            }
        } else if (code != 0 && send_key_fn) {
            send_key_fn(item.ses, item.raw_ev);
            if (ev_id == 1) {
                /* Follow KEY_DOWN with KEY_UP so control keys never stick */
                item.raw_ev[0] = 2;
                send_key_fn(item.ses, item.raw_ev);
            }
        }
    }
    return NULL;
}

static void *get_libinput_client_handle(void) {
    static void *h = NULL;
    if (!h) h = dlopen("/lib/libinput_client.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!h) h = dlopen("libinput_client.so.1", RTLD_LAZY | RTLD_LOCAL);
    return h;
}

void *ictrl_open_session(void *iface) {
    typedef void *(*fn_t)(void *);
    static fn_t real_fn = NULL;
    if (!real_fn) {
        void *h = get_libinput_client_handle();
        if (h) real_fn = (fn_t)dlsym(h, "ictrl_open_session");
    }
    void *ses = real_fn ? real_fn(iface) : NULL;
    int need_start = 0;
    pthread_mutex_lock(&g_ic_mtx);
    if (iface) {
        void **tbl = (void **)iface;
        g_ic_commit_text = (ic_commit_text_fn_t)tbl[2];
        g_ic_send_key = (ic_send_key_fn_t)tbl[15];
    }
    if (ses) g_ic_session = ses;
    if (!g_ic_worker_started) {
        g_ic_worker_started = 1;
        need_start = 1;
    }
    pthread_mutex_unlock(&g_ic_mtx);

    if (need_start) {
        pthread_t tid;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&tid, &attr, ictrl_key_worker, NULL) != 0) {
            pthread_mutex_lock(&g_ic_mtx);
            g_ic_worker_started = 0;
            pthread_mutex_unlock(&g_ic_mtx);
        }
        pthread_attr_destroy(&attr);
    }
    compat_log("bb10_compat: ictrl_open_session -> ses=%p commit=%p sendKey=%p",
               ses, (void *)g_ic_commit_text, (void *)g_ic_send_key);
    return ses;
}

int ictrl_close_session(void *ses) {
    typedef int (*fn_t)(void *);
    static fn_t real_fn = NULL;
    if (!real_fn) {
        void *h = get_libinput_client_handle();
        if (h) real_fn = (fn_t)dlsym(h, "ictrl_close_session");
    }
    pthread_mutex_lock(&g_ic_mtx);
    if (ses && ses == g_ic_session) g_ic_session = NULL;
    pthread_mutex_unlock(&g_ic_mtx);
    compat_log("bb10_compat: ictrl_close_session(ses=%p)", ses);
    return real_fn ? real_fn(ses) : 0;
}

int ictrl_dispatch_event(void *ev_ptr) {
    typedef int (*fn_t)(void *);
    static fn_t real_fn = NULL;
    static int key_log_count = 0;
    if (!real_fn) {
        void *h = get_libinput_client_handle();
        if (h) real_fn = (fn_t)dlsym(h, "ictrl_dispatch_event");
    }
    if (ev_ptr) {
        int32_t *ev = (int32_t *)ev_ptr;
        if (ev[1] == 1) { /* EVENT_TYPE_KEY */
            if (key_log_count < 30) {
                key_log_count++;
                compat_log("bb10_compat: ictrl_dispatch_event KEY id=%d sym=0x%x cap=0x%x",
                           ev[0], (uint32_t)ev[7], (uint32_t)ev[8]);
            }
            pthread_mutex_lock(&g_ic_mtx);
            if (g_ic_session) {
                if (g_ic_count == IC_KEY_RING_SIZE) {
                    g_ic_tail++;
                    g_ic_count--;
                }
                ic_key_item_t *slot = &g_ic_ring[g_ic_head & (IC_KEY_RING_SIZE - 1)];
                slot->ses = g_ic_session;
                memcpy(slot->raw_ev, ev_ptr, sizeof(slot->raw_ev));
                g_ic_head++;
                g_ic_count++;
                pthread_cond_signal(&g_ic_cv);
            }
            pthread_mutex_unlock(&g_ic_mtx);
            return 0;
        }
    }
    return real_fn ? real_fn(ev_ptr) : 0;
}
int clipboard_write_time(void *a, void *b) { return 0; }

/*
 * PlayBook 2.1 libcamapi.so.1 compatibility wrappers for BB10 camera.default.so.
 *
 * PlayBook 2.1 libcamapi.so.1 accepts CAMERA_IMGPROP keys 0..18 and private
 * keys 0x40000000..0x4000000b, but returns EINVAL (22) for BB10-added keys
 * (19=CREATEWINDOW, 21, 24). BB10's BBCamera2 also rounds rear photo height
 * down to a multiple of 16 (2592x1456 and 2592x1936), which fails PlayBook
 * camera2-omap's exact integer aspect-ratio check against 1024x576 (1458)
 * and 800x600 (1944). Filter unknown keys and restore exact aspect heights.
 */
static void *camapi_sym(const char *name) {
    void *fn = dlsym(RTLD_NEXT, name);
    if (!fn) {
        void *h = dlopen("/usr/lib/libcamapi.so.1", RTLD_LAZY | RTLD_GLOBAL);
        if (h) fn = dlsym(h, name);
    }
    return fn;
}

static int camapi_filter_set_props(const char *fn_name, int is_photo_out, int handle, va_list ap) {
    typedef int (*set_prop_fn)(int, ...);
    set_prop_fn real_fn = (set_prop_fn)camapi_sym(fn_name);
    if (!real_fn) return -1;

    int has_w = 0, has_h = 0;
    uint32_t w = 0, h = 0;
    int has_fps = 0, has_minfps = 0;
    double fps = 0.0, minfps = 0.0;
    int has_grp = 0, has_wid = 0;
    const char *grp = NULL, *wid = NULL;
    int other_keys[16];
    uint32_t other_vals[16];
    int n_other = 0;
    int has_bdiv = 0;
    double bdiv = 0.0;
    int skipped = 0;

    for (int iter = 0; iter < 32; iter++) {
        int key = va_arg(ap, int);
        if (key == -1) break;
        if (key == 3) {
            fps = va_arg(ap, double);
            has_fps = 1;
        } else if (key == 17) {
            minfps = va_arg(ap, double);
            has_minfps = 1;
        } else if (key == 14) {
            bdiv = va_arg(ap, double);
            has_bdiv = 1;
        } else if (key == 11) {
            grp = va_arg(ap, const char *);
            has_grp = 1;
        } else if (key == 12) {
            wid = va_arg(ap, const char *);
            has_wid = 1;
        } else {
            uint32_t val = va_arg(ap, uint32_t);
            if (key == 1) { w = val; has_w = 1; }
            else if (key == 2) { h = val; has_h = 1; }
            else if (key > 18 && key < 0x40000000) {
                skipped++;
            } else if (n_other < 16) {
                other_keys[n_other] = key;
                other_vals[n_other] = val;
                n_other++;
            }
        }
    }

    if (is_photo_out && has_w && has_h && w == 2592) {
        if (h == 1456) { h = 1458; compat_log("bb10_compat: %s adjusted 2592x1456 -> 2592x1458", fn_name); }
        else if (h == 1936) { h = 1944; compat_log("bb10_compat: %s adjusted 2592x1936 -> 2592x1944", fn_name); }
    }
    if (skipped > 0) {
        compat_log("bb10_compat: %s filtered %d BB10-only imgprop key(s)", fn_name, skipped);
    }

    int rc = 0;
    if (has_grp && has_wid) {
        rc = real_fn(handle, 11, grp, 12, wid, -1);
        if (rc != 0) return rc;
    } else if (has_grp) {
        rc = real_fn(handle, 11, grp, -1);
        if (rc != 0) return rc;
    } else if (has_wid) {
        rc = real_fn(handle, 12, wid, -1);
        if (rc != 0) return rc;
    }

    if (has_w && has_h) {
        rc = real_fn(handle, 1, w, 2, h, -1);
        if (rc != 0) return rc;
    } else if (has_w) {
        rc = real_fn(handle, 1, w, -1);
        if (rc != 0) return rc;
    } else if (has_h) {
        rc = real_fn(handle, 2, h, -1);
        if (rc != 0) return rc;
    }

    if (has_fps && has_minfps) {
        rc = real_fn(handle, 3, fps, 17, minfps, -1);
        if (rc != 0) return rc;
    } else if (has_fps) {
        rc = real_fn(handle, 3, fps, -1);
        if (rc != 0) return rc;
    } else if (has_minfps) {
        rc = real_fn(handle, 17, minfps, -1);
        if (rc != 0) return rc;
    }

    if (has_bdiv) {
        rc = real_fn(handle, 14, bdiv, -1);
        if (rc != 0) return rc;
    }

    for (int i = 0; i < n_other; i++) {
        rc = real_fn(handle, other_keys[i], other_vals[i], -1);
        if (rc != 0) return rc;
    }
    return 0;
}

int _camera_set_photovf_property(int handle, ...) {
    va_list ap;
    va_start(ap, handle);
    int rc = camapi_filter_set_props("_camera_set_photovf_property", 0, handle, ap);
    va_end(ap);
    return rc;
}

int _camera_set_videovf_property(int handle, ...) {
    va_list ap;
    va_start(ap, handle);
    int rc = camapi_filter_set_props("_camera_set_videovf_property", 0, handle, ap);
    va_end(ap);
    return rc;
}

int _camera_set_photo_property(int handle, ...) {
    va_list ap;
    va_start(ap, handle);
    int rc = camapi_filter_set_props("_camera_set_photo_property", 1, handle, ap);
    va_end(ap);
    return rc;
}

int _camera_set_video_property(int handle, ...) {
    va_list ap;
    va_start(ap, handle);
    int rc = camapi_filter_set_props("_camera_set_video_property", 0, handle, ap);
    va_end(ap);
    return rc;
}

int _camera_get_physical_property(void *a, void *b, void *c) { return -1; }
int camera_config_focus_assist(void *a, void *b) { return 0; }
int camera_init_video_encoder(void *a, void *b, void *c) { return -1; }
int camera_meta_get_face_id(void *a, void *b) { return -1; }
int camera_meta_get_face_region(void *a, void *b) { return -1; }
int camera_meta_get_face_score(void *a, void *b) { return -1; }
int camera_meta_iterate_metadata(void *a, void *b, void *c) { return -1; }
int camera_set_resource_pid(void *a, int pid) { return 0; }
int camera_set_vf_mode(void *a, int mode) { return 0; }
int camera_start_encode(void *a) { return -1; }
int camera_stop_encode(void *a) { return -1; }

/*
 * Camera preview SurfaceTexture compatibility for PlayBook's 2013 SGX540
 * wsegl-screen.so:
 *   BB10's camera.default.so requests format 0x21 (33, QNX NV12) via
 *   Surface::setBuffersFormat(33) and copies NV12 frames via
 *   android::copy_frame(). PlayBook's wsegl-screen.so rejects
 *   SCREEN_FORMAT_NV12 (12) pixmaps in eglCreateImageKHR with
 *   EGL_BAD_PARAMETER (0x300c). Remap format 33 -> 1 (RGBA_8888) at
 *   Surface::setBuffersFormat and BufferQueue::dequeueBuffer, and convert
 *   NV12 -> RGBA8888/BGRA8888 in android::copy_frame().
 */
int _ZN7android7Surface16setBuffersFormatEi(void *self, int format) {
    typedef int (*fn_t)(void *, int);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "_ZN7android7Surface16setBuffersFormatEi");
    if (format == 33) {
        compat_log("bb10_compat: Surface::setBuffersFormat(33/NV12 -> 1/RGBA_8888)");
        format = 1;
    }
    return real_fn ? real_fn(self, format) : -1;
}

int _ZN7android11BufferQueue13dequeueBufferEPiPNS_2spINS_5FenceEEEjjjj(
    void *self, int *outBuf, void *outFence,
    uint32_t w, uint32_t h, uint32_t format, uint32_t usage)
{
    typedef int (*fn_t)(void *, int *, void *, uint32_t, uint32_t, uint32_t, uint32_t);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "_ZN7android11BufferQueue13dequeueBufferEPiPNS_2spINS_5FenceEEEjjjj");
    if (format == 33) {
        format = 1;
    }
    return real_fn ? real_fn(self, outBuf, outFence, w, h, format, usage) : -1;
}

int _Z31gralloc_format_to_native_formati(int fmt) {
    if (fmt == 33) {
        return 8; /* SCREEN_FORMAT_RGBA8888 */
    }
    typedef int (*fn_t)(int);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "_Z31gralloc_format_to_native_formati");
    return real_fn ? real_fn(fmt) : -1;
}

int _Z18get_bpp_for_formati(int fmt) {
    if (fmt == 33) {
        return 4;
    }
    typedef int (*fn_t)(int);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(RTLD_NEXT, "_Z18get_bpp_for_formati");
    return real_fn ? real_fn(fmt) : 4;
}

static inline uint8_t clamp_u8(int v) {
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static int g_copy_frame_logged = 0;

void _ZN7android10copy_frameEPhS0_jjjxxi(
    uint8_t *src, uint8_t *dst,
    uint32_t w, uint32_t h,
    uint32_t src_stride,
    int64_t uv_offset, int64_t uv_stride,
    int dst_stride)
{
    if (!src || !dst || w == 0 || h == 0) return;
    if (!g_copy_frame_logged) {
        g_copy_frame_logged = 1;
        compat_log("bb10_compat: copy_frame NV12->RGBA %ux%u src_s=%u uv_off=%lld uv_s=%lld dst_s=%d",
                   w, h, src_stride, (long long)uv_offset, (long long)uv_stride, dst_stride);
    }
    int64_t min_uv = (int64_t)h * (int64_t)src_stride;
    int64_t uvo = (uv_offset > min_uv) ? uv_offset : min_uv;
    const uint8_t *uv_base = src + uvo;
    uint32_t uvs = (uv_stride > 0) ? (uint32_t)uv_stride : src_stride;
    uint32_t dst_row_bytes = (uint32_t)(dst_stride > 0 ? dst_stride : (int)w) * 4u;

    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *yp = src + (size_t)y * src_stride;
        const uint8_t *uvp = uv_base + (size_t)(y >> 1) * uvs;
        uint8_t *dp = dst + (size_t)y * dst_row_bytes;
        for (uint32_t x = 0; x < w; x += 2) {
            int u = (int)uvp[x] - 128;
            int v = (int)uvp[x + 1] - 128;
            int r_off = (359 * v) >> 8;
            int g_off = (-88 * u - 183 * v) >> 8;
            int b_off = (454 * u) >> 8;

            int y0 = (int)yp[x];
            dp[0] = clamp_u8(y0 + b_off);
            dp[1] = clamp_u8(y0 + g_off);
            dp[2] = clamp_u8(y0 + r_off);
            dp[3] = 255;

            if (x + 1 < w) {
                int y1 = (int)yp[x + 1];
                dp[4] = clamp_u8(y1 + b_off);
                dp[5] = clamp_u8(y1 + g_off);
                dp[6] = clamp_u8(y1 + r_off);
                dp[7] = 255;
            }
            dp += 8;
        }
    }
}

/*
 * ARMv7 Linux __ARM_NR_cacheflush (0x000f0002) syscall patcher for QNX 6.6.
 *
 * BB10's QNX 8.0 kernel handles raw ARM "svc #0" with r7=0x000f0002 from
 * Android NDK JIT runtimes (such as LuaJIT's lj_vm_cachesync in KOReader).
 * PlayBook's QNX 6.6 kernel interprets "svc #0" as a QNX kernel call using r12,
 * corrupting process state and crashing with SIGSEGV.
 *
 * Interpose libandroidloader.so's linker_dlopen() to scan newly-mapped Android
 * NDK executable segments once and redirect ARM __ARM_NR_cacheflush stubs to
 * bb10_arm_cacheflush(), which calls QNX msync(..., MS_INVALIDATE_ICACHE |
 * MS_INVALIDATE) using the exact 0x01000002 flags from BB10's libchost.so.
 */
static int bb10_arm_cacheflush(void *start, void *end, int flags) __asm__("bb10_arm_cacheflush_impl");
__attribute__((used, noinline))
static int bb10_arm_cacheflush(void *start, void *end, int flags) {
    (void)flags;
    uintptr_t s = (uintptr_t)start;
    uintptr_t e = (uintptr_t)end;
    if (e > s) {
        msync((void *)s, (size_t)(e - s), 0x01000002);
    }
    return 0;
}

__attribute__((used, naked, target("arm")))
static void bb10_inline_cacheflush_tramp(void) {
    __asm__ volatile(
        "push {r1, r2, r3, r4, r12, lr}\n"
        "mov r2, #0\n"
        "bl bb10_arm_cacheflush_impl\n"
        "ldr r7, [sp, #20]\n"
        "pop {r1, r2, r3, r4, r12}\n"
        "add sp, sp, #4\n"
        "pop {lr}\n"
        "bx r7\n"
    );
}

static int (*g_real_mprotect)(void *, size_t, int) = NULL;
static int call_real_mprotect(void *addr, size_t len, int prot) {
    if (!g_real_mprotect) g_real_mprotect = (int (*)(void *, size_t, int))dlsym(RTLD_NEXT, "mprotect");
    return g_real_mprotect ? g_real_mprotect(addr, len, prot) : -1;
}

static int bb10_arm_cacheflush_len(void *start, size_t size) {
    if (start && size > 0) {
        msync(start, size, 0x01000002);
    }
    return 0;
}

static int patch_thumb_jump(uint16_t *h, uintptr_t target) {
    uintptr_t p0 = (uintptr_t)h & ~(uintptr_t)4095u;
    uintptr_t p1 = ((uintptr_t)(h + 5) + 4095u) & ~(uintptr_t)4095u;
    if (call_real_mprotect((void *)p0, p1 - p0, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return -1;
    uint16_t *dst = h;
    if (((uintptr_t)dst & 2u) != 0) {
        *dst++ = 0xbf00u; /* Thumb nop so ldr.w pc, [pc, #0] is 4-byte aligned */
    }
    dst[0] = 0xf8dfu; /* ldr.w pc, [pc, #0] */
    dst[1] = 0xf000u;
    dst[2] = (uint16_t)(target & 0xffffu);
    dst[3] = (uint16_t)(target >> 16);
    msync((void *)p0, p1 - p0, 0x01000002);
    call_real_mprotect((void *)p0, p1 - p0, PROT_READ | PROT_EXEC);
    return 0;
}

static void encode_thumb_mov16_r7(uint16_t *out, uint16_t base_op, uint16_t imm16) {
    uint16_t imm4 = (uint16_t)((imm16 >> 12) & 0xfu);
    uint16_t i    = (uint16_t)((imm16 >> 11) & 0x1u);
    uint16_t imm3 = (uint16_t)((imm16 >> 8)  & 0x7u);
    uint16_t imm8 = (uint16_t)(imm16 & 0xffu);
    out[0] = (uint16_t)(base_op | (i << 10) | imm4);
    out[1] = (uint16_t)((imm3 << 12) | (7u << 8) | imm8);
}

/* Patch inline Thumb-2 SpiderMonkey/clang cacheflush svc #0 sites:
 *   mov.w r7, #0xf0000 (f44f 2770)
 *   add.w r7, r7, #2   (f107 0702)
 *   mov.w r2, #0       (f04f 0200)
 *   svc   #0           (df00)
 * Exact 14 bytes replaced in-place with push {lr}; movw/movt r7, &tramp; blx r7; nop.
 */
static int patch_thumb_inline_cacheflush_region(void *addr, size_t len, const char *tag) {
    if (!addr || len < 14u) return 0;
    uint16_t *h = (uint16_t *)addr;
    uint16_t *hend = (uint16_t *)((uint8_t *)addr + len - 14u);
    uintptr_t tramp = (uintptr_t)&bb10_inline_cacheflush_tramp;
    int patched = 0;
    for (; h <= hend; h++) {
        if (h[6] == 0xdf00u && h[0] == 0xf44fu && h[1] == 0x2770u &&
            h[2] == 0xf107u && h[3] == 0x0702u && h[4] == 0xf04fu && h[5] == 0x0200u) {
            uintptr_t p0 = (uintptr_t)h & ~(uintptr_t)4095u;
            uintptr_t p1 = ((uintptr_t)(h + 7) + 4095u) & ~(uintptr_t)4095u;
            if (call_real_mprotect((void *)p0, p1 - p0, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
                h[0] = 0xb500u; /* push {lr} */
                encode_thumb_mov16_r7(&h[1], 0xf240u, (uint16_t)(tramp & 0xffffu));
                encode_thumb_mov16_r7(&h[3], 0xf2c0u, (uint16_t)(tramp >> 16));
                h[5] = 0x47b8u; /* blx r7 */
                h[6] = 0xbf00u; /* nop */
                msync((void *)p0, p1 - p0, 0x01000002);
                call_real_mprotect((void *)p0, p1 - p0, PROT_READ | PROT_EXEC);
                patched++;
                h += 6;
            }
        }
    }
    if (patched > 0) {
        compat_log("bb10_compat: patched %d inline Thumb cacheflush svc #0 site(s) in %.48s (%p+%u)",
                   patched, tag ? tag : "exec", addr, (unsigned)len);
    }
    return patched;
}

static pthread_mutex_t g_cf_mtx = PTHREAD_MUTEX_INITIALIZER;
static uintptr_t g_cf_seen[128];
static int g_cf_seen_cnt = 0;

static void patch_soinfo_cacheflush(void *si) {
    if (!si) return;
    if (strstr((const char *)si, "libmozglue") != NULL) {
        g_mozglue_loaded = 1;
    }
    const uint8_t *p = (const uint8_t *)si;
    uintptr_t base = *(const uintptr_t *)(p + 0x8c);
    uintptr_t load_start = *(const uintptr_t *)(p + 0x124);
    size_t load_size = *(const size_t *)(p + 0x128);
    if (!load_start || load_size < 52) return;

    pthread_mutex_lock(&g_cf_mtx);
    for (int i = 0; i < g_cf_seen_cnt; i++) {
        if (g_cf_seen[i] == load_start) {
            pthread_mutex_unlock(&g_cf_mtx);
            return;
        }
    }
    if (g_cf_seen_cnt < 128) g_cf_seen[g_cf_seen_cnt++] = load_start;
    pthread_mutex_unlock(&g_cf_mtx);

    const uint8_t *eh = (const uint8_t *)load_start;
    if (eh[0] != 0x7f || eh[1] != 'E' || eh[2] != 'L' || eh[3] != 'F') return;
    if (eh[4] != 1 /* ELFCLASS32 */) return;

    uint32_t e_phoff = *(const uint32_t *)(eh + 28);
    uint16_t e_phentsize = *(const uint16_t *)(eh + 42);
    uint16_t e_phnum = *(const uint16_t *)(eh + 44);
    if (e_phentsize < 32 || e_phnum == 0 || e_phnum > 64) return;
    if ((size_t)e_phoff + (size_t)e_phnum * e_phentsize > load_size) return;

    uintptr_t load_end = load_start + load_size;
    for (uint16_t i = 0; i < e_phnum; i++) {
        const uint8_t *ph = eh + e_phoff + (size_t)i * e_phentsize;
        uint32_t p_type = *(const uint32_t *)(ph + 0);
        uint32_t p_vaddr = *(const uint32_t *)(ph + 8);
        uint32_t p_filesz = *(const uint32_t *)(ph + 16);
        uint32_t p_flags = *(const uint32_t *)(ph + 24);
        if (p_type != 1 /* PT_LOAD */ || !(p_flags & 1 /* PF_X */)) continue;
        uintptr_t seg_s = base + p_vaddr;
        uintptr_t seg_e = seg_s + p_filesz;
        if (seg_s < load_start) seg_s = load_start;
        if (seg_e > load_end) seg_e = load_end;
        seg_s = (seg_s + 3u) & ~(uintptr_t)3u;
        if (seg_e <= seg_s + 24u) continue;

        uint32_t *w = (uint32_t *)seg_s;
        uint32_t *wend = (uint32_t *)(seg_e - 24u);
        for (; w <= wend; w++) {
            /* LuaJIT lj_vm_cachesync / ARM EABI cacheflush(start, end, 0):
             *   push {r7, lr}; movw r7,#2; mov r2,#0; movt r7,#15; svc #0; pop {r7, pc}
             */
            if (w[0] == 0xe92d4080u && w[1] == 0xe3007002u && w[2] == 0xe3a02000u &&
                w[3] == 0xe340700fu && w[4] == 0xef000000u && w[5] == 0xe8bd8080u) {
                uintptr_t p0 = (uintptr_t)w & ~(uintptr_t)4095u;
                uintptr_t p1 = ((uintptr_t)(w + 2) + 4095u) & ~(uintptr_t)4095u;
                if (call_real_mprotect((void *)p0, p1 - p0, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
                    w[0] = 0xe51ff004u; /* ldr pc, [pc, #-4] */
                    w[1] = (uint32_t)(uintptr_t)&bb10_arm_cacheflush;
                    msync((void *)p0, p1 - p0, 0x01000002);
                    call_real_mprotect((void *)p0, p1 - p0, PROT_READ | PROT_EXEC);
                    compat_log("bb10_compat: patched ARM cacheflush svc #0 in %.64s at %p",
                               (const char *)si, (void *)w);
                }
            }
        }

        /* Thumb-2 cacheflush svc #0 patterns (r7 = 0x000f0002, __ARM_NR_cacheflush):
         *   T1 (libgcc / libmozglue __clear_cache(start, end)):
         *     push {r7}; movw r7,#2; movt r7,#15; mov.w r2,#0; svc #0; pop {r7}; bx lr
         *   T2 (V8 / libj2v8 CpuFeatures::FlushICache(start, size)):
         *     add r1, r0; movs r2,#0; push {r7}; ldr r7,[pc,#8]; svc #0; pop {r7}; bx lr; [nop;] .word 0x000f0002
         */
        uint16_t *h = (uint16_t *)seg_s;
        uint16_t *hend = (uint16_t *)(seg_e - 20u);
        for (; h <= hend; h++) {
            if (h[0] == 0xb480u && h[1] == 0xf240u && h[2] == 0x0702u &&
                h[3] == 0xf2c0u && h[4] == 0x070fu && h[5] == 0xf04fu &&
                h[6] == 0x0200u && h[7] == 0xdf00u && h[8] == 0xbc80u && h[9] == 0x4770u) {
                if (patch_thumb_jump(h, (uintptr_t)&bb10_arm_cacheflush) == 0) {
                    compat_log("bb10_compat: patched Thumb __clear_cache svc #0 in %.64s at %p",
                               (const char *)si, (void *)h);
                    h += 9;
                }
            } else if (h[0] == 0x4401u && h[1] == 0x2200u && h[2] == 0xb480u &&
                       h[3] == 0x4f02u && h[4] == 0xdf00u && h[5] == 0xbc80u &&
                       h[6] == 0x4770u &&
                       ((h[7] == 0xbf00u && h[8] == 0x0002u && h[9] == 0x000fu) ||
                        (h[7] == 0x0002u && h[8] == 0x000fu))) {
                if (patch_thumb_jump(h, (uintptr_t)&bb10_arm_cacheflush_len) == 0) {
                    compat_log("bb10_compat: patched Thumb V8 FlushICache svc #0 in %.64s at %p",
                               (const char *)si, (void *)h);
                    h += 8;
                }
            }
        }
    }
}

static int bb10_bionic_sigemptyset(unsigned long *set) {
    if (!set) { errno = EINVAL; return -1; }
    *set = 0UL;
    return 0;
}

static int bb10_bionic_sigfillset(unsigned long *set) {
    if (!set) { errno = EINVAL; return -1; }
    *set = ~0UL;
    return 0;
}

static int bb10_bionic_sigaddset(unsigned long *set, int signum) {
    if (!set || signum < 1 || signum > 32) { errno = EINVAL; return -1; }
    *set |= (1UL << (signum - 1));
    return 0;
}

static int bb10_bionic_sigdelset(unsigned long *set, int signum) {
    if (!set || signum < 1 || signum > 32) { errno = EINVAL; return -1; }
    *set &= ~(1UL << (signum - 1));
    return 0;
}

static int bb10_bionic_sigismember(const unsigned long *set, int signum) {
    if (!set || signum < 1 || signum > 32) { errno = EINVAL; return -1; }
    return (int)((*set >> (signum - 1)) & 1UL);
}

static double bb10_bionic_atof(const char *s) {
    return strtod(s ? s : "0", NULL);
}

static float bb10_bionic_strtof(const char *s, char **endptr) {
    return strtof(s ? s : "", endptr);
}

static long double bb10_bionic_strtold(const char *s, char **endptr) {
    return (long double)strtod(s ? s : "", endptr);
}

static double bb10_bionic_strtod_l(const char *s, char **endptr, void *loc) {
    (void)loc;
    return strtod(s ? s : "", endptr);
}

static float bb10_bionic_strtof_l(const char *s, char **endptr, void *loc) {
    (void)loc;
    return strtof(s ? s : "", endptr);
}

static long double bb10_bionic_strtold_l(const char *s, char **endptr, void *loc) {
    (void)loc;
    return (long double)strtod(s ? s : "", endptr);
}

static long long bb10_bionic_strtoll_l(const char *s, char **endptr, int base, void *loc) {
    (void)loc;
    return strtoll(s ? s : "", endptr, base);
}

static unsigned long long bb10_bionic_strtoull_l(const char *s, char **endptr, int base, void *loc) {
    (void)loc;
    return strtoull(s ? s : "", endptr, base);
}

static int bb10_bionic_abs(int x) { return x < 0 ? -x : x; }
static long bb10_bionic_labs(long x) { return x < 0 ? -x : x; }
static long long bb10_bionic_llabs(long long x) { return x < 0 ? -x : x; }
static intmax_t bb10_bionic_imaxabs(intmax_t x) { return x < 0 ? -x : x; }

static imaxdiv_t bb10_bionic_imaxdiv(intmax_t numer, intmax_t denom) {
    imaxdiv_t r;
    r.quot = numer / denom;
    r.rem = numer % denom;
    return r;
}

static int bb10_bionic_isfinite(double x) {
    uint64_t bits;
    memcpy(&bits, &x, sizeof(bits));
    return ((bits >> 52) & 0x7ffULL) != 0x7ffULL ? 1 : 0;
}

static uint64_t g_bb10_rand_state = 1ULL;

static void bb10_bionic_srand(unsigned int seed) {
    g_bb10_rand_state = seed ? (uint64_t)seed : 1ULL;
}

static int bb10_bionic_rand(void) {
    uint64_t s = g_bb10_rand_state * 6364136223846793005ULL + 1ULL;
    g_bb10_rand_state = s;
    return (int)((s >> 33) & 0x7fffffffULL);
}

static void bb10_bionic_srandom(unsigned int seed) {
    bb10_bionic_srand(seed);
}

static long bb10_bionic_random(void) {
    return (long)bb10_bionic_rand();
}

static char *bb10_bionic_stpcpy(char *dst, const char *src) {
    while ((*dst = *src) != '\0') { dst++; src++; }
    return dst;
}

static char *bb10_bionic_stpncpy(char *dst, const char *src, size_t n) {
    while (n > 0 && *src != '\0') {
        *dst++ = *src++;
        n--;
    }
    char *ret = dst;
    while (n > 0) {
        *dst++ = '\0';
        n--;
    }
    return ret;
}

static void *bb10_bionic_mempcpy(void *dst, const void *src, size_t n) {
    memcpy(dst, src, n);
    return (unsigned char *)dst + n;
}

static char *bb10_bionic_strchrnul(const char *s, int c) {
    unsigned char ch = (unsigned char)c;
    while (*s && (unsigned char)*s != ch) s++;
    return (char *)s;
}

static void *bb10_bionic_rawmemchr(const void *s, int c) {
    const unsigned char *p = (const unsigned char *)s;
    unsigned char ch = (unsigned char)c;
    while (*p != ch) p++;
    return (void *)p;
}

static void bb10_bionic_explicit_bzero(void *buf, size_t n) {
    volatile unsigned char *p = (volatile unsigned char *)buf;
    while (n--) *p++ = 0;
}

static int bb10_bionic_fd_isset_chk(int fd, const void *set, size_t set_size) {
    if (!set || fd < 0 || (size_t)(fd / 8) >= set_size) return 0;
    const unsigned long *bits = (const unsigned long *)set;
    return (int)((bits[(unsigned int)fd / 32u] >> ((unsigned int)fd % 32u)) & 1UL);
}

static void bb10_bionic_fd_set_chk(int fd, void *set, size_t set_size) {
    if (!set || fd < 0 || (size_t)(fd / 8) >= set_size) return;
    unsigned long *bits = (unsigned long *)set;
    bits[(unsigned int)fd / 32u] |= (1UL << ((unsigned int)fd % 32u));
}

static void bb10_bionic_fd_clr_chk(int fd, void *set, size_t set_size) {
    if (!set || fd < 0 || (size_t)(fd / 8) >= set_size) return;
    unsigned long *bits = (unsigned long *)set;
    bits[(unsigned int)fd / 32u] &= ~(1UL << ((unsigned int)fd % 32u));
}

static unsigned long bb10_bionic_getauxval(unsigned long type) {
    /* AT_HWCAP (16): VFP + NEON + VFPv3 on PlayBook OMAP4430 Cortex-A9 (no IDIV) */
    if (type == 16UL) return 0x3040UL; /* HWCAP_VFP | HWCAP_NEON | HWCAP_VFPv3 */
    return 0UL;
}

static void *bb10_ndk_extra_lookup(void *userdata, const char *name) {
    static const struct { const char *name; void *fn; } syms[] = {
        { "sigemptyset",    (void *)&bb10_bionic_sigemptyset },
        { "sigfillset",     (void *)&bb10_bionic_sigfillset },
        { "sigaddset",      (void *)&bb10_bionic_sigaddset },
        { "sigdelset",      (void *)&bb10_bionic_sigdelset },
        { "sigismember",    (void *)&bb10_bionic_sigismember },
        { "atof",           (void *)&bb10_bionic_atof },
        { "strtof",         (void *)&bb10_bionic_strtof },
        { "strtold",        (void *)&bb10_bionic_strtold },
        { "strtod_l",       (void *)&bb10_bionic_strtod_l },
        { "strtof_l",       (void *)&bb10_bionic_strtof_l },
        { "strtold_l",      (void *)&bb10_bionic_strtold_l },
        { "strtoll_l",      (void *)&bb10_bionic_strtoll_l },
        { "strtoull_l",     (void *)&bb10_bionic_strtoull_l },
        { "abs",            (void *)&bb10_bionic_abs },
        { "labs",           (void *)&bb10_bionic_labs },
        { "llabs",          (void *)&bb10_bionic_llabs },
        { "imaxabs",        (void *)&bb10_bionic_imaxabs },
        { "imaxdiv",        (void *)&bb10_bionic_imaxdiv },
        { "isfinite",       (void *)&bb10_bionic_isfinite },
        { "rand",           (void *)&bb10_bionic_rand },
        { "srand",          (void *)&bb10_bionic_srand },
        { "random",         (void *)&bb10_bionic_random },
        { "srandom",        (void *)&bb10_bionic_srandom },
        { "stpcpy",         (void *)&bb10_bionic_stpcpy },
        { "stpncpy",        (void *)&bb10_bionic_stpncpy },
        { "mempcpy",        (void *)&bb10_bionic_mempcpy },
        { "strchrnul",      (void *)&bb10_bionic_strchrnul },
        { "rawmemchr",      (void *)&bb10_bionic_rawmemchr },
        { "explicit_bzero", (void *)&bb10_bionic_explicit_bzero },
        { "__FD_ISSET_chk", (void *)&bb10_bionic_fd_isset_chk },
        { "__FD_SET_chk",   (void *)&bb10_bionic_fd_set_chk },
        { "__FD_CLR_chk",   (void *)&bb10_bionic_fd_clr_chk },
        { "getauxval",      (void *)&bb10_bionic_getauxval },
    };
    (void)userdata;
    if (!name) return NULL;
    for (size_t i = 0; i < sizeof(syms) / sizeof(syms[0]); i++) {
        if (strcmp(name, syms[i].name) == 0) return syms[i].fn;
    }
    return NULL;
}

void linker_set_preload(const char *preloads) {
    typedef void (*set_preload_fn)(const char *);
    typedef int (*add_lazy_fn)(const char *, void *, void *(*)(void *, const char *));
    static set_preload_fn real_set = NULL;
    static add_lazy_fn real_add_lazy = NULL;
    static int added_extra = 0;

    void *h = dlopen("/var/bb10rt/native/system/lib/libandroidloader.so", RTLD_LAZY | RTLD_LOCAL);
    if (!h) h = dlopen("libandroidloader.so", RTLD_LAZY | RTLD_LOCAL);
    if (!real_set) {
        set_preload_fn f = (set_preload_fn)dlsym(RTLD_NEXT, "linker_set_preload");
        if (f && f != &linker_set_preload) real_set = f;
        else if (h) {
            f = (set_preload_fn)dlsym(h, "linker_set_preload");
            if (f && f != &linker_set_preload) real_set = f;
        }
    }
    if (!real_add_lazy && h) {
        real_add_lazy = (add_lazy_fn)dlsym(h, "linker_add_lazy_external");
    }
    if (!real_set) return;

    if (!added_extra && real_add_lazy) {
        added_extra = 1;
        real_add_lazy("libbb10_ndk_extra.so", NULL, &bb10_ndk_extra_lookup);
    }
    char buf[512];
    if (preloads && preloads[0] && strstr(preloads, "libbb10_ndk_extra.so") == NULL) {
        snprintf(buf, sizeof(buf), "%s:libbb10_ndk_extra.so", preloads);
        real_set(buf);
    } else if (!preloads || !preloads[0]) {
        real_set("libbb10_ndk_extra.so");
    } else {
        real_set(preloads);
    }
}

void *linker_dlopen(const char *filename, int flag) {
    typedef void *(*fn_t)(const char *, int);
    static fn_t real_fn = NULL;
    if (!real_fn) {
        fn_t f = (fn_t)dlsym(RTLD_NEXT, "linker_dlopen");
        if (f && f != &linker_dlopen) real_fn = f;
    }
    if (!real_fn) {
        void *h = dlopen("/var/bb10rt/native/system/lib/libandroidloader.so", RTLD_LAZY | RTLD_LOCAL);
        if (!h) h = dlopen("libandroidloader.so", RTLD_LAZY | RTLD_LOCAL);
        if (h) {
            fn_t f = (fn_t)dlsym(h, "linker_dlopen");
            if (f && f != &linker_dlopen) real_fn = f;
        }
    }
    if (!real_fn) return NULL;
    void *si = real_fn(filename, flag);
    void *cur = si;
    for (int depth = 0; cur && depth < 64; depth++) {
        patch_soinfo_cacheflush(cur);
        cur = *(void **)((uint8_t *)cur + 0xa4);
    }
    return si;
}
"""

AUDIO_MANAGER_C = r"""
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/*
 * Clean-room libaudio_manager.so.1 shim for PlayBook.
 * Satisfies BB10 audio.primary.default.so and audio_policy.default.so so
 * AudioFlinger and AudioPolicyService initialize and stream PCM through
 * PlayBook's native QNX libasound.so.2 (/dev/snd/pcmPreferredp + mixerC0D0),
 * while reading/writing real speaker volume through PlayBook's audioman PPS
 * interface (/pps/services/audio/status and /pps/services/audio/control).
 */
static double g_output_level = 0.0;
static double g_voice_level = 0.0;
static int g_input_mute = 0;
static int g_btsco_status = 0;
static unsigned int g_next_handle = 1;

static int pps_headphone_connected(void) {
    FILE *f = fopen("/pps/services/audio/devices/headphone", "r");
    if (!f) return 0;
    char line[128];
    int conn = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "connected:b:true", 16) == 0) {
            conn = 1;
            break;
        }
    }
    fclose(f);
    return conn;
}

static double pps_read_volume(const char *dev_name, double fallback) {
    FILE *f = fopen("/pps/services/audio/status", "r");
    if (!f) return fallback;
    char key[64];
    snprintf(key, sizeof(key), "output.%s.volume:n:", dev_name);
    size_t klen = strlen(key);
    char line[256];
    double val = fallback;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, key, klen) == 0) {
            val = atof(line + klen);
            break;
        }
    }
    fclose(f);
    return val;
}

static void pps_write_volume(const char *dev_name, double level) {
    if (level < 0.0) level = 0.0;
    if (level > 100.0) level = 100.0;
    FILE *f = fopen("/pps/services/audio/control", "w");
    if (!f) return;
    fprintf(f, "msg::set_output_level\nid::1\ndat:json:{\"name\":\"%s\",\"level\":%.2f}\n",
            dev_name, level);
    fclose(f);
}

int audio_manager_wait_for_initialization(void) { return 0; }

int audio_manager_get_default_device(int *dev) {
    if (dev) *dev = pps_headphone_connected() ? 1 : 0; /* 0=speaker, 1=headphone */
    return 0;
}

int audio_manager_is_device_connected(int dev, uint8_t *connected) {
    if (connected) {
        if (dev == 0) *connected = 1;
        else if (dev == 1 || dev == 2) *connected = (uint8_t)pps_headphone_connected();
        else *connected = 0;
    }
    return 0;
}

int audio_manager_get_handle_for_runtime(int runtime, int pid, int type, int start_suspended, unsigned int *handle) {
    (void)runtime; (void)pid; (void)type; (void)start_suspended;
    if (handle) *handle = g_next_handle++;
    return 0;
}

int audio_manager_set_handle_type(unsigned int handle, int type, int pref_in, int pref_out) {
    (void)handle; (void)type; (void)pref_in; (void)pref_out;
    return 0;
}

int audio_manager_free_handle(unsigned int handle) {
    (void)handle;
    return 0;
}

int audio_manager_get_voice_service_status(int service, int *status) {
    (void)service;
    if (status) *status = 0;
    return 0;
}

int audio_manager_get_output_level(int dev, double *level) {
    const char *name = (dev == 1 || (dev == 255 && pps_headphone_connected())) ? "headphone" : "speaker";
    g_output_level = pps_read_volume(name, g_output_level);
    if (level) *level = g_output_level;
    return 0;
}

int audio_manager_set_output_level(int dev, double level) {
    const char *name = (dev == 1 || (dev == 255 && pps_headphone_connected())) ? "headphone" : "speaker";
    if (level < 0.0) level = 0.0;
    if (level > 100.0) level = 100.0;
    g_output_level = level;
    pps_write_volume(name, level);
    return 0;
}

int audio_manager_set_voice_output_level(int dev, double level) {
    (void)dev;
    g_voice_level = level;
    return 0;
}

int audio_manager_get_input_mute(int dev, int *muted) {
    (void)dev;
    if (muted) *muted = g_input_mute;
    return 0;
}

int audio_manager_set_input_mute(int dev, int muted) {
    (void)dev;
    g_input_mute = muted ? 1 : 0;
    return 0;
}

int audio_manager_get_android_btsco_status(int *status) {
    if (status) *status = g_btsco_status;
    return 0;
}

int audio_manager_set_android_btsco_status(int status) {
    g_btsco_status = status;
    return 0;
}

int audio_manager_get_event_context(void **ctx) {
    if (ctx) *ctx = (void *)0x1;
    return 0;
}

int audio_manager_add_routing_change_event(void *ctx) {
    (void)ctx;
    return 0;
}

/*
 * audio_policy.default.so runs a dedicated thread calling audio_manager_get_event()
 * in a loop and unconditionally dereferences the returned event params struct.
 * Block cleanly at 0% CPU until routing-change events are implemented.
 */
int audio_manager_get_event(void *ctx, int *ev_type, void **ev_params) {
    (void)ctx; (void)ev_type; (void)ev_params;
    for (;;) sleep(3600);
    return 0;
}

int audio_manager_dispatch_event(void *ctx, int ev_type, void *ev_params) {
    (void)ctx; (void)ev_type; (void)ev_params;
    return 0;
}
"""


def parse_unresolved_by_lib():
    libs = {}
    cur = None
    with open(UNRESOLVED_TXT) as f:
        for line in f:
            m = re.match(r"^##\s+([^\s:]+):", line)
            if m:
                cur = m.group(1)
                if "(inferred)" in line or cur.startswith("CORE"):
                    cur = None
                continue
            if cur and line.startswith("  syms: "):
                libs.setdefault(cur, set()).update(line.strip()[6:].split())
    return libs


def run(cmd, env):
    print("+", " ".join(cmd))
    subprocess.run(cmd, check=True, env=env)


def main():
    env = os.environ.copy()
    env["QNX_TARGET"] = QNX_TARGET
    env["QNX_HOST"] = QNX_HOST
    env.setdefault("QNX_ABI", "arm-blackberry-qnx8eabi")
    env.setdefault("QNX_INC", os.path.join(QNX_TARGET, "include"))
    env.setdefault("QNX_BIN", os.path.join(QNX_TARGET, "bin"))
    env.setdefault("QNX_PREBUILT", os.path.join(QNX_TARGET, env["QNX_ABI"]))
    env.setdefault("QNX_PREBUILT_BIN", os.path.join(QNX_HOST, env["QNX_ABI"], "bin"))
    env.setdefault("QNX_PREBUILT_LIBEXEC", os.path.join(QNX_HOST, env["QNX_ABI"], "lib"))
    env.setdefault("QNX_PREBUILT_GCCLIB", os.path.join(env["QNX_PREBUILT_LIBEXEC"], "gcc", env["QNX_ABI"], "9.3.0"))

    # 1. Build libbb10_compat.so.1
    compat_src = os.path.join(OUT_SRC, "bb10_compat.c")
    compat_so = os.path.join(OUT_LIB, "libbb10_compat.so.1")
    with open(compat_src, "w") as f:
        f.write(COMPAT_C)
    run([
        CC, *CFLAGS, *LDFLAGS,
        "-Wl,-soname,libbb10_compat.so.1",
        "-Wl,-rpath,/var/bb10rt/shims:/var/bb10rt/native/system/lib:/usr/lib:/lib",
        "-Wl,--allow-shlib-undefined",
        compat_src, "-lm", "-o", compat_so,
    ], env)

    # 2. Build libslog2.so.1 (pulls in libbb10_compat.so.1 for every BB10 ELF)
    slog2_src = os.path.join(OUT_SRC, "slog2.c")
    slog2_so = os.path.join(OUT_LIB, "libslog2.so.1")
    with open(slog2_src, "w") as f:
        f.write(SLOG2_C)
    run([
        CC, *CFLAGS, *LDFLAGS,
        "-Wl,-soname,libslog2.so.1",
        "-Wl,--no-as-needed",
        slog2_src, compat_so,
        "-o", slog2_so,
    ], env)

    # 2b. Build real libaudio_manager.so.1 shim (18 symbols)
    am_src = os.path.join(OUT_SRC, "audio_manager.c")
    am_so = os.path.join(OUT_LIB, "libaudio_manager.so.1")
    with open(am_src, "w") as f:
        f.write(AUDIO_MANAGER_C)
    run([
        CC, *CFLAGS, *LDFLAGS,
        "-Wl,-soname,libaudio_manager.so.1",
        am_src, "-o", am_so,
    ], env)

    # 2c. Build clean-room PlayBook OMAP4430 IVA-HD Ducati + SW VP9/Opus OMX plugin (libstagefrighthw.so)
    sw_inc = os.path.join(HERE, "out", "sw-codecs", "install", "include")
    sw_lib = os.path.join(HERE, "out", "sw-codecs", "install", "lib")
    vpx_a = os.path.join(sw_lib, "libvpx.a")
    opus_a = os.path.join(sw_lib, "libopus.a")
    if not (os.path.isfile(vpx_a) and os.path.isfile(opus_a)):
        run([sys.executable, os.path.join(HERE, "build_sw_codecs.py")], env)
    omx_src = os.path.join(HERE, "src", "playbook_omx_dce.c")
    omx_sw_src = os.path.join(HERE, "src", "playbook_omx_sw.c")
    omx_so = os.path.join(OUT_LIB, "libstagefrighthw.so")
    run([
        CC, *CFLAGS, *LDFLAGS,
        f"-I{sw_inc}",
        "-Wl,-soname,libstagefrighthw.so",
        omx_src, omx_sw_src, vpx_a, opus_a, "-lm", "-o", omx_so,
    ], env)

    # 2d. Build clean-room PlayBook geolocation shim (liblocation_manager.so.1)
    loc_src = os.path.join(HERE, "src", "playbook_location.c")
    loc_so = os.path.join(OUT_LIB, "liblocation_manager.so.1")
    run([
        CC, *CFLAGS, *LDFLAGS,
        "-Wl,-soname,liblocation_manager.so.1",
        loc_src, "-o", loc_so,
    ], env)

    # 2e. Build clean-room PlayBook classic Bluetooth shim (libbtapi.so.1)
    bt_src = os.path.join(HERE, "src", "playbook_bt.c")
    bt_so = os.path.join(OUT_LIB, "libbtapi.so.1")
    run([
        CC, *CFLAGS, *LDFLAGS,
        "-Wl,-soname,libbtapi.so.1",
        bt_src, "-o", bt_so,
    ], env)

    # 3. Build stubs for the remaining 13 missing BB10 libraries
    unres = parse_unresolved_by_lib()
    stub_libs = [
        "libcsm.so.1",
        "libpng16.so.0",
        "libsensor.so.1",
        "libresarb.so.1",
        "libVoiceServices.so.1",
        "libgeo_search.so.1",
        "libtracelog.so.1",
        "libbb_a11y_rt.so.1",
        "libbb_a11y_at.so.1",
        "libcontext.so.1",
        "libnfc.so.1",
        "libtrackpad_converter.so.1",
        "libPushService.so.1",
    ]
    return_zero = {
        "audio_manager_wait_for_initialization",
        "ccl_init",
        "ccl_shutdown",
        "bb_a11y_bridge_initialize",
        "resarb_register",
        "resarb_deregister",
        "resarb_begin",
        "resarb_end",
        "sensor_exists",
        "TrackpadAlgoInit",
    }

    for lib in stub_libs:
        syms = sorted(unres.get(lib, set()))
        c_lines = [
            "#include <errno.h>",
            "#include <stdint.h>",
            f"/* Auto-generated stub for {lib} ({len(syms)} symbols) */",
        ]
        for s in syms:
            ret = "0" if s in return_zero else "-1"
            safe_id = "stub_" + re.sub(r"[^A-Za-z0-9_]", "_", s)
            c_lines.append(
                f'int {safe_id}(void) __asm__("{s}");\n'
                f"int {safe_id}(void) {{ errno = ENOSYS; return {ret}; }}"
            )
        if not syms:
            c_lines.append("int __bb10rt_empty_stub(void) { return 0; }")
        src_path = os.path.join(OUT_SRC, lib + ".c")
        so_path = os.path.join(OUT_LIB, lib)
        with open(src_path, "w") as f:
            f.write("\n".join(c_lines) + "\n")
        run([CC, *CFLAGS, *LDFLAGS, f"-Wl,-soname,{lib}", src_path, "-o", so_path], env)

    # 4. Build helper binaries (bb10_exec, test_ndk, android43_host)
    bin_flags = [
        "-march=armv7-a", "-mtune=cortex-a9", "-mfpu=neon", "-mfloat-abi=softfp",
        "-O2", "-static-libgcc", "-Wall", "-Wextra",
    ]
    for name in ("bb10_exec", "test_ndk", "android43_ctl"):
        run([
            CC, *bin_flags,
            os.path.join(HERE, "src", name + ".c"),
            "-o", os.path.join(OUT_BIN, name),
        ], env)
    run([
        CC, *bin_flags,
        os.path.join(HERE, "src", "uid_owner_repair.c"),
        os.path.join(env["QNX_PREBUILT"], "usr/lib/libexpatS.a"),
        "-o", os.path.join(OUT_BIN, "uid-owner-repair"),
    ], env)
    rpath_link = f"{env['QNX_PREBUILT']}/lib:{env['QNX_PREBUILT']}/usr/lib"
    run([
        CC, *bin_flags,
        f"-Wl,-rpath-link,{rpath_link}",
        os.path.join(HERE, "src", "android43_host.c"),
        "-lbps", "-lscreen",
        "-o", os.path.join(OUT_BIN, "android43_host"),
    ], env)
    run([
        CC, *bin_flags,
        f"-Wl,-rpath-link,{rpath_link}",
        os.path.join(HERE, "src", "pb_grab.c"),
        "-lscreen",
        "-o", os.path.join(OUT_BIN, "pb_grab"),
    ], env)

    # Verify zero libgcc_s.so.1 dependencies
    print("\n=== Built shims verification ===")
    for fn in sorted(os.listdir(OUT_LIB)):
        p = os.path.join(OUT_LIB, fn)
        out = subprocess.run(["readelf", "-d", p], capture_output=True, text=True).stdout
        needed = re.findall(r"NEEDED.*\[(.*)\]", out)
        print(f"  {fn:30s} ({os.path.getsize(p):6d} B) NEEDED={needed}")
        if "libgcc_s.so.1" in needed:
            print("ERROR: libgcc_s.so.1 dependency found in", fn, file=sys.stderr)
            sys.exit(1)


if __name__ == "__main__":
    main()
