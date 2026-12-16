#include <ctype.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

static volatile sig_atomic_t g_shutdown_req = 0;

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

static int run_cmd_capture(const char *prog, char *const argv[], char *out, size_t out_sz) {
    out[0] = '\0';
    int pfd[2];
    if (pipe(pfd) != 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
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
    size_t total = 0;
    ssize_t n;
    while (total + 1 < out_sz && (n = read(pfd[0], out + total, out_sz - 1 - total)) > 0) {
        total += (size_t)n;
    }
    out[total] = '\0';
    close(pfd[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void write_install_res(const char *msg) {
    FILE *f = fopen(INSTALL_RES_TMP, "w");
    if (!f) return;
    fputs(msg, f);
    fputc('\n', f);
    fclose(f);
    chmod(INSTALL_RES_TMP, 0666);
    rename(INSTALL_RES_TMP, INSTALL_RES_FILE);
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
        run_cmd_capture("/var/bb10rt/a43", argv, out, sizeof(out));
        unlink(STAGED_APK_HOST);
        if (strstr(out, "Success") != NULL) {
            write_install_res("OK");
        } else {
            char err[256];
            char *fail = strstr(out, "Failure");
            snprintf(err, sizeof(err), "ERR: %.220s", fail ? fail : (out[0] ? out : "pm install failed"));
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
        run_cmd_capture("/var/bb10rt/a43", argv, out, sizeof(out));
        if (strstr(out, "Success") != NULL) {
            write_install_res("OK");
        } else {
            char err[256];
            snprintf(err, sizeof(err), "ERR: %.220s", out[0] ? out : "pm uninstall failed");
            for (char *p = err; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
            write_install_res(err);
        }
    } else {
        write_install_res("ERR: Unknown request");
    }
}

static void run_cmd_wait(const char *prog, char *const argv[]);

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

static void handle_kill_foreground(void) {
    char pkg[128] = {0};
    char focus_app[128] = {0};
    int pfd[2];
    if (pipe(pfd) == 0) {
        pid_t pid = fork();
        if (pid == 0) {
            close(pfd[0]);
            dup2(pfd[1], STDOUT_FILENO);
            close(pfd[1]);
            char *dump_argv[] = {"/var/bb10rt/a43", "/system/bin/dumpsys", "window", NULL};
            execv("/var/bb10rt/a43", dump_argv);
            _exit(127);
        }
        close(pfd[1]);
        if (pid > 0) {
            FILE *fp = fdopen(pfd[0], "r");
            if (fp) {
                char line[512];
                while (fgets(line, sizeof(line), fp)) {
                    if (strstr(line, "mCurrentFocus=")) {
                        extract_pkg_from_focus_line(line, pkg, sizeof(pkg));
                    } else if (strstr(line, "mFocusedApp=")) {
                        extract_pkg_from_focus_line(line, focus_app, sizeof(focus_app));
                    }
                }
                fclose(fp);
            } else {
                close(pfd[0]);
            }
            int st = 0;
            waitpid(pid, &st, 0);
        } else {
            close(pfd[0]);
        }
    }

    const char *target = (pkg[0] && is_safe_pkg(pkg)) ? pkg :
                         (focus_app[0] && is_safe_pkg(focus_app)) ? focus_app : NULL;
    if (target) {
        char *stop_argv[] = {"/var/bb10rt/a43", "am", "force-stop", (char *)target, NULL};
        run_cmd_wait("/var/bb10rt/a43", stop_argv);
    }

    char *wake_argv[] = {
        "/bin/sh", "-c",
        "if /var/bb10rt/a43 /system/bin/dumpsys power 2>/dev/null | grep -q 'mScreenOn=false'; then "
        "/var/bb10rt/a43 input keyevent 26 >/dev/null 2>&1; fi",
        NULL
    };
    run_cmd_wait("/bin/sh", wake_argv);
    char *home_argv[] = {"/var/bb10rt/a43", "am", "start", "-n", "com.local.pblauncher/.LauncherActivity", NULL};
    run_cmd_wait("/var/bb10rt/a43", home_argv);
}

static void run_cmd_wait(const char *prog, char *const argv[]) {
    pid_t pid = fork();
    if (pid == 0) {
        execv(prog, argv);
        _exit(127);
    } else if (pid > 0) {
        int st = 0;
        waitpid(pid, &st, 0);
    }
}

static void run_start_async(void) {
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

static void perform_clean_shutdown(void) {
    char *cleanup_argv[] = {
        "/bin/sh", "-c",
        "for p in $(pidin arg | awk '/sshd-watchdog\\.sh/ && !/awk/ {print $1}'); do "
        "kill -9 \"$p\" 2>/dev/null; done; "
        "umount -f /q 2>/dev/null || true",
        NULL
    };
    run_cmd_wait("/bin/sh", cleanup_argv);
    if (is_android43_running() && access("/var/bb10rt/stop-android43.sh", X_OK) == 0) {
        char *argv[] = {"/bin/sh", "/var/bb10rt/stop-android43.sh", "--keep-ctl", NULL};
        run_cmd_wait("/bin/sh", argv);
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

        /* 1. One-tap auto-start when Android 4.3 BAR is opened after reboot */
        if (access(GROUP_FILE, F_OK) == 0 && !is_android43_running()) {
            time_t now = time(NULL);
            if (now - last_boot_attempt >= 45) {
                last_boot_attempt = now;
                run_start_async();
            }
        }

        /* 2. Dispatch App Switcher / keyboard commands */
        FILE *f = fopen(CMD_FILE, "r");
        if (f) {
            char line[160] = {0};
            if (fgets(line, sizeof(line), f)) {
                size_t len = strlen(line);
                while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
            }
            fclose(f);
            unlink(CMD_FILE);

            if (strncmp(line, "launch ", 7) == 0 && is_safe_component(line + 7)) {
                char *wake_argv[] = {
                    "/bin/sh", "-c",
                    "if /var/bb10rt/a43 /system/bin/dumpsys power 2>/dev/null | grep -q 'mScreenOn=false'; then "
                    "/var/bb10rt/a43 input keyevent 26 >/dev/null 2>&1; fi",
                    NULL
                };
                run_cmd_wait("/bin/sh", wake_argv);
                char *argv[] = {"/var/bb10rt/a43", "am", "start", "-n", line + 7, NULL};
                run_cmd_wait("/var/bb10rt/a43", argv);
            } else if (strncmp(line, "key ", 4) == 0 && is_safe_digits(line + 4)) {
                char *argv[] = {"/var/bb10rt/a43", "input", "keyevent", line + 4, NULL};
                run_cmd_wait("/var/bb10rt/a43", argv);
            } else if (strncmp(line, "text ", 5) == 0 && is_safe_text(line + 5)) {
                char *argv[] = {"/var/bb10rt/a43", "input", "text", line + 5, NULL};
                run_cmd_wait("/var/bb10rt/a43", argv);
            } else if (strncmp(line, "stop ", 5) == 0 && is_safe_pkg(line + 5)) {
                char *argv[] = {"/var/bb10rt/a43", "am", "force-stop", line + 5, NULL};
                run_cmd_wait("/var/bb10rt/a43", argv);
            } else if (strcmp(line, "kill_fg") == 0) {
                handle_kill_foreground();
            }
        }

        /* 3. Single-app RAM reclaim requested by PBLauncher on return to Home */
        FILE *sf = fopen(STOP_FILE, "r");
        if (sf) {
            char pkg[128] = {0};
            if (fgets(pkg, sizeof(pkg), sf)) {
                size_t len = strlen(pkg);
                while (len > 0 && (pkg[len - 1] == '\n' || pkg[len - 1] == '\r')) pkg[--len] = '\0';
            }
            fclose(sf);
            unlink(STOP_FILE);
            if (is_safe_pkg(pkg)) {
                char *argv[] = {"/var/bb10rt/a43", "am", "force-stop", pkg, NULL};
                run_cmd_wait("/var/bb10rt/a43", argv);
            }
        }

        /* 4. APK install/uninstall requests from PBLauncher InstallActivity */
        FILE *irf = fopen(INSTALL_REQ_FILE, "r");
        if (irf) {
            char req[512] = {0};
            if (fgets(req, sizeof(req), irf)) {
                size_t len = strlen(req);
                while (len > 0 && (req[len - 1] == '\n' || req[len - 1] == '\r')) req[--len] = '\0';
            }
            fclose(irf);
            unlink(INSTALL_REQ_FILE);
            if (req[0]) {
                handle_install_request(req);
            }
        }

        usleep(100000);
    }
    return 0;
}
