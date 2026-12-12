#include <bps/bps.h>
#include <bps/navigator.h>
#include <bps/screen.h>
#include <errno.h>
#include <screen/screen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * Minimal PlayBook QNX Screen host window for BB10's Android 4.3 runtime.
 *
 * PlayBook's sys.navigator only displays SCREEN_APPLICATION_WINDOWs launched
 * as PlayBook apps. BB10's libframebuffer_screen.so creates android.framebuffer
 * as a SCREEN_CHILD_WINDOW; libbb10_compat.so.1 reads /tmp/android43_group and
 * joins that child window into our parent group so SurfaceFlinger renders live
 * at 60 fps on the physical 1024x600 LCD and receives touch events directly.
 */
static const char *GROUP_NAME = "android43-host-group";
static const char *GROUP_FILE = "/tmp/android43_group";

static void attach_child_window(screen_context_t ctx, screen_window_t child) {
    int pos[2] = {0, 0};
    int size[2] = {1024, 600};
    int z = 5;
    int vis = 1;
    int sens = SCREEN_SENSITIVITY_ALWAYS;
    screen_set_window_property_iv(child, SCREEN_PROPERTY_POSITION, pos);
    screen_set_window_property_iv(child, SCREEN_PROPERTY_SIZE, size);
    screen_set_window_property_iv(child, SCREEN_PROPERTY_ZORDER, &z);
    screen_set_window_property_iv(child, SCREEN_PROPERTY_VISIBLE, &vis);
    screen_set_window_property_iv(child, SCREEN_PROPERTY_SENSITIVITY, &sens);
    screen_flush_context(ctx, 0);
}

int main(void) {
    bps_initialize();
    navigator_request_events(0);

    screen_context_t ctx = NULL;
    if (screen_create_context(&ctx, SCREEN_APPLICATION_CONTEXT) != 0) {
        fprintf(stderr, "android43_host: screen_create_context failed: %s\n", strerror(errno));
        return 1;
    }
    screen_request_events(ctx);

    screen_window_t win = NULL;
    if (screen_create_window(&win, ctx) != 0) {
        fprintf(stderr, "android43_host: screen_create_window failed: %s\n", strerror(errno));
        return 2;
    }

    int usage = SCREEN_USAGE_NATIVE;
    int fmt = SCREEN_FORMAT_RGBA8888;
    int size[2] = {1024, 600};
    int sens = SCREEN_SENSITIVITY_ALWAYS;
    screen_set_window_property_iv(win, SCREEN_PROPERTY_USAGE, &usage);
    screen_set_window_property_iv(win, SCREEN_PROPERTY_FORMAT, &fmt);
    screen_set_window_property_iv(win, SCREEN_PROPERTY_BUFFER_SIZE, size);
    screen_set_window_property_iv(win, SCREEN_PROPERTY_SIZE, size);
    screen_set_window_property_iv(win, SCREEN_PROPERTY_SENSITIVITY, &sens);

    if (screen_create_window_group(win, GROUP_NAME) != 0) {
        fprintf(stderr, "android43_host: screen_create_window_group failed: %s\n", strerror(errno));
    }

    /* Publish group name for libbb10_compat.so.1's screen_create_window_type hook */
    FILE *f = fopen(GROUP_FILE, "w");
    if (f) {
        fprintf(f, "%s\n", GROUP_NAME);
        fclose(f);
        chmod(GROUP_FILE, 0666);
    }

    /* Post a solid dark backdrop frame so sys.navigator activates the window immediately */
    screen_create_window_buffers(win, 1);
    screen_buffer_t buf = NULL;
    screen_get_window_property_pv(win, SCREEN_PROPERTY_RENDER_BUFFERS, (void **)&buf);
    if (buf) {
        unsigned char *ptr = NULL;
        int stride = 0;
        screen_get_buffer_property_pv(buf, SCREEN_PROPERTY_POINTER, (void **)&ptr);
        screen_get_buffer_property_iv(buf, SCREEN_PROPERTY_STRIDE, &stride);
        if (ptr && stride > 0) {
            for (int y = 0; y < 600; y++) {
                unsigned char *row = ptr + y * stride;
                for (int x = 0; x < 1024; x++) {
                    row[x * 4 + 0] = 0x24; /* B */
                    row[x * 4 + 1] = 0x16; /* G */
                    row[x * 4 + 2] = 0x0e; /* R */
                    row[x * 4 + 3] = 0xff; /* A */
                }
            }
        }
        int dirty[4] = {0, 0, 1024, 600};
        screen_post_window(win, buf, 1, dirty, 0);
    }
    screen_flush_context(ctx, 0);

    int running = 1;
    while (running) {
        bps_event_t *ev = NULL;
        if (bps_get_event(&ev, -1) != BPS_SUCCESS || !ev) continue;
        int dom = bps_event_get_domain(ev);
        if (dom == navigator_get_domain()) {
            unsigned int code = bps_event_get_code(ev);
            if (code == NAVIGATOR_EXIT) {
                running = 0;
            }
        } else if (dom == screen_get_domain()) {
            screen_event_t sev = screen_event_get_event(ev);
            int type = SCREEN_EVENT_NONE;
            screen_get_event_property_iv(sev, SCREEN_PROPERTY_TYPE, &type);
            if (type == SCREEN_EVENT_CREATE) {
                screen_window_t child = NULL;
                screen_get_event_property_pv(sev, SCREEN_PROPERTY_WINDOW, (void **)&child);
                if (child) {
                    attach_child_window(ctx, child);
                }
            } else if (type == SCREEN_EVENT_POST) {
                screen_window_t child = NULL;
                screen_get_event_property_pv(sev, SCREEN_PROPERTY_WINDOW, (void **)&child);
                if (child && child != win) {
                    attach_child_window(ctx, child);
                }
            }
        }
    }

    unlink(GROUP_FILE);
    screen_stop_events(ctx);
    screen_destroy_window(win);
    screen_destroy_context(ctx);
    bps_shutdown();
    return 0;
}
