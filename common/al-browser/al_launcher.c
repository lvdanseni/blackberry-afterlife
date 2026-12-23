/* Minimal QNX BAR entry-point launcher for AL Browser (BlackBerry 10 & PlayBook).
 * Keeps the exact PID spawned by launcher/launcher-secure via execv(), so
 * sys.navigator manages the window, touch input, virtual keyboard, and bezel
 * gestures natively, while loading the shared WPE WebKit runtime and storing
 * profile data inside the app's own writable sandbox directory.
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

static int file_exists(const char *p)
{
    return access(p, F_OK) == 0;
}

int main(int argc, char **argv)
{
    (void)argc;
    char cwd[384];
    if (!getcwd(cwd, sizeof(cwd)))
        snprintf(cwd, sizeof(cwd), "/var/albrowser");

    /* Locate the AL Browser runtime root: prefer bundled app/native if present,
     * else shared /var/albrowser, else legacy /var/pb-browser. */
    char root[512];
    char bin_path[600];
    snprintf(bin_path, sizeof(bin_path), "%s/app/native/bin/al-browser", cwd);
    if (file_exists(bin_path)) {
        snprintf(root, sizeof(root), "%s/app/native", cwd);
    } else if (file_exists("/var/albrowser/bin/al-browser")) {
        snprintf(root, sizeof(root), "/var/albrowser");
    } else if (file_exists("/var/pb-browser/bin/al-browser")) {
        snprintf(root, sizeof(root), "/var/pb-browser");
    } else {
        snprintf(root, sizeof(root), "/var/albrowser");
    }

    /* Both BB10 (QNX 8.0) and PlayBook (QNX 6.5) have /base/usr/lib;
     * only BB10 ships IANA zoneinfo under /base/usr/share/zoneinfo. */
    int is_bb10 = file_exists("/base/usr/share/zoneinfo");

    char ld_path[1024];
    char exec_dir[600];
    char gio_dir[600];
    char libgcc[600];
    snprintf(exec_dir, sizeof(exec_dir), "%s/bin", root);
    snprintf(gio_dir, sizeof(gio_dir), "%s/lib/gio/modules", root);
    snprintf(libgcc, sizeof(libgcc), "%s/lib/libgcc_s.so.1", root);

    if (is_bb10) {
        /* Preserve GRAPHICS_ROOT / ADRENO / ASIC_PATH provided by BB10 launcher
         * so one binary works across Adreno 225/320/330 and SGX544 devices. */
        if (!getenv("GRAPHICS_ROOT") && file_exists("/base/usr/lib/graphics/msm8960"))
            setenv("GRAPHICS_ROOT", "/base/usr/lib/graphics/msm8960", 0);
        snprintf(ld_path, sizeof(ld_path),
                 "%s/lib:/base/usr/lib:/base/lib:/proc/boot:/usr/lib:/lib", root);
        setenv("LD_LIBRARY_PATH", ld_path, 1);
        /* Preload GCC 9 libgcc_s.so.1 for __aeabi_l2d; do NOT preload libEGL.so.1
         * (wpe_backend_qnx.c loads libEGL/libGLESv2 via dlopen RTLD_GLOBAL). */
        if (file_exists(libgcc))
            setenv("LD_PRELOAD", libgcc, 1);
        if (file_exists("/var/rootdata/cacerts"))
            setenv("SSL_CERT_DIR", "/var/rootdata/cacerts", 1);
        else if (file_exists("/etc/openssl/certs"))
            setenv("SSL_CERT_DIR", "/etc/openssl/certs", 1);
    } else {
        /* PlayBook QNX 6.5 (OMAP4430 / PowerVR SGX540) */
        if (!getenv("GRAPHICS_ROOT"))
            setenv("GRAPHICS_ROOT", "/usr/lib/graphics/omap4430", 0);
        snprintf(ld_path, sizeof(ld_path),
                 "%s/lib:/usr/lib/graphics/omap4430:/proc/boot:/lib:/usr/lib:/lib/dll", root);
        setenv("LD_LIBRARY_PATH", ld_path, 1);
        if (file_exists("/var/tls102/certs"))
            setenv("SSL_CERT_DIR", "/var/tls102/certs", 1);
    }

    setenv("WEBKIT_EXEC_PATH", exec_dir, 1);
    setenv("GIO_EXTRA_MODULES", gio_dir, 1);

    /* BB10 launcher sets LANG=C, which makes GLib try iconv("UTF-8" -> "C")
     * and abort inside GIO when QNX lacks a "C" iconv table. Clearing LANG
     * lets QNX/GLib stay natively UTF-8 with zero conversion failures. */
    unsetenv("LANG");
    unsetenv("LC_ALL");
    unsetenv("LC_CTYPE");
    setenv("G_FILENAME_ENCODING", "UTF-8", 1);
    setenv("NO_AT_BRIDGE", "1", 1);
    setenv("GSETTINGS_BACKEND", "memory", 1);

    set_subdir_env(cwd, "data", "HOME");
    set_subdir_env(cwd, "data", "XDG_DATA_HOME");
    set_subdir_env(cwd, "config", "XDG_CONFIG_HOME");
    set_subdir_env(cwd, "tmp", "XDG_RUNTIME_DIR");
    set_subdir_env(cwd, "tmp", "TMPDIR");

    /* On BB10, cwd itself is apps:dev0 (0750), so mkdir(cwd/cache) fails with
     * EACCES. Store XDG_CACHE_HOME and the GStreamer plugin registry under the
     * writable data/albrowser/cache directory on both BB10 and PlayBook. */
    char al_dir[512], cache_dir[560];
    snprintf(al_dir, sizeof(al_dir), "%s/data/albrowser", cwd);
    mkdir(al_dir, 0755);
    snprintf(cache_dir, sizeof(cache_dir), "%s/cache", al_dir);
    mkdir(cache_dir, 0755);
    setenv("XDG_CACHE_HOME", cache_dir, 1);

    /* GStreamer plugin discovery & in-process registry (no fork on QNX) */
    char gst_dir[600], gst_reg[600];
    snprintf(gst_dir, sizeof(gst_dir), "%s/lib/gstreamer-1.0", root);
    snprintf(gst_reg, sizeof(gst_reg), "%s/gst-registry.bin", cache_dir);
    if (file_exists(gst_dir)) {
        setenv("GST_PLUGIN_PATH_1_0", gst_dir, 1);
        setenv("GST_PLUGIN_SYSTEM_PATH_1_0", "", 1);
        setenv("GST_REGISTRY_FORK", "no", 1);
        setenv("GST_REGISTRY", gst_reg, 1);
    }

    snprintf(bin_path, sizeof(bin_path), "%s/bin/al-browser", root);
    argv[0] = bin_path;
    execv(bin_path, argv);
    fprintf(stderr, "[al-launcher] execv(%s) failed: %s\n", bin_path, strerror(errno));
    return 127;
}
