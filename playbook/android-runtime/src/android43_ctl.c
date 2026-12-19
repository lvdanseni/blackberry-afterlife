#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/*
 * Lightweight host dispatcher + on-demand boot watcher + clean shutdown +
 * single-app RAM reclaimer for Android 4.3 on PlayBook.
 *
 * 1. One-tap auto-start: started at root time (/accounts/devuser/root.sh or
 *    on-boot-root.sh). Whenever /tmp/android43_group appears (user tapped the
 *    "Android 4.3" PlayBook icon) and /dev/binder does not exist yet,
 *    automatically runs start-android43.sh.
 * 2. Top-bezel App Switcher & keyboard commands: watches /tmp/android43_cmd
 *    (100 ms poll, 0% idle CPU) and executes sanitized "launch <pkg/activity>",
 *    "key <keycode>", or "text <ascii>" actions via /var/bb10rt/a43.
 * 3. Single-app RAM reclaim: watches /tmp/android43_stop written by PBLauncher
 *    on return to Home and runs "a43 am force-stop <pkg>" so closed apps do
 *    not stay cached in PlayBook's 1 GB RAM.
 * 4. Clean power-off/reboot: watches /dev/shmem/runlevel for Runlevel 0 (or
 *    SIGTERM) and stops Android 4.3, stops sshd-watchdog.sh, and unmounts /q
 *    before QNX shutdown -b runs so PlayBook powers off cleanly without hanging.
 */
static const char *GROUP_FILE        = "/tmp/android43_group";
static const char *CMD_FILE          = "/tmp/android43_cmd";
static const char *STOP_FILE         = "/tmp/android43_stop";
static const char *INSTALL_REQ_FILE  = "/tmp/android43_install_req";
static const char *INSTALL_RES_FILE  = "/tmp/android43_install_res";
static const char *INSTALL_RES_TMP   = "/tmp/android43_install_res.tmp";
static const char *STAGED_APK_HOST   = "/var/bb10rt/data/local/tmp/pb_install.apk";
static const char *STAGED_APK_ANDR   = "/data/local/tmp/pb_install.apk";
static const char *RUNLEVEL_FILE     = "/dev/shmem/runlevel";
static const char *VOL_FILE          = "/tmp/android43_vol";
static const char *ORIENT_FILE       = "/tmp/android43_orient";
static const char *STAGE_FILE        = "/tmp/android43_stage";
static const char *READY_FILE        = "/tmp/android43_ready";
static const char *START_LOCK_PID    = "/var/tmp/start-android43.lock/pid";

static volatile sig_atomic_t g_shutdown_req = 0;
static int g_portrait_mode = 0;

static void on_term_signal(int sig) {
    (void)sig;
    g_shutdown_req = 1;
}

static int is_safe_component(const char *s) {
    if (!s || !*s || strlen(s) > 120) return 0;
    int has_slash = 0;
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '.' || c == '_' || c == '-' || c == '$') continue;
        if (c == '/') { has_slash++; continue; }
        return 0;
    }
    return has_slash == 1;
}

static int is_safe_pkg(const char *s) {
    if (!s || strlen(s) < 3 || strlen(s) > 96) return 0;
    int has_dot = 0;
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '_') continue;
        if (c == '.') { has_dot = 1; continue; }
        return 0;
    }
    if (!has_dot) return 0;
    if (strcmp(s, "com.local.pblauncher") == 0) return 0;
    if (strcmp(s, "com.qnx.android.app.launcher") == 0) return 0;
    if (strcmp(s, "com.android.systemui") == 0) return 0;
    if (strcmp(s, "com.android.systemapps") == 0) return 0;
    return 1;
}

static int is_safe_digits(const char *s) {
    if (!s || !*s || strlen(s) > 6) return 0;
    for (const char *p = s; *p; p++) {
        if (!isdigit((unsigned char)*p)) return 0;
    }
    return 1;
}

static int is_safe_text(const char *s) {
    if (!s || !*s || strlen(s) > 64) return 0;
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x21 || c > 0x7e) return 0;
    }
    return 1;
}

static int is_safe_apk_path(const char *s) {
    if (!s || strlen(s) < 10 || strlen(s) > 400) return 0;
    if (strncmp(s, "/data/", 6) != 0 &&
        strncmp(s, "/sdcard/", 8) != 0 &&
        strncmp(s, "/mnt/sdcard/", 12) != 0 &&
        strncmp(s, "/storage/", 9) != 0) return 0;
    if (strstr(s, "..") != NULL) return 0;
    size_t n = strlen(s);
    if (n < 4 || strcasecmp(s + n - 4, ".apk") != 0) return 0;
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c > 0x7e) return 0;
    }
    return 1;
}

static int copy_file_0644(const char *src, const char *dst) {
    FILE *in = fopen(src, "rb");
    if (!in) return -1;
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return -1; }
    char buf[16384];
    size_t n;
    int ok = 1;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) { ok = 0; break; }
    }
    if (ferror(in)) ok = 0;
    fclose(in);
    if (fclose(out) != 0) ok = 0;
    if (!ok) { unlink(dst); return -1; }
    chmod(dst, 0644);
    return 0;
}

static long long mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
    }
    return (long long)time(NULL) * 1000LL;
}

static int wait_child_timeout(pid_t pid, int timeout_sec) {
    long long deadline = mono_ms() + (long long)timeout_sec * 1000LL;
    int st = 0;
    for (;;) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) {
            return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        }
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (mono_ms() >= deadline) {
            kill(-pid, SIGKILL);
            kill(pid, SIGKILL);
            for (int i = 0; i < 40; i++) {
                if (waitpid(pid, &st, WNOHANG) != 0) break;
                usleep(50000);
            }
            return -1;
        }
        usleep(25000);
    }
}

static void run_cmd_wait(const char *prog, char *const argv[], int timeout_sec) {
    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        execv(prog, argv);
        _exit(127);
    } else if (pid > 0) {
        (void)wait_child_timeout(pid, timeout_sec);
    }
}

static int run_cmd_capture(const char *prog, char *const argv[], char *out, size_t out_sz, int timeout_sec) {
    out[0] = '\0';
    int pfd[2];
    if (pipe(pfd) != 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);
        execv(prog, argv);
        _exit(127);
    }
    close(pfd[1]);
    if (pid < 0) {
        close(pfd[0]);
        return -1;
    }
    long long deadline = mono_ms() + (long long)timeout_sec * 1000LL;
    size_t total = 0;
    int timed_out = 0;
    for (;;) {
        long long rem = deadline - mono_ms();
        if (rem <= 0) {
            timed_out = 1;
            break;
        }
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(pfd[0], &rfds);
        struct timeval tv;
        tv.tv_sec = (time_t)(rem / 1000LL);
        tv.tv_usec = (suseconds_t)((rem % 1000LL) * 1000LL);
        int sr = select(pfd[0] + 1, &rfds, NULL, NULL, &tv);
        if (sr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (sr == 0) {
            timed_out = 1;
            break;
        }
        char discard[256];
        ssize_t n;
        if (total + 1 < out_sz) {
            n = read(pfd[0], out + total, out_sz - 1 - total);
            if (n > 0) total += (size_t)n;
        } else {
            n = read(pfd[0], discard, sizeof(discard));
        }
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
    }
    out[total] = '\0';
    close(pfd[0]);
    if (timed_out) {
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        (void)wait_child_timeout(pid, 2);
        return -1;
    }
    long long rem_sec = (deadline - mono_ms() + 999LL) / 1000LL;
    if (rem_sec < 1) rem_sec = 1;
    return wait_child_timeout(pid, (int)rem_sec);
}

static void write_install_res(const char *msg) {
    char buf[300];
    int n = snprintf(buf, sizeof(buf), "%s\n", msg);
    if (n <= 0) return;
    if ((size_t)n >= sizeof(buf)) n = (int)(sizeof(buf) - 1);
    /* /tmp is /dev/shmem on PlayBook where rename() fails with ENOSYS;
     * write directly in a single write() syscall. */
    int fd = open(INSTALL_RES_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return;
    (void)write(fd, buf, (size_t)n);
    close(fd);
    chmod(INSTALL_RES_FILE, 0666);
}

static void handle_install_request(const char *req) {
    char out[1024];
    if (strncmp(req, "install ", 8) == 0) {
        const char *apk = req + 8;
        if (!is_safe_apk_path(apk)) {
            write_install_res("ERR: Invalid APK path");
            return;
        }
        if (copy_file_0644(apk, STAGED_APK_HOST) != 0) {
            write_install_res("ERR: Could not read APK file");
            return;
        }
        char *argv[] = {"/var/bb10rt/a43", "pm", "install", "-r", (char *)STAGED_APK_ANDR, NULL};
        int rc = run_cmd_capture("/var/bb10rt/a43", argv, out, sizeof(out), 60);
        unlink(STAGED_APK_HOST);
        if (strstr(out, "Success") != NULL) {
            write_install_res("OK");
        } else {
            char err[256];
            char *fail = strstr(out, "Failure");
            const char *fallback = (rc < 0) ? "pm install timed out or failed" : "pm install failed";
            snprintf(err, sizeof(err), "ERR: %.220s", fail ? fail : (out[0] ? out : fallback));
            for (char *p = err; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
            write_install_res(err);
        }
    } else if (strncmp(req, "uninstall ", 10) == 0) {
        const char *pkg = req + 10;
        if (!is_safe_pkg(pkg)) {
            write_install_res("ERR: Invalid package name");
            return;
        }
        char *argv[] = {"/var/bb10rt/a43", "pm", "uninstall", (char *)pkg, NULL};
        int rc = run_cmd_capture("/var/bb10rt/a43", argv, out, sizeof(out), 60);
        if (strstr(out, "Success") != NULL) {
            write_install_res("OK");
        } else {
            char err[256];
            const char *fallback = (rc < 0) ? "pm uninstall timed out or failed" : "pm uninstall failed";
            snprintf(err, sizeof(err), "ERR: %.220s", out[0] ? out : fallback);
            for (char *p = err; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
            write_install_res(err);
        }
    } else {
        write_install_res("ERR: Unknown request");
    }
}

static void extract_pkg_from_focus_line(const char *line, char *pkg, size_t pkg_sz) {
    const char *slash = strchr(line, '/');
    if (!slash) return;
    const char *start = slash;
    while (start > line && start[-1] != ' ' && start[-1] != '{') start--;
    size_t len = (size_t)(slash - start);
    if (len >= 3 && len < pkg_sz) {
        memcpy(pkg, start, len);
        pkg[len] = '\0';
    }
}

static void get_foreground_pkgs(char *cur_focus, size_t cur_sz, char *focus_app, size_t app_sz) {
    cur_focus[0] = '\0';
    focus_app[0] = '\0';
    int pfd[2];
    if (pipe(pfd) != 0) return;
    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        char *dump_argv[] = {"/var/bb10rt/a43", "/system/bin/dumpsys", "window", NULL};
        execv("/var/bb10rt/a43", dump_argv);
        _exit(127);
    }
    close(pfd[1]);
    if (pid < 0) {
        close(pfd[0]);
        return;
    }
    long long deadline = mono_ms() + 10000LL;
    char chunk[512];
    char line[512];
    size_t llen = 0;
    int timed_out = 0;
    for (;;) {
        long long rem = deadline - mono_ms();
        if (rem <= 0) { timed_out = 1; break; }
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(pfd[0], &rfds);
        struct timeval tv;
        tv.tv_sec = (time_t)(rem / 1000LL);
        tv.tv_usec = (suseconds_t)((rem % 1000LL) * 1000LL);
        int sr = select(pfd[0] + 1, &rfds, NULL, NULL, &tv);
        if (sr < 0) { if (errno == EINTR) continue; break; }
        if (sr == 0) { timed_out = 1; break; }
        ssize_t n = read(pfd[0], chunk, sizeof(chunk));
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        for (ssize_t i = 0; i < n; i++) {
            char c = chunk[i];
            if (c == '\n') {
                line[llen] = '\0';
                if (strstr(line, "mCurrentFocus=")) {
                    extract_pkg_from_focus_line(line, cur_focus, cur_sz);
                } else if (strstr(line, "mFocusedApp=")) {
                    extract_pkg_from_focus_line(line, focus_app, app_sz);
                }
                llen = 0;
            } else if (c != '\r' && llen + 1 < sizeof(line)) {
                line[llen++] = c;
            }
        }
    }
    if (llen > 0) {
        line[llen] = '\0';
        if (strstr(line, "mCurrentFocus=")) {
            extract_pkg_from_focus_line(line, cur_focus, cur_sz);
        } else if (strstr(line, "mFocusedApp=")) {
            extract_pkg_from_focus_line(line, focus_app, app_sz);
        }
    }
    close(pfd[0]);
    if (timed_out) {
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        (void)wait_child_timeout(pid, 2);
    } else {
        long long rem_sec = (deadline - mono_ms() + 999LL) / 1000LL;
        if (rem_sec < 1) rem_sec = 1;
        (void)wait_child_timeout(pid, (int)rem_sec);
    }
}

static void write_tmp_int(const char *path, int val) {
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "%d\n", val);
    if (n <= 0) return;
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return;
    (void)write(fd, buf, (size_t)n);
    close(fd);
    chmod(path, 0666);
}

static void sync_volume_file(void) {
    int fd = open("/pps/services/audio/status", O_RDONLY);
    if (fd < 0) return;
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return;
    buf[n] = '\0';
    char *p = strstr(buf, "output.speaker.volume:n:");
    if (!p) return;
    int pct = (int)(atof(p + 24) + 0.5);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    write_tmp_int(VOL_FILE, pct);
}

static int is_safe_tz(const char *s) {
    if (!s || !s[0] || strlen(s) > 64) return 0;
    for (const char *p = s; *p; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '/' || *p == '_' || *p == '-' || *p == '+')) {
            return 0;
        }
    }
    return 1;
}

/*
 * BB10's QNXSettingsSync subscribes to /pps/services/clock/status and passes
 * PlayBook's raw POSIX TZ string (e.g. EST5EDT,M3.2.0,M11.1.0) to Android's
 * AlarmManager.setTimeZone(), which fails Java tzdata lookup and overwrites
 * persist.sys.timezone with "GMT". Keep Android 4.3 locked to the canonical
 * IANA timezone saved in /var/bb10rt/timezone by sync-time.sh.
 */
static void sync_android_timezone(void) {
    if (access("/tmp/android43_ready", F_OK) != 0) return;
    char want[80] = {0};
    FILE *fw = fopen("/var/bb10rt/timezone", "r");
    if (!fw) return;
    if (!fgets(want, sizeof(want), fw)) { fclose(fw); return; }
    fclose(fw);
    size_t wl = strlen(want);
    while (wl > 0 && (want[wl - 1] == '\n' || want[wl - 1] == '\r')) want[--wl] = '\0';
    if (!is_safe_tz(want)) return;

    char cur[80] = {0};
    FILE *fc = fopen("/var/bb10rt/data/property/persist.sys.timezone", "r");
    if (fc) {
        size_t n = fread(cur, 1, sizeof(cur) - 1, fc);
        fclose(fc);
        cur[n] = '\0';
        while (n > 0 && (cur[n - 1] == '\n' || cur[n - 1] == '\r')) cur[--n] = '\0';
    }
    if (strcmp(cur, want) == 0) return;

    char *sp_argv[] = {"/var/bb10rt/a43", "/system/bin/setprop", "persist.sys.timezone", want, NULL};
    run_cmd_wait("/var/bb10rt/a43", sp_argv, 10);
    char *bc_argv[] = {
        "/var/bb10rt/a43", "am", "broadcast", "-a",
        "android.intent.action.TIMEZONE_CHANGED", "--es", "time-zone", want, NULL
    };
    run_cmd_wait("/var/bb10rt/a43", bc_argv, 15);
}

static void adjust_volume(int up) {
    int fd = open("/pps/services/audio/control", O_RDWR);
    if (fd >= 0) {
        const char *msg = up
            ? "msg::increase_output_level\nid::1\ndat:json:{}\n"
            : "msg::decrease_output_level\nid::1\ndat:json:{}\n";
        (void)write(fd, msg, strlen(msg));
        usleep(80000);
        char resp[512];
        (void)read(fd, resp, sizeof(resp));
        close(fd);
    }
    sync_volume_file();
}

static void handle_toggle_orient(void) {
    g_portrait_mode = !g_portrait_mode;
    write_tmp_int(ORIENT_FILE, g_portrait_mode);
    /* True 90-degree display rotation lock via native /system/bin/service
     * (requires ro.qnx.rotation_enabled=1 in init.cfg).
     * Verified from framework.odex IWindowManager$Stub and PlayBook PhoneWindowManager:
     *   65 = TRANSACTION_freezeRotation(int rotation)
     *   0  = Surface.ROTATION_0 (Landscape 1024x600)
     *   3  = Surface.ROTATION_270 (PlayBook mPortraitRotation, Portrait 600x1024) */
    const char *rot = g_portrait_mode ? "3" : "0";
    char *argv[] = {
        "/var/bb10rt/a43", "service", "call", "window", "65",
        "i32", (char *)rot, NULL
    };
    run_cmd_wait("/var/bb10rt/a43", argv, 8);
}

static void ensure_screen_on_and_home(void) {
    char *wake_argv[] = {
        "/bin/sh", "-c",
        "if /var/bb10rt/a43 /system/bin/dumpsys power 2>/dev/null | grep -q 'mScreenOn=false'; then "
        "/var/bb10rt/a43 input keyevent 26 >/dev/null 2>&1; fi",
        NULL
    };
    run_cmd_wait("/bin/sh", wake_argv, 15);
    char *home_argv[] = {"/var/bb10rt/a43", "am", "start", "-n", "com.local.pblauncher/.LauncherActivity", NULL};
    run_cmd_wait("/var/bb10rt/a43", home_argv, 15);
}

static void handle_close_foreground(int force_immediately) {
    char pkg[128] = {0};
    char focus_app[128] = {0};
    get_foreground_pkgs(pkg, sizeof(pkg), focus_app, sizeof(focus_app));

    const char *target = (pkg[0] && is_safe_pkg(pkg)) ? pkg :
                         (focus_app[0] && is_safe_pkg(focus_app)) ? focus_app : NULL;
    if (target) {
        int exited_gracefully = 0;
        if (!force_immediately) {
            /* Try graceful exit first by sending Back up to 3 times */
            for (int attempt = 0; attempt < 3; attempt++) {
                char *back_argv[] = {"/var/bb10rt/a43", "input", "keyevent", "4", NULL};
                run_cmd_wait("/var/bb10rt/a43", back_argv, 8);
                usleep(400000);
                char cur[128] = {0};
                char app[128] = {0};
                get_foreground_pkgs(cur, sizeof(cur), app, sizeof(app));
                if (strcmp(cur, target) != 0 && strcmp(app, target) != 0) {
                    exited_gracefully = 1;
                    break;
                }
            }
        }
        if (!exited_gracefully) {
            char *stop_argv[] = {"/var/bb10rt/a43", "am", "force-stop", (char *)target, NULL};
            run_cmd_wait("/var/bb10rt/a43", stop_argv, 15);
        }
    }

    ensure_screen_on_and_home();
}

static void write_stage_text(const char *text) {
    int fd = open(STAGE_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return;
    (void)write(fd, text, strlen(text));
    close(fd);
    chmod(STAGE_FILE, 0666);
}

static int is_start_locked(void) {
    FILE *f = fopen(START_LOCK_PID, "r");
    if (!f) return 0;
    long pid = 0;
    int got = fscanf(f, "%ld", &pid);
    fclose(f);
    if (got == 1 && pid > 1) {
        if (kill((pid_t)pid, 0) == 0 || errno == EPERM) return 1;
    }
    return 0;
}

static void run_start_async(void) {
    unlink(READY_FILE);
    write_stage_text("5|STARTING RUNTIME...\n");
    pid_t pid = fork();
    if (pid == 0) {
        /* Double-fork so start-android43.sh is reaped cleanly */
        pid_t p2 = fork();
        if (p2 == 0) {
            char *argv[] = {"/bin/sh", "/var/bb10rt/start-android43.sh", NULL};
            execv("/bin/sh", argv);
            _exit(127);
        }
        _exit(0);
    } else if (pid > 0) {
        int st = 0;
        waitpid(pid, &st, 0);
    }
}

static int read_runlevel(void) {
    FILE *f = fopen(RUNLEVEL_FILE, "r");
    if (!f) return -1;
    int rl = -1;
    if (fscanf(f, "%d", &rl) != 1) rl = -1;
    fclose(f);
    return rl;
}

static int is_android43_running(void) {
    char target[256];
    ssize_t n = readlink("/system", target, sizeof(target) - 1);
    if (n <= 0) return 0;
    target[n] = '\0';
    return (strncmp(target, "/var/bb10rt/", 12) == 0 && access("/dev/binder", F_OK) == 0);
}

/*
 * Read a newline-terminated IPC line from /tmp (/dev/shmem, where sandboxed
 * apps cannot rename()). Retries once after 20 ms if the trailing newline has
 * not landed yet so an in-flight write is never torn or dropped.
 */
static int read_complete_line(const char *path, char *buf, size_t sz) {
    buf[0] = '\0';
    for (int attempt = 0; attempt < 2; attempt++) {
        FILE *f = fopen(path, "r");
        if (!f) return 0;
        char *got = fgets(buf, (int)sz, f);
        fclose(f);
        if (got) {
            size_t len = strlen(buf);
            if (len > 0 && (buf[len - 1] == '\n' || len + 1 >= sz)) {
                while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) buf[--len] = '\0';
                unlink(path);
                return (len > 0);
            }
        }
        if (attempt == 0) usleep(20000);
    }
    size_t len = strlen(buf);
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) buf[--len] = '\0';
    unlink(path);
    return (len > 0);
}

/*
 * Return 1 if /tmp/android43_group exists and its recorded host PID is alive.
 * If the file holds a dead PID (ESRCH), unlink the stale file immediately.
 * If the file is empty/incomplete (in-flight write), only unlink if it stays
 * unparseable for at least 3 seconds.
 */
static int check_host_group_alive(void) {
    char line[160] = {0};
    for (int attempt = 0; attempt < 2; attempt++) {
        FILE *f = fopen(GROUP_FILE, "r");
        if (!f) return 0;
        char *got = fgets(line, sizeof(line), f);
        fclose(f);
        if (got) {
            size_t len = strlen(line);
            if (len > 0 && (line[len - 1] == '\n' || len + 1 >= sizeof(line))) break;
        }
        if (attempt == 0) usleep(20000);
    }
    char grp[128] = {0};
    long host_pid = 0;
    if (sscanf(line, "%127s %ld", grp, &host_pid) == 2 && host_pid > 1) {
        if (kill((pid_t)host_pid, 0) == 0 || errno == EPERM) {
            return 1;
        }
        if (errno == ESRCH) {
            unlink(GROUP_FILE);
        }
        return 0;
    }
    struct stat st;
    if (stat(GROUP_FILE, &st) == 0 && (time(NULL) - st.st_mtime) >= 3) {
        unlink(GROUP_FILE);
    }
    return 0;
}

static void perform_clean_shutdown(void) {
    char *cleanup_argv[] = {
        "/bin/sh", "-c",
        "for p in $(pidin arg | awk '/sshd-watchdog\\.sh/ && !/awk/ {print $1}'); do "
        "kill -9 \"$p\" 2>/dev/null; done; "
        "umount -f /q 2>/dev/null || true",
        NULL
    };
    run_cmd_wait("/bin/sh", cleanup_argv, 15);
    if (is_android43_running() && access("/var/bb10rt/stop-android43.sh", X_OK) == 0) {
        char *argv[] = {"/bin/sh", "/var/bb10rt/stop-android43.sh", "--keep-ctl", NULL};
        run_cmd_wait("/bin/sh", argv, 25);
    }
}

int main(void) {
    signal(SIGTERM, on_term_signal);
    signal(SIGINT, on_term_signal);

    /* PlayBook creates RAM /tmp as 0755 on every boot; sandboxed android43_host
     * (dev1) and PBLauncher need sticky world-write to drop trigger/cmd files. */
    chmod("/tmp", 01777);

    unlink(CMD_FILE);
    unlink(STOP_FILE);
    unlink(INSTALL_REQ_FILE);
    unlink(INSTALL_RES_FILE);
    unlink(INSTALL_RES_TMP);
    if (!is_android43_running()) {
        unlink(READY_FILE);
        unlink(STAGE_FILE);
    }
    g_portrait_mode = 0;
    write_tmp_int(ORIENT_FILE, 0);
    sync_volume_file();
    time_t last_boot_attempt = 0;
    int saw_active_runlevel = (read_runlevel() >= 2);
    unsigned int tick = 0;

    for (;;) {
        /* 0. Clean shutdown hook before QNX shutdown -b runs */
        if (g_shutdown_req) {
            perform_clean_shutdown();
            return 0;
        }
        if ((tick++ % 5) == 0) {
            int rl = read_runlevel();
            if (rl >= 2) {
                saw_active_runlevel = 1;
            } else if (saw_active_runlevel && rl >= 0 && rl <= 1) {
                perform_clean_shutdown();
                return 0;
            }
        }
        if ((tick % 50) == 0) {
            sync_volume_file();
            sync_android_timezone();
        }

        /* 1. One-tap auto-start when live Android 4.3 BAR is opened after reboot */
        if (!is_android43_running() && !is_start_locked() && check_host_group_alive()) {
            time_t now = time(NULL);
            if (now - last_boot_attempt >= 45) {
                last_boot_attempt = now;
                run_start_async();
            }
        }

        /* 2. Dispatch App Switcher / keyboard commands.
         * Gate Android a43 commands on READY_FILE so a mid-boot launch can never hit
         * a half-initialized ActivityManagerService and crash system_server. */
        int a43_ready = (access(READY_FILE, F_OK) == 0);
        char line[160] = {0};
        if (read_complete_line(CMD_FILE, line, sizeof(line))) {
            if (strcmp(line, "vol_up") == 0) {
                adjust_volume(1);
            } else if (strcmp(line, "vol_down") == 0) {
                adjust_volume(0);
            } else if (strcmp(line, "stop_android") == 0) {
                if (access("/var/bb10rt/stop-android43.sh", X_OK) == 0) {
                    char *stop_argv[] = {"/bin/sh", "/var/bb10rt/stop-android43.sh", "--keep-ctl", NULL};
                    run_cmd_wait("/bin/sh", stop_argv, 25);
                }
                unlink(READY_FILE);
                unlink(STAGE_FILE);
                /* Allow immediate 1-tap relaunch right after an intentional stop */
                last_boot_attempt = 0;
            } else if (!a43_ready) {
                /* Drop non-volume Android commands while Android 4.3 is still booting */
            } else if (strncmp(line, "launch ", 7) == 0 && is_safe_component(line + 7)) {
                char *wake_argv[] = {
                    "/bin/sh", "-c",
                    "if /var/bb10rt/a43 /system/bin/dumpsys power 2>/dev/null | grep -q 'mScreenOn=false'; then "
                    "/var/bb10rt/a43 input keyevent 26 >/dev/null 2>&1; fi",
                    NULL
                };
                run_cmd_wait("/bin/sh", wake_argv, 15);
                char *argv[] = {"/var/bb10rt/a43", "am", "start", "-n", line + 7, NULL};
                run_cmd_wait("/var/bb10rt/a43", argv, 15);
            } else if (strncmp(line, "key ", 4) == 0 && is_safe_digits(line + 4)) {
                char *argv[] = {"/var/bb10rt/a43", "input", "keyevent", line + 4, NULL};
                run_cmd_wait("/var/bb10rt/a43", argv, 15);
            } else if (strncmp(line, "text ", 5) == 0 && is_safe_text(line + 5)) {
                char *argv[] = {"/var/bb10rt/a43", "input", "text", line + 5, NULL};
                run_cmd_wait("/var/bb10rt/a43", argv, 15);
            } else if (strncmp(line, "stop ", 5) == 0 && is_safe_pkg(line + 5)) {
                char *argv[] = {"/var/bb10rt/a43", "am", "force-stop", line + 5, NULL};
                run_cmd_wait("/var/bb10rt/a43", argv, 15);
            } else if (strcmp(line, "close_fg") == 0) {
                handle_close_foreground(0);
            } else if (strcmp(line, "kill_fg") == 0) {
                handle_close_foreground(1);
            } else if (strcmp(line, "toggle_orient") == 0) {
                handle_toggle_orient();
            }
        }

        /* 3. Single-app RAM reclaim requested by PBLauncher on return to Home */
        char pkg[128] = {0};
        if (a43_ready && read_complete_line(STOP_FILE, pkg, sizeof(pkg)) && is_safe_pkg(pkg)) {
            char cur_focus[128] = {0};
            char focus_app[128] = {0};
            get_foreground_pkgs(cur_focus, sizeof(cur_focus), focus_app, sizeof(focus_app));
            if (strcmp(cur_focus, pkg) != 0 && strcmp(focus_app, pkg) != 0) {
                char *argv[] = {"/var/bb10rt/a43", "am", "force-stop", pkg, NULL};
                run_cmd_wait("/var/bb10rt/a43", argv, 15);
            }
        }

        /* 4. APK install/uninstall requests from PBLauncher InstallActivity */
        char req[512] = {0};
        if (a43_ready && read_complete_line(INSTALL_REQ_FILE, req, sizeof(req))) {
            handle_install_request(req);
        }

        usleep(100000);
    }
    return 0;
}
