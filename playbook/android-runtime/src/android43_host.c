#include <bps/bps.h>
#include <bps/navigator.h>
#include <bps/screen.h>
#include <bps/virtualkeyboard.h>
#include <ctype.h>
#include <errno.h>
#include <screen/screen.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * PlayBook QNX Screen host window + top-bezel App Switcher for BB10 Android 4.3.
 *
 * - Hosts BB10's SurfaceFlinger child window (android.framebuffer) fullscreen
 *   at 1024x600 inside window group "android43-host-group".
 * - Swiping down from the top bezel (NAVIGATOR_SWIPE_DOWN) toggles an on-device
 *   touch App Switcher & control bar (no SSH needed to switch apps, send Back/
 *   Home/Wake, or adjust PlayBook speaker volume).
 * - Selected app/key actions are written to /tmp/android43_cmd and executed by
 *   the android43_ctl loop launched by start-android43.sh.
 */
static const char *GROUP_NAME = "android43-host-group";
static const char *GROUP_FILE = "/tmp/android43_group";
static const char *CMD_FILE   = "/tmp/android43_cmd";
static const char *APPS_FILE  = "/tmp/android43_apps.txt";
static const char *STAGE_FILE = "/tmp/android43_stage";
static const char *READY_FILE = "/tmp/android43_ready";

#define WIN_W 1024
#define WIN_H 600
#define MAX_APPS 8

typedef struct {
    char label[24];
    char component[96];
} AppTile;

static AppTile g_apps[MAX_APPS];
static int g_app_count = 0;

/* Compact 5x7 uppercase + digit + symbol bitmap font (column-major, 5 bytes/glyph) */
static const uint8_t *glyph5x7(char c) {
    static const uint8_t G_SPACE[5] = {0x00,0x00,0x00,0x00,0x00};
    static const uint8_t G_DASH[5]  = {0x08,0x08,0x08,0x08,0x08};
    static const uint8_t G_PLUS[5]  = {0x08,0x08,0x3E,0x08,0x08};
    static const uint8_t G_DOT[5]   = {0x00,0x60,0x60,0x00,0x00};
    static const uint8_t G_COLON[5] = {0x00,0x36,0x36,0x00,0x00};
    static const uint8_t G_PCT[5]   = {0x62,0x64,0x08,0x13,0x23};
    static const uint8_t G_SLASH[5] = {0x20,0x10,0x08,0x04,0x02};
    static const uint8_t G_DIG[10][5] = {
        {0x3E,0x51,0x49,0x45,0x3E},{0x00,0x42,0x7F,0x40,0x00},
        {0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4B,0x31},
        {0x18,0x14,0x12,0x7F,0x10},{0x27,0x45,0x45,0x45,0x39},
        {0x3C,0x4A,0x49,0x49,0x30},{0x01,0x71,0x09,0x05,0x03},
        {0x36,0x49,0x49,0x49,0x36},{0x06,0x49,0x49,0x29,0x1E},
    };
    static const uint8_t G_AZ[26][5] = {
        {0x7E,0x11,0x11,0x11,0x7E},{0x7F,0x49,0x49,0x49,0x36},
        {0x3E,0x41,0x41,0x41,0x22},{0x7F,0x41,0x41,0x22,0x1C},
        {0x7F,0x49,0x49,0x49,0x41},{0x7F,0x09,0x09,0x09,0x01},
        {0x3E,0x41,0x49,0x49,0x7A},{0x7F,0x08,0x08,0x08,0x7F},
        {0x00,0x41,0x7F,0x41,0x00},{0x20,0x40,0x41,0x3F,0x01},
        {0x7F,0x08,0x14,0x22,0x41},{0x7F,0x40,0x40,0x40,0x40},
        {0x7F,0x02,0x0C,0x02,0x7F},{0x7F,0x04,0x08,0x10,0x7F},
        {0x3E,0x41,0x41,0x41,0x3E},{0x7F,0x09,0x09,0x09,0x06},
        {0x3E,0x41,0x51,0x21,0x5E},{0x7F,0x09,0x19,0x29,0x46},
        {0x46,0x49,0x49,0x49,0x31},{0x01,0x01,0x7F,0x01,0x01},
        {0x3F,0x40,0x40,0x40,0x3F},{0x1F,0x20,0x40,0x20,0x1F},
        {0x3F,0x40,0x38,0x40,0x3F},{0x63,0x14,0x08,0x14,0x63},
        {0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43},
    };
    c = (char)toupper((unsigned char)c);
    if (c >= 'A' && c <= 'Z') return G_AZ[c - 'A'];
    if (c >= '0' && c <= '9') return G_DIG[c - '0'];
    if (c == '-') return G_DASH;
    if (c == '+') return G_PLUS;
    if (c == '.') return G_DOT;
    if (c == ':') return G_COLON;
    if (c == '%') return G_PCT;
    if (c == '/') return G_SLASH;
    return G_SPACE;
}

static void fill_rect(uint8_t *ptr, int stride, int x0, int y0, int w, int h,
                      uint8_t r, uint8_t g, uint8_t b) {
    if (x0 < 0) { w += x0; x0 = 0; }
    if (y0 < 0) { h += y0; y0 = 0; }
    if (x0 + w > WIN_W) w = WIN_W - x0;
    if (y0 + h > WIN_H) h = WIN_H - y0;
    for (int y = y0; y < y0 + h; y++) {
        uint8_t *row = ptr + y * stride + x0 * 4;
        for (int x = 0; x < w; x++) {
            row[x * 4 + 0] = b;
            row[x * 4 + 1] = g;
            row[x * 4 + 2] = r;
            row[x * 4 + 3] = 0xff;
        }
    }
}

static void draw_border(uint8_t *ptr, int stride, int x, int y, int w, int h,
                        int t, uint8_t r, uint8_t g, uint8_t b) {
    fill_rect(ptr, stride, x, y, w, t, r, g, b);
    fill_rect(ptr, stride, x, y + h - t, w, t, r, g, b);
    fill_rect(ptr, stride, x, y, t, h, r, g, b);
    fill_rect(ptr, stride, x + w - t, y, t, h, r, g, b);
}

static void draw_text(uint8_t *ptr, int stride, int x, int y, int scale,
                      const char *text, uint8_t r, uint8_t g, uint8_t b) {
    for (size_t i = 0; text[i]; i++) {
        const uint8_t *gl = glyph5x7(text[i]);
        for (int col = 0; col < 5; col++) {
            uint8_t bits = gl[col];
            for (int row = 0; row < 7; row++) {
                if (bits & (1u << row)) {
                    fill_rect(ptr, stride,
                              x + (int)i * 6 * scale + col * scale,
                              y + row * scale,
                              scale, scale, r, g, b);
                }
            }
        }
    }
}

static void draw_text_centered(uint8_t *ptr, int stride, int bx, int by, int bw, int bh,
                               int scale, const char *text, uint8_t r, uint8_t g, uint8_t b) {
    int len = (int)strlen(text);
    int tw = len > 0 ? (len * 6 - 1) * scale : 0;
    int th = 7 * scale;
    draw_text(ptr, stride, bx + (bw - tw) / 2, by + (bh - th) / 2, scale, text, r, g, b);
}

static double read_speaker_volume(void) {
    FILE *f = fopen("/pps/services/audio/status", "r");
    if (!f) return 50.0;
    char line[256];
    double vol = 50.0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "output.speaker.volume:n:", 24) == 0) {
            vol = atof(line + 24);
            break;
        }
    }
    fclose(f);
    return vol;
}

static void set_speaker_volume(double vol) {
    if (vol < 0.0) vol = 0.0;
    if (vol > 100.0) vol = 100.0;
    FILE *f = fopen("/pps/services/audio/control", "w");
    if (!f) return;
    fprintf(f, "msg::set_output_level\nid::1\ndat:json:{\"name\":\"speaker\",\"level\":%.2f}\n", vol);
    fclose(f);
}

static void load_app_tiles(void) {
    static const AppTile defaults[] = {
        {"SETTINGS",    "com.android.settings/.Settings"},
        {"CALCULATOR",  "com.android.calculator2/.Calculator"},
        {"CHROMA DOZE", "net.pmarks.chromadoze/.ChromaDoze"},
        {"VLC",         "org.videolan.vlc/.StartActivity"},
        {"BROWSER",     "com.android.browser/.BrowserActivity"},
        {"GALLERY",     "com.android.gallery3d/.app.Gallery"},
        {"DEV TOOLS",   "com.android.development/.Development"},
        {"SOUND REC",   "com.android.soundrecorder/.SoundRecorder"},
    };
    g_app_count = 0;
    FILE *f = fopen(APPS_FILE, "r");
    if (f) {
        char line[160];
        while (g_app_count < MAX_APPS && fgets(line, sizeof(line), f)) {
            size_t len = strlen(line);
            while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
            char *bar = strchr(line, '|');
            if (!bar || bar == line || !bar[1]) continue;
            *bar = '\0';
            snprintf(g_apps[g_app_count].label, sizeof(g_apps[g_app_count].label), "%.23s", line);
            snprintf(g_apps[g_app_count].component, sizeof(g_apps[g_app_count].component), "%.95s", bar + 1);
            g_app_count++;
        }
        fclose(f);
    }
    if (g_app_count == 0) {
        int n = (int)(sizeof(defaults) / sizeof(defaults[0]));
        for (int i = 0; i < n && i < MAX_APPS; i++) g_apps[i] = defaults[i];
        g_app_count = n;
    }
}

static void send_cmd(const char *cmd) {
    FILE *f = fopen(CMD_FILE, "w");
    if (!f) return;
    fprintf(f, "%s\n", cmd);
    fclose(f);
    chmod(CMD_FILE, 0666);
}

static void read_boot_stage(int *out_pct, char *out_msg, size_t msg_sz) {
    *out_pct = 10;
    snprintf(out_msg, msg_sz, "STARTING ANDROID 4.3...");
    FILE *f = fopen(STAGE_FILE, "r");
    if (!f) return;
    char line[128] = {0};
    if (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        char *bar = strchr(line, '|');
        if (bar && bar[1]) {
            *bar = '\0';
            int p = atoi(line);
            if (p < 0) p = 0;
            if (p > 100) p = 100;
            *out_pct = p;
            snprintf(out_msg, msg_sz, "%s", bar + 1);
        }
    }
    fclose(f);
}

static void render_host_frame(screen_context_t ctx, screen_window_t win,
                              int menu_open, int booting, int pct, int anim_tick,
                              const char *stage_msg) {
    screen_buffer_t buf = NULL;
    screen_get_window_property_pv(win, SCREEN_PROPERTY_RENDER_BUFFERS, (void **)&buf);
    if (!buf) return;
    uint8_t *ptr = NULL;
    int stride = 0;
    screen_get_buffer_property_pv(buf, SCREEN_PROPERTY_POINTER, (void **)&ptr);
    screen_get_buffer_property_iv(buf, SCREEN_PROPERTY_STRIDE, &stride);
    if (!ptr || stride <= 0) return;

    /* Deep navy backdrop */
    fill_rect(ptr, stride, 0, 0, WIN_W, WIN_H, 0x0E, 0x16, 0x24);

    if (!menu_open) {
        draw_text_centered(ptr, stride, 0, 196, WIN_W, 40, 3, "ANDROID 4.3", 0xE6, 0xEE, 0xF8);
        if (booting) {
            const char *msg = (stage_msg && *stage_msg) ? stage_msg : "STARTING ANDROID 4.3...";
            draw_text_centered(ptr, stride, 0, 254, WIN_W, 30, 2, msg, 0xF0, 0x8A, 0x24);

            /* Progress bar track: x=212..812 (w=600), y=306..334 (h=28) */
            int bx = 212, by = 306, bw = 600, bh = 28;
            fill_rect(ptr, stride, bx, by, bw, bh, 0x16, 0x26, 0x3E);
            draw_border(ptr, stride, bx, by, bw, bh, 2, 0x5B, 0x9B, 0xD5);

            int inner_w = bw - 8;
            int fill_w = (inner_w * pct) / 100;
            if (fill_w < 12) fill_w = 12;
            if (fill_w > inner_w) fill_w = inner_w;
            fill_rect(ptr, stride, bx + 4, by + 4, fill_w, bh - 8, 0x2D, 0x7D, 0xC4);

            /* Animated orange shimmer moving smoothly across the filled bar */
            int pulse_w = 48;
            if (pulse_w > fill_w) pulse_w = fill_w;
            int span = fill_w - pulse_w;
            int pulse_x = (span > 0) ? ((anim_tick * 12) % (span + 1)) : 0;
            fill_rect(ptr, stride, bx + 4 + pulse_x, by + 4, pulse_w, bh - 8, 0xF0, 0x8A, 0x24);

            char pbuf[16];
            snprintf(pbuf, sizeof(pbuf), "%d%%", pct);
            draw_text_centered(ptr, stride, 0, 348, WIN_W, 24, 2, pbuf, 0x8A, 0xA4, 0xC4);
        } else {
            draw_text_centered(ptr, stride, 0, 258, WIN_W, 30, 2, "RUNTIME READY", 0xF0, 0x8A, 0x24);
            draw_text_centered(ptr, stride, 0, 304, WIN_W, 30, 2, "SWIPE DOWN FROM TOP BEZEL FOR APPS", 0x8A, 0xA4, 0xC4);
        }
    } else {
        /* Top header bar */
        fill_rect(ptr, stride, 0, 0, WIN_W, 74, 0x14, 0x28, 0x44);
        fill_rect(ptr, stride, 0, 72, WIN_W, 2, 0xF0, 0x8A, 0x24);
        draw_text(ptr, stride, 28, 26, 3, "ANDROID 4.3 APPS", 0xFF, 0xFF, 0xFF);

        char vbuf[32];
        snprintf(vbuf, sizeof(vbuf), "VOL: %d%%", (int)(read_speaker_volume() + 0.5));
        draw_text(ptr, stride, 610, 28, 3, vbuf, 0xF0, 0x8A, 0x24);

        /* Close button (top-right: x=856..996, y=14..60) */
        fill_rect(ptr, stride, 856, 14, 140, 46, 0xF0, 0x8A, 0x24);
        draw_text_centered(ptr, stride, 856, 14, 140, 46, 2, "CLOSE", 0x0E, 0x16, 0x24);

        /* 4x2 grid of app tiles: x = 28 + col*246, y = 102 + row*182, w=226, h=156 */
        for (int i = 0; i < g_app_count; i++) {
            int col = i % 4;
            int row = i / 4;
            int tx = 28 + col * 246;
            int ty = 102 + row * 182;
            fill_rect(ptr, stride, tx, ty, 226, 156, 0x1B, 0x4F, 0x8A);
            draw_border(ptr, stride, tx, ty, 226, 156, 2, 0x5B, 0x9B, 0xD5);
            draw_text_centered(ptr, stride, tx, ty, 226, 156, 2, g_apps[i].label, 0xFF, 0xFF, 0xFF);
        }

        /* Bottom control strip: y = 492..576, 5 buttons */
        const char *ctl_labels[5] = {"BACK", "HOME", "KEYBOARD", "VOL -", "VOL +"};
        for (int i = 0; i < 5; i++) {
            int bx = 28 + i * 198;
            int by = 492;
            int bw = 178;
            int bh = 80;
            int accent = (i >= 3);
            fill_rect(ptr, stride, bx, by, bw, bh,
                      accent ? 0xC8 : 0x22, accent ? 0x6E : 0x35, accent ? 0x1A : 0x4E);
            draw_border(ptr, stride, bx, by, bw, bh, 2,
                        accent ? 0xF5 : 0x5B, accent ? 0xA6 : 0x9B, accent ? 0x42 : 0xD5);
            draw_text_centered(ptr, stride, bx, by, bw, bh, 2, ctl_labels[i], 0xFF, 0xFF, 0xFF);
        }
    }

    int dirty[4] = {0, 0, WIN_W, WIN_H};
    screen_post_window(win, buf, 1, dirty, 0);
    screen_flush_context(ctx, 0);
}

static void set_child_visible(screen_context_t ctx, screen_window_t child, int visible) {
    if (!child) return;
    int pos[2] = {0, 0};
    int size[2] = {WIN_W, WIN_H};
    int z = visible ? 5 : -1;
    int vis = visible ? 1 : 0;
    int sens = visible ? SCREEN_SENSITIVITY_ALWAYS : SCREEN_SENSITIVITY_NEVER;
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
    virtualkeyboard_request_events(0);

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
    int size[2] = {WIN_W, WIN_H};
    int sens = SCREEN_SENSITIVITY_ALWAYS;
    screen_set_window_property_iv(win, SCREEN_PROPERTY_USAGE, &usage);
    screen_set_window_property_iv(win, SCREEN_PROPERTY_FORMAT, &fmt);
    screen_set_window_property_iv(win, SCREEN_PROPERTY_BUFFER_SIZE, size);
    screen_set_window_property_iv(win, SCREEN_PROPERTY_SIZE, size);
    screen_set_window_property_iv(win, SCREEN_PROPERTY_SENSITIVITY, &sens);

    if (screen_create_window_group(win, GROUP_NAME) != 0) {
        fprintf(stderr, "android43_host: screen_create_window_group failed: %s\n", strerror(errno));
    }

    /* Publish group name directly (QNX app sandbox blocks rename() inside /tmp) */
    FILE *f = fopen(GROUP_FILE, "w");
    if (f) {
        fprintf(f, "%s\n", GROUP_NAME);
        fclose(f);
        chmod(GROUP_FILE, 0666);
    }

    screen_create_window_buffers(win, 1);
    load_app_tiles();
    int booting = (access("/dev/binder", F_OK) != 0);
    int menu_open = 0;
    int kb_visible = 0;
    int anim_tick = 0;
    int disp_pct = 8;
    int target_pct = 10;
    char stage_msg[96] = "STARTING ANDROID 4.3...";
    screen_window_t child_win = NULL;
    if (booting) read_boot_stage(&target_pct, stage_msg, sizeof(stage_msg));
    render_host_frame(ctx, win, menu_open, booting, disp_pct, anim_tick, stage_msg);

    int running = 1;
    while (running) {
        if (booting) {
            read_boot_stage(&target_pct, stage_msg, sizeof(stage_msg));
            if (disp_pct < target_pct) {
                disp_pct += 2;
                if (disp_pct > target_pct) disp_pct = target_pct;
            } else if (disp_pct < 92 && (anim_tick % 6) == 0) {
                /* Gentle creep while Android framework preloads so progress never looks stuck */
                disp_pct++;
            }
            anim_tick++;

            if (access(READY_FILE, F_OK) == 0 || (anim_tick >= 600 && child_win != NULL)) {
                booting = 0;
                disp_pct = 100;
                menu_open = 1;
                load_app_tiles();
                set_child_visible(ctx, child_win, 0);
                render_host_frame(ctx, win, menu_open, 0, 100, 0, "READY");
            } else {
                render_host_frame(ctx, win, 0, 1, disp_pct, anim_tick, stage_msg);
            }
        }

        bps_event_t *ev = NULL;
        if (bps_get_event(&ev, booting ? 100 : -1) != BPS_SUCCESS || !ev) continue;
        int dom = bps_event_get_domain(ev);
        if (dom == navigator_get_domain()) {
            unsigned int code = bps_event_get_code(ev);
            if (code == NAVIGATOR_EXIT) {
                running = 0;
            } else if (code == NAVIGATOR_SWIPE_DOWN && !booting) {
                if (kb_visible) virtualkeyboard_hide();
                menu_open = !menu_open;
                if (menu_open) load_app_tiles();
                set_child_visible(ctx, child_win, !menu_open);
                render_host_frame(ctx, win, menu_open, 0, 100, 0, stage_msg);
            }
        } else if (dom == virtualkeyboard_get_domain()) {
            unsigned int code = bps_event_get_code(ev);
            if (code == VIRTUALKEYBOARD_EVENT_VISIBLE) {
                kb_visible = 1;
            } else if (code == VIRTUALKEYBOARD_EVENT_HIDDEN) {
                kb_visible = 0;
            }
        } else if (dom == screen_get_domain()) {
            screen_event_t sev = screen_event_get_event(ev);
            int type = SCREEN_EVENT_NONE;
            screen_get_event_property_iv(sev, SCREEN_PROPERTY_TYPE, &type);
            if (type == SCREEN_EVENT_CREATE || type == SCREEN_EVENT_POST) {
                screen_window_t child = NULL;
                screen_get_event_property_pv(sev, SCREEN_PROPERTY_WINDOW, (void **)&child);
                if (child && child != win) {
                    child_win = child;
                    set_child_visible(ctx, child_win, (!booting && !menu_open));
                }
            } else if (type == SCREEN_EVENT_CLOSE) {
                screen_window_t child = NULL;
                screen_get_event_property_pv(sev, SCREEN_PROPERTY_WINDOW, (void **)&child);
                if (child && child == child_win) child_win = NULL;
            } else if (type == SCREEN_EVENT_MTOUCH_RELEASE && menu_open) {
                int pos[2] = {0, 0};
                screen_get_event_property_iv(sev, SCREEN_PROPERTY_SOURCE_POSITION, pos);
                int x = pos[0], y = pos[1];

                /* Close button */
                if (x >= 856 && x <= 996 && y >= 14 && y <= 60) {
                    menu_open = 0;
                    set_child_visible(ctx, child_win, 1);
                    render_host_frame(ctx, win, 0, 0, 100, 0, stage_msg);
                    continue;
                }

                /* App grid */
                int handled = 0;
                for (int i = 0; i < g_app_count; i++) {
                    int col = i % 4, row = i / 4;
                    int tx = 28 + col * 246;
                    int ty = 102 + row * 182;
                    if (x >= tx && x <= tx + 226 && y >= ty && y <= ty + 156) {
                        char cmd[128];
                        snprintf(cmd, sizeof(cmd), "launch %s", g_apps[i].component);
                        send_cmd(cmd);
                        menu_open = 0;
                        set_child_visible(ctx, child_win, 1);
                        render_host_frame(ctx, win, 0, 0, 100, 0, stage_msg);
                        handled = 1;
                        break;
                    }
                }
                if (handled) continue;

                /* Bottom control strip */
                if (y >= 492 && y <= 572) {
                    for (int i = 0; i < 5; i++) {
                        int bx = 28 + i * 198;
                        if (x >= bx && x <= bx + 178) {
                            if (i == 0) {
                                send_cmd("key 4"); /* BACK */
                                menu_open = 0;
                                set_child_visible(ctx, child_win, 1);
                                render_host_frame(ctx, win, 0, 0, 100, 0, stage_msg);
                            } else if (i == 1) {
                                send_cmd("key 3"); /* HOME */
                                menu_open = 0;
                                set_child_visible(ctx, child_win, 1);
                                render_host_frame(ctx, win, 0, 0, 100, 0, stage_msg);
                            } else if (i == 2) {
                                menu_open = 0;
                                set_child_visible(ctx, child_win, 1);
                                render_host_frame(ctx, win, 0, 0, 100, 0, stage_msg);
                                if (kb_visible) {
                                    virtualkeyboard_hide();
                                } else {
                                    virtualkeyboard_change_options(VIRTUALKEYBOARD_LAYOUT_DEFAULT,
                                                                   VIRTUALKEYBOARD_ENTER_DEFAULT);
                                    virtualkeyboard_show();
                                }
                            } else if (i == 3) {
                                set_speaker_volume(read_speaker_volume() - 10.0);
                                render_host_frame(ctx, win, 1, 0, 100, 0, stage_msg);
                            } else if (i == 4) {
                                set_speaker_volume(read_speaker_volume() + 10.0);
                                render_host_frame(ctx, win, 1, 0, 100, 0, stage_msg);
                            }
                            break;
                        }
                    }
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
