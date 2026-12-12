#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/*
 * Lightweight host dispatcher + on-demand boot watcher for Android 4.3 on PlayBook.
 *
 * 1. One-tap auto-start: started at root time (/accounts/devuser/root.sh).
 *    Whenever /tmp/android43_group appears (user tapped the "Android 4.3" PlayBook
 *    icon) and /dev/binder does not exist yet, automatically runs start-android43.sh.
 * 2. Top-bezel App Switcher & keyboard commands: watches /tmp/android43_cmd
 *    (100 ms poll, 0% idle CPU) and executes sanitized "launch <pkg/activity>",
 *    "key <keycode>", or "text <ascii>" actions via /var/bb10rt/a43.
 */
static const char *GROUP_FILE = "/tmp/android43_group";
static const char *CMD_FILE   = "/tmp/android43_cmd";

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

int main(void) {
    unlink(CMD_FILE);
    time_t last_boot_attempt = 0;

    for (;;) {
        /* 1. One-tap auto-start when Android 4.3 BAR is opened after reboot */
        if (access(GROUP_FILE, F_OK) == 0 && access("/dev/binder", F_OK) != 0) {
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
                char *argv[] = {"/var/bb10rt/a43", "am", "start", "-n", line + 7, NULL};
                run_cmd_wait("/var/bb10rt/a43", argv);
            } else if (strncmp(line, "key ", 4) == 0 && is_safe_digits(line + 4)) {
                char *argv[] = {"/var/bb10rt/a43", "input", "keyevent", line + 4, NULL};
                run_cmd_wait("/var/bb10rt/a43", argv);
            } else if (strncmp(line, "text ", 5) == 0 && is_safe_text(line + 5)) {
                char *argv[] = {"/var/bb10rt/a43", "input", "text", line + 5, NULL};
                run_cmd_wait("/var/bb10rt/a43", argv);
            }
        }
        usleep(100000);
    }
    return 0;
}
