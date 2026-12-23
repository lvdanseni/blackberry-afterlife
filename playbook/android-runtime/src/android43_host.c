#include <bps/bps.h>
#include <bps/navigator.h>
#include <bps/screen.h>
#include <bps/virtualkeyboard.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <screen/screen.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/*
 * PlayBook QNX Screen host window + top-bezel Controls overlay for BB10 Android 4.3.
 *
 * - Hosts BB10's SurfaceFlinger child window (android.framebuffer) fullscreen
 *   at 1024x600 inside window group "android43-host-group".
 * - Swiping down from the top bezel (NAVIGATOR_SWIPE_DOWN) toggles a clean,
 *   icon-driven Controls overlay (Home, Close App, Back, Keyboard, Portrait/
 *   Landscape toggle, Volume -/+) without needing SSH.
 * - Actions are written to /tmp/android43_cmd and executed by the root
 *   android43_ctl daemon.
 */
static const char *GROUP_NAME  = "android43-host-group";
static const char *GROUP_FILE  = "/tmp/android43_group";
static const char *CMD_FILE    = "/tmp/android43_cmd";
static const char *STAGE_FILE  = "/tmp/android43_stage";
static const char *READY_FILE  = "/tmp/android43_ready";
static const char *VOL_FILE    = "/tmp/android43_vol";
static const char *ORIENT_FILE = "/tmp/android43_orient";
static const char *LAUNCHER_COMPONENT = "com.local.pblauncher/.LauncherActivity";

#define WIN_W 1024
#define WIN_H 600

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
    if (w <= 0 || h <= 0) return;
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

static int read_speaker_volume_pct(void) {
    /* Prefer live volume cached by root android43_ctl */
    FILE *f = fopen(VOL_FILE, "r");
    if (f) {
        int v = -1;
        if (fscanf(f, "%d", &v) == 1 && v >= 0 && v <= 100) {
            fclose(f);
            return v;
        }
        fclose(f);
    }
    /* Fallback: single-read PPS status (avoids EMSGSIZE from small fgets buffers) */
    int fd = open("/pps/services/audio/status", O_RDONLY);
    if (fd >= 0) {
        char buf[4096];
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) {
            buf[n] = '\0';
            char *p = strstr(buf, "output.speaker.volume:n:");
            if (p) {
                int v = (int)(atof(p + 24) + 0.5);
                if (v < 0) v = 0;
                if (v > 100) v = 100;
                return v;
            }
        }
    }
    return 50;
}

static int read_portrait_mode(void) {
    FILE *f = fopen(ORIENT_FILE, "r");
    if (!f) return 0;
    int v = 0;
    if (fscanf(f, "%d", &v) != 1) v = 0;
    fclose(f);
    return (v != 0) ? 1 : 0;
}

static void fill_circle(uint8_t *ptr, int stride, int cx, int cy, int r,
                        int half_top_only, uint8_t cr, uint8_t cg, uint8_t cb) {
    int y0 = cy - r;
    int y1 = half_top_only ? cy : (cy + r);
    for (int y = y0; y <= y1; y++) {
        if (y < 0 || y >= WIN_H) continue;
        int dy = y - cy;
        for (int x = cx - r; x <= cx + r; x++) {
            if (x < 0 || x >= WIN_W) continue;
            int dx = x - cx;
            if (dx * dx + dy * dy <= r * r) {
                uint8_t *p = ptr + y * stride + x * 4;
                p[0] = cb;
                p[1] = cg;
                p[2] = cr;
                p[3] = 0xff;
            }
        }
    }
}

static void draw_ring(uint8_t *ptr, int stride, int cx, int cy, int r_out, int r_in,
                      uint8_t cr, uint8_t cg, uint8_t cb) {
    int r2o = r_out * r_out;
    int r2i = r_in * r_in;
    for (int y = cy - r_out; y <= cy + r_out; y++) {
        if (y < 0 || y >= WIN_H) continue;
        int dy = y - cy;
        for (int x = cx - r_out; x <= cx + r_out; x++) {
            if (x < 0 || x >= WIN_W) continue;
            int dx = x - cx;
            int d2 = dx * dx + dy * dy;
            if (d2 <= r2o && d2 >= r2i) {
                uint8_t *p = ptr + y * stride + x * 4;
                p[0] = cb;
                p[1] = cg;
                p[2] = cr;
                p[3] = 0xff;
            }
        }
    }
}

static void draw_capsule(uint8_t *ptr, int stride, int x0, int y0, int w, int h,
                         uint8_t cr, uint8_t cg, uint8_t cb) {
    int r = w / 2;
    if (h < w) {
        fill_rect(ptr, stride, x0, y0, w, h, cr, cg, cb);
        return;
    }
    fill_circle(ptr, stride, x0 + r, y0 + r, r, 0, cr, cg, cb);
    fill_circle(ptr, stride, x0 + r, y0 + h - r, r, 0, cr, cg, cb);
    fill_rect(ptr, stride, x0, y0 + r, w, h - 2 * r, cr, cg, cb);
}

static void draw_thick_line(uint8_t *ptr, int stride, int x0, int y0, int x1, int y1,
                            int r, uint8_t cr, uint8_t cg, uint8_t cb) {
    int dx = x1 - x0;
    int dy = y1 - y0;
    int steps = (abs(dx) > abs(dy)) ? abs(dx) : abs(dy);
    if (steps < 1) steps = 1;
    for (int i = 0; i <= steps; i++) {
        int x = x0 + (dx * i) / steps;
        int y = y0 + (dy * i) / steps;
        fill_circle(ptr, stride, x, y, r, 0, cr, cg, cb);
    }
}

/* Vector icons for the top-bezel Controls overlay */
static void draw_icon_home(uint8_t *ptr, int stride, int cx, int cy,
                           uint8_t r, uint8_t g, uint8_t b,
                           uint8_t bg_r, uint8_t bg_g, uint8_t bg_b) {
    /* Roof */
    draw_thick_line(ptr, stride, cx, cy - 22, cx - 24, cy - 1, 3, r, g, b);
    draw_thick_line(ptr, stride, cx, cy - 22, cx + 24, cy - 1, 3, r, g, b);
    /* House body + doorway cutout */
    fill_rect(ptr, stride, cx - 17, cy - 2, 34, 24, r, g, b);
    fill_rect(ptr, stride, cx - 5, cy + 7, 10, 15, bg_r, bg_g, bg_b);
}

static void draw_icon_close_app(uint8_t *ptr, int stride, int cx, int cy,
                                uint8_t r, uint8_t g, uint8_t b) {
    draw_ring(ptr, stride, cx, cy, 22, 18, r, g, b);
    draw_thick_line(ptr, stride, cx - 9, cy - 9, cx + 9, cy + 9, 2, r, g, b);
    draw_thick_line(ptr, stride, cx + 9, cy - 9, cx - 9, cy + 9, 2, r, g, b);
}

static void draw_icon_back(uint8_t *ptr, int stride, int cx, int cy,
                           uint8_t r, uint8_t g, uint8_t b) {
    draw_thick_line(ptr, stride, cx - 16, cy, cx + 16, cy, 2, r, g, b);
    draw_thick_line(ptr, stride, cx - 16, cy, cx - 4, cy - 12, 2, r, g, b);
    draw_thick_line(ptr, stride, cx - 16, cy, cx - 4, cy + 12, 2, r, g, b);
}

static void draw_icon_keyboard(uint8_t *ptr, int stride, int cx, int cy,
                               uint8_t r, uint8_t g, uint8_t b) {
    draw_border(ptr, stride, cx - 24, cy - 15, 48, 30, 3, r, g, b);
    /* Top and middle key rows */
    for (int i = 0; i < 5; i++) {
        fill_rect(ptr, stride, cx - 18 + i * 8, cy - 9, 5, 5, r, g, b);
        fill_rect(ptr, stride, cx - 18 + i * 8, cy - 1, 5, 5, r, g, b);
    }
    /* Spacebar */
    fill_rect(ptr, stride, cx - 12, cy + 7, 24, 4, r, g, b);
}

static void draw_icon_rotate(uint8_t *ptr, int stride, int cx, int cy, int portrait,
                             uint8_t r, uint8_t g, uint8_t b) {
    /* Draw target device outline (tall phone for portrait, wide tablet for landscape) */
    if (portrait) {
        draw_border(ptr, stride, cx - 11, cy - 19, 22, 38, 3, r, g, b);
        fill_rect(ptr, stride, cx - 3, cy + 13, 6, 3, r, g, b);
    } else {
        draw_border(ptr, stride, cx - 19, cy - 12, 38, 24, 3, r, g, b);
        fill_rect(ptr, stride, cx + 12, cy - 3, 3, 6, r, g, b);
    }
    /* Small curved indicator ticks at top-right */
    draw_thick_line(ptr, stride, cx + 16, cy - 18, cx + 22, cy - 12, 1, r, g, b);
    draw_thick_line(ptr, stride, cx + 22, cy - 12, cx + 16, cy - 12, 1, r, g, b);
}

static void draw_icon_volume(uint8_t *ptr, int stride, int cx, int cy, int is_plus,
                             uint8_t r, uint8_t g, uint8_t b) {
    /* Speaker body + cone on the left */
    int sx = cx - 12;
    fill_rect(ptr, stride, sx - 10, cy - 6, 8, 12, r, g, b);
    for (int i = 0; i <= 10; i++) {
        int hh = 6 + i;
        fill_rect(ptr, stride, sx - 2 + i, cy - hh, 1, hh * 2, r, g, b);
    }
    /* Minus or Plus sign on the right */
    int px = cx + 13;
    fill_rect(ptr, stride, px - 7, cy - 2, 14, 4, r, g, b);
    if (is_plus) {
        fill_rect(ptr, stride, px - 2, cy - 7, 4, 14, r, g, b);
    }
}

static void draw_icon_power(uint8_t *ptr, int stride, int cx, int cy,
                            uint8_t r, uint8_t g, uint8_t b,
                            uint8_t bg_r, uint8_t bg_g, uint8_t bg_b) {
    draw_ring(ptr, stride, cx, cy + 1, 11, 8, r, g, b);
    /* Notch at top of ring + vertical stem */
    fill_rect(ptr, stride, cx - 4, cy - 11, 8, 7, bg_r, bg_g, bg_b);
    fill_rect(ptr, stride, cx - 2, cy - 12, 4, 11, r, g, b);
}

static void draw_icon_stopwatch(uint8_t *ptr, int stride, int cx, int cy,
                                uint8_t r, uint8_t g, uint8_t b) {
    /* Stopwatch case ring */
    draw_ring(ptr, stride, cx, cy + 1, 9, 7, r, g, b);
    /* Top crown button + stem */
    fill_rect(ptr, stride, cx - 3, cy - 11, 6, 2, r, g, b);
    fill_rect(ptr, stride, cx - 1, cy - 9, 2, 2, r, g, b);
    /* Top-right stopwatch side pusher */
    fill_rect(ptr, stride, cx + 6, cy - 8, 3, 3, r, g, b);
    /* Clock hands inside face */
    fill_rect(ptr, stride, cx - 1, cy - 4, 2, 6, r, g, b);
    fill_rect(ptr, stride, cx, cy, 4, 2, r, g, b);
}

static void draw_android_logo(uint8_t *ptr, int stride, int cx, int dome_y) {
    const uint8_t gr = 0x3D, gg = 0xDC, gb = 0x84;
    const uint8_t bg_r = 0x0E, bg_g = 0x16, bg_b = 0x24;

    /* Antennae */
    draw_thick_line(ptr, stride, cx - 14, dome_y - 23, cx - 22, dome_y - 37, 2, gr, gg, gb);
    draw_thick_line(ptr, stride, cx + 14, dome_y - 23, cx + 22, dome_y - 37, 2, gr, gg, gb);

    /* Dome head + eyes */
    fill_circle(ptr, stride, cx, dome_y, 28, 1, gr, gg, gb);
    fill_circle(ptr, stride, cx - 12, dome_y - 12, 3, 0, bg_r, bg_g, bg_b);
    fill_circle(ptr, stride, cx + 12, dome_y - 12, 3, 0, bg_r, bg_g, bg_b);

    /* Torso (rounded bottom corners) */
    int body_y = dome_y + 4;
    fill_rect(ptr, stride, cx - 28, body_y, 56, 34, gr, gg, gb);
    fill_rect(ptr, stride, cx - 22, body_y + 34, 44, 6, gr, gg, gb);
    fill_circle(ptr, stride, cx - 22, body_y + 34, 6, 0, gr, gg, gb);
    fill_circle(ptr, stride, cx + 22, body_y + 34, 6, 0, gr, gg, gb);

    /* Arms */
    draw_capsule(ptr, stride, cx - 44, body_y, 12, 34, gr, gg, gb);
    draw_capsule(ptr, stride, cx + 32, body_y, 12, 34, gr, gg, gb);

    /* Legs */
    draw_capsule(ptr, stride, cx - 19, body_y + 36, 12, 22, gr, gg, gb);
    draw_capsule(ptr, stride, cx + 7,  body_y + 36, 12, 22, gr, gg, gb);
}

static void write_file_atomic_single(const char *path, const char *text) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return;
    (void)write(fd, text, strlen(text));
    close(fd);
    chmod(path, 0666);
}

static void send_cmd(const char *cmd) {
    char buf[160];
    int n = snprintf(buf, sizeof(buf), "%s\n", cmd);
    if (n <= 0) return;
    write_file_atomic_single(CMD_FILE, buf);
}

static long mono_seconds(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return (long)ts.tv_sec;
    }
    return (long)time(NULL);
}

static void read_boot_stage(int *out_pct, char *out_msg, size_t msg_sz, int ready_exists) {
    *out_pct = 5;
    snprintf(out_msg, msg_sz, "STARTING...");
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
            /* Ignore stale 100|READY text left over from a prior run if READY_FILE is absent */
            if (!ready_exists && (p >= 100 || strcmp(bar + 1, "READY") == 0)) {
                fclose(f);
                return;
            }
            *out_pct = p;
            snprintf(out_msg, msg_sz, "%s", bar + 1);
        }
    }
    fclose(f);
}

static void render_host_frame(screen_context_t ctx, screen_window_t win,
                              int menu_open, int booting, int pct, int anim_tick,
                              int elapsed_sec, const char *stage_msg) {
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
        draw_android_logo(ptr, stride, WIN_W / 2, 196);
        draw_text_centered(ptr, stride, 0, 272, WIN_W, 40, 3, "ANDROID 4.3", 0xE6, 0xEE, 0xF8);
        if (booting) {
            const char *msg = (stage_msg && *stage_msg) ? stage_msg : "STARTING...";
            draw_text_centered(ptr, stride, 0, 326, WIN_W, 30, 2, msg, 0xF0, 0x8A, 0x24);

            /* Progress bar track: x=212..812 (w=600), y=372..400 (h=28) */
            int bx = 212, by = 372, bw = 600, bh = 28;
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
            draw_text_centered(ptr, stride, 0, 414, WIN_W, 24, 2, pbuf, 0x8A, 0xA4, 0xC4);
            if (elapsed_sec >= 0) {
                char tbuf[16];
                int mins = elapsed_sec / 60;
                int secs = elapsed_sec % 60;
                snprintf(tbuf, sizeof(tbuf), "%02d:%02d", mins, secs);
                int tlen = (int)strlen(tbuf);
                int tw = (tlen * 6 - 1) * 2;
                int total_w = 19 + 10 + tw;
                int x0 = (WIN_W - total_w) / 2;
                draw_icon_stopwatch(ptr, stride, x0 + 9, 457, 0x6B, 0x86, 0xA8);
                draw_text(ptr, stride, x0 + 29, 450, 2, tbuf, 0x6B, 0x86, 0xA8);
            }
        } else {
            draw_text_centered(ptr, stride, 0, 328, WIN_W, 30, 2, "LOADING APPS...", 0xF0, 0x8A, 0x24);
            draw_text_centered(ptr, stride, 0, 374, WIN_W, 30, 2, "SWIPE DOWN FROM TOP BEZEL FOR CONTROLS", 0x8A, 0xA4, 0xC4);
        }
    } else {
        int vol = read_speaker_volume_pct();
        int portrait = read_portrait_mode();

        /* Top header bar */
        fill_rect(ptr, stride, 0, 0, WIN_W, 74, 0x14, 0x28, 0x44);
        fill_rect(ptr, stride, 0, 72, WIN_W, 2, 0xF0, 0x8A, 0x24);
        draw_text(ptr, stride, 28, 26, 3, "ANDROID 4.3", 0xFF, 0xFF, 0xFF);

        /* Status indicators in header: Orientation + Volume */
        const char *mode_txt = portrait ? "PORTRAIT" : "LANDSCAPE";
        draw_text(ptr, stride, 370, 28, 2, mode_txt, 0x8A, 0xC4, 0xF8);

        char vbuf[32];
        snprintf(vbuf, sizeof(vbuf), "VOL: %d%%", vol);
        draw_text(ptr, stride, 620, 28, 3, vbuf, 0xF0, 0x8A, 0x24);

        /* Close button (top-right: x=856..996, y=14..60) */
        fill_rect(ptr, stride, 856, 14, 140, 46, 0xF0, 0x8A, 0x24);
        draw_text_centered(ptr, stride, 856, 14, 140, 46, 2, "CLOSE", 0x0E, 0x16, 0x24);

        /* Primary top row: HOME (left, blue) + CLOSE APP (right, orange) */
        fill_rect(ptr, stride, 52, 114, 448, 154, 0x1B, 0x4F, 0x8A);
        draw_border(ptr, stride, 52, 114, 448, 154, 3, 0x5B, 0x9B, 0xD5);
        draw_icon_home(ptr, stride, 52 + 224, 166, 0xFF, 0xFF, 0xFF, 0x1B, 0x4F, 0x8A);
        draw_text_centered(ptr, stride, 52, 212, 448, 40, 3, "HOME", 0xFF, 0xFF, 0xFF);

        fill_rect(ptr, stride, 524, 114, 448, 154, 0xB8, 0x5A, 0x14);
        draw_border(ptr, stride, 524, 114, 448, 154, 3, 0xF5, 0xA6, 0x42);
        draw_icon_close_app(ptr, stride, 524 + 224, 166, 0xFF, 0xFF, 0xFF);
        draw_text_centered(ptr, stride, 524, 212, 448, 40, 3, "CLOSE APP", 0xFF, 0xFF, 0xFF);

        /* Quick navigation, layout, and audio strip: y = 304..456, 5 buttons */
        const char *ctl_labels[5] = {
            "BACK",
            "KEYBOARD",
            portrait ? "LANDSCAPE" : "PORTRAIT",
            "VOL -",
            "VOL +"
        };
        for (int i = 0; i < 5; i++) {
            int bx = 52 + i * 187;
            int by = 304;
            int bw = 172;
            int bh = 152;
            int is_vol = (i >= 3);
            int is_active_orient = (i == 2 && portrait);
            uint8_t fr = is_vol ? 0xC8 : (is_active_orient ? 0x1B : 0x1E);
            uint8_t fg = is_vol ? 0x6E : (is_active_orient ? 0x58 : 0x33);
            uint8_t fb = is_vol ? 0x1A : (is_active_orient ? 0x96 : 0x4D);
            uint8_t br = is_vol ? 0xF5 : (is_active_orient ? 0x8A : 0x5B);
            uint8_t bg = is_vol ? 0xA6 : (is_active_orient ? 0xC4 : 0x9B);
            uint8_t bb = is_vol ? 0x42 : (is_active_orient ? 0xF8 : 0xD5);

            fill_rect(ptr, stride, bx, by, bw, bh, fr, fg, fb);
            draw_border(ptr, stride, bx, by, bw, bh, is_active_orient ? 3 : 2, br, bg, bb);

            int icx = bx + bw / 2;
            int icy = by + 56;
            if (i == 0) draw_icon_back(ptr, stride, icx, icy, 0xFF, 0xFF, 0xFF);
            else if (i == 1) draw_icon_keyboard(ptr, stride, icx, icy, 0xFF, 0xFF, 0xFF);
            else if (i == 2) draw_icon_rotate(ptr, stride, icx, icy, !portrait, 0xFF, 0xFF, 0xFF);
            else if (i == 3) draw_icon_volume(ptr, stride, icx, icy, 0, 0xFF, 0xFF, 0xFF);
            else if (i == 4) draw_icon_volume(ptr, stride, icx, icy, 1, 0xFF, 0xFF, 0xFF);

            draw_text_centered(ptr, stride, bx, by + 104, bw, 36, 2, ctl_labels[i], 0xFF, 0xFF, 0xFF);
        }

        draw_text(ptr, stride, 52, 508, 2,
                  "SWIPE DOWN OR TAP CLOSE TO RETURN", 0x8A, 0xA4, 0xC4);

        /* STOP ANDROID button (bottom-right: x=716..972, y=488..544) - stops Android 4.3 only */
        fill_rect(ptr, stride, 716, 488, 256, 56, 0x4A, 0x22, 0x08);
        draw_border(ptr, stride, 716, 488, 256, 56, 2, 0xF5, 0xA6, 0x42);
        draw_icon_power(ptr, stride, 748, 516, 0xFF, 0xFF, 0xFF, 0x4A, 0x22, 0x08);
        draw_text(ptr, stride, 774, 509, 2, "STOP ANDROID", 0xFF, 0xFF, 0xFF);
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

    /* Publish group name + host PID directly in a single write() syscall */
    char grp_buf[96];
    snprintf(grp_buf, sizeof(grp_buf), "%s %d\n", GROUP_NAME, (int)getpid());
    write_file_atomic_single(GROUP_FILE, grp_buf);

    screen_create_window_buffers(win, 1);
    /* Always base boot state on READY_FILE, never /dev/binder (stock Android 2.3
     * after re-root or a mid-boot runtime both create /dev/binder before ready). */
    int ready_now = (access(READY_FILE, F_OK) == 0);
    int booting = !ready_now;
    int menu_open = 0;
    int kb_visible = 0;
    int anim_tick = 0;
    int disp_pct = 5;
    int target_pct = 5;
    long boot_start_sec = mono_seconds();
    char stage_msg[96] = "STARTING...";
    screen_window_t child_win = NULL;
    if (booting) read_boot_stage(&target_pct, stage_msg, sizeof(stage_msg), 0);
    render_host_frame(ctx, win, menu_open, booting, disp_pct, anim_tick, 0, stage_msg);

    int running = 1;
    while (running) {
        if (booting) {
            ready_now = (access(READY_FILE, F_OK) == 0);
            read_boot_stage(&target_pct, stage_msg, sizeof(stage_msg), ready_now);
            if (disp_pct < target_pct) {
                disp_pct += 2;
                if (disp_pct > target_pct) disp_pct = target_pct;
            } else if (disp_pct < 94 && (anim_tick % 8) == 0) {
                /* Gentle creep while Android framework preloads so progress never looks stuck */
                disp_pct++;
            }
            anim_tick++;

            int elapsed_sec = (int)(mono_seconds() - boot_start_sec);
            if (elapsed_sec < 0) elapsed_sec = 0;

            /* Never drop the splash to a black screen on a fixed timeout while READY_FILE is absent. */
            if (ready_now && child_win != NULL) {
                booting = 0;
                disp_pct = 100;
                menu_open = 0;
                set_child_visible(ctx, child_win, 1);
                render_host_frame(ctx, win, 0, 0, 100, 0, -1, "READY");
            } else {
                /* Keep SurfaceFlinger's black boot framebuffer hidden behind our splash even if
                 * libframebuffer_screen re-asserts VISIBLE=1 or ZORDER during EGL init. */
                if (child_win != NULL) {
                    set_child_visible(ctx, child_win, 0);
                }
                render_host_frame(ctx, win, 0, 1, disp_pct, anim_tick, elapsed_sec, stage_msg);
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
                set_child_visible(ctx, child_win, !menu_open);
                render_host_frame(ctx, win, menu_open, 0, 100, 0, -1, stage_msg);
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
                if (child && child == child_win) {
                    child_win = NULL;
                    booting = 1;
                    menu_open = 0;
                    disp_pct = 5;
                    anim_tick = 0;
                    boot_start_sec = mono_seconds();
                    read_boot_stage(&target_pct, stage_msg, sizeof(stage_msg), 0);
                    render_host_frame(ctx, win, 0, 1, disp_pct, anim_tick, 0, stage_msg);
                }
            } else if (type == SCREEN_EVENT_MTOUCH_RELEASE && menu_open) {
                int pos[2] = {0, 0};
                screen_get_event_property_iv(sev, SCREEN_PROPERTY_SOURCE_POSITION, pos);
                int x = pos[0], y = pos[1];

                /* Close button */
                if (x >= 856 && x <= 996 && y >= 14 && y <= 60) {
                    menu_open = 0;
                    set_child_visible(ctx, child_win, 1);
                    render_host_frame(ctx, win, 0, 0, 100, 0, -1, stage_msg);
                    continue;
                }

                /* Primary HOME button (x=52..500, y=114..268) */
                if (x >= 52 && x <= 500 && y >= 114 && y <= 268) {
                    char cmd[128];
                    snprintf(cmd, sizeof(cmd), "launch %s", LAUNCHER_COMPONENT);
                    send_cmd(cmd);
                    menu_open = 0;
                    set_child_visible(ctx, child_win, 1);
                    render_host_frame(ctx, win, 0, 0, 100, 0, -1, stage_msg);
                    continue;
                }

                /* Primary CLOSE APP button (x=524..972, y=114..268): graceful Back then force-stop fallback */
                if (x >= 524 && x <= 972 && y >= 114 && y <= 268) {
                    send_cmd("close_fg");
                    menu_open = 0;
                    set_child_visible(ctx, child_win, 1);
                    render_host_frame(ctx, win, 0, 0, 100, 0, -1, stage_msg);
                    continue;
                }

                /* STOP ANDROID button (x=716..972, y=488..544): fully stop Android 4.3 runtime only */
                if (x >= 716 && x <= 972 && y >= 488 && y <= 544) {
                    unlink(GROUP_FILE);
                    menu_open = 0;
                    set_child_visible(ctx, child_win, 0);
                    render_host_frame(ctx, win, 0, 1, 100, 0, -1, "STOPPING ANDROID 4.3...");
                    send_cmd("stop_android");
                    usleep(150000);
                    running = 0;
                    continue;
                }

                /* Quick controls strip: y = 304..456, 5 buttons */
                if (y >= 304 && y <= 456) {
                    for (int i = 0; i < 5; i++) {
                        int bx = 52 + i * 187;
                        if (x >= bx && x <= bx + 172) {
                            if (i == 0) {
                                send_cmd("key 4"); /* BACK */
                                menu_open = 0;
                                set_child_visible(ctx, child_win, 1);
                                render_host_frame(ctx, win, 0, 0, 100, 0, -1, stage_msg);
                            } else if (i == 1) {
                                menu_open = 0;
                                set_child_visible(ctx, child_win, 1);
                                render_host_frame(ctx, win, 0, 0, 100, 0, -1, stage_msg);
                                if (kb_visible) {
                                    virtualkeyboard_hide();
                                } else {
                                    virtualkeyboard_change_options(VIRTUALKEYBOARD_LAYOUT_DEFAULT,
                                                                   VIRTUALKEYBOARD_ENTER_DEFAULT);
                                    virtualkeyboard_show();
                                }
                            } else if (i == 2) {
                                send_cmd("toggle_orient");
                                menu_open = 0;
                                set_child_visible(ctx, child_win, 1);
                                render_host_frame(ctx, win, 0, 0, 100, 0, -1, stage_msg);
                            } else if (i == 3) {
                                send_cmd("vol_down");
                                usleep(260000);
                                render_host_frame(ctx, win, 1, 0, 100, 0, -1, stage_msg);
                            } else if (i == 4) {
                                send_cmd("vol_up");
                                usleep(260000);
                                render_host_frame(ctx, win, 1, 0, 100, 0, -1, stage_msg);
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
