/* Minimal QNX/PlayBook BAR entry-point launcher for pb-browser.
 * Keeps the exact PID spawned by launcher-secure via execv(), so sys.navigator
 * manages the window, touch input, virtual keyboard, and bezel gestures natively,
 * while loading binaries/libs from /var/pb-browser/ and storing profile data
 * inside the app's own writable sandbox directory.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void set_subdir_env(const char *cwd, const char *sub, const char *var)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", cwd, sub);
    mkdir(path, 0755);
    setenv(var, path, 1);
}

int main(int argc, char **argv)
{
    (void)argc;
    char cwd[384];
    if (!getcwd(cwd, sizeof(cwd)))
        snprintf(cwd, sizeof(cwd), "/var/pb-browser");

    setenv("GRAPHICS_ROOT", "/usr/lib/graphics/omap4430", 1);
    setenv("LD_LIBRARY_PATH",
           "/var/pb-browser/lib:/usr/lib/graphics/omap4430:/proc/boot:/lib:/usr/lib:/lib/dll", 1);
    setenv("LD_PRELOAD", "/usr/lib/libEGL.so.1:/usr/lib/libGLESv2.so.1", 1);
    setenv("WEBKIT_EXEC_PATH", "/var/pb-browser/bin", 1);
    setenv("GIO_EXTRA_MODULES", "/var/pb-browser/lib/gio/modules", 1);
    setenv("SSL_CERT_DIR", "/var/tls102/certs", 1);

    set_subdir_env(cwd, "data", "HOME");
    set_subdir_env(cwd, "data", "XDG_DATA_HOME");
    set_subdir_env(cwd, "cache", "XDG_CACHE_HOME");
    set_subdir_env(cwd, "config", "XDG_CONFIG_HOME");
    set_subdir_env(cwd, "tmp", "XDG_RUNTIME_DIR");
    set_subdir_env(cwd, "tmp", "TMPDIR");

    argv[0] = (char *)"/var/pb-browser/bin/pb-browser";
    execv("/var/pb-browser/bin/pb-browser", argv);
    fprintf(stderr, "[pb-launcher] execv(/var/pb-browser/bin/pb-browser) failed: %s\n", strerror(errno));
    return 127;
}
