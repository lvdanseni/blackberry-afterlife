/* Minimal QNX libscreen + EGL backend for libwpe (BlackBerry 10 & PlayBook).
 *
 * WPEWebProcess creates a SCREEN_CHILD_WINDOW and joins the UI process's
 * libscreen window group over a UNIX socket (zero SCM_RIGHTS), so the GPU
 * (Adreno 225/320/330 or PowerVR SGX540/544) composites WebKit's EGL surface
 * directly into the native window with zero pixel copies and no Wayland layer.
 */

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <glib.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/iomgr.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <EGL/egl.h>
#include <screen/screen.h>
#include <wpe/wpe.h>
#include <wpe/wpe-egl.h>

#include "al_wpe_backend.h"

#define AL_CMD_INIT   1
#define AL_CMD_RESIZE 2
#define AL_CMD_FRAME  3

struct al_ipc_msg {
    uint32_t cmd;
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    int32_t rotation;
    char group_name[64];
};

static int set_cloexec(int fd)
{
    int flags = fcntl(fd, F_GETFD);
    if (flags >= 0)
        fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    return fd;
}

static int set_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    if (flags >= 0)
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    return fd;
}

static void write_all_nonfatal(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n > 0) {
            p += n;
            len -= (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
}

static bool read_msg_with_timeout(int fd, struct al_ipc_msg *msg, int timeout_ms)
{
    uint8_t *p = (uint8_t *)msg;
    size_t got = 0;
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    while (got < sizeof(*msg)) {
        ssize_t n = read(fd, p + got, sizeof(*msg) - got);
        if (n > 0) {
            got += (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

/* ---------- Renderer Host (UI process) ---------- */

static void *host_create(void)
{
    return (void *)1;
}

static void host_destroy(void *data)
{
    (void)data;
}

static const char *al_ipc_tmp_dir(void)
{
    const char *d = getenv("TMPDIR");
    if (!d || !d[0] || strlen(d) > 80)
        d = getenv("XDG_RUNTIME_DIR");
    if (!d || !d[0] || strlen(d) > 80)
        d = "/var/tmp";
    return d;
}

static int host_create_client(void *data)
{
    (void)data;
    /* Return a regular /dev/null fd so zero SCM_RIGHTS control messages are used. */
    int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    return fd >= 0 ? set_cloexec(fd) : -1;
}

static struct wpe_renderer_host_interface s_renderer_host_interface = {
    host_create,
    host_destroy,
    host_create_client,
    NULL, NULL, NULL, NULL
};

/* ---------- View Backend (UI process) ---------- */

struct al_view_backend {
    struct wpe_view_backend *backend;
    int listen_fd;
    int host_fd;
    guint listen_watch_id;
    guint io_watch_id;
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    int32_t rotation;
    char group_name[64];
    char sock_path[104];
    char tok_path[128];
    bool sent_init;
};

static void view_send_init(struct al_view_backend *v)
{
    if (v->host_fd < 0)
        return;
    struct al_ipc_msg msg;
    memset(&msg, 0, sizeof(msg));
    msg.cmd = v->sent_init ? AL_CMD_RESIZE : AL_CMD_INIT;
    msg.x = v->x;
    msg.y = v->y;
    msg.width = v->width;
    msg.height = v->height;
    msg.rotation = v->rotation;
    snprintf(msg.group_name, sizeof(msg.group_name), "%s", v->group_name);
    write_all_nonfatal(v->host_fd, &msg, sizeof(msg));
    v->sent_init = true;
}

static gboolean view_host_io_cb(GIOChannel *src, GIOCondition cond, gpointer user_data)
{
    (void)src;
    struct al_view_backend *v = (struct al_view_backend *)user_data;
    if (cond & (G_IO_HUP | G_IO_ERR | G_IO_NVAL)) {
        v->io_watch_id = 0;
        return G_SOURCE_REMOVE;
    }

    uint8_t buf[64];
    ssize_t n = read(v->host_fd, buf, sizeof(buf));
    if (n > 0)
        wpe_view_backend_dispatch_frame_displayed(v->backend);
    return G_SOURCE_CONTINUE;
}

static gboolean view_listen_cb(GIOChannel *src, GIOCondition cond, gpointer user_data)
{
    (void)src;
    struct al_view_backend *v = (struct al_view_backend *)user_data;
    if (cond & (G_IO_HUP | G_IO_ERR | G_IO_NVAL)) {
        v->listen_watch_id = 0;
        return G_SOURCE_REMOVE;
    }

    int fd = accept(v->listen_fd, NULL, NULL);
    if (fd < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
            return G_SOURCE_CONTINUE;
        v->listen_watch_id = 0;
        return G_SOURCE_REMOVE;
    }

    if (v->io_watch_id) {
        g_source_remove(v->io_watch_id);
        v->io_watch_id = 0;
    }
    if (v->host_fd >= 0)
        close(v->host_fd);

    v->host_fd = set_nonblock(set_cloexec(fd));
    v->sent_init = false;
    view_send_init(v);

    GIOChannel *ch = g_io_channel_unix_new(v->host_fd);
    v->io_watch_id = g_io_add_watch(ch, G_IO_IN | G_IO_HUP | G_IO_ERR, view_host_io_cb, v);
    g_io_channel_unref(ch);
    return G_SOURCE_CONTINUE;
}

static void *view_create(void *userdata, struct wpe_view_backend *backend)
{
    (void)userdata;
    struct al_view_backend *v = (struct al_view_backend *)calloc(1, sizeof(*v));
    if (!v)
        return NULL;

    v->backend = backend;
    v->listen_fd = -1;
    v->host_fd = -1;
    v->x = 0;
    v->y = 64;
    v->width = 720;
    v->height = 1216;

    const char *env_group = getenv("AL_WPE_GROUP");
    if (!env_group || !env_group[0])
        env_group = getenv("PB_WPE_GROUP");
    if (env_group && env_group[0])
        snprintf(v->group_name, sizeof(v->group_name), "%s", env_group);

    static unsigned s_view_seq = 0;
    unsigned seq = ++s_view_seq;
    const char *dir = al_ipc_tmp_dir();
    snprintf(v->sock_path, sizeof(v->sock_path), "%s/v%ld_%u.s", dir, (long)getpid(), seq);
    snprintf(v->tok_path, sizeof(v->tok_path), "%s/v%ld_%u.k", dir, (long)getpid(), seq);
    unlink(v->sock_path);
    unlink(v->tok_path);

    int ls = socket(AF_UNIX, SOCK_STREAM, 0);
    if (ls >= 0) {
        struct sockaddr_un sa;
        memset(&sa, 0, sizeof(sa));
        sa.sun_family = AF_UNIX;
        snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", v->sock_path);
        if (bind(ls, (struct sockaddr *)&sa, sizeof(sa)) == 0 && listen(ls, 2) == 0) {
            v->listen_fd = set_nonblock(set_cloexec(ls));
            int tw = open(v->tok_path, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
            if (tw >= 0) {
                write_all_nonfatal(tw, v->sock_path, strlen(v->sock_path) + 1);
                close(tw);
            }
            GIOChannel *ch = g_io_channel_unix_new(v->listen_fd);
            v->listen_watch_id = g_io_add_watch(ch, G_IO_IN | G_IO_HUP | G_IO_ERR, view_listen_cb, v);
            g_io_channel_unref(ch);
        } else {
            fprintf(stderr, "[al-wpe] bind/listen(%s) failed: %s\n", v->sock_path, strerror(errno));
            close(ls);
        }
    }
    return v;
}

static void view_destroy(void *data)
{
    struct al_view_backend *v = (struct al_view_backend *)data;
    if (!v)
        return;
    if (v->listen_watch_id)
        g_source_remove(v->listen_watch_id);
    if (v->io_watch_id)
        g_source_remove(v->io_watch_id);
    if (v->listen_fd >= 0)
        close(v->listen_fd);
    if (v->host_fd >= 0)
        close(v->host_fd);
    if (v->sock_path[0])
        unlink(v->sock_path);
    if (v->tok_path[0])
        unlink(v->tok_path);
    free(v);
}

static void view_initialize(void *data)
{
    struct al_view_backend *v = (struct al_view_backend *)data;
    wpe_view_backend_dispatch_set_size(v->backend, v->width, v->height);
    wpe_view_backend_add_activity_state(
        v->backend,
        wpe_view_activity_state_visible |
        wpe_view_activity_state_focused |
        wpe_view_activity_state_in_window);
}

static int view_get_renderer_host_fd(void *data)
{
    struct al_view_backend *v = (struct al_view_backend *)data;
    if (!v->tok_path[0])
        return -1;
    int fd = open(v->tok_path, O_RDONLY | O_CLOEXEC);
    return fd >= 0 ? set_cloexec(fd) : -1;
}

static struct wpe_view_backend_interface s_view_backend_interface = {
    view_create,
    view_destroy,
    view_initialize,
    view_get_renderer_host_fd,
    NULL, NULL, NULL, NULL
};

void al_wpe_view_set_window_group(struct wpe_view_backend *backend,
                                  const char *group_name,
                                  int32_t x, int32_t y,
                                  uint32_t width, uint32_t height)
{
    if (!backend)
        return;
    struct wpe_view_backend_base *base = (struct wpe_view_backend_base *)backend;
    struct al_view_backend *v = (struct al_view_backend *)base->interface_data;
    if (!v)
        return;

    v->x = x;
    v->y = y;
    v->width = width;
    v->height = height;
    if (group_name)
        snprintf(v->group_name, sizeof(v->group_name), "%s", group_name);

    wpe_view_backend_dispatch_set_size(backend, width, height);

    if (v->host_fd >= 0) {
        struct al_ipc_msg msg;
        memset(&msg, 0, sizeof(msg));
        msg.cmd = v->sent_init ? AL_CMD_RESIZE : AL_CMD_INIT;
        msg.x = x;
        msg.y = y;
        msg.width = width;
        msg.height = height;
        msg.rotation = v->rotation;
        snprintf(msg.group_name, sizeof(msg.group_name), "%s", v->group_name);
        write_all_nonfatal(v->host_fd, &msg, sizeof(msg));
        v->sent_init = true;
    }
}

void al_wpe_view_set_geometry(struct wpe_view_backend *backend,
                              int32_t x, int32_t y,
                              uint32_t width, uint32_t height)
{
    if (!backend)
        return;
    struct wpe_view_backend_base *base = (struct wpe_view_backend_base *)backend;
    struct al_view_backend *v = (struct al_view_backend *)base->interface_data;
    if (!v)
        return;

    v->x = x;
    v->y = y;
    v->width = width;
    v->height = height;
    wpe_view_backend_dispatch_set_size(backend, width, height);

    if (v->host_fd >= 0 && v->sent_init) {
        struct al_ipc_msg msg;
        memset(&msg, 0, sizeof(msg));
        msg.cmd = AL_CMD_RESIZE;
        msg.x = x;
        msg.y = y;
        msg.width = width;
        msg.height = height;
        msg.rotation = v->rotation;
        snprintf(msg.group_name, sizeof(msg.group_name), "%s", v->group_name);
        write_all_nonfatal(v->host_fd, &msg, sizeof(msg));
    }
}

void al_wpe_view_set_orientation(struct wpe_view_backend *backend,
                                 int32_t rotation,
                                 int32_t x, int32_t y,
                                 uint32_t width, uint32_t height)
{
    if (!backend)
        return;
    struct wpe_view_backend_base *base = (struct wpe_view_backend_base *)backend;
    struct al_view_backend *v = (struct al_view_backend *)base->interface_data;
    if (!v)
        return;

    v->rotation = rotation;
    v->x = x;
    v->y = y;
    v->width = width;
    v->height = height;

    /* Send AL_CMD_RESIZE before dispatching set_size so WPEWebProcess's
     * egl_target_resize() can drain the new rotation/position/size atomically
     * right between GLContextEGL surface release and recreate. */
    if (v->host_fd >= 0 && v->sent_init) {
        struct al_ipc_msg msg;
        memset(&msg, 0, sizeof(msg));
        msg.cmd = AL_CMD_RESIZE;
        msg.x = x;
        msg.y = y;
        msg.width = width;
        msg.height = height;
        msg.rotation = rotation;
        snprintf(msg.group_name, sizeof(msg.group_name), "%s", v->group_name);
        write_all_nonfatal(v->host_fd, &msg, sizeof(msg));
    }

    wpe_view_backend_dispatch_set_size(backend, width, height);
}

/* ---------- Renderer Backend EGL (WPEWebProcess) ---------- */

struct al_egl_backend {
    screen_context_t screen_ctx;
    int host_fd;
};

static EGLint (*g_egl_get_error)(void) = NULL;

static void *egl_create(int host_fd)
{
    /* Load system libEGL.so.1 and libGLESv2.so.1 into global symbol scope
     * before libepoxy dlopen()s libGLESv2.so.2. QNX libGLESv2.so.1 lacks
     * DT_NEEDED libEGL.so.1 (it references _egl_tls / _gles2_fntbl), and
     * preloading libEGL.so.1 via LD_PRELOAD crashes QNX 8.0 _egl_tls init. */
    void *egl_lib = dlopen("libEGL.so.1", RTLD_NOW | RTLD_GLOBAL);
    if (!egl_lib)
        fprintf(stderr, "[al-wpe] dlopen(libEGL.so.1) failed: %s\n", dlerror());
    else
        g_egl_get_error = (EGLint (*)(void))dlsym(egl_lib, "eglGetError");
    if (!dlopen("libGLESv2.so.1", RTLD_NOW | RTLD_GLOBAL))
        fprintf(stderr, "[al-wpe] dlopen(libGLESv2.so.1) failed: %s\n", dlerror());

    struct al_egl_backend *b = (struct al_egl_backend *)calloc(1, sizeof(*b));
    if (!b)
        return NULL;
    b->host_fd = host_fd;
    if (screen_create_context(&b->screen_ctx, SCREEN_APPLICATION_CONTEXT) != 0) {
        fprintf(stderr, "[al-wpe] screen_create_context failed: %s\n", strerror(errno));
        b->screen_ctx = NULL;
    }
    return b;
}

static void egl_destroy(void *data)
{
    struct al_egl_backend *b = (struct al_egl_backend *)data;
    if (!b)
        return;
    if (b->screen_ctx)
        screen_destroy_context(b->screen_ctx);
    if (b->host_fd >= 0)
        close(b->host_fd);
    free(b);
}

static EGLNativeDisplayType egl_get_native_display(void *data)
{
    (void)data;
    return EGL_DEFAULT_DISPLAY;
}

static uint32_t egl_get_platform(void *data)
{
    (void)data;
    return 0;
}

static struct wpe_renderer_backend_egl_interface s_egl_interface = {
    egl_create,
    egl_destroy,
    egl_get_native_display,
    egl_get_platform,
    NULL, NULL, NULL
};

/* ---------- Renderer Backend EGL Target (WPEWebProcess) ---------- */

struct al_egl_target {
    struct wpe_renderer_backend_egl_target *target;
    struct al_egl_backend *backend;
    pthread_mutex_t lock;
    screen_window_t win;
    int fd;
    guint io_watch_id;
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    int32_t rotation;
    int is_playbook;
    uint32_t native_short;
    uint32_t native_long;
    uint32_t buf_w;
    uint32_t buf_h;
};

static bool drain_ipc_locked(struct al_egl_target *t)
{
    if (t->fd < 0)
        return false;
    bool got = false;
    struct al_ipc_msg msg;
    while (read(t->fd, &msg, sizeof(msg)) == (ssize_t)sizeof(msg)) {
        if (msg.cmd == AL_CMD_RESIZE) {
            t->x = msg.x;
            t->y = msg.y;
            t->width = msg.width > 0 ? msg.width : 1;
            t->height = msg.height > 0 ? msg.height : 1;
            t->rotation = msg.rotation;
            got = true;
        }
    }
    return got;
}

static bool target_needs_buf_resize_locked(const struct al_egl_target *t)
{
    if (t->is_playbook || t->buf_w == 0 || t->buf_h == 0)
        return false;
    return (t->width > t->buf_w || t->height > t->buf_h) ||
           ((t->buf_w > t->buf_h) != (t->width > t->height));
}

static void apply_window_geometry_locked(struct al_egl_target *t, bool recreate_buffers)
{
    if (!t->win || !t->backend || !t->backend->screen_ctx)
        return;

    if (recreate_buffers && !t->is_playbook) {
        /* Called from egl_target_resize() on the Compositor thread while
         * GLContextEGL has released the EGLSurface (patch 0008). Recreate the
         * QNX Screen buffers at the new full orientation size so BB10 Adreno
         * keeps exact screen-sized EGL buffers with zero fillrate penalty.
         * Note: t->win is a SCREEN_CHILD_WINDOW and inherits parent app->win's
         * SCREEN_PROPERTY_ROTATION, so do NOT set ROTATION on t->win (doing so
         * double-rotates the child window sideways!).
         * Derive full_w/full_h and pos_y from native screen dimensions rather
         * than t->y so an out-of-order AL_CMD_RESIZE can never miscompute the
         * buffer size or y offset. */
        bool landscape = (t->width > t->height);
        uint32_t full_w = landscape ? t->native_long : t->native_short;
        uint32_t full_h = landscape ? t->native_short : t->native_long;
        if (full_w < t->width) full_w = t->width;
        if (full_h < t->height) full_h = t->height;
        int32_t pos_y = (full_h > t->height) ? (int32_t)(full_h - t->height) : 0;
        int pos[2] = { t->x, pos_y };
        int size[2] = { (int)t->width, (int)t->height };
        int src_pos[2] = { 0, pos_y };
        int bsize[2] = { (int)full_w, (int)full_h };

        /* On BB10 Adreno (QNX 8.0), GLContextEGL::releaseSurfaceForResize()
         * has just destroyed the old EGLSurface before calling resize(), and
         * recreateSurfaceAfterResize() will create a fresh EGLSurface right
         * after we return. Wait for WFD scanout idle, destroy the old window
         * buffers (so no in-flight scanout buffer from the previous surface
         * state can cause Adreno200-EGLSUB screenGetBackBuffer EGL_BAD_ALLOC),
         * then recreate 3 clean buffers at the new orientation size and flush
         * synchronously before eglCreateWindowSurface(). */
        screen_flush_context(t->backend->screen_ctx, SCREEN_WAIT_IDLE);
        screen_destroy_window_buffers(t->win);
        screen_set_window_property_iv(t->win, SCREEN_PROPERTY_POSITION, pos);
        screen_set_window_property_iv(t->win, SCREEN_PROPERTY_SIZE, size);
        screen_set_window_property_iv(t->win, SCREEN_PROPERTY_SOURCE_POSITION, src_pos);
        screen_set_window_property_iv(t->win, SCREEN_PROPERTY_SOURCE_SIZE, size);
        int brc = screen_set_window_property_iv(t->win, SCREEN_PROPERTY_BUFFER_SIZE, bsize);
        if (brc != 0)
            fprintf(stderr, "[al-wpe] SCREEN_PROPERTY_BUFFER_SIZE(%ux%u) failed: %s\n",
                    full_w, full_h, strerror(errno));
        if (screen_create_window_buffers(t->win, 3) != 0 &&
            screen_create_window_buffers(t->win, 2) != 0)
            fprintf(stderr, "[al-wpe] screen_create_window_buffers(%ux%u) failed: %s\n",
                    full_w, full_h, strerror(errno));
        t->buf_w = full_w;
        t->buf_h = full_h;
        t->y = pos_y;
        screen_flush_context(t->backend->screen_ctx, SCREEN_WAIT_IDLE);
        return;
    }

    /* Within the same orientation (e.g. fullscreen enter/exit), never resize
     * BUFFER_SIZE: crop via SOURCE_POSITION/SOURCE_SIZE to match glViewport. */
    uint32_t sw = t->width > t->buf_w ? t->buf_w : t->width;
    uint32_t sh = t->height > t->buf_h ? t->buf_h : t->height;
    int32_t pos_y = (t->buf_h > sh) ? (int32_t)(t->buf_h - sh) : 0;
    int pos[2] = { t->x, pos_y };
    int size[2] = { (int)sw, (int)sh };
    int src_pos[2] = { 0, pos_y };
    int src_size[2] = { (int)sw, (int)sh };
    t->y = pos_y;
    screen_set_window_property_iv(t->win, SCREEN_PROPERTY_POSITION, pos);
    screen_set_window_property_iv(t->win, SCREEN_PROPERTY_SIZE, size);
    screen_set_window_property_iv(t->win, SCREEN_PROPERTY_SOURCE_POSITION, src_pos);
    screen_set_window_property_iv(t->win, SCREEN_PROPERTY_SOURCE_SIZE, src_size);
    screen_flush_context(t->backend->screen_ctx, 0);
}

static gboolean target_io_cb(GIOChannel *src, GIOCondition cond, gpointer user_data)
{
    (void)src;
    struct al_egl_target *t = (struct al_egl_target *)user_data;
    if (cond & (G_IO_HUP | G_IO_ERR | G_IO_NVAL))
        return G_SOURCE_REMOVE;

    /* Drain IPC only; never call libscreen from the main thread because
     * t->backend->screen_ctx and t->win are owned by the Compositor thread
     * (egl_target_resize + Adreno EGL). Every geometry/fullscreen/rotation
     * change triggers wpe_view_backend_dispatch_set_size -> egl_target_resize. */
    pthread_mutex_lock(&t->lock);
    drain_ipc_locked(t);
    pthread_mutex_unlock(&t->lock);
    return G_SOURCE_CONTINUE;
}

static void *egl_target_create(struct wpe_renderer_backend_egl_target *target, int host_fd)
{
    struct al_egl_target *t = (struct al_egl_target *)calloc(1, sizeof(*t));
    if (!t)
        return NULL;
    pthread_mutex_init(&t->lock, NULL);
    t->target = target;
    t->fd = host_fd;
    t->x = 0;
    t->y = 64;
    t->width = 720;
    t->height = 1216;
    return t;
}

static void egl_target_deinitialize(void *data)
{
    struct al_egl_target *t = (struct al_egl_target *)data;
    if (!t)
        return;
    if (t->io_watch_id) {
        g_source_remove(t->io_watch_id);
        t->io_watch_id = 0;
    }
}

static void egl_target_destroy(void *data)
{
    struct al_egl_target *t = (struct al_egl_target *)data;
    if (!t)
        return;
    egl_target_deinitialize(t);
    if (t->win) {
        screen_destroy_window(t->win);
        t->win = NULL;
        if (t->backend && t->backend->screen_ctx)
            screen_flush_context(t->backend->screen_ctx, 0);
    }
    if (t->fd >= 0)
        close(t->fd);
    pthread_mutex_destroy(&t->lock);
    free(t);
}

static void egl_target_initialize(void *data, void *backend_data, uint32_t width, uint32_t height)
{
    struct al_egl_target *t = (struct al_egl_target *)data;
    struct al_egl_backend *b = (struct al_egl_backend *)backend_data;
    t->backend = b;
    t->width = width > 0 ? width : 720;
    t->height = height > 0 ? height : 1216;

    char group_name[64] = {0};
    const char *env_group = getenv("AL_WPE_GROUP");
    if (!env_group || !env_group[0])
        env_group = getenv("PB_WPE_GROUP");
    if (env_group && env_group[0])
        snprintf(group_name, sizeof(group_name), "%s", env_group);

    if (t->fd >= 0) {
        struct stat st;
        if (fstat(t->fd, &st) == 0 && S_ISREG(st.st_mode)) {
            char sock_path[104] = {0};
            ssize_t rn = pread(t->fd, sock_path, sizeof(sock_path) - 1, 0);
            close(t->fd);
            t->fd = -1;
            if (rn > 0 && sock_path[0]) {
                int s = socket(AF_UNIX, SOCK_STREAM, 0);
                if (s >= 0) {
                    struct sockaddr_un sa;
                    memset(&sa, 0, sizeof(sa));
                    sa.sun_family = AF_UNIX;
                    snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", sock_path);
                    int rc;
                    do {
                        rc = connect(s, (struct sockaddr *)&sa, sizeof(sa));
                    } while (rc == -1 && errno == EINTR);
                    if (rc == 0) {
                        t->fd = set_cloexec(s);
                    } else {
                        fprintf(stderr, "[al-wpe] connect(%s) failed: %s\n", sock_path, strerror(errno));
                        close(s);
                    }
                }
            }
        }
    }

    if (t->fd >= 0) {
        struct al_ipc_msg msg;
        if (read_msg_with_timeout(t->fd, &msg, 1000) && msg.cmd == AL_CMD_INIT) {
            t->x = msg.x;
            t->y = msg.y;
            if (msg.width > 0) t->width = msg.width;
            if (msg.height > 0) t->height = msg.height;
            t->rotation = msg.rotation;
            if (msg.group_name[0])
                snprintf(group_name, sizeof(group_name), "%s", msg.group_name);
        }
        set_nonblock(t->fd);
        GIOChannel *ch = g_io_channel_unix_new(t->fd);
        t->io_watch_id = g_io_add_watch(ch, G_IO_IN | G_IO_HUP | G_IO_ERR, target_io_cb, t);
        g_io_channel_unref(ch);
    }

    if (!b || !b->screen_ctx)
        return;

    int rc = group_name[0]
        ? screen_create_window_type(&t->win, b->screen_ctx, SCREEN_CHILD_WINDOW)
        : screen_create_window(&t->win, b->screen_ctx);
    if (rc != 0) {
        fprintf(stderr, "[al-wpe] screen_create_window failed: %s\n", strerror(errno));
        t->win = NULL;
        return;
    }

    if (group_name[0]) {
        if (screen_join_window_group(t->win, group_name) != 0)
            fprintf(stderr, "[al-wpe] screen_join_window_group(%s) failed: %s\n",
                    group_name, strerror(errno));
    }

    /* Allocate EGL buffers at exact full screen size (width x (height + y)) so
     * entering/exiting fullscreen never resizes BUFFER_SIZE, without wasting
     * fillrate on an oversized square buffer. */
    t->is_playbook = (access("/usr/lib/graphics/omap4430", F_OK) == 0);
    t->buf_w = t->width;
    t->buf_h = t->height + (t->y > 0 ? (uint32_t)t->y : 0u);
    t->native_short = t->buf_w < t->buf_h ? t->buf_w : t->buf_h;
    t->native_long = t->buf_w > t->buf_h ? t->buf_w : t->buf_h;

    int usage = SCREEN_USAGE_OPENGL_ES2 | (t->is_playbook ? 0 : SCREEN_USAGE_ROTATION);
    /* PlayBook's OMAP4430 io-winmgr alpha-blends RGBA8888 windows on the GPU
     * (~62 ms/frame); RGBX8888 marks the opaque WebKit viewport for direct
     * scanout (~16 ms/frame) while triple buffering avoids double-buffer
     * stalls between SGX540 and io-winmgr. Keep RGBA8888 on BB10 where we
     * have not verified RGBX8888 against Adreno's EGL config matching. */
    int format = t->is_playbook ? SCREEN_FORMAT_RGBX8888 : SCREEN_FORMAT_RGBA8888;
    int interval = 1;
    int zorder = 5;
    int sens = SCREEN_SENSITIVITY_NEVER;
    int pos[2] = { t->x, t->y };
    int size[2] = { (int)t->width, (int)t->height };
    int src_pos[2] = { 0, (int)(t->buf_h > t->height ? (t->buf_h - t->height) : 0) };
    int bsize[2] = { (int)t->buf_w, (int)t->buf_h };

    screen_set_window_property_iv(t->win, SCREEN_PROPERTY_USAGE, &usage);
    screen_set_window_property_iv(t->win, SCREEN_PROPERTY_FORMAT, &format);
    screen_set_window_property_iv(t->win, SCREEN_PROPERTY_SWAP_INTERVAL, &interval);
    screen_set_window_property_iv(t->win, SCREEN_PROPERTY_ZORDER, &zorder);
    screen_set_window_property_iv(t->win, SCREEN_PROPERTY_SENSITIVITY, &sens);
    screen_set_window_property_iv(t->win, SCREEN_PROPERTY_POSITION, pos);
    screen_set_window_property_iv(t->win, SCREEN_PROPERTY_SIZE, size);
    screen_set_window_property_iv(t->win, SCREEN_PROPERTY_SOURCE_POSITION, src_pos);
    screen_set_window_property_iv(t->win, SCREEN_PROPERTY_SOURCE_SIZE, size);
    screen_set_window_property_iv(t->win, SCREEN_PROPERTY_BUFFER_SIZE, bsize);

    if (screen_create_window_buffers(t->win, 3) != 0 &&
        screen_create_window_buffers(t->win, 2) != 0)
        fprintf(stderr, "[al-wpe] screen_create_window_buffers failed: %s\n", strerror(errno));
    screen_flush_context(b->screen_ctx, 0);
}

static EGLNativeWindowType egl_target_get_native_window(void *data)
{
    struct al_egl_target *t = (struct al_egl_target *)data;
    return (EGLNativeWindowType)t->win;
}

static void egl_target_resize(void *data, uint32_t width, uint32_t height)
{
    struct al_egl_target *t = (struct al_egl_target *)data;
    uint32_t nw = width > 0 ? width : 1;
    uint32_t nh = height > 0 ? height : 1;
    pthread_mutex_lock(&t->lock);
    drain_ipc_locked(t);
    t->width = nw;
    t->height = nh;
    bool need_buf = target_needs_buf_resize_locked(t);
    apply_window_geometry_locked(t, need_buf);
    pthread_mutex_unlock(&t->lock);
}

static struct timespec g_will_ts = {0, 0};
static struct timespec g_done_ts = {0, 0};
static double g_render_sum = 0.0;
static double g_gap_sum = 0.0;

static void egl_target_frame_will_render(void *data)
{
    (void)data;
    clock_gettime(CLOCK_MONOTONIC, &g_will_ts);
    if (g_done_ts.tv_sec != 0) {
        g_gap_sum += (g_will_ts.tv_sec - g_done_ts.tv_sec) * 1000.0 +
                     (g_will_ts.tv_nsec - g_done_ts.tv_nsec) / 1e6;
    }
}

static void egl_target_frame_rendered(void *data)
{
    struct al_egl_target *t = (struct al_egl_target *)data;
    static int fps_init = 0;
    static int fps_log = 0;
    static int fps_cnt = 0;
    static int egl_err_cnt = 0;
    static struct timespec fps_t0 = {0, 0};
    if (g_egl_get_error) {
        EGLint err = g_egl_get_error();
        if (err != EGL_SUCCESS && egl_err_cnt < 10) {
            egl_err_cnt++;
            fprintf(stderr, "[al-wpe] eglSwapBuffers error=0x%x (count=%d)\n",
                    (unsigned)err, egl_err_cnt);
            fflush(stderr);
        }
    }
    if (!fps_init) {
        const char *env = getenv("AL_WPE_FPS_LOG");
        fps_log = (env && env[0] == '1');
        fps_init = 1;
        if (fps_log)
            clock_gettime(CLOCK_MONOTONIC, &fps_t0);
    }
    if (fps_log) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (g_will_ts.tv_sec != 0) {
            g_render_sum += (now.tv_sec - g_will_ts.tv_sec) * 1000.0 +
                            (now.tv_nsec - g_will_ts.tv_nsec) / 1e6;
        }
        g_done_ts = now;
        fps_cnt++;
        double dt = (now.tv_sec - fps_t0.tv_sec) + (now.tv_nsec - fps_t0.tv_nsec) / 1e9;
        if (dt >= 2.0) {
            fprintf(stderr, "[al-wpe] swap_fps=%.1f (%d frames in %.2fs, avg_render=%.1fms, avg_gap=%.1fms)\n",
                    fps_cnt / dt, fps_cnt, dt, g_render_sum / fps_cnt, g_gap_sum / fps_cnt);
            fflush(stderr);
            fps_cnt = 0;
            g_render_sum = 0.0;
            g_gap_sum = 0.0;
            fps_t0 = now;
        }
    }
    if (t->fd >= 0) {
        uint8_t b = AL_CMD_FRAME;
        write_all_nonfatal(t->fd, &b, 1);
    }
    /* eglSwapBuffers() already synced to vsync on this Compositor thread;
     * dispatch frame_complete directly here so it never races with the main
     * thread or stalls on busy page JS/layout. */
    wpe_renderer_backend_egl_target_dispatch_frame_complete(t->target);
}

static struct wpe_renderer_backend_egl_target_interface s_egl_target_interface = {
    egl_target_create,
    egl_target_destroy,
    egl_target_initialize,
    egl_target_get_native_window,
    egl_target_resize,
    egl_target_frame_will_render,
    egl_target_frame_rendered,
    egl_target_deinitialize,
    NULL, NULL, NULL
};

/* ---------- Renderer Backend EGL Offscreen Target (WPEWebProcess) ---------- */

struct al_egl_offscreen {
    struct al_egl_backend *backend;
    screen_window_t win;
};

static void *egl_offscreen_create(void)
{
    return calloc(1, sizeof(struct al_egl_offscreen));
}

static void egl_offscreen_destroy(void *data)
{
    struct al_egl_offscreen *o = (struct al_egl_offscreen *)data;
    if (!o)
        return;
    if (o->win) {
        screen_destroy_window(o->win);
        if (o->backend && o->backend->screen_ctx)
            screen_flush_context(o->backend->screen_ctx, 0);
    }
    free(o);
}

static void egl_offscreen_initialize(void *data, void *backend_data)
{
    struct al_egl_offscreen *o = (struct al_egl_offscreen *)data;
    struct al_egl_backend *b = (struct al_egl_backend *)backend_data;
    o->backend = b;
    if (!b || !b->screen_ctx)
        return;

    /* Create as an invisible SCREEN_CHILD_WINDOW joined to AL_WPE_GROUP so
     * PlayBook sys.navigator never mistakes the offscreen EGL dummy for a
     * second top-level app window (which desyncs navigator on exit/crash). */
    const char *env_group = getenv("AL_WPE_GROUP");
    if (!env_group || !env_group[0])
        env_group = getenv("PB_WPE_GROUP");
    int rc = (env_group && env_group[0])
        ? screen_create_window_type(&o->win, b->screen_ctx, SCREEN_CHILD_WINDOW)
        : screen_create_window(&o->win, b->screen_ctx);
    if (rc != 0) {
        o->win = NULL;
        return;
    }
    if (env_group && env_group[0])
        screen_join_window_group(o->win, env_group);

    int usage = SCREEN_USAGE_OPENGL_ES2;
    int format = SCREEN_FORMAT_RGBA8888;
    int visible = 0;
    int sens = SCREEN_SENSITIVITY_NEVER;
    int zorder = -10;
    int size[2] = { 1, 1 };
    screen_set_window_property_iv(o->win, SCREEN_PROPERTY_USAGE, &usage);
    screen_set_window_property_iv(o->win, SCREEN_PROPERTY_FORMAT, &format);
    screen_set_window_property_iv(o->win, SCREEN_PROPERTY_VISIBLE, &visible);
    screen_set_window_property_iv(o->win, SCREEN_PROPERTY_SENSITIVITY, &sens);
    screen_set_window_property_iv(o->win, SCREEN_PROPERTY_ZORDER, &zorder);
    screen_set_window_property_iv(o->win, SCREEN_PROPERTY_SIZE, size);
    screen_set_window_property_iv(o->win, SCREEN_PROPERTY_BUFFER_SIZE, size);
    screen_create_window_buffers(o->win, 1);
    screen_flush_context(b->screen_ctx, 0);
}

static EGLNativeWindowType egl_offscreen_get_native_window(void *data)
{
    struct al_egl_offscreen *o = (struct al_egl_offscreen *)data;
    return (EGLNativeWindowType)o->win;
}

static struct wpe_renderer_backend_egl_offscreen_target_interface s_egl_offscreen_interface = {
    egl_offscreen_create,
    egl_offscreen_destroy,
    egl_offscreen_initialize,
    egl_offscreen_get_native_window,
    NULL, NULL, NULL, NULL
};

/* ---------- WPE Loader Entry Point ---------- */

static void *al_load_object(const char *name)
{
    if (!name)
        return NULL;
    if (strcmp(name, "_wpe_renderer_host_interface") == 0)
        return &s_renderer_host_interface;
    if (strcmp(name, "_wpe_view_backend_interface") == 0)
        return &s_view_backend_interface;
    if (strcmp(name, "_wpe_renderer_backend_egl_interface") == 0)
        return &s_egl_interface;
    if (strcmp(name, "_wpe_renderer_backend_egl_target_interface") == 0)
        return &s_egl_target_interface;
    if (strcmp(name, "_wpe_renderer_backend_egl_offscreen_target_interface") == 0)
        return &s_egl_offscreen_interface;
    return NULL;
}

__attribute__((visibility("default")))
struct wpe_loader_interface _wpe_loader_interface = {
    al_load_object,
    NULL, NULL, NULL, NULL
};
