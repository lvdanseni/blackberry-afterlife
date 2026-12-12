#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/*
 * Lightweight command dispatcher for android43_host's top-bezel App Switcher.
 * Watches /tmp/android43_cmd (100 ms poll, 0% idle CPU) and executes sanitized
 * "launch <pkg/activity>" or "key <keycode>" actions via /var/bb10rt/a43.
 */
static const char *CMD_FILE = "/tmp/android43_cmd";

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

static void run_a43(char *const argv[]) {
    pid_t pid = fork();
    if (pid == 0) {
        execv("/var/bb10rt/a43", argv);
        _exit(127);
    } else if (pid > 0) {
        int st = 0;
        waitpid(pid, &st, 0);
    }
}

int main(void) {
    unlink(CMD_FILE);
    for (;;) {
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
                run_a43(argv);
            } else if (strncmp(line, "key ", 4) == 0 && is_safe_digits(line + 4)) {
                char *argv[] = {"/var/bb10rt/a43", "input", "keyevent", line + 4, NULL};
                run_a43(argv);
            }
        }
        usleep(100000);
    }
    return 0;
}
