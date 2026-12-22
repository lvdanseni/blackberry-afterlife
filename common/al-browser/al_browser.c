/* al-browser (Afterlife Browser): Minimal, low-RAM standalone WPE WebKit 2.36.8
 * browser for BlackBerry 10 phones (Leap, Z30, Z10, Q10, Q5, Classic, Passport)
 * and BlackBerry PlayBook.
 *
 * Features:
 *   - Dynamic libscreen layout + scaled Cairo top bar (Back, Forward, Reload/Stop,
 *     URL bar, Reader Mode, Star/Bookmark, Zero-RAM Tabs [N], Mobile/Desktop, Home)
 *   - Native WebKit DFA Ad/Tracker Blocker + Heavy Web-Font Blocker (ON by default)
 *   - Document-start lazy image loading (zero scrolling/tiling artifacts)
 *   - Zero-RAM frozen tabs (single WPEWebProcess, scroll position preserved)
 *   - Persistent cookies & site storage + cookie policy + 1-tap data clear
 *   - Per-site Mobile/Desktop memory (Mobile default; WhatsApp Web -> Desktop)
 *   - Built-in al://home, al://tabs, al://history, al://settings
 *   - Native BPS Geolocation bridge (<bps/geolocation.h> -> WebKitGeolocationManager)
 */

#include "al_browser.h"
#include "al_wpe_backend.h"

#include <cairo.h>
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/keycodes.h>
#include <sys/time.h>
#include <ucontext.h>
#include <unistd.h>

#include <bps/bps.h>
#include <bps/geolocation.h>
#include <bps/navigator.h>
#include <bps/screen.h>
#include <bps/virtualkeyboard.h>

static const char *AL_UA_MOBILE =
    "Mozilla/5.0 (iPhone; CPU iPhone OS 16_6 like Mac OS X) "
    "AppleWebKit/605.1.15 (KHTML, like Gecko) Version/16.6 Mobile/15E148 Safari/604.1";

/* iPhone Safari UA disables YouTube MSE/DASH, while Android Chrome UA triggers
 * Google SABR BotGuard engine-mismatch rejection (STREAM_PROTECTION_STATUS=3 at
 * 1:03). iPadOS Safari UA matches our real AppleWebKit/605.1.15 engine so
 * BotGuard PO-tokens pass (status=1) while keeping H.264+AAC MSE enabled. */
static const char *AL_UA_MOBILE_YT =
    "Mozilla/5.0 (iPad; CPU OS 16_6 like Mac OS X) "
    "AppleWebKit/605.1.15 (KHTML, like Gecko) Version/16.6 Mobile/15E148 Safari/604.1";

static const char *AL_UA_DESKTOP =
    "Mozilla/5.0 (X11; Linux armv7l) "
    "AppleWebKit/605.1.15 (KHTML, like Gecko) Version/16.6 Safari/605.1.15";

static bool is_youtube_url(const char *url)
{
    if (!url)
        return false;
    const char *p = strstr(url, "://");
    if (!p)
        return false;
    p += 3;
    const char *end = p;
    while (*end && *end != '/' && *end != ':' && *end != '?' && *end != '#')
        end++;
    size_t len = (size_t)(end - p);
    if (len == 11 && g_ascii_strncasecmp(p, "youtube.com", 11) == 0) return true;
    if (len > 12 && g_ascii_strncasecmp(end - 12, ".youtube.com", 12) == 0) return true;
    if (len == 8 && g_ascii_strncasecmp(p, "youtu.be", 8) == 0) return true;
    if (len > 9 && g_ascii_strncasecmp(end - 9, ".youtu.be", 9) == 0) return true;
    return false;
}

static const char *select_ua_for_url(bool desktop_mode, const char *url)
{
    if (desktop_mode)
        return AL_UA_DESKTOP;
    return is_youtube_url(url) ? AL_UA_MOBILE_YT : AL_UA_MOBILE;
}

static uint32_t now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint32_t)(tv.tv_sec * 1000u + tv.tv_usec / 1000u);
}

bool is_bb10_os(void)
{
    /* Both BB10 (QNX 8.0) and PlayBook (QNX 6.5) have /base/usr/lib;
     * only BB10 ships IANA zoneinfo under /base/usr/share/zoneinfo. */
    return access("/base/usr/share/zoneinfo", F_OK) == 0;
}

static double compute_zoom_for_mode(const struct al_app *app)
{
    const char *env_zoom = getenv("AL_ZOOM");
    if (env_zoom && env_zoom[0]) {
        double z = atof(env_zoom);
        if (z >= 0.5 && z <= 4.0)
            return z;
    }

    if (app->desktop_mode) {
        double z = (double)app->screen_w / 1024.0;
        if (z < 0.65) z = 0.65;
        if (z > 2.0) z = 2.0;
        return z;
    }

    /* Mobile mode: ~390 CSS px on portrait phones, ~680 CSS px on BB10
     * landscape phones, ~640 CSS px on landscape PlayBook. */
    double target_css = 390.0;
    if (app->screen_w >= 1000)
        target_css = is_bb10_os() ? 680.0 : 640.0;
    double z = (double)app->screen_w / target_css;
    if (z < 1.0) z = 1.0;
    if (z > 3.5) z = 3.5;
    return z;
}

static void compute_layout(struct al_app *app)
{
    int w = app->screen_w;
    int h = app->screen_h;
    int min_dim = (w < h) ? w : h;

    if (!is_bb10_os() && w >= 1000 && h <= 650) {
        /* PlayBook landscape 1024x600 */
        app->ui_scale = 1.0;
        app->top_bar_h = 48;
        app->btn_w = 50;
    } else {
        /* BB10 phones (Leap/Z30/Z10/Q10/Classic/Passport) */
        double s = (double)min_dim / 540.0;
        if (s < 1.0) s = 1.0;
        if (s > 2.25) s = 2.25;
        app->ui_scale = s;
        app->top_bar_h = (int)(52.0 * s + 0.5);
        app->btn_w = (int)(38.0 * s + 0.5);
        if (app->btn_w < 46)
            app->btn_w = 46;
    }

    app->page_zoom = compute_zoom_for_mode(app);

    int pad = (int)(5.0 * app->ui_scale + 0.5);
    app->url_x = app->btn_w * 3 + pad;
    app->home_x = w - app->btn_w;
    app->mode_x = app->home_x - app->btn_w;
    app->tabs_x = app->mode_x - app->btn_w;
    app->star_x = app->tabs_x - app->btn_w;
    app->reader_x = app->star_x - app->btn_w;
    app->url_w = app->reader_x - app->url_x - pad;
    if (app->url_w < 110)
        app->url_w = 110;
}

static void apply_view_mode_for_url(struct al_app *app, const char *target_url)
{
    app->page_zoom = compute_zoom_for_mode(app);
    if (!app->web_view)
        return;
    const char *uri = (target_url && target_url[0]) ? target_url : webkit_web_view_get_uri(app->web_view);
    WebKitSettings *settings = webkit_web_view_get_settings(app->web_view);
    if (settings) {
        const char *want_ua = select_ua_for_url(app->desktop_mode, uri);
        const char *cur_ua = webkit_settings_get_user_agent(settings);
        if (!cur_ua || strcmp(cur_ua, want_ua) != 0)
            webkit_settings_set_user_agent(settings, want_ua);
    }
    /* Keep internal al:// pages and HTML5 fullscreen video at 1.0x zoom */
    if (app->in_fullscreen)
        webkit_web_view_set_zoom_level(app->web_view, 1.0);
    else if (uri && strncmp(uri, "al://", 5) == 0)
        webkit_web_view_set_zoom_level(app->web_view, is_bb10_os() ? app->ui_scale : 1.0);
    else
        webkit_web_view_set_zoom_level(app->web_view, app->page_zoom);
    app->bar_dirty = true;
}

static gboolean finish_enter_fs_cb(gpointer user_data)
{
    struct al_app *app = (struct al_app *)user_data;
    if (app && app->wpe_backend && app->in_fullscreen)
        wpe_view_backend_dispatch_did_enter_fullscreen(app->wpe_backend);
    return G_SOURCE_REMOVE;
}

static gboolean finish_exit_fs_cb(gpointer user_data)
{
    struct al_app *app = (struct al_app *)user_data;
    if (app && app->wpe_backend && !app->in_fullscreen)
        wpe_view_backend_dispatch_did_exit_fullscreen(app->wpe_backend);
    return G_SOURCE_REMOVE;
}

static void render_fs_exit_btn(struct al_app *app);
static void render_fs_ctrl_bar(struct al_app *app);
static void render_vid_fs_btn(struct al_app *app);

static void set_fs_btn_visible(struct al_app *app, bool visible)
{
    if (!app)
        return;
    if (app->fs_btn_visible == visible)
        return;
    app->fs_btn_visible = visible;
    int vis = visible ? 1 : 0;
    if (app->fs_btn_win)
        screen_set_window_property_iv(app->fs_btn_win, SCREEN_PROPERTY_VISIBLE, &vis);
    if (app->fs_ctrl_win)
        screen_set_window_property_iv(app->fs_ctrl_win, SCREEN_PROPERTY_VISIBLE, &vis);
    if (visible) {
        render_fs_exit_btn(app);
        render_fs_ctrl_bar(app);
    }
    screen_flush_context(app->screen_ctx, 0);
}

static gboolean hide_fs_btn_cb(gpointer user_data)
{
    struct al_app *app = (struct al_app *)user_data;
    if (app) {
        app->fs_btn_timer_id = 0;
        if (!app->fs_scrub_active)
            set_fs_btn_visible(app, false);
    }
    return G_SOURCE_REMOVE;
}

static void show_fs_btn_briefly(struct al_app *app)
{
    if (!app || !app->in_fullscreen)
        return;
    if (app->fs_btn_timer_id) {
        g_source_remove(app->fs_btn_timer_id);
        app->fs_btn_timer_id = 0;
    }
    set_fs_btn_visible(app, true);
    /* Keep big native fullscreen controls visible for 7 seconds so taps never race an auto-hide */
    app->fs_btn_timer_id = g_timeout_add(7000, hide_fs_btn_cb, app);
}

static void update_vid_fs_visibility(struct al_app *app)
{
    if (!app || !app->vid_fs_win)
        return;
    bool want = app->vid_has_visible && !app->in_fullscreen &&
                !app->editing_url && app->kb_height == 0;
    if (app->vid_fs_visible == want)
        return;
    app->vid_fs_visible = want;
    int vis = want ? 1 : 0;
    screen_set_window_property_iv(app->vid_fs_win, SCREEN_PROPERTY_VISIBLE, &vis);
    if (want)
        render_vid_fs_btn(app);
    screen_flush_context(app->screen_ctx, 0);
}

static void draw_rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r)
{
    if (r > h * 0.5) r = h * 0.5;
    if (r > w * 0.5) r = w * 0.5;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

static void format_media_time(double sec, char *out, size_t sz)
{
    if (sec < 0.0 || sec > 359999.0)
        sec = 0.0;
    int total = (int)(sec + 0.5);
    int h = total / 3600;
    int m = (total % 3600) / 60;
    int s = total % 60;
    if (h > 0)
        snprintf(out, sz, "%d:%02d:%02d", h, m, s);
    else
        snprintf(out, sz, "%d:%02d", m, s);
}

static void render_fs_exit_btn(struct al_app *app)
{
    if (!app || !app->fs_btn_win)
        return;
    screen_buffer_t buf = NULL;
    void *ptr = NULL;
    int stride = 0;
    if (screen_get_window_property_pv(app->fs_btn_win, SCREEN_PROPERTY_RENDER_BUFFERS, (void **)&buf) != 0 || !buf)
        return;
    screen_get_buffer_property_pv(buf, SCREEN_PROPERTY_POINTER, &ptr);
    screen_get_buffer_property_iv(buf, SCREEN_PROPERTY_STRIDE, &stride);
    if (!ptr || stride <= 0)
        return;

    int bw = app->fs_btn_w, bh = app->fs_btn_h;
    double s = app->ui_scale;
    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        (unsigned char *)ptr, CAIRO_FORMAT_ARGB32, bw, bh, stride);
    cairo_t *cr = cairo_create(surf);

    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    draw_rounded_rect(cr, 1.0, 1.0, bw - 2.0, bh - 2.0, bh * 0.46);
    if (app->fs_btn_pressed)
        cairo_set_source_rgba(cr, 0.15, 0.39, 0.92, 0.96);
    else
        cairo_set_source_rgba(cr, 0.06, 0.09, 0.15, 0.86);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, app->fs_btn_pressed ? 0.80 : 0.42);
    cairo_set_line_width(cr, 1.6 * s);
    cairo_stroke(cr);

    cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 15.0 * s);
    cairo_set_source_rgba(cr, 0.96, 0.98, 1.0, 0.98);
    if (app->fs_btn_pressed) {
        cairo_text_extents_t ext;
        cairo_text_extents(cr, "Exiting...", &ext);
        cairo_move_to(cr, (bw - ext.width) * 0.5 - ext.x_bearing, bh * 0.5 + ext.height * 0.5);
        cairo_show_text(cr, "Exiting...");
    } else {
        cairo_text_extents_t ext;
        cairo_text_extents(cr, "Exit", &ext);
        double ir = 6.0 * s;
        double gap = 10.0 * s;
        double total_w = (ir * 2.0) + gap + ext.width;
        double start_x = (bw - total_w) * 0.5;
        double ix = start_x + ir;
        double iy = bh * 0.5;

        cairo_set_line_width(cr, 2.4 * s);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_move_to(cr, ix - ir, iy - ir);
        cairo_line_to(cr, ix + ir, iy + ir);
        cairo_move_to(cr, ix + ir, iy - ir);
        cairo_line_to(cr, ix - ir, iy + ir);
        cairo_stroke(cr);

        cairo_move_to(cr, start_x + (ir * 2.0) + gap - ext.x_bearing, bh * 0.5 + ext.height * 0.5);
        cairo_show_text(cr, "Exit");
    }

    cairo_destroy(cr);
    cairo_surface_destroy(surf);

    int dirty[4] = { 0, 0, bw, bh };
    screen_post_window(app->fs_btn_win, buf, 1, dirty, 0);
}

static void render_vid_fs_btn(struct al_app *app)
{
    if (!app || !app->vid_fs_win)
        return;
    screen_buffer_t buf = NULL;
    void *ptr = NULL;
    int stride = 0;
    if (screen_get_window_property_pv(app->vid_fs_win, SCREEN_PROPERTY_RENDER_BUFFERS, (void **)&buf) != 0 || !buf)
        return;
    screen_get_buffer_property_pv(buf, SCREEN_PROPERTY_POINTER, &ptr);
    screen_get_buffer_property_iv(buf, SCREEN_PROPERTY_STRIDE, &stride);
    if (!ptr || stride <= 0)
        return;

    int bw = app->vid_fs_w, bh = app->vid_fs_h;
    double s = app->ui_scale;
    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        (unsigned char *)ptr, CAIRO_FORMAT_ARGB32, bw, bh, stride);
    cairo_t *cr = cairo_create(surf);

    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    draw_rounded_rect(cr, 1.0, 1.0, bw - 2.0, bh - 2.0, bh * 0.46);
    if (app->vid_fs_pressed)
        cairo_set_source_rgba(cr, 0.15, 0.39, 0.92, 0.98);
    else
        cairo_set_source_rgba(cr, 0.08, 0.14, 0.26, 0.92);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.38, 0.65, 0.98, 0.85);
    cairo_set_line_width(cr, 1.8 * s);
    cairo_stroke(cr);

    cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 14.5 * s);
    cairo_set_source_rgba(cr, 0.96, 0.98, 1.0, 0.98);
    if (app->vid_fs_pressed) {
        cairo_text_extents_t ext;
        cairo_text_extents(cr, "Entering...", &ext);
        cairo_move_to(cr, (bw - ext.width) * 0.5 - ext.x_bearing, bh * 0.5 + ext.height * 0.5);
        cairo_show_text(cr, "Entering...");
    } else {
        cairo_text_extents_t ext;
        cairo_text_extents(cr, "Fullscreen", &ext);
        double isz = 14.0 * s;
        double gap = 9.0 * s;
        double total_w = isz + gap + ext.width;
        double sx = (bw - total_w) * 0.5;
        double ix = sx;
        double iy = (bh - isz) * 0.5;
        double c = 4.8 * s;

        /* Crisp 4-corner expand icon */
        cairo_set_line_width(cr, 2.2 * s);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_move_to(cr, ix, iy + c); cairo_line_to(cr, ix, iy); cairo_line_to(cr, ix + c, iy);
        cairo_move_to(cr, ix + isz - c, iy); cairo_line_to(cr, ix + isz, iy); cairo_line_to(cr, ix + isz, iy + c);
        cairo_move_to(cr, ix, iy + isz - c); cairo_line_to(cr, ix, iy + isz); cairo_line_to(cr, ix + c, iy + isz);
        cairo_move_to(cr, ix + isz - c, iy + isz); cairo_line_to(cr, ix + isz, iy + isz); cairo_line_to(cr, ix + isz, iy + isz - c);
        cairo_stroke(cr);

        cairo_move_to(cr, sx + isz + gap - ext.x_bearing, bh * 0.5 + ext.height * 0.5);
        cairo_show_text(cr, "Fullscreen");
    }

    cairo_destroy(cr);
    cairo_surface_destroy(surf);

    int dirty[4] = { 0, 0, bw, bh };
    screen_post_window(app->vid_fs_win, buf, 1, dirty, 0);
}

static void fs_ctrl_btn_rects(const struct al_app *app, int bx[4], int bw[4], int *by, int *bh)
{
    double s = app->ui_scale;
    int w_small = (int)(74.0 * s + 0.5);
    int w_play  = (int)(108.0 * s + 0.5);
    int gap     = (int)(14.0 * s + 0.5);
    int total   = w_small * 3 + w_play + gap * 3;
    int x0      = (app->screen_w - total) / 2;
    if (x0 < 8) x0 = 8;

    bw[0] = w_small;
    bw[1] = w_play;
    bw[2] = w_small;
    bw[3] = w_small;
    bx[0] = x0;
    bx[1] = bx[0] + bw[0] + gap;
    bx[2] = bx[1] + bw[1] + gap;
    bx[3] = bx[2] + bw[2] + gap;
    *by = app->fs_scrub_row_h + (int)(2.0 * s + 0.5);
    *bh = app->fs_ctrl_h - *by - (int)(8.0 * s + 0.5);
}

static void render_fs_ctrl_bar(struct al_app *app)
{
    if (!app || !app->fs_ctrl_win)
        return;
    screen_buffer_t buf = NULL;
    void *ptr = NULL;
    int stride = 0;
    if (screen_get_window_property_pv(app->fs_ctrl_win, SCREEN_PROPERTY_RENDER_BUFFERS, (void **)&buf) != 0 || !buf)
        return;
    screen_get_buffer_property_pv(buf, SCREEN_PROPERTY_POINTER, &ptr);
    screen_get_buffer_property_iv(buf, SCREEN_PROPERTY_STRIDE, &stride);
    if (!ptr || stride <= 0)
        return;

    int w = app->screen_w;
    if (w > app->fs_ctrl_buf_w)
        w = app->fs_ctrl_buf_w;
    int h = app->fs_ctrl_h;
    double s = app->ui_scale;

    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        (unsigned char *)ptr, CAIRO_FORMAT_ARGB32, app->fs_ctrl_buf_w, h, stride);
    cairo_t *cr = cairo_create(surf);

    /* Translucent dark bar backdrop with subtle top border */
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0.04, 0.07, 0.12, 0.94);
    cairo_rectangle(cr, 0, 0, w, h);
    cairo_fill(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    cairo_set_source_rgba(cr, 0.35, 0.48, 0.68, 0.50);
    cairo_rectangle(cr, 0, 0, w, 1.5 * s);
    cairo_fill(cr);

    /* Top row: time labels + thick scrubber bar */
    double pad_x = 16.0 * s;
    double cy = app->fs_scrub_row_h * 0.52;
    char tcur[24], tdur[24];
    double shown_time = (app->fs_scrub_active && app->vid_duration > 0.0)
        ? (app->fs_scrub_ratio * app->vid_duration)
        : app->vid_time;
    format_media_time(shown_time, tcur, sizeof(tcur));
    if (app->vid_duration > 0.0)
        format_media_time(app->vid_duration, tdur, sizeof(tdur));
    else
        snprintf(tdur, sizeof(tdur), "LIVE");

    cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 14.0 * s);
    cairo_text_extents_t e1, e2;
    cairo_text_extents(cr, tcur, &e1);
    cairo_text_extents(cr, tdur, &e2);
    double lbl_w = (e1.width > e2.width ? e1.width : e2.width) + 12.0 * s;
    if (lbl_w < 54.0 * s) lbl_w = 54.0 * s;

    cairo_set_source_rgba(cr, 0.94, 0.96, 1.0, 0.96);
    cairo_move_to(cr, pad_x, cy + e1.height * 0.5);
    cairo_show_text(cr, tcur);
    cairo_move_to(cr, w - pad_x - e2.width - e2.x_bearing, cy + e2.height * 0.5);
    cairo_show_text(cr, tdur);

    double tx0 = pad_x + lbl_w;
    double tx1 = w - pad_x - lbl_w;
    if (tx1 < tx0 + 60.0) { tx0 = pad_x + 48.0; tx1 = w - pad_x - 48.0; }
    app->fs_scrub_x0 = (int)(tx0 + 0.5);
    app->fs_scrub_w  = (int)(tx1 - tx0 + 0.5);

    double trk_h = 8.0 * s;
    double ratio = 1.0;
    if (app->vid_duration > 0.0) {
        ratio = app->fs_scrub_active ? app->fs_scrub_ratio : (app->vid_time / app->vid_duration);
        if (ratio < 0.0) ratio = 0.0;
        if (ratio > 1.0) ratio = 1.0;
    }
    double fill_w = (tx1 - tx0) * ratio;

    draw_rounded_rect(cr, tx0, cy - trk_h * 0.5, tx1 - tx0, trk_h, trk_h * 0.5);
    cairo_set_source_rgba(cr, 0.30, 0.38, 0.52, 0.72);
    cairo_fill(cr);

    if (fill_w > 1.0) {
        draw_rounded_rect(cr, tx0, cy - trk_h * 0.5, fill_w, trk_h, trk_h * 0.5);
        cairo_set_source_rgba(cr, 0.23, 0.51, 0.96, 1.0);
        cairo_fill(cr);
    }

    if (app->vid_duration > 0.0) {
        double kr = (app->fs_scrub_active ? 12.0 : 9.5) * s;
        double kx = tx0 + fill_w;
        cairo_arc(cr, kx, cy, kr, 0.0, 2.0 * M_PI);
        cairo_set_source_rgba(cr, 0.98, 0.99, 1.0, 1.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.15, 0.39, 0.92, 1.0);
        cairo_set_line_width(cr, 2.2 * s);
        cairo_stroke(cr);
    }

    /* Bottom row: -10s, Play/Pause (hero), +10s, Mute/Unmute */
    int bx[4], bw[4], by = 0, bh = 0;
    fs_ctrl_btn_rects(app, bx, bw, &by, &bh);
    for (int i = 0; i < 4; i++) {
        bool pressed = (app->fs_ctrl_active_btn == i);
        bool is_play = (i == 1);
        bool is_muted_btn = (i == 3 && app->vid_muted);
        draw_rounded_rect(cr, bx[i], by, bw[i], bh, 10.0 * s);
        if (pressed)
            cairo_set_source_rgba(cr, 0.23, 0.51, 0.96, 0.98);
        else if (is_play)
            cairo_set_source_rgba(cr, 0.15, 0.39, 0.92, 0.92);
        else if (is_muted_btn)
            cairo_set_source_rgba(cr, 0.85, 0.47, 0.05, 0.92);
        else
            cairo_set_source_rgba(cr, 0.14, 0.20, 0.31, 0.92);
        cairo_fill_preserve(cr);

        if (is_muted_btn)
            cairo_set_source_rgba(cr, 0.99, 0.75, 0.35, 0.95);
        else if (is_play || pressed)
            cairo_set_source_rgba(cr, 0.70, 0.85, 1.0, 0.90);
        else
            cairo_set_source_rgba(cr, 0.40, 0.52, 0.70, 0.75);
        cairo_set_line_width(cr, 1.5 * s);
        cairo_stroke(cr);

        double cx = bx[i] + bw[i] * 0.5;
        double mcy = by + bh * 0.5;
        cairo_set_source_rgba(cr, 0.98, 0.99, 1.0, 0.98);

        if (i == 0 || i == 2) {
            const char *lbl = (i == 0) ? "-10s" : "+10s";
            cairo_set_font_size(cr, 15.5 * s);
            cairo_text_extents_t te;
            cairo_text_extents(cr, lbl, &te);
            cairo_move_to(cr, cx - te.width * 0.5 - te.x_bearing, mcy + te.height * 0.5);
            cairo_show_text(cr, lbl);
        } else if (i == 1) {
            /* Crisp Play triangle or Pause twin bars */
            double r = 10.5 * s;
            if (app->vid_paused) {
                cairo_move_to(cr, cx - r * 0.55, mcy - r);
                cairo_line_to(cr, cx + r * 0.95, mcy);
                cairo_line_to(cr, cx - r * 0.55, mcy + r);
                cairo_close_path(cr);
                cairo_fill(cr);
            } else {
                double bar_w = 4.6 * s;
                double gap = 5.0 * s;
                cairo_rectangle(cr, cx - gap * 0.5 - bar_w, mcy - r, bar_w, r * 2.0);
                cairo_rectangle(cr, cx + gap * 0.5, mcy - r, bar_w, r * 2.0);
                cairo_fill(cr);
            }
        } else {
            const char *lbl = app->vid_muted ? "Muted" : "Sound";
            cairo_set_font_size(cr, 14.0 * s);
            cairo_text_extents_t te;
            cairo_text_extents(cr, lbl, &te);
            cairo_move_to(cr, cx - te.width * 0.5 - te.x_bearing, mcy + te.height * 0.5);
            cairo_show_text(cr, lbl);
        }
    }

    cairo_destroy(cr);
    cairo_surface_destroy(surf);

    int dirty[4] = { 0, 0, w, h };
    screen_post_window(app->fs_ctrl_win, buf, 1, dirty, 0);
}

static gboolean clear_fs_ctrl_hl_cb(gpointer user_data)
{
    struct al_app *app = (struct al_app *)user_data;
    if (app) {
        app->fs_ctrl_hl_timer_id = 0;
        if (app->fs_ctrl_active_btn != -1) {
            app->fs_ctrl_active_btn = -1;
            if (app->fs_btn_visible) {
                render_fs_ctrl_bar(app);
                screen_flush_context(app->screen_ctx, 0);
            }
        }
        if (app->fs_btn_pressed) {
            app->fs_btn_pressed = false;
            if (app->fs_btn_visible) {
                render_fs_exit_btn(app);
                screen_flush_context(app->screen_ctx, 0);
            }
        }
    }
    return G_SOURCE_REMOVE;
}

static gboolean clear_vid_fs_hl_cb(gpointer user_data)
{
    struct al_app *app = (struct al_app *)user_data;
    if (app) {
        app->vid_fs_hl_timer_id = 0;
        app->fs_transition_busy = false;
        if (app->vid_fs_pressed) {
            app->vid_fs_pressed = false;
            if (app->vid_fs_visible) {
                render_vid_fs_btn(app);
                screen_flush_context(app->screen_ctx, 0);
            }
        }
    }
    return G_SOURCE_REMOVE;
}

static void init_fs_exit_overlay(struct al_app *app)
{
    if (!app || !app->screen_ctx)
        return;

    double s = app->ui_scale;
    int margin = (int)(14.0 * s + 0.5);
    int usage = SCREEN_USAGE_WRITE | SCREEN_USAGE_NATIVE |
                (is_bb10_os() ? SCREEN_USAGE_ROTATION : 0);
    int format = SCREEN_FORMAT_RGBA8888;
    int transp = SCREEN_TRANSPARENCY_SOURCE_OVER;
    int zorder = 10;
    int sens = SCREEN_SENSITIVITY_NEVER;
    int vis = 0;

    /* 1. Top-right fullscreen "X Exit" pill */
    if (!app->fs_btn_win) {
        int bw = (int)(106.0 * s + 0.5);
        int bh = (int)(42.0 * s + 0.5);
        app->fs_btn_w = bw;
        app->fs_btn_h = bh;
        app->fs_btn_x = app->screen_w - bw - margin;
        app->fs_btn_y = margin;

        if (screen_create_window_type(&app->fs_btn_win, app->screen_ctx, SCREEN_CHILD_WINDOW) == 0) {
            screen_join_window_group(app->fs_btn_win, app->group_name);
            int pos[2] = { app->fs_btn_x, app->fs_btn_y };
            int size[2] = { bw, bh };
            screen_set_window_property_iv(app->fs_btn_win, SCREEN_PROPERTY_USAGE, &usage);
            screen_set_window_property_iv(app->fs_btn_win, SCREEN_PROPERTY_FORMAT, &format);
            screen_set_window_property_iv(app->fs_btn_win, SCREEN_PROPERTY_TRANSPARENCY, &transp);
            screen_set_window_property_iv(app->fs_btn_win, SCREEN_PROPERTY_ZORDER, &zorder);
            screen_set_window_property_iv(app->fs_btn_win, SCREEN_PROPERTY_SENSITIVITY, &sens);
            screen_set_window_property_iv(app->fs_btn_win, SCREEN_PROPERTY_VISIBLE, &vis);
            screen_set_window_property_iv(app->fs_btn_win, SCREEN_PROPERTY_POSITION, pos);
            screen_set_window_property_iv(app->fs_btn_win, SCREEN_PROPERTY_SIZE, size);
            screen_set_window_property_iv(app->fs_btn_win, SCREEN_PROPERTY_BUFFER_SIZE, size);
            if (screen_create_window_buffers(app->fs_btn_win, 2) == 0 ||
                screen_create_window_buffers(app->fs_btn_win, 1) == 0)
                render_fs_exit_btn(app);
            else {
                screen_destroy_window(app->fs_btn_win);
                app->fs_btn_win = NULL;
            }
        }
    }

    /* 2. Bottom fullscreen playback control bar (single allocation at max screen width) */
    if (!app->fs_ctrl_win) {
        int max_w = app->native_w > app->native_h ? app->native_w : app->native_h;
        if (max_w < app->screen_w) max_w = app->screen_w;
        int ch = (int)(84.0 * s + 0.5);
        app->fs_ctrl_buf_w = max_w;
        app->fs_ctrl_h = ch;
        app->fs_scrub_row_h = (int)(36.0 * s + 0.5);
        app->fs_ctrl_active_btn = -1;
        app->last_ctrl_sec = -1;
        app->last_ctrl_dur = -1;

        if (screen_create_window_type(&app->fs_ctrl_win, app->screen_ctx, SCREEN_CHILD_WINDOW) == 0) {
            screen_join_window_group(app->fs_ctrl_win, app->group_name);
            int pos[2] = { 0, app->screen_h - ch };
            int size[2] = { app->screen_w, ch };
            int bsize[2] = { max_w, ch };
            int src_pos[2] = { 0, 0 };
            screen_set_window_property_iv(app->fs_ctrl_win, SCREEN_PROPERTY_USAGE, &usage);
            screen_set_window_property_iv(app->fs_ctrl_win, SCREEN_PROPERTY_FORMAT, &format);
            screen_set_window_property_iv(app->fs_ctrl_win, SCREEN_PROPERTY_TRANSPARENCY, &transp);
            screen_set_window_property_iv(app->fs_ctrl_win, SCREEN_PROPERTY_ZORDER, &zorder);
            screen_set_window_property_iv(app->fs_ctrl_win, SCREEN_PROPERTY_SENSITIVITY, &sens);
            screen_set_window_property_iv(app->fs_ctrl_win, SCREEN_PROPERTY_VISIBLE, &vis);
            screen_set_window_property_iv(app->fs_ctrl_win, SCREEN_PROPERTY_POSITION, pos);
            screen_set_window_property_iv(app->fs_ctrl_win, SCREEN_PROPERTY_SIZE, size);
            screen_set_window_property_iv(app->fs_ctrl_win, SCREEN_PROPERTY_SOURCE_POSITION, src_pos);
            screen_set_window_property_iv(app->fs_ctrl_win, SCREEN_PROPERTY_SOURCE_SIZE, size);
            screen_set_window_property_iv(app->fs_ctrl_win, SCREEN_PROPERTY_BUFFER_SIZE, bsize);
            if (screen_create_window_buffers(app->fs_ctrl_win, 2) == 0 ||
                screen_create_window_buffers(app->fs_ctrl_win, 1) == 0)
                render_fs_ctrl_bar(app);
            else {
                screen_destroy_window(app->fs_ctrl_win);
                app->fs_ctrl_win = NULL;
            }
        }
    }

    /* 3. Bottom-right inline "[ Fullscreen ]" floating pill */
    if (!app->vid_fs_win) {
        int vw = (int)(124.0 * s + 0.5);
        int vh = (int)(42.0 * s + 0.5);
        app->vid_fs_w = vw;
        app->vid_fs_h = vh;
        app->vid_fs_x = app->screen_w - vw - margin;
        app->vid_fs_y = app->screen_h - vh - margin;

        if (screen_create_window_type(&app->vid_fs_win, app->screen_ctx, SCREEN_CHILD_WINDOW) == 0) {
            screen_join_window_group(app->vid_fs_win, app->group_name);
            int pos[2] = { app->vid_fs_x, app->vid_fs_y };
            int size[2] = { vw, vh };
            screen_set_window_property_iv(app->vid_fs_win, SCREEN_PROPERTY_USAGE, &usage);
            screen_set_window_property_iv(app->vid_fs_win, SCREEN_PROPERTY_FORMAT, &format);
            screen_set_window_property_iv(app->vid_fs_win, SCREEN_PROPERTY_TRANSPARENCY, &transp);
            screen_set_window_property_iv(app->vid_fs_win, SCREEN_PROPERTY_ZORDER, &zorder);
            screen_set_window_property_iv(app->vid_fs_win, SCREEN_PROPERTY_SENSITIVITY, &sens);
            screen_set_window_property_iv(app->vid_fs_win, SCREEN_PROPERTY_VISIBLE, &vis);
            screen_set_window_property_iv(app->vid_fs_win, SCREEN_PROPERTY_POSITION, pos);
            screen_set_window_property_iv(app->vid_fs_win, SCREEN_PROPERTY_SIZE, size);
            screen_set_window_property_iv(app->vid_fs_win, SCREEN_PROPERTY_BUFFER_SIZE, size);
            if (screen_create_window_buffers(app->vid_fs_win, 2) == 0 ||
                screen_create_window_buffers(app->vid_fs_win, 1) == 0)
                render_vid_fs_btn(app);
            else {
                screen_destroy_window(app->vid_fs_win);
                app->vid_fs_win = NULL;
            }
        }
    }

    screen_flush_context(app->screen_ctx, 0);
}

static void on_al_media_message(WebKitUserContentManager *ucm,
                                WebKitJavascriptResult *res,
                                gpointer user_data)
{
    (void)ucm;
    struct al_app *app = (struct al_app *)user_data;
    if (!app || !res)
        return;
    JSCValue *val = webkit_javascript_result_get_js_value(res);
    if (!val || !jsc_value_is_string(val))
        return;
    gchar *str = jsc_value_to_string(val);
    if (!str)
        return;

    int vis = 0, paused = 1, muted = 0;
    double ct = 0.0, dur = 0.0;
    if (sscanf(str, "%d|%d|%d|%lf|%lf", &vis, &paused, &muted, &ct, &dur) >= 3) {
        app->vid_has_visible = (vis != 0);
        app->vid_paused = (paused != 0);
        app->vid_muted = (muted != 0);
        if (!app->fs_scrub_active) {
            app->vid_time = ct;
            app->vid_duration = dur;
        }
        update_vid_fs_visibility(app);
        if (app->in_fullscreen && app->fs_btn_visible && !app->fs_scrub_active) {
            int cur_s = (int)(app->vid_time + 0.5);
            int dur_s = (int)(app->vid_duration + 0.5);
            if (cur_s != app->last_ctrl_sec || dur_s != app->last_ctrl_dur ||
                app->vid_paused != app->last_ctrl_paused ||
                app->vid_muted != app->last_ctrl_muted) {
                app->last_ctrl_sec = cur_s;
                app->last_ctrl_dur = dur_s;
                app->last_ctrl_paused = app->vid_paused;
                app->last_ctrl_muted = app->vid_muted;
                render_fs_ctrl_bar(app);
                screen_flush_context(app->screen_ctx, 0);
            }
        }
    }
    g_free(str);
}

static void run_media_cmd(struct al_app *app, const char *cmd, double val)
{
    if (!app || !app->web_view || !cmd)
        return;
    char js[160];
    snprintf(js, sizeof(js),
             "try{if(window.__alMediaCmd)window.__alMediaCmd('%s',%.2f);}catch(e){}",
             cmd, val);
    webkit_web_view_run_javascript(app->web_view, js, NULL, NULL, NULL);
}

static void render_top_bar(struct al_app *app);

static bool on_wpe_fullscreen(void *userdata, bool enable)
{
    struct al_app *app = (struct al_app *)userdata;
    if (!app || !app->wpe_backend)
        return false;
    if (app->in_fullscreen == enable)
        return true;
    app->in_fullscreen = enable;
    app->fs_transition_busy = false;
    app->vid_fs_pressed = false;
    app->fs_btn_pressed = false;
    /* Short post-transition tap cooldown so an impatient second tap during
     * enter/exit fullscreen cannot hit Play/Pause or a YouTube card underneath. */
    app->fs_touch_lockout_until_us = g_get_monotonic_time() + 450000;
    if (enable) {
        if (app->fs_exit_fallback_timer_id) {
            g_source_remove(app->fs_exit_fallback_timer_id);
            app->fs_exit_fallback_timer_id = 0;
        }
        int idle_mode = SCREEN_IDLE_MODE_KEEP_AWAKE;
        if (app->win)
            screen_set_window_property_iv(app->win, SCREEN_PROPERTY_IDLE_MODE, &idle_mode);
        app->editing_url = false;
        virtualkeyboard_hide();
        app->fs_scrub_active = false;
        app->last_ctrl_sec = -1;
        update_vid_fs_visibility(app);
        al_wpe_view_set_geometry(app->wpe_backend, 0, 0,
                                 (uint32_t)app->screen_w, (uint32_t)app->screen_h);
        if (app->web_view)
            webkit_web_view_set_zoom_level(app->web_view, 1.0);
        show_fs_btn_briefly(app);
        g_idle_add(finish_enter_fs_cb, app);
    } else {
        if (app->fs_exit_fallback_timer_id) {
            g_source_remove(app->fs_exit_fallback_timer_id);
            app->fs_exit_fallback_timer_id = 0;
        }
        int idle_mode = SCREEN_IDLE_MODE_NORMAL;
        if (app->win)
            screen_set_window_property_iv(app->win, SCREEN_PROPERTY_IDLE_MODE, &idle_mode);
        if (app->fs_btn_timer_id) {
            g_source_remove(app->fs_btn_timer_id);
            app->fs_btn_timer_id = 0;
        }
        app->fs_scrub_active = false;
        app->fs_btn_pressed = false;
        app->fs_ctrl_active_btn = -1;
        set_fs_btn_visible(app, false);
        al_wpe_view_set_geometry(app->wpe_backend, 0, app->top_bar_h,
                                 (uint32_t)app->screen_w,
                                 (uint32_t)(app->screen_h - app->top_bar_h));
        apply_view_mode(app);
        app->bg_cleared = false;
        app->bar_dirty = true;
        render_top_bar(app);
        update_vid_fs_visibility(app);
        screen_flush_context(app->screen_ctx, 0);
        g_idle_add(finish_exit_fs_cb, app);
    }
    fprintf(stderr, "[al-browser] fullscreen=%d geom=%dx%d\n",
            enable ? 1 : 0, app->screen_w, enable ? app->screen_h : (app->screen_h - app->top_bar_h));
    return true;
}

void apply_view_mode(struct al_app *app)
{
    apply_view_mode_for_url(app, NULL);
}

void apply_settings_live(struct al_app *app)
{
    if (app->web_view) {
        WebKitSettings *s = webkit_web_view_get_settings(app->web_view);
        if (s)
            webkit_settings_set_enable_javascript(s, app->cfg.javascript ? TRUE : FALSE);
    }
    if (app->web_ctx) {
        WebKitCookieManager *cm = webkit_web_context_get_cookie_manager(app->web_ctx);
        if (cm) {
            WebKitCookieAcceptPolicy pol = WEBKIT_COOKIE_POLICY_ACCEPT_NO_THIRD_PARTY;
            if (app->cfg.cookie_policy == AL_COOKIE_ALL)
                pol = WEBKIT_COOKIE_POLICY_ACCEPT_ALWAYS;
            else if (app->cfg.cookie_policy == AL_COOKIE_NEVER)
                pol = WEBKIT_COOKIE_POLICY_ACCEPT_NEVER;
            webkit_cookie_manager_set_accept_policy(cm, pol);
        }
    }
    if (!app->cfg.allow_gps && app->geo_active) {
        geolocation_stop_events(0);
        app->geo_active = false;
    }
    al_content_apply(app);
    apply_view_mode(app);
}

void halt_current_page(struct al_app *app, bool jettison_dom)
{
    if (!app->web_view)
        return;
    webkit_web_view_stop_loading(app->web_view);
    app->is_loading = false;
    app->progress = 0.0;
    app->reader_active = false;

    if (jettison_dom) {
        webkit_web_view_run_javascript(
            app->web_view,
            "try{window.stop();for(var i=1;i<2048;i++){clearTimeout(i);clearInterval(i);}"
            "if(document.body)document.body.innerHTML='';}catch(e){}",
            NULL, NULL, NULL);
        if (app->web_ctx)
            webkit_web_context_clear_cache(app->web_ctx);
    } else {
        webkit_web_view_run_javascript(
            app->web_view,
            "try{window.stop();for(var i=1;i<2048;i++){clearTimeout(i);clearInterval(i);}}catch(e){}",
            NULL, NULL, NULL);
    }
    app->bar_dirty = true;
}

static void sync_active_tab_meta(struct al_app *app)
{
    if (app->active_tab < 0 || app->active_tab >= app->tab_count)
        return;
    struct al_tab *t = &app->tabs[app->active_tab];
    if (app->url_buf[0])
        g_strlcpy(t->url, app->url_buf, sizeof(t->url));
    if (app->title_buf[0])
        g_strlcpy(t->title, app->title_buf, sizeof(t->title));
    t->desktop_mode = app->desktop_mode;
}

static void apply_mode_for_target(struct al_app *app, const char *url, bool use_tab_fallback, bool tab_mode)
{
    bool site_desktop = false;
    if (al_site_lookup_desktop(app, url, &site_desktop))
        app->desktop_mode = site_desktop;
    else if (use_tab_fallback)
        app->desktop_mode = tab_mode;
    else
        app->desktop_mode = app->cfg.default_desktop;
    apply_view_mode_for_url(app, url);
}

void load_al_page(struct al_app *app, const char *page_url)
{
    if (app->in_fullscreen)
        on_wpe_fullscreen(app, false);
    app->editing_url = false;
    app->reader_active = false;
    virtualkeyboard_hide();
    halt_current_page(app, true);
    g_strlcpy(app->url_buf, page_url, sizeof(app->url_buf));
    if (strcmp(page_url, "al://home") == 0) {
        g_strlcpy(app->title_buf, "Home", sizeof(app->title_buf));
        sync_active_tab_meta(app);
        al_tabs_save(app);
    }
    webkit_web_view_set_zoom_level(app->web_view, is_bb10_os() ? app->ui_scale : 1.0);
    char *html = al_pages_render_html(app, page_url);
    webkit_web_view_load_html(app->web_view, html, page_url);
    g_free(html);
    app->bar_dirty = true;
}

void navigate_to_url(struct al_app *app, const char *url)
{
    if (!url || !url[0])
        return;
    if (strncmp(url, "al://", 5) == 0) {
        load_al_page(app, url);
        return;
    }
    app->editing_url = false;
    app->reader_active = false;
    virtualkeyboard_hide();
    halt_current_page(app, true);
    apply_mode_for_target(app, url, false, app->cfg.default_desktop);
    g_strlcpy(app->url_buf, url, sizeof(app->url_buf));
    g_strlcpy(app->title_buf, url, sizeof(app->title_buf));
    if (app->active_tab >= 0 && app->active_tab < app->tab_count) {
        app->tabs[app->active_tab].scroll_y = 0;
        sync_active_tab_meta(app);
        al_tabs_save(app);
    }
    webkit_web_view_load_uri(app->web_view, url);
    app->bar_dirty = true;
}

void navigate_to_text(struct al_app *app, const char *raw)
{
    while (*raw && isspace((unsigned char)*raw))
        raw++;
    if (!*raw) {
        app->editing_url = false;
        virtualkeyboard_hide();
        app->bar_dirty = true;
        return;
    }

    char target[1280];
    if (strstr(raw, "://") != NULL || strncmp(raw, "about:", 6) == 0) {
        snprintf(target, sizeof(target), "%s", raw);
    } else if (strchr(raw, ' ') == NULL && strchr(raw, '.') != NULL) {
        snprintf(target, sizeof(target), "https://%s", raw);
    } else {
        gchar *escaped = g_uri_escape_string(raw, NULL, FALSE);
        const char *q = escaped ? escaped : raw;
        if (app->cfg.search_engine == AL_SEARCH_GOOGLE)
            snprintf(target, sizeof(target), "https://www.google.com/search?q=%s", q);
        else
            snprintf(target, sizeof(target), "https://lite.duckduckgo.com/lite/?q=%s", q);
        g_free(escaped);
    }
    navigate_to_url(app, target);
}

/* ---------- Zero-RAM Frozen Tab Switching ---------- */

static void finish_tab_switch(struct al_app *app, int index)
{
    app->switching_tab = false;
    if (index < 0 || index >= app->tab_count)
        return;
    app->active_tab = index;
    struct al_tab *t = &app->tabs[index];
    app->pending_scroll_y = t->scroll_y;
    al_tabs_save(app);

    if (strncmp(t->url, "al://", 5) == 0) {
        load_al_page(app, t->url);
        return;
    }
    app->editing_url = false;
    app->reader_active = false;
    virtualkeyboard_hide();
    halt_current_page(app, true);
    apply_mode_for_target(app, t->url, true, t->desktop_mode);
    g_strlcpy(app->url_buf, t->url, sizeof(app->url_buf));
    g_strlcpy(app->title_buf, t->title, sizeof(app->title_buf));
    webkit_web_view_load_uri(app->web_view, t->url);
    app->bar_dirty = true;
}

static void on_scroll_captured(GObject *obj, GAsyncResult *res, gpointer user_data)
{
    struct al_app *app = (struct al_app *)user_data;
    GError *err = NULL;
    WebKitJavascriptResult *js = webkit_web_view_run_javascript_finish(WEBKIT_WEB_VIEW(obj), res, &err);
    if (err) {
        g_error_free(err);
    } else if (js) {
        JSCValue *v = webkit_javascript_result_get_js_value(js);
        if (v && jsc_value_is_number(v) && app->active_tab >= 0 && app->active_tab < app->tab_count) {
            int sy = jsc_value_to_int32(v);
            app->tabs[app->active_tab].scroll_y = sy > 0 ? sy : 0;
        }
        webkit_javascript_result_unref(js);
    }
    int target = app->pending_switch_tab;
    if (target >= 0) {
        app->pending_switch_tab = -1;
        finish_tab_switch(app, target);
    }
}

void switch_to_tab(struct al_app *app, int index)
{
    if (index < 0 || index >= app->tab_count)
        return;
    const char *cur = webkit_web_view_get_uri(app->web_view);
    if (cur && strncmp(cur, "http", 4) == 0 && !app->switching_tab) {
        app->switching_tab = true;
        app->pending_switch_tab = index;
        webkit_web_view_run_javascript(app->web_view, "Math.round(window.scrollY||0)",
                                       NULL, on_scroll_captured, app);
        return;
    }
    finish_tab_switch(app, index);
}

int create_new_tab(struct al_app *app, const char *url, bool make_active)
{
    if (app->tab_count >= AL_MAX_TABS)
        return -1;
    int idx = app->tab_count++;
    g_strlcpy(app->tabs[idx].url, (url && url[0]) ? url : "al://home", sizeof(app->tabs[0].url));
    g_strlcpy(app->tabs[idx].title, strcmp(app->tabs[idx].url, "al://home") == 0 ? "Home" : app->tabs[idx].url,
              sizeof(app->tabs[0].title));
    app->tabs[idx].scroll_y = 0;
    app->tabs[idx].desktop_mode = app->cfg.default_desktop;
    al_tabs_save(app);
    if (make_active)
        finish_tab_switch(app, idx);
    app->bar_dirty = true;
    return idx;
}

void close_tab_at(struct al_app *app, int index)
{
    if (index < 0 || index >= app->tab_count)
        return;
    if (app->tab_count == 1) {
        g_strlcpy(app->tabs[0].url, "al://home", sizeof(app->tabs[0].url));
        g_strlcpy(app->tabs[0].title, "Home", sizeof(app->tabs[0].title));
        app->tabs[0].scroll_y = 0;
        app->active_tab = 0;
        al_tabs_save(app);
        return;
    }
    memmove(&app->tabs[index], &app->tabs[index + 1],
            sizeof(app->tabs[0]) * (size_t)(app->tab_count - index - 1));
    app->tab_count--;
    if (app->active_tab >= app->tab_count)
        app->active_tab = app->tab_count - 1;
    else if (app->active_tab > index)
        app->active_tab--;
    al_tabs_save(app);
    app->bar_dirty = true;
}

void close_other_tabs(struct al_app *app)
{
    if (app->tab_count <= 1)
        return;
    struct al_tab keep = app->tabs[app->active_tab];
    app->tabs[0] = keep;
    app->tab_count = 1;
    app->active_tab = 0;
    al_tabs_save(app);
    app->bar_dirty = true;
}

void toggle_reader_mode(struct al_app *app)
{
    if (!app->web_view)
        return;
    const char *uri = webkit_web_view_get_uri(app->web_view);
    if (!uri || strncmp(uri, "http", 4) != 0)
        return;
    if (app->reader_active) {
        app->reader_active = false;
        halt_current_page(app, true);
        webkit_web_view_load_uri(app->web_view, uri);
    } else {
        app->reader_active = true;
        webkit_web_view_run_javascript(app->web_view, al_reader_mode_script(), NULL, NULL, NULL);
    }
    app->bar_dirty = true;
}

/* ---------- Cairo Top Bar Renderer ---------- */

enum al_btn_icon {
    ICON_BACK = 0,
    ICON_FORWARD = 1,
    ICON_REFRESH = 2,
    ICON_STOP = 3,
    ICON_HOME = 4,
    ICON_MOBILE = 5,
    ICON_DESKTOP = 6,
    ICON_TABS = 7,
    ICON_STAR = 8,
    ICON_READER = 9,
};

static void draw_button(cairo_t *cr, struct al_app *app, int x, int w,
                        enum al_btn_icon icon, bool enabled, bool pressed, bool highlight)
{
    double s = app->ui_scale;
    double pad_x = 3.0 * s;
    double pad_y = 6.0 * s;

    if (pressed && enabled)
        cairo_set_source_rgb(cr, 0.96, 0.62, 0.15);
    else if (highlight)
        cairo_set_source_rgb(cr, 0.16, 0.28, 0.48);
    else
        cairo_set_source_rgb(cr, enabled ? 0.20 : 0.13, enabled ? 0.25 : 0.16, enabled ? 0.33 : 0.21);
    cairo_rectangle(cr, x + pad_x, pad_y, w - 2.0 * pad_x, app->top_bar_h - 2.0 * pad_y);
    cairo_fill(cr);

    if (pressed && enabled)
        cairo_set_source_rgb(cr, 0.05, 0.07, 0.11);
    else if (icon == ICON_MOBILE)
        cairo_set_source_rgb(cr, 0.45, 0.72, 0.98);
    else if (icon == ICON_DESKTOP || (icon == ICON_STAR && highlight) || (icon == ICON_READER && highlight))
        cairo_set_source_rgb(cr, 0.96, 0.62, 0.15);
    else
        cairo_set_source_rgb(cr, enabled ? 0.95 : 0.45, enabled ? 0.96 : 0.48, enabled ? 0.98 : 0.52);

    double cx = x + w / 2.0;
    double cy = app->top_bar_h / 2.0;
    cairo_save(cr);
    cairo_set_line_width(cr, 2.2 * s);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    switch (icon) {
    case ICON_BACK:
        cairo_move_to(cr, cx + 6.5 * s, cy);
        cairo_line_to(cr, cx - 5.5 * s, cy);
        cairo_move_to(cr, cx - 0.5 * s, cy - 5.5 * s);
        cairo_line_to(cr, cx - 6.0 * s, cy);
        cairo_line_to(cr, cx - 0.5 * s, cy + 5.5 * s);
        cairo_stroke(cr);
        break;
    case ICON_FORWARD:
        cairo_move_to(cr, cx - 6.5 * s, cy);
        cairo_line_to(cr, cx + 5.5 * s, cy);
        cairo_move_to(cr, cx + 0.5 * s, cy - 5.5 * s);
        cairo_line_to(cr, cx + 6.0 * s, cy);
        cairo_line_to(cr, cx + 0.5 * s, cy + 5.5 * s);
        cairo_stroke(cr);
        break;
    case ICON_REFRESH: {
        double r = 7.2 * s;
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, r, 0.65, 5.45);
        cairo_stroke(cr);
        double ax = cx + r * 0.672;
        double ay = cy - r * 0.741;
        cairo_move_to(cr, ax - 5.0 * s, ay - 0.8 * s);
        cairo_line_to(cr, ax + 1.0 * s, ay + 0.8 * s);
        cairo_line_to(cr, ax - 0.8 * s, ay - 5.0 * s);
        cairo_close_path(cr);
        cairo_fill(cr);
        break;
    }
    case ICON_STOP:
        cairo_move_to(cr, cx - 5.8 * s, cy - 5.8 * s);
        cairo_line_to(cr, cx + 5.8 * s, cy + 5.8 * s);
        cairo_move_to(cr, cx + 5.8 * s, cy - 5.8 * s);
        cairo_line_to(cr, cx - 5.8 * s, cy + 5.8 * s);
        cairo_stroke(cr);
        break;
    case ICON_HOME:
        cairo_move_to(cr, cx - 8.8 * s, cy - 0.5 * s);
        cairo_line_to(cr, cx, cy - 8.5 * s);
        cairo_line_to(cr, cx + 8.8 * s, cy - 0.5 * s);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - 6.0 * s, cy - 1.0 * s);
        cairo_line_to(cr, cx - 6.0 * s, cy + 8.0 * s);
        cairo_line_to(cr, cx + 6.0 * s, cy + 8.0 * s);
        cairo_line_to(cr, cx + 6.0 * s, cy - 1.0 * s);
        cairo_stroke(cr);
        break;
    case ICON_MOBILE:
        cairo_rectangle(cr, cx - 5.0 * s, cy - 8.5 * s, 10.0 * s, 17.0 * s);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - 1.5 * s, cy + 5.5 * s);
        cairo_line_to(cr, cx + 1.5 * s, cy + 5.5 * s);
        cairo_stroke(cr);
        break;
    case ICON_DESKTOP:
        cairo_rectangle(cr, cx - 8.5 * s, cy - 7.5 * s, 17.0 * s, 11.5 * s);
        cairo_stroke(cr);
        cairo_move_to(cr, cx, cy + 4.0 * s);
        cairo_line_to(cr, cx, cy + 8.0 * s);
        cairo_move_to(cr, cx - 4.5 * s, cy + 8.0 * s);
        cairo_line_to(cr, cx + 4.5 * s, cy + 8.0 * s);
        cairo_stroke(cr);
        break;
    case ICON_TABS: {
        double b = 7.5 * s;
        cairo_rectangle(cr, cx - b, cy - b, b * 2.0, b * 2.0);
        cairo_stroke(cr);
        char nb[8];
        snprintf(nb, sizeof(nb), "%d", app->tab_count);
        cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 11.5 * s);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, nb, &ext);
        cairo_move_to(cr, cx - ext.width / 2.0 - ext.x_bearing, cy + ext.height / 2.0);
        cairo_show_text(cr, nb);
        break;
    }
    case ICON_STAR: {
        double r_out = 8.5 * s, r_in = 3.6 * s;
        for (int i = 0; i < 10; i++) {
            double ang = -1.5707963 + i * 0.6283185;
            double r = (i % 2 == 0) ? r_out : r_in;
            double px = cx + r * cos(ang);
            double py = cy + r * sin(ang);
            if (i == 0) cairo_move_to(cr, px, py);
            else        cairo_line_to(cr, px, py);
        }
        cairo_close_path(cr);
        if (highlight) cairo_fill(cr);
        else           cairo_stroke(cr);
        break;
    }
    case ICON_READER:
        /* Three horizontal text lines icon */
        cairo_move_to(cr, cx - 7.5 * s, cy - 5.5 * s);
        cairo_line_to(cr, cx + 7.5 * s, cy - 5.5 * s);
        cairo_move_to(cr, cx - 7.5 * s, cy);
        cairo_line_to(cr, cx + 7.5 * s, cy);
        cairo_move_to(cr, cx - 7.5 * s, cy + 5.5 * s);
        cairo_line_to(cr, cx + 3.5 * s, cy + 5.5 * s);
        cairo_stroke(cr);
        break;
    }

    cairo_restore(cr);
}

static void render_top_bar(struct al_app *app)
{
    if (app->in_fullscreen && app->bg_cleared)
        return;
    screen_buffer_t buf = NULL;
    if (screen_get_window_property_pv(app->win, SCREEN_PROPERTY_RENDER_BUFFERS, (void **)&buf) != 0 || !buf)
        return;

    void *ptr = NULL;
    int stride = 0;
    screen_get_buffer_property_pv(buf, SCREEN_PROPERTY_POINTER, &ptr);
    screen_get_buffer_property_iv(buf, SCREEN_PROPERTY_STRIDE, &stride);
    if (!ptr || stride <= 0)
        return;

    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        (unsigned char *)ptr, CAIRO_FORMAT_ARGB32, app->screen_w, app->screen_h, stride);
    cairo_t *cr = cairo_create(surf);

    if (app->in_fullscreen) {
        /* Keep app->win realized and freshly posted after orientation buffer
         * recreation or Active Frame restore so BB10 navigator never detaches
         * the display layer or stalls hdcovers_wait_for_post for 6 seconds. */
        cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
        cairo_rectangle(cr, 0, 0, app->screen_w, app->screen_h);
        cairo_fill(cr);
        cairo_destroy(cr);
        cairo_surface_destroy(surf);
        int full[4] = { 0, 0, app->screen_w, app->screen_h };
        screen_post_window(app->win, buf, 1, full, 0);
        app->bg_cleared = true;
        app->bar_dirty = false;
        return;
    }

    double s = app->ui_scale;
    double pad_y = 6.0 * s;

    if (!app->bg_cleared) {
        cairo_set_source_rgb(cr, 0.067, 0.094, 0.153);
        cairo_rectangle(cr, 0, 0, app->screen_w, app->screen_h);
        cairo_fill(cr);
    }

    cairo_set_source_rgb(cr, 0.09, 0.12, 0.18);
    cairo_rectangle(cr, 0, 0, app->screen_w, app->top_bar_h);
    cairo_fill(cr);

    cairo_set_source_rgb(cr, 0.22, 0.28, 0.38);
    cairo_rectangle(cr, 0, app->top_bar_h - 1, app->screen_w, 1);
    cairo_fill(cr);

    bool is_http = (strncmp(app->url_buf, "http://", 7) == 0 || strncmp(app->url_buf, "https://", 8) == 0);
    bool is_starred = is_http && (al_bookmark_find(app, app->url_buf) >= 0);

    draw_button(cr, app, 0, app->btn_w, ICON_BACK, app->can_back, app->active_btn == 0, false);
    draw_button(cr, app, app->btn_w, app->btn_w, ICON_FORWARD, app->can_forward, app->active_btn == 1, false);
    draw_button(cr, app, app->btn_w * 2, app->btn_w,
                app->is_loading ? ICON_STOP : ICON_REFRESH, true, app->active_btn == 2, false);

    draw_button(cr, app, app->reader_x, app->btn_w, ICON_READER, is_http,
                app->active_btn == 7, app->reader_active);
    draw_button(cr, app, app->star_x, app->btn_w, ICON_STAR, is_http,
                app->active_btn == 6, is_starred);
    draw_button(cr, app, app->tabs_x, app->btn_w, ICON_TABS, true,
                app->active_btn == 5, strncmp(app->url_buf, "al://tabs", 9) == 0);
    draw_button(cr, app, app->mode_x, app->btn_w,
                app->desktop_mode ? ICON_DESKTOP : ICON_MOBILE, true, app->active_btn == 4, false);
    draw_button(cr, app, app->home_x, app->btn_w, ICON_HOME, true,
                app->active_btn == 3, strncmp(app->url_buf, "al://home", 9) == 0);

    /* URL box */
    cairo_set_source_rgb(cr, 0.05, 0.07, 0.11);
    cairo_rectangle(cr, app->url_x, pad_y, app->url_w, app->top_bar_h - 2.0 * pad_y);
    cairo_fill(cr);

    if (app->editing_url)
        cairo_set_source_rgb(cr, 0.96, 0.62, 0.15);
    else
        cairo_set_source_rgb(cr, 0.25, 0.35, 0.50);
    cairo_set_line_width(cr, app->editing_url ? 2.5 * s : 1.0 * s);
    cairo_rectangle(cr, app->url_x + 0.5, pad_y + 0.5,
                    app->url_w - 1.0, app->top_bar_h - 2.0 * pad_y - 1.0);
    cairo_stroke(cr);

    if (app->is_loading && app->progress > 0.0 && app->progress < 1.0) {
        double ph = 3.0 * s;
        cairo_set_source_rgb(cr, 0.23, 0.51, 0.96);
        cairo_rectangle(cr, app->url_x + 2.0, app->top_bar_h - pad_y - ph,
                        (app->url_w - 4.0) * app->progress, ph);
        cairo_fill(cr);
    }

    cairo_save(cr);
    double tpad = 8.0 * s;
    cairo_rectangle(cr, app->url_x + tpad, pad_y, app->url_w - 2.0 * tpad, app->top_bar_h - 2.0 * pad_y);
    cairo_clip(cr);
    cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    double font_px = 16.5 * s;
    cairo_set_font_size(cr, font_px);
    cairo_set_source_rgb(cr, 0.94, 0.96, 0.99);

    const char *text = app->editing_url ? app->edit_buf : app->url_buf;
    char display[1030];
    if (app->editing_url)
        snprintf(display, sizeof(display), "%s|", text);
    else
        snprintf(display, sizeof(display), "%s", text);
    cairo_move_to(cr, app->url_x + tpad + 2.0, app->top_bar_h / 2.0 + font_px * 0.34);
    cairo_show_text(cr, display);
    cairo_restore(cr);

    cairo_destroy(cr);
    cairo_surface_destroy(surf);

    if (!app->bg_cleared) {
        int full[4] = { 0, 0, app->screen_w, app->screen_h };
        screen_post_window(app->win, buf, 1, full, 0);
        app->bg_cleared = true;
    } else {
        int dirty[4] = { 0, 0, app->screen_w, app->top_bar_h };
        screen_post_window(app->win, buf, 1, dirty, 0);
    }
    app->bar_dirty = false;
}

/* ---------- WebKit Input Method Context (Page Virtual Keyboard) ---------- */

typedef struct {
    WebKitInputMethodContext parent;
    struct al_app *app;
} AlImContext;

typedef struct {
    WebKitInputMethodContextClass parent_class;
} AlImContextClass;

G_DEFINE_TYPE(AlImContext, al_im_context, WEBKIT_TYPE_INPUT_METHOD_CONTEXT)

static void al_im_focus_in(WebKitInputMethodContext *context)
{
    AlImContext *self = (AlImContext *)context;
    if (self->app && self->app->editing_url)
        return;
    virtualkeyboard_layout_t layout = VIRTUALKEYBOARD_LAYOUT_WEB;
    switch (webkit_input_method_context_get_input_purpose(context)) {
    case WEBKIT_INPUT_PURPOSE_URL:    layout = VIRTUALKEYBOARD_LAYOUT_URL; break;
    case WEBKIT_INPUT_PURPOSE_EMAIL:  layout = VIRTUALKEYBOARD_LAYOUT_EMAIL; break;
    case WEBKIT_INPUT_PURPOSE_PHONE:  layout = VIRTUALKEYBOARD_LAYOUT_PHONE; break;
    case WEBKIT_INPUT_PURPOSE_DIGITS:
    case WEBKIT_INPUT_PURPOSE_NUMBER: layout = VIRTUALKEYBOARD_LAYOUT_NUM_PUNC; break;
    default: break;
    }
    virtualkeyboard_change_options(layout, VIRTUALKEYBOARD_ENTER_DEFAULT);
    virtualkeyboard_show();
}

static void al_im_focus_out(WebKitInputMethodContext *context)
{
    AlImContext *self = (AlImContext *)context;
    if (self->app && !self->app->editing_url)
        virtualkeyboard_hide();
}

static void al_im_context_init(AlImContext *self)
{
    (void)self;
}

static void al_im_context_class_init(AlImContextClass *klass)
{
    WebKitInputMethodContextClass *im_class = WEBKIT_INPUT_METHOD_CONTEXT_CLASS(klass);
    im_class->notify_focus_in = al_im_focus_in;
    im_class->notify_focus_out = al_im_focus_out;
}

/* ---------- BPS Geolocation Bridge ---------- */

static gboolean on_geo_start(WebKitGeolocationManager *mgr, gpointer user_data)
{
    struct al_app *app = (struct al_app *)user_data;
    if (!app->cfg.allow_gps) {
        webkit_geolocation_manager_failed(mgr, "Geolocation disabled in AL Browser Settings");
        return FALSE;
    }
    geolocation_set_period(3);
    if (geolocation_request_events(0) == BPS_SUCCESS) {
        app->geo_active = true;
        fprintf(stderr, "[al-browser] BPS geolocation started\n");
    } else {
        webkit_geolocation_manager_failed(mgr, "BPS geolocation unavailable");
    }
    return TRUE;
}

static void on_geo_stop(WebKitGeolocationManager *mgr, gpointer user_data)
{
    (void)mgr;
    struct al_app *app = (struct al_app *)user_data;
    if (app->geo_active) {
        geolocation_stop_events(0);
        app->geo_active = false;
        fprintf(stderr, "[al-browser] BPS geolocation stopped\n");
    }
}

static gboolean on_permission_request(WebKitWebView *view,
                                      WebKitPermissionRequest *req,
                                      gpointer user_data)
{
    (void)view;
    struct al_app *app = (struct al_app *)user_data;
    if (WEBKIT_IS_GEOLOCATION_PERMISSION_REQUEST(req)) {
        if (app->cfg.allow_gps)
            webkit_permission_request_allow(req);
        else
            webkit_permission_request_deny(req);
        return TRUE;
    }
    if (WEBKIT_IS_USER_MEDIA_PERMISSION_REQUEST(req)) {
        if (app->cfg.allow_media)
            webkit_permission_request_allow(req);
        else
            webkit_permission_request_deny(req);
        return TRUE;
    }
    return FALSE;
}

/* ---------- WebKit Signals ---------- */

static void on_js_dump_done(GObject *obj, GAsyncResult *res, gpointer user_data)
{
    (void)user_data;
    GError *err = NULL;
    WebKitJavascriptResult *js = webkit_web_view_run_javascript_finish(WEBKIT_WEB_VIEW(obj), res, &err);
    if (err) {
        fprintf(stderr, "[al-browser] JS dump error: %s\n", err->message);
        g_error_free(err);
        return;
    }
    if (js) {
        JSCValue *val = webkit_javascript_result_get_js_value(js);
        if (val && jsc_value_is_string(val)) {
            gchar *s = jsc_value_to_string(val);
            fprintf(stderr, "[al-browser] PAGE TEXT:\n%s\n--- END PAGE TEXT ---\n", s ? s : "");
            g_free(s);
        }
        webkit_javascript_result_unref(js);
    }
    fflush(stderr);
}

static gboolean delayed_js_dump_cb(gpointer user_data)
{
    WebKitWebView *view = WEBKIT_WEB_VIEW(user_data);
    webkit_web_view_run_javascript(
        view,
        "(function(){return (document.title||'') + '\\n' + (document.body ? document.body.innerText.slice(0,800) : '');})()",
        NULL, on_js_dump_done, NULL);
    return G_SOURCE_REMOVE;
}

static void on_load_changed(WebKitWebView *view, WebKitLoadEvent event, gpointer user_data)
{
    struct al_app *app = (struct al_app *)user_data;
    app->is_loading = (event != WEBKIT_LOAD_FINISHED);
    if (event == WEBKIT_LOAD_STARTED) {
        app->reader_active = false;
        app->vid_has_visible = false;
        app->vid_time = 0.0;
        app->vid_duration = 0.0;
        update_vid_fs_visibility(app);
        if (!app->editing_url)
            virtualkeyboard_hide();
    }
    app->can_back = webkit_web_view_can_go_back(view);
    app->can_forward = webkit_web_view_can_go_forward(view);
    const char *uri = webkit_web_view_get_uri(view);
    const char *title = webkit_web_view_get_title(view);
    if (uri && uri[0])
        g_strlcpy(app->url_buf, uri, sizeof(app->url_buf));
    if (title && title[0])
        g_strlcpy(app->title_buf, title, sizeof(app->title_buf));

    if (event == WEBKIT_LOAD_COMMITTED && uri && uri[0]) {
        if (strncmp(uri, "al://", 5) == 0) {
            webkit_web_view_set_zoom_level(view, is_bb10_os() ? app->ui_scale : 1.0);
        } else {
            bool site_desktop = false;
            if (al_site_lookup_desktop(app, uri, &site_desktop) && site_desktop != app->desktop_mode) {
                app->desktop_mode = site_desktop;
                apply_view_mode(app);
            } else {
                webkit_web_view_set_zoom_level(view, app->page_zoom);
            }
        }
    }

    if (event == WEBKIT_LOAD_FINISHED) {
        if (uri && strncmp(uri, "http", 4) == 0) {
            al_history_record(app, title, uri);
            sync_active_tab_meta(app);
            al_tabs_save(app);
        }
        if (app->pending_scroll_y > 0) {
            char js[96];
            snprintf(js, sizeof(js), "window.scrollTo(0, %d);", app->pending_scroll_y);
            app->pending_scroll_y = 0;
            webkit_web_view_run_javascript(view, js, NULL, NULL, NULL);
        }
        if (getenv("AL_DUMP") || getenv("PB_DUMP")) {
            const char *d = getenv("AL_DUMP_DELAY");
            if (!d) d = getenv("PB_DUMP_DELAY");
            int delay_s = d ? atoi(d) : 0;
            if (delay_s > 0)
                g_timeout_add_seconds((guint)delay_s, delayed_js_dump_cb, view);
            else
                delayed_js_dump_cb(view);
        }
    }

    fprintf(stderr, "[al-browser] load-changed event=%d uri=%s title=%s\n",
            (int)event, uri ? uri : "(null)", title ? title : "(null)");
    fflush(stderr);
    app->bar_dirty = true;
}

static gboolean on_load_failed(WebKitWebView *view, WebKitLoadEvent event,
                               const gchar *failing_uri, GError *error, gpointer user_data)
{
    (void)view; (void)user_data;
    fprintf(stderr, "[al-browser] load-failed event=%d uri=%s err=%s\n",
            (int)event, failing_uri ? failing_uri : "(null)",
            error ? error->message : "(null)");
    fflush(stderr);
    return FALSE;
}

static gboolean on_tls_error(WebKitWebView *view, const gchar *failing_uri,
                             GTlsCertificate *cert, GTlsCertificateFlags errors, gpointer user_data)
{
    (void)view; (void)cert; (void)user_data;
    fprintf(stderr, "[al-browser] load-failed-with-tls-errors uri=%s flags=0x%x\n",
            failing_uri ? failing_uri : "(null)", (unsigned)errors);
    fflush(stderr);
    return FALSE;
}

static void on_progress_changed(WebKitWebView *view, GParamSpec *pspec, gpointer user_data)
{
    (void)pspec;
    struct al_app *app = (struct al_app *)user_data;
    app->progress = webkit_web_view_get_estimated_load_progress(view);
    app->bar_dirty = true;
}

static void on_uri_changed(WebKitWebView *view, GParamSpec *pspec, gpointer user_data)
{
    (void)pspec;
    struct al_app *app = (struct al_app *)user_data;
    const char *uri = webkit_web_view_get_uri(view);
    if (uri && uri[0])
        g_strlcpy(app->url_buf, uri, sizeof(app->url_buf));
    app->can_back = webkit_web_view_can_go_back(view);
    app->can_forward = webkit_web_view_can_go_forward(view);
    app->bar_dirty = true;
}

static void on_title_changed(WebKitWebView *view, GParamSpec *pspec, gpointer user_data)
{
    (void)pspec;
    struct al_app *app = (struct al_app *)user_data;
    const char *title = webkit_web_view_get_title(view);
    if (title && title[0]) {
        g_strlcpy(app->title_buf, title, sizeof(app->title_buf));
        if (strncmp(app->url_buf, "http", 4) == 0)
            sync_active_tab_meta(app);
    }
}

static gboolean on_decide_policy(WebKitWebView *view,
                                 WebKitPolicyDecision *decision,
                                 WebKitPolicyDecisionType type,
                                 gpointer user_data)
{
    (void)view;
    struct al_app *app = (struct al_app *)user_data;
    if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION) {
        WebKitNavigationPolicyDecision *nav_dec = WEBKIT_NAVIGATION_POLICY_DECISION(decision);
        WebKitNavigationAction *act = webkit_navigation_policy_decision_get_navigation_action(nav_dec);
        WebKitURIRequest *req = act ? webkit_navigation_action_get_request(act) : NULL;
        const char *uri = req ? webkit_uri_request_get_uri(req) : NULL;
        if (act && webkit_navigation_action_get_navigation_type(act) == WEBKIT_NAVIGATION_TYPE_LINK_CLICKED &&
            uri && strncmp(uri, "al://", 5) == 0) {
            /* Intercept internal al:// link taps and render directly via load_html */
            char target[64];
            g_strlcpy(target, uri, sizeof(target));
            webkit_policy_decision_ignore(decision);
            load_al_page(app, target);
            return TRUE;
        }
        if (act && webkit_navigation_action_get_navigation_type(act) == WEBKIT_NAVIGATION_TYPE_LINK_CLICKED &&
            uri && (strncmp(uri, "https://", 8) == 0 || strncmp(uri, "http://", 7) == 0)) {
            WebKitSettings *settings = webkit_web_view_get_settings(view);
            const char *cur_ua = settings ? webkit_settings_get_user_agent(settings) : NULL;
            const char *want_ua = select_ua_for_url(app->desktop_mode, uri);
            if (settings && (!cur_ua || strcmp(cur_ua, want_ua) != 0)) {
                char target[1024];
                g_strlcpy(target, uri, sizeof(target));
                webkit_settings_set_user_agent(settings, want_ua);
                webkit_policy_decision_ignore(decision);
                webkit_web_view_load_uri(view, target);
                return TRUE;
            }
        }
    } else if (type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
        WebKitNavigationPolicyDecision *nav_dec = WEBKIT_NAVIGATION_POLICY_DECISION(decision);
        WebKitNavigationAction *act = webkit_navigation_policy_decision_get_navigation_action(nav_dec);
        WebKitURIRequest *req = act ? webkit_navigation_action_get_request(act) : NULL;
        const char *uri = req ? webkit_uri_request_get_uri(req) : NULL;
        webkit_policy_decision_ignore(decision);
        /* Open user-tapped target="_blank" links in place; drop background ad popups */
        if (act && webkit_navigation_action_is_user_gesture(act) &&
            uri && (strncmp(uri, "https://", 8) == 0 || strncmp(uri, "http://", 7) == 0)) {
            char target[1024];
            g_strlcpy(target, uri, sizeof(target));
            navigate_to_url(app, target);
        }
        return TRUE;
    }
    return FALSE;
}

static gboolean show_crashed_page_cb(gpointer user_data)
{
    struct al_app *app = (struct al_app *)user_data;
    if (!app || !app->web_view)
        return G_SOURCE_REMOVE;
    char *html = al_pages_render_html(app, "al://crashed");
    webkit_web_view_set_zoom_level(app->web_view, is_bb10_os() ? app->ui_scale : 1.0);
    webkit_web_view_load_html(app->web_view, html, "al://crashed");
    g_free(html);
    /* Keep crashed URL in the address bar so the toolbar Reload button retries it */
    if (app->crashed_url[0])
        g_strlcpy(app->url_buf, app->crashed_url, sizeof(app->url_buf));
    app->is_loading = false;
    app->bar_dirty = true;
    return G_SOURCE_REMOVE;
}

static gboolean on_web_process_terminated(WebKitWebView *view,
                                          WebKitWebProcessTerminationReason reason,
                                          gpointer user_data)
{
    (void)view;
    struct al_app *app = (struct al_app *)user_data;
    fprintf(stderr, "[al-browser] WebProcess terminated (reason=%d)\n", (int)reason);
    if (app && reason != WEBKIT_WEB_PROCESS_TERMINATED_BY_API) {
        if (app->in_fullscreen)
            on_wpe_fullscreen(app, false);
        app->crashed_reason = (int)reason;
        if (app->url_buf[0] && strncmp(app->url_buf, "al://crashed", 12) != 0)
            g_strlcpy(app->crashed_url, app->url_buf, sizeof(app->crashed_url));
        app->is_loading = false;
        app->bar_dirty = true;
        g_timeout_add(250, show_crashed_page_cb, app);
    }
    return FALSE;
}

/* ---------- Input Handling ---------- */

static gboolean clear_btn_highlight_cb(gpointer user_data)
{
    struct al_app *app = (struct al_app *)user_data;
    if (app->active_btn != -1) {
        app->active_btn = -1;
        app->bar_dirty = true;
    }
    return G_SOURCE_REMOVE;
}

static void handle_bar_tap(struct al_app *app, int x)
{
    if (x < app->btn_w) {
        app->active_btn = 0;
        if (webkit_web_view_can_go_back(app->web_view)) {
            halt_current_page(app, true);
            webkit_web_view_go_back(app->web_view);
        }
    } else if (x < app->btn_w * 2) {
        app->active_btn = 1;
        if (webkit_web_view_can_go_forward(app->web_view)) {
            halt_current_page(app, true);
            webkit_web_view_go_forward(app->web_view);
        }
    } else if (x < app->btn_w * 3) {
        app->active_btn = 2;
        if (app->is_loading) {
            halt_current_page(app, false);
        } else {
            const char *cur = webkit_web_view_get_uri(app->web_view);
            if (cur && strncmp(cur, "al://crashed", 12) == 0 && app->crashed_url[0]) {
                navigate_to_url(app, app->crashed_url);
            } else {
                halt_current_page(app, false);
                webkit_web_view_reload(app->web_view);
            }
        }
    } else if (x >= app->home_x) {
        app->active_btn = 3;
        load_al_page(app, "al://home");
    } else if (x >= app->mode_x) {
        app->active_btn = 4;
        app->desktop_mode = !app->desktop_mode;
        apply_view_mode(app);
        if (strncmp(app->url_buf, "http", 4) == 0) {
            al_site_set_desktop(app, app->url_buf, app->desktop_mode);
            sync_active_tab_meta(app);
            al_tabs_save(app);
            halt_current_page(app, true);
            webkit_web_view_load_uri(app->web_view, app->url_buf);
        }
    } else if (x >= app->tabs_x) {
        app->active_btn = 5;
        if (strncmp(app->url_buf, "al://tabs", 9) == 0)
            switch_to_tab(app, app->active_tab);
        else
            load_al_page(app, "al://tabs");
    } else if (x >= app->star_x) {
        app->active_btn = 6;
        if (strncmp(app->url_buf, "http", 4) == 0)
            al_bookmark_toggle(app, app->title_buf, app->url_buf);
    } else if (x >= app->reader_x) {
        app->active_btn = 7;
        toggle_reader_mode(app);
    } else {
        app->active_btn = -1;
        halt_current_page(app, false);
        app->editing_url = true;
        update_vid_fs_visibility(app);
        app->edit_buf[0] = '\0';
        virtualkeyboard_change_options(VIRTUALKEYBOARD_LAYOUT_URL, VIRTUALKEYBOARD_ENTER_GO);
        virtualkeyboard_show();
        app->bar_dirty = true;
        return;
    }
    app->bar_dirty = true;
    render_top_bar(app);
    screen_flush_context(app->screen_ctx, 0);
    g_timeout_add(160, clear_btn_highlight_cb, app);
}

static double abs_d(double v)
{
    return v < 0.0 ? -v : v;
}

static void send_axis_2d(struct al_app *app, int32_t anchor_x, int32_t anchor_y, double dx, double dy)
{
    struct wpe_input_axis_2d_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.base.type = (enum wpe_input_axis_event_type)(
        wpe_input_axis_event_type_mask_2d | wpe_input_axis_event_type_motion_smooth);
    ev.base.time = now_ms();
    ev.base.x = anchor_x;
    ev.base.y = anchor_y;
    ev.x_axis = dx;
    ev.y_axis = dy;
    wpe_view_backend_dispatch_axis_event(app->wpe_backend, &ev.base);
}

static void send_pointer_click(struct al_app *app, int32_t x, int32_t y)
{
    uint32_t ts = now_ms();
    struct wpe_input_pointer_event pev;

    memset(&pev, 0, sizeof(pev));
    pev.type = wpe_input_pointer_event_type_motion;
    pev.time = ts;
    pev.x = x;
    pev.y = y;
    wpe_view_backend_dispatch_pointer_event(app->wpe_backend, &pev);

    memset(&pev, 0, sizeof(pev));
    pev.type = wpe_input_pointer_event_type_button;
    pev.time = ts;
    pev.x = x;
    pev.y = y;
    pev.button = 1;
    pev.state = 1;
    wpe_view_backend_dispatch_pointer_event(app->wpe_backend, &pev);

    memset(&pev, 0, sizeof(pev));
    pev.type = wpe_input_pointer_event_type_button;
    pev.time = ts + 1;
    pev.x = x;
    pev.y = y;
    pev.button = 1;
    pev.state = 0;
    wpe_view_backend_dispatch_pointer_event(app->wpe_backend, &pev);
}

static void flush_web_touch_drag(struct al_app *app)
{
    if (!app->web_touch_active || !app->touch_moved_pending)
        return;
    app->touch_moved_pending = false;

    int32_t deadzone = (int32_t)(10.0 * app->ui_scale);
    int32_t unlock_dist = (int32_t)(32.0 * app->ui_scale);
    int32_t total_dx = app->touch_cur_x - app->touch_start_x;
    int32_t total_dy = app->touch_cur_y - app->touch_start_y;
    int32_t adx = total_dx < 0 ? -total_dx : total_dx;
    int32_t ady = total_dy < 0 ? -total_dy : total_dy;

    if (!app->web_dragging) {
        if (adx < deadzone && ady < deadzone)
            return;
        app->web_dragging = true;
        app->allow_x = (adx >= ady / 2);
        app->allow_y = (ady >= adx / 2);
        if (!app->allow_x && !app->allow_y) {
            app->allow_x = true;
            app->allow_y = true;
        }
    }

    if (adx >= unlock_dist)
        app->allow_x = true;
    if (ady >= unlock_dist)
        app->allow_y = true;

    double dx = app->allow_x ? (double)(app->touch_cur_x - app->touch_last_x) : 0.0;
    double dy = app->allow_y ? (double)(app->touch_cur_y - app->touch_last_y) : 0.0;
    app->touch_last_x = app->touch_cur_x;
    app->touch_last_y = app->touch_cur_y;

    app->mom_vx = app->mom_vx * 0.45 + dx * 0.55;
    app->mom_vy = app->mom_vy * 0.45 + dy * 0.55;

    if (dx != 0.0 || dy != 0.0)
        send_axis_2d(app, app->touch_start_x, app->touch_start_y, dx, dy);
}

static void request_exit_fullscreen(struct al_app *app);

static void handle_screen_event(struct al_app *app, screen_event_t sev)
{
    int type = SCREEN_EVENT_NONE;
    screen_get_event_property_iv(sev, SCREEN_PROPERTY_TYPE, &type);

    if (type == SCREEN_EVENT_MTOUCH_TOUCH ||
        type == SCREEN_EVENT_MTOUCH_MOVE ||
        type == SCREEN_EVENT_MTOUCH_RELEASE) {
        int id = 0;
        int pos[2] = {0, 0};
        screen_get_event_property_iv(sev, SCREEN_PROPERTY_TOUCH_ID, &id);
        screen_get_event_property_iv(sev, SCREEN_PROPERTY_SOURCE_POSITION, pos);

        if (app->fs_scrub_active && id == app->fs_scrub_id) {
            if (app->vid_duration > 0.0 && app->fs_scrub_w > 0) {
                double r = (double)(pos[0] - app->fs_scrub_x0) / (double)app->fs_scrub_w;
                if (r < 0.0) r = 0.0;
                if (r > 1.0) r = 1.0;
                app->fs_scrub_ratio = r;
                app->vid_time = r * app->vid_duration;
                render_fs_ctrl_bar(app);
                screen_flush_context(app->screen_ctx, 0);
            }
            if (type == SCREEN_EVENT_MTOUCH_RELEASE) {
                app->fs_scrub_active = false;
                if (app->vid_duration > 0.0)
                    run_media_cmd(app, "seekabs", app->fs_scrub_ratio * app->vid_duration);
                show_fs_btn_briefly(app);
            }
            return;
        }

        if (app->bar_touch_active && id == app->bar_touch_id) {
            if (type == SCREEN_EVENT_MTOUCH_RELEASE)
                app->bar_touch_active = false;
            return;
        }

        if (app->web_touch_active && id == app->web_touch_id) {
            int bar_h = app->in_fullscreen ? 0 : app->top_bar_h;
            int32_t wy = pos[1] - bar_h;
            if (wy < 0)
                wy = 0;
            app->touch_cur_x = pos[0];
            app->touch_cur_y = wy;
            if (type == SCREEN_EVENT_MTOUCH_MOVE) {
                app->touch_moved_pending = true;
            } else if (type == SCREEN_EVENT_MTOUCH_RELEASE) {
                app->touch_moved_pending = true;
                flush_web_touch_drag(app);
                app->web_touch_active = false;
                if (!app->web_dragging) {
                    send_pointer_click(app, app->touch_cur_x, app->touch_cur_y);
                } else {
                    double vmax = 65.0 * app->ui_scale;
                    double vmin = 2.5 * app->ui_scale;
                    if (abs_d(app->mom_vx) > vmin || abs_d(app->mom_vy) > vmin) {
                        if (app->mom_vx > vmax) app->mom_vx = vmax;
                        if (app->mom_vx < -vmax) app->mom_vx = -vmax;
                        if (app->mom_vy > vmax) app->mom_vy = vmax;
                        if (app->mom_vy < -vmax) app->mom_vy = -vmax;
                        app->momentum_active = true;
                        app->mom_anchor_x = app->touch_start_x;
                        app->mom_anchor_y = app->touch_start_y;
                    } else {
                        send_axis_2d(app, app->touch_start_x, app->touch_start_y, 0.0, 0.0);
                    }
                }
            }
            return;
        }

        if (type != SCREEN_EVENT_MTOUCH_TOUCH)
            return;

        /* Always allow immediate taps on the browser's own top toolbar (Home/Back/Reload)
         * even during the short post-fullscreen viewport tap lockout. */
        if (!app->in_fullscreen && pos[1] < app->top_bar_h) {
            app->bar_touch_active = true;
            app->bar_touch_id = id;
            handle_bar_tap(app, pos[0]);
            return;
        }

        if (g_get_monotonic_time() < app->fs_touch_lockout_until_us) {
            app->bar_touch_active = true;
            app->bar_touch_id = id;
            return;
        }

        if (app->in_fullscreen) {
            app->bar_touch_active = true;
            app->bar_touch_id = id;
            if (!app->fs_btn_visible) {
                show_fs_btn_briefly(app);
                return;
            }
            int pad = (int)(14.0 * app->ui_scale + 0.5);
            if (app->fs_btn_win &&
                pos[0] >= app->fs_btn_x - pad && pos[0] <= app->fs_btn_x + app->fs_btn_w + pad &&
                pos[1] >= app->fs_btn_y - pad && pos[1] <= app->fs_btn_y + app->fs_btn_h + pad) {
                app->fs_btn_pressed = true;
                app->fs_transition_busy = true;
                app->fs_touch_lockout_until_us = g_get_monotonic_time() + 650000;
                render_fs_exit_btn(app);
                screen_flush_context(app->screen_ctx, 0);
                if (app->fs_ctrl_hl_timer_id) g_source_remove(app->fs_ctrl_hl_timer_id);
                app->fs_ctrl_hl_timer_id = g_timeout_add(1200, clear_fs_ctrl_hl_cb, app);
                request_exit_fullscreen(app);
                return;
            }
            int bar_top = app->screen_h - app->fs_ctrl_h;
            if (app->fs_ctrl_win && pos[1] >= bar_top - pad) {
                int ly = pos[1] - bar_top;
                if (ly < app->fs_scrub_row_h + (int)(4.0 * app->ui_scale)) {
                    if (app->vid_duration > 0.0 && app->fs_scrub_w > 0) {
                        double r = (double)(pos[0] - app->fs_scrub_x0) / (double)app->fs_scrub_w;
                        if (r < 0.0) r = 0.0;
                        if (r > 1.0) r = 1.0;
                        app->bar_touch_active = false;
                        app->fs_scrub_active = true;
                        app->fs_scrub_id = id;
                        app->fs_scrub_ratio = r;
                        app->vid_time = r * app->vid_duration;
                        if (app->fs_btn_timer_id) {
                            g_source_remove(app->fs_btn_timer_id);
                            app->fs_btn_timer_id = 0;
                        }
                        render_fs_ctrl_bar(app);
                        screen_flush_context(app->screen_ctx, 0);
                    } else {
                        show_fs_btn_briefly(app);
                    }
                    return;
                }
                int bx[4], bw[4], by = 0, bh = 0;
                fs_ctrl_btn_rects(app, bx, bw, &by, &bh);
                int hit = -1;
                int bpad = (int)(8.0 * app->ui_scale + 0.5);
                for (int i = 0; i < 4; i++) {
                    if (pos[0] >= bx[i] - bpad && pos[0] <= bx[i] + bw[i] + bpad) {
                        hit = i;
                        break;
                    }
                }
                if (hit >= 0) {
                    app->fs_ctrl_active_btn = hit;
                    if (hit == 0) {
                        app->vid_time = app->vid_time > 10.0 ? app->vid_time - 10.0 : 0.0;
                        run_media_cmd(app, "seekrel", -10.0);
                    } else if (hit == 1) {
                        app->vid_paused = !app->vid_paused;
                        run_media_cmd(app, "playpause", 0.0);
                    } else if (hit == 2) {
                        app->vid_time += 10.0;
                        if (app->vid_duration > 0.0 && app->vid_time > app->vid_duration)
                            app->vid_time = app->vid_duration;
                        run_media_cmd(app, "seekrel", 10.0);
                    } else if (hit == 3) {
                        app->vid_muted = !app->vid_muted;
                        run_media_cmd(app, "mute", 0.0);
                    }
                    render_fs_ctrl_bar(app);
                    screen_flush_context(app->screen_ctx, 0);
                    if (app->fs_ctrl_hl_timer_id) g_source_remove(app->fs_ctrl_hl_timer_id);
                    app->fs_ctrl_hl_timer_id = g_timeout_add(180, clear_fs_ctrl_hl_cb, app);
                }
                show_fs_btn_briefly(app);
                return;
            }
            /* Tap outside native fullscreen controls toggles them off without
             * forwarding a stray click into YouTube's DOM (no accidental pause). */
            if (app->fs_btn_timer_id) {
                g_source_remove(app->fs_btn_timer_id);
                app->fs_btn_timer_id = 0;
            }
            set_fs_btn_visible(app, false);
            return;
        }

        if (!app->in_fullscreen && app->vid_fs_visible && app->vid_fs_win) {
            int pad = (int)(12.0 * app->ui_scale + 0.5);
            if (pos[0] >= app->vid_fs_x - pad && pos[0] <= app->vid_fs_x + app->vid_fs_w + pad &&
                pos[1] >= app->vid_fs_y - pad && pos[1] <= app->vid_fs_y + app->vid_fs_h + pad) {
                app->bar_touch_active = true;
                app->bar_touch_id = id;
                app->vid_fs_pressed = true;
                app->fs_transition_busy = true;
                app->fs_touch_lockout_until_us = g_get_monotonic_time() + 650000;
                render_vid_fs_btn(app);
                screen_flush_context(app->screen_ctx, 0);
                if (app->vid_fs_hl_timer_id) g_source_remove(app->vid_fs_hl_timer_id);
                app->vid_fs_hl_timer_id = g_timeout_add(1200, clear_vid_fs_hl_cb, app);
                run_media_cmd(app, "fs", 0.0);
                return;
            }
        }

        if (app->web_touch_active)
            return;

        if (app->momentum_active) {
            app->momentum_active = false;
            send_axis_2d(app, app->mom_anchor_x, app->mom_anchor_y, 0.0, 0.0);
        }

        if (app->editing_url) {
            app->editing_url = false;
            virtualkeyboard_hide();
            update_vid_fs_visibility(app);
            app->bar_dirty = true;
        }

        int bar_h = app->in_fullscreen ? 0 : app->top_bar_h;
        int32_t wy = pos[1] - bar_h;
        app->web_touch_active = true;
        app->web_touch_id = id;
        app->web_dragging = false;
        app->touch_moved_pending = false;
        app->allow_x = false;
        app->allow_y = false;
        app->touch_start_x = app->touch_last_x = app->touch_cur_x = pos[0];
        app->touch_start_y = app->touch_last_y = app->touch_cur_y = wy;
        app->mom_vx = 0.0;
        app->mom_vy = 0.0;
        return;
    }

    if (type == SCREEN_EVENT_KEYBOARD) {
        int flags = 0, sym = 0, scan = 0;
        screen_get_event_property_iv(sev, SCREEN_PROPERTY_KEY_FLAGS, &flags);
        screen_get_event_property_iv(sev, SCREEN_PROPERTY_KEY_SYM, &sym);
        screen_get_event_property_iv(sev, SCREEN_PROPERTY_KEY_SCAN, &scan);
        bool pressed = (flags & KEY_DOWN) != 0;

        if (app->editing_url) {
            if (!pressed || !(flags & KEY_SYM_VALID))
                return;
            size_t len = strlen(app->edit_buf);
            if (sym == KEYCODE_RETURN || sym == '\r' || sym == '\n') {
                navigate_to_text(app, app->edit_buf);
            } else if (sym == KEYCODE_ESCAPE) {
                app->editing_url = false;
                virtualkeyboard_hide();
                update_vid_fs_visibility(app);
                app->bar_dirty = true;
            } else if (sym == KEYCODE_BACKSPACE || sym == 0x08) {
                if (len > 0) {
                    app->edit_buf[len - 1] = '\0';
                    app->bar_dirty = true;
                }
            } else if (sym >= 0x20 && sym < 0x7f && len + 1 < sizeof(app->edit_buf)) {
                app->edit_buf[len] = (char)sym;
                app->edit_buf[len + 1] = '\0';
                app->bar_dirty = true;
            }
            return;
        }

        if (app->in_fullscreen && pressed && sym == KEYCODE_ESCAPE) {
            request_exit_fullscreen(app);
            return;
        }

        uint32_t wpe_key = 0;
        if (sym == KEYCODE_RETURN || sym == '\r' || sym == '\n')
            wpe_key = WPE_KEY_Return;
        else if (sym == KEYCODE_BACKSPACE || sym == 0x08)
            wpe_key = WPE_KEY_BackSpace;
        else if (sym == KEYCODE_ESCAPE)
            wpe_key = WPE_KEY_Escape;
        else if (sym >= 0x20 && sym < 0x110000)
            wpe_key = wpe_unicode_to_key_code((uint32_t)sym);

        if (wpe_key) {
            struct wpe_input_keyboard_event kev;
            memset(&kev, 0, sizeof(kev));
            kev.time = now_ms();
            kev.key_code = wpe_key;
            kev.hardware_key_code = (uint32_t)scan;
            kev.pressed = pressed;
            wpe_view_backend_dispatch_keyboard_event(app->wpe_backend, &kev);
            if (wpe_key == WPE_KEY_Return && pressed)
                virtualkeyboard_hide();
        }
    }
}

static void handle_geolocation_event(struct al_app *app, bps_event_t *ev)
{
    if (!app->geo_mgr || !app->cfg.allow_gps)
        return;
    unsigned int code = bps_event_get_code(ev);
    if (code == GEOLOCATION_INFO) {
        double lat = geolocation_event_get_latitude(ev);
        double lon = geolocation_event_get_longitude(ev);
        double acc = geolocation_event_get_accuracy(ev);
        WebKitGeolocationPosition *pos = webkit_geolocation_position_new(lat, lon, acc);
        if (geolocation_event_is_altitude_valid(ev))
            webkit_geolocation_position_set_altitude(pos, geolocation_event_get_altitude(ev));
        if (geolocation_event_is_altitude_accuracy_valid(ev))
            webkit_geolocation_position_set_altitude_accuracy(pos, geolocation_event_get_altitude_accuracy(ev));
        if (geolocation_event_is_heading_valid(ev))
            webkit_geolocation_position_set_heading(pos, geolocation_event_get_heading(ev));
        if (geolocation_event_is_speed_valid(ev))
            webkit_geolocation_position_set_speed(pos, geolocation_event_get_speed(ev));
        webkit_geolocation_position_set_timestamp(pos, (guint64)time(NULL));
        webkit_geolocation_manager_update_position(app->geo_mgr, pos);
        webkit_geolocation_position_free(pos);
    } else if (code == GEOLOCATION_CANCEL) {
        webkit_geolocation_manager_failed(app->geo_mgr, "Geolocation cancelled by system");
    }
}

static gboolean force_exit_fs_fallback_cb(gpointer user_data)
{
    struct al_app *app = (struct al_app *)user_data;
    if (app) {
        app->fs_exit_fallback_timer_id = 0;
        if (app->in_fullscreen)
            on_wpe_fullscreen(app, false);
    }
    return G_SOURCE_REMOVE;
}

static void request_exit_fullscreen(struct al_app *app)
{
    if (!app || !app->in_fullscreen)
        return;
    if (app->wpe_backend)
        wpe_view_backend_dispatch_request_exit_fullscreen(app->wpe_backend);
    if (app->web_view) {
        webkit_web_view_run_javascript(
            app->web_view,
            "try{if(document.fullscreenElement)document.exitFullscreen();"
            "else if(document.webkitFullscreenElement)document.webkitExitFullscreen();}catch(e){}",
            NULL, NULL, NULL);
    }
    if (app->fs_exit_fallback_timer_id) {
        g_source_remove(app->fs_exit_fallback_timer_id);
        app->fs_exit_fallback_timer_id = 0;
    }
    app->fs_exit_fallback_timer_id = g_timeout_add(3000, force_exit_fs_fallback_cb, app);
}

static void handle_orientation_change(struct al_app *app, int angle)
{
    if (!app || !is_bb10_os())
        return;
    angle = ((angle % 360) + 360) % 360;
    if (angle != 0 && angle != 90 && angle != 180 && angle != 270)
        return;
    if (angle == app->orientation)
        return;

    int new_w = (angle == 90 || angle == 270) ? app->native_h : app->native_w;
    int new_h = (angle == 90 || angle == 270) ? app->native_w : app->native_h;
    if (new_w <= 0 || new_h <= 0)
        return;

    app->orientation = angle;
    app->screen_w = new_w;
    app->screen_h = new_h;
    compute_layout(app);

    int size[2] = { app->screen_w, app->screen_h };
    int src_pos[2] = { 0, 0 };
    /* app->win is created with SCREEN_USAGE_ROTATION on BB10 so QNX Screen
     * reconfigures the existing backing buffer in-place without destroying or
     * reallocating WFD images (zero memory leak, zero unrealize). */
    screen_set_window_property_iv(app->win, SCREEN_PROPERTY_ROTATION, &angle);
    screen_set_window_property_iv(app->win, SCREEN_PROPERTY_SIZE, size);
    screen_set_window_property_iv(app->win, SCREEN_PROPERTY_BUFFER_SIZE, size);
    screen_set_window_property_iv(app->win, SCREEN_PROPERTY_SOURCE_POSITION, src_pos);
    screen_set_window_property_iv(app->win, SCREEN_PROPERTY_SOURCE_SIZE, size);

    if (app->fs_btn_win) {
        int margin = (int)(14.0 * app->ui_scale + 0.5);
        app->fs_btn_x = app->screen_w - app->fs_btn_w - margin;
        app->fs_btn_y = margin;
        int fpos[2] = { app->fs_btn_x, app->fs_btn_y };
        /* fs_btn_win is a SCREEN_CHILD_WINDOW and inherits app->win's rotation */
        screen_set_window_property_iv(app->fs_btn_win, SCREEN_PROPERTY_POSITION, fpos);
    }
    if (app->vid_fs_win) {
        int margin = (int)(14.0 * app->ui_scale + 0.5);
        app->vid_fs_x = app->screen_w - app->vid_fs_w - margin;
        app->vid_fs_y = app->screen_h - app->vid_fs_h - margin;
        int vpos[2] = { app->vid_fs_x, app->vid_fs_y };
        screen_set_window_property_iv(app->vid_fs_win, SCREEN_PROPERTY_POSITION, vpos);
    }
    if (app->fs_ctrl_win) {
        int cw = app->screen_w > app->fs_ctrl_buf_w ? app->fs_ctrl_buf_w : app->screen_w;
        int cpos[2] = { 0, app->screen_h - app->fs_ctrl_h };
        int csize[2] = { cw, app->fs_ctrl_h };
        int csrc[2] = { 0, 0 };
        screen_set_window_property_iv(app->fs_ctrl_win, SCREEN_PROPERTY_POSITION, cpos);
        screen_set_window_property_iv(app->fs_ctrl_win, SCREEN_PROPERTY_SIZE, csize);
        screen_set_window_property_iv(app->fs_ctrl_win, SCREEN_PROPERTY_SOURCE_POSITION, csrc);
        screen_set_window_property_iv(app->fs_ctrl_win, SCREEN_PROPERTY_SOURCE_SIZE, csize);
        if (app->fs_btn_visible)
            render_fs_ctrl_bar(app);
    }

    /* Post app->win immediately before resizing WPE so app->win is always
     * realized in the new orientation right away. */
    app->bg_cleared = false;
    app->bar_dirty = true;
    render_top_bar(app);
    screen_flush_context(app->screen_ctx, 0);

    if (app->wpe_backend) {
        if (app->in_fullscreen)
            al_wpe_view_set_orientation(app->wpe_backend, angle, 0, 0,
                                        (uint32_t)app->screen_w, (uint32_t)app->screen_h);
        else
            al_wpe_view_set_orientation(app->wpe_backend, angle, 0, app->top_bar_h,
                                        (uint32_t)app->screen_w,
                                        (uint32_t)(app->screen_h - app->top_bar_h));
    }

    apply_view_mode(app);
    fprintf(stderr, "[al-browser] orientation=%d geom=%dx%d fs=%d zoom=%.2f\n",
            angle, app->screen_w, app->screen_h, app->in_fullscreen ? 1 : 0, app->page_zoom);
}

static gboolean poll_bps_cb(gpointer user_data)
{
    struct al_app *app = (struct al_app *)user_data;
    bps_event_t *ev = NULL;

    while (bps_get_event(&ev, 0) == BPS_SUCCESS && ev != NULL) {
        int domain = bps_event_get_domain(ev);
        if (domain == screen_get_domain()) {
            handle_screen_event(app, screen_event_get_event(ev));
        } else if (domain == virtualkeyboard_get_domain()) {
            unsigned int code = bps_event_get_code(ev);
            if (code == VIRTUALKEYBOARD_EVENT_VISIBLE || code == VIRTUALKEYBOARD_EVENT_INFO)
                app->kb_height = virtualkeyboard_event_get_height(ev);
            else if (code == VIRTUALKEYBOARD_EVENT_HIDDEN)
                app->kb_height = 0;
            update_vid_fs_visibility(app);
        } else if (domain == geolocation_get_domain()) {
            handle_geolocation_event(app, ev);
        } else if (domain == navigator_get_domain()) {
            unsigned int code = bps_event_get_code(ev);
            if (code == NAVIGATOR_EXIT) {
                g_main_loop_quit(app->loop);
                return G_SOURCE_REMOVE;
            } else if (code == NAVIGATOR_BACK) {
                if (app->in_fullscreen)
                    request_exit_fullscreen(app);
                else if (webkit_web_view_can_go_back(app->web_view))
                    webkit_web_view_go_back(app->web_view);
            } else if (code == NAVIGATOR_SWIPE_DOWN) {
                if (app->in_fullscreen)
                    request_exit_fullscreen(app);
                else
                    handle_bar_tap(app, app->url_x + 10);
            } else if (code == NAVIGATOR_LOW_MEMORY) {
                if (app->web_ctx)
                    webkit_web_context_clear_cache(app->web_ctx);
            } else if (code == NAVIGATOR_ORIENTATION_CHECK) {
                navigator_orientation_check_response(ev, is_bb10_os() ? true : false);
            } else if (code == NAVIGATOR_ORIENTATION) {
                handle_orientation_change(app, navigator_event_get_orientation_angle(ev));
                navigator_done_orientation(ev);
            } else if (code == NAVIGATOR_WINDOW_ACTIVE ||
                       (code == NAVIGATOR_WINDOW_STATE &&
                        navigator_event_get_window_state(ev) == NAVIGATOR_WINDOW_FULLSCREEN)) {
                /* Re-post app->win right away when restored from an Active Frame
                 * so BB10 navigator's hdcovers_wait_for_post completes instantly. */
                app->bg_cleared = false;
                app->bar_dirty = true;
                render_top_bar(app);
                screen_flush_context(app->screen_ctx, 0);
            }
        }
    }

    if (app->web_touch_active) {
        if (app->touch_moved_pending) {
            flush_web_touch_drag(app);
        } else if (app->web_dragging) {
            app->mom_vx *= 0.5;
            app->mom_vy *= 0.5;
        }
    } else if (app->momentum_active) {
        app->mom_vx *= 0.90;
        app->mom_vy *= 0.90;
        if (abs_d(app->mom_vx) < 0.8 && abs_d(app->mom_vy) < 0.8) {
            app->momentum_active = false;
            send_axis_2d(app, app->mom_anchor_x, app->mom_anchor_y, 0.0, 0.0);
        } else {
            send_axis_2d(app, app->mom_anchor_x, app->mom_anchor_y, app->mom_vx, app->mom_vy);
        }
    }

    if (app->bar_dirty)
        render_top_bar(app);

    return G_SOURCE_CONTINUE;
}

static void sweep_stale_ipc_files(void)
{
    DIR *d = opendir("/dev/shmem");
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strncmp(ent->d_name, "WK2Shm.", 7) == 0) {
                long pid = strtol(ent->d_name + 7, NULL, 10);
                if (pid > 1 && kill((pid_t)pid, 0) != 0 && errno == ESRCH) {
                    char path[128];
                    snprintf(path, sizeof(path), "/dev/shmem/%s", ent->d_name);
                    unlink(path);
                }
            }
        }
        closedir(d);
    }

    const char *tdir = getenv("TMPDIR");
    if (!tdir || !tdir[0])
        tdir = "/var/tmp";
    d = opendir(tdir);
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if ((ent->d_name[0] == 'w' || ent->d_name[0] == 'v') &&
                isdigit((unsigned char)ent->d_name[1])) {
                long pid = strtol(ent->d_name + 1, NULL, 10);
                if (pid > 1 && kill((pid_t)pid, 0) != 0 && errno == ESRCH) {
                    char path[256];
                    snprintf(path, sizeof(path), "%s/%s", tdir, ent->d_name);
                    unlink(path);
                }
            }
        }
        closedir(d);
    }
}

static void print_addr(const char *tag, uintptr_t ip)
{
    Dl_info info;
    memset(&info, 0, sizeof(info));
    if (dladdr((void *)ip, &info) && info.dli_fname) {
        uintptr_t off = ip - (uintptr_t)info.dli_fbase;
        uintptr_t soff = info.dli_saddr ? (ip - (uintptr_t)info.dli_saddr) : 0;
        fprintf(stderr, "  %s %p %s+0x%lx (%s+0x%lx)\n",
                tag, (void *)ip, info.dli_fname, (unsigned long)off,
                info.dli_sname ? info.dli_sname : "?", (unsigned long)soff);
    }
}

static GMainLoop *g_quit_loop = NULL;
static screen_context_t g_crash_screen_ctx = NULL;
static screen_window_t g_crash_win = NULL;

static void on_term_signal(int sig)
{
    (void)sig;
    if (g_quit_loop)
        g_main_loop_quit(g_quit_loop);
}

static void on_crash_signal(int sig, siginfo_t *si, void *uctx)
{
    (void)si;
    /* Destroy the top-level QNX Screen window first so PlayBook /sbin/screen
     * never leaves a frozen full-screen AL Browser window stuck above Home. */
    if (g_crash_win) {
        int vis = 0;
        screen_set_window_property_iv(g_crash_win, SCREEN_PROPERTY_VISIBLE, &vis);
        screen_destroy_window(g_crash_win);
        g_crash_win = NULL;
    }
    if (g_crash_screen_ctx) {
        screen_flush_context(g_crash_screen_ctx, 0);
        screen_destroy_context(g_crash_screen_ctx);
        g_crash_screen_ctx = NULL;
    }
    ucontext_t *uc = (ucontext_t *)uctx;
    uintptr_t pc = uc->uc_mcontext.cpu.gpr[15];
    uintptr_t lr = uc->uc_mcontext.cpu.gpr[14];
    uintptr_t sp = uc->uc_mcontext.cpu.gpr[13];
    fprintf(stderr, "[al-browser] Caught signal %d pc=%p lr=%p sp=%p\n",
            sig, (void *)pc, (void *)lr, (void *)sp);
    print_addr("PC", pc);
    print_addr("LR", lr);
    uintptr_t *words = (uintptr_t *)sp;
    for (int i = 0; i < 128; i++) {
        uintptr_t w = words[i];
        if (w >= 0x70000000u && w < 0xf0000000u) {
            Dl_info info;
            memset(&info, 0, sizeof(info));
            if (dladdr((void *)w, &info) && info.dli_fname &&
                strstr(info.dli_fname, "WPE") != NULL) {
                char tag[16];
                snprintf(tag, sizeof(tag), "SP+%03d", i * 4);
                print_addr(tag, w);
            }
        }
    }
    fflush(stderr);
    signal(sig, SIG_DFL);
    raise(sig);
}

int main(int argc, char **argv)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = on_crash_signal;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGABRT, &sa, NULL);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);

    static struct al_app app;
    memset(&app, 0, sizeof(app));
    app.active_btn = -1;
    app.pending_switch_tab = -1;

    if (!getenv("SSL_CERT_DIR")) {
        if (access("/var/rootdata/cacerts", R_OK | X_OK) == 0)
            setenv("SSL_CERT_DIR", "/var/rootdata/cacerts", 0);
        else if (access("/var/tls102/certs", R_OK | X_OK) == 0)
            setenv("SSL_CERT_DIR", "/var/tls102/certs", 0);
        else if (access("/etc/openssl/certs", R_OK | X_OK) == 0)
            setenv("SSL_CERT_DIR", "/etc/openssl/certs", 0);
    }

    sweep_stale_ipc_files();
    al_profile_init(&app);
    app.desktop_mode = app.cfg.default_desktop;

    if (bps_initialize() != BPS_SUCCESS) {
        fprintf(stderr, "[al-browser] bps_initialize failed\n");
        return 1;
    }

    if (screen_create_context(&app.screen_ctx, SCREEN_APPLICATION_CONTEXT) != 0) {
        fprintf(stderr, "[al-browser] screen_create_context failed: %s\n", strerror(errno));
        return 1;
    }
    if (screen_create_window(&app.win, app.screen_ctx) != 0) {
        fprintf(stderr, "[al-browser] screen_create_window failed: %s\n", strerror(errno));
        return 1;
    }
    g_crash_screen_ctx = app.screen_ctx;
    g_crash_win = app.win;

    screen_display_t disp = NULL;
    int disp_size[2] = {0, 0};
    if (screen_get_window_property_pv(app.win, SCREEN_PROPERTY_DISPLAY, (void **)&disp) == 0 && disp)
        screen_get_display_property_iv(disp, SCREEN_PROPERTY_SIZE, disp_size);

    if (disp_size[0] > 0 && disp_size[1] > 0) {
        app.native_w = disp_size[0];
        app.native_h = disp_size[1];
    } else if (is_bb10_os()) {
        app.native_w = 720;
        app.native_h = 1280;
    } else {
        app.native_w = 1024;
        app.native_h = 600;
    }
    app.orientation = 0;
    if (is_bb10_os()) {
        const char *env_ori = getenv("ORIENTATION");
        if (env_ori && env_ori[0]) {
            int ang = ((atoi(env_ori) % 360) + 360) % 360;
            if (ang == 0 || ang == 90 || ang == 180 || ang == 270)
                app.orientation = ang;
        }
    }
    app.screen_w = (app.orientation == 90 || app.orientation == 270) ? app.native_h : app.native_w;
    app.screen_h = (app.orientation == 90 || app.orientation == 270) ? app.native_w : app.native_h;
    compute_layout(&app);
    fprintf(stderr, "[al-browser] build=%s display=%dx%d ori=%d bar=%d btn=%d scale=%.2f zoom=%.2f profile=%s\n",
            AL_BROWSER_BUILD_DATE, app.screen_w, app.screen_h, app.orientation,
            app.top_bar_h, app.btn_w, app.ui_scale, app.page_zoom, app.profile_dir);

    snprintf(app.group_name, sizeof(app.group_name), "al-wpe-%d", (int)getpid());
    setenv("AL_WPE_GROUP", app.group_name, 1);
    screen_create_window_group(app.win, app.group_name);

    int usage = SCREEN_USAGE_WRITE | SCREEN_USAGE_NATIVE |
                (is_bb10_os() ? SCREEN_USAGE_ROTATION : 0);
    int format = SCREEN_FORMAT_RGBA8888;
    int size[2] = { app.screen_w, app.screen_h };
    int sens = SCREEN_SENSITIVITY_ALWAYS;
    screen_set_window_property_iv(app.win, SCREEN_PROPERTY_USAGE, &usage);
    screen_set_window_property_iv(app.win, SCREEN_PROPERTY_FORMAT, &format);
    if (app.orientation != 0)
        screen_set_window_property_iv(app.win, SCREEN_PROPERTY_ROTATION, &app.orientation);
    screen_set_window_property_iv(app.win, SCREEN_PROPERTY_SIZE, size);
    screen_set_window_property_iv(app.win, SCREEN_PROPERTY_BUFFER_SIZE, size);
    screen_set_window_property_iv(app.win, SCREEN_PROPERTY_SOURCE_SIZE, size);
    screen_set_window_property_iv(app.win, SCREEN_PROPERTY_SENSITIVITY, &sens);
    screen_create_window_buffers(app.win, 1);
    init_fs_exit_overlay(&app);

    screen_request_events(app.screen_ctx);
    navigator_request_events(0);
    if (is_bb10_os())
        navigator_rotation_lock(false);
    virtualkeyboard_request_events(0);

    if (!wpe_loader_init("libWPEBackend-al.so") &&
        !wpe_loader_init("libWPEBackend-playbook.so")) {
        fprintf(stderr, "[al-browser] wpe_loader_init failed\n");
        return 1;
    }

    app.wpe_backend = wpe_view_backend_create();
    wpe_view_backend_set_fullscreen_handler(app.wpe_backend, on_wpe_fullscreen, &app);
    al_wpe_view_set_window_group(app.wpe_backend, app.group_name, 0, app.top_bar_h,
                                 (uint32_t)app.screen_w, (uint32_t)(app.screen_h - app.top_bar_h));
    if (app.orientation != 0)
        al_wpe_view_set_orientation(app.wpe_backend, app.orientation, 0, app.top_bar_h,
                                    (uint32_t)app.screen_w, (uint32_t)(app.screen_h - app.top_bar_h));

    WebKitWebViewBackend *wk_backend = webkit_web_view_backend_new(
        app.wpe_backend, (GDestroyNotify)wpe_view_backend_destroy, app.wpe_backend);

    /* On 2 GB BB10 devices (Leap/Z10/Z30/Classic), BB10 + Android Runtime
     * leave ~370-420 MB free and MemoryMonitor terminates the foreground app
     * below 150 MB free; keep WPE's soft/strict GC thresholds below that. */
    guint mem_limit = 220;
    const char *env_ram = getenv("PHY_RAM_SIZE_KB");
    if (env_ram && atoi(env_ram) >= 2800000)
        mem_limit = 380;
    const char *env_mem = getenv("AL_MEM_LIMIT_MB");
    if (env_mem && atoi(env_mem) >= 128)
        mem_limit = (guint)atoi(env_mem);

    WebKitMemoryPressureSettings *mps = webkit_memory_pressure_settings_new();
    webkit_memory_pressure_settings_set_memory_limit(mps, mem_limit);
    webkit_memory_pressure_settings_set_strict_threshold(mps, 0.80);
    webkit_memory_pressure_settings_set_conservative_threshold(mps, 0.60);
    webkit_memory_pressure_settings_set_kill_threshold(mps, 0.98);
    webkit_memory_pressure_settings_set_poll_interval(mps, 5.0);
    webkit_website_data_manager_set_memory_pressure_settings(mps);

    char data_dir[320], cache_dir[320], cookie_file[320];
    snprintf(data_dir, sizeof(data_dir), "%s/data", app.profile_dir);
    snprintf(cache_dir, sizeof(cache_dir), "%s/cache", app.profile_dir);
    snprintf(cookie_file, sizeof(cookie_file), "%s/cookies.txt", app.profile_dir);

    setenv("WPE_DISABLE_PSON", "1", 0);

    app.data_mgr = webkit_website_data_manager_new(
        "base-data-directory", data_dir,
        "base-cache-directory", cache_dir,
        NULL);
    app.web_ctx = WEBKIT_WEB_CONTEXT(g_object_new(
        WEBKIT_TYPE_WEB_CONTEXT,
        "website-data-manager", app.data_mgr,
        "memory-pressure-settings", mps,
        NULL));
    webkit_memory_pressure_settings_free(mps);
    /* Start every launch with a clean memory/disk cache while preserving cookies,
     * bookmarks, history, and settings. Must run after web_ctx attaches data_mgr. */
    webkit_web_context_clear_cache(app.web_ctx);
    {
        static const char *const langs[] = { "en-US", "en", NULL };
        webkit_web_context_set_preferred_languages(app.web_ctx, langs);
    }
    webkit_web_context_set_cache_model(app.web_ctx, WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER);

    WebKitCookieManager *cm = webkit_web_context_get_cookie_manager(app.web_ctx);
    if (cm)
        webkit_cookie_manager_set_persistent_storage(cm, cookie_file, WEBKIT_COOKIE_PERSISTENT_STORAGE_TEXT);

    app.geo_mgr = webkit_web_context_get_geolocation_manager(app.web_ctx);
    if (app.geo_mgr) {
        g_signal_connect(app.geo_mgr, "start", G_CALLBACK(on_geo_start), &app);
        g_signal_connect(app.geo_mgr, "stop", G_CALLBACK(on_geo_stop), &app);
    }

    app.ucm = webkit_user_content_manager_new();
    al_pages_register(&app);
    webkit_user_content_manager_register_script_message_handler(app.ucm, "alMedia");
    g_signal_connect(app.ucm, "script-message-received::alMedia",
                     G_CALLBACK(on_al_media_message), &app);
    al_content_init(&app);

    WebKitSettings *settings = webkit_settings_new_with_settings(
        "enable-javascript", app.cfg.javascript ? TRUE : FALSE,
        "enable-page-cache", FALSE,
        "enable-smooth-scrolling", FALSE,
        "enable-webgl", FALSE,
        "enable-webaudio", TRUE,
        "enable-developer-extras", FALSE,
        "enable-write-console-messages-to-stdout", getenv("AL_DEBUG_CONSOLE") ? TRUE : FALSE,
        "enable-media-stream", TRUE,
        "enable-mediasource", TRUE,
        "user-agent", app.desktop_mode ? AL_UA_DESKTOP : AL_UA_MOBILE,
        NULL);

    app.web_view = WEBKIT_WEB_VIEW(g_object_new(
        WEBKIT_TYPE_WEB_VIEW,
        "backend", wk_backend,
        "web-context", app.web_ctx,
        "user-content-manager", app.ucm,
        "settings", settings,
        NULL));
    g_object_unref(settings);
    if (getenv("AL_MUTE"))
        webkit_web_view_set_is_muted(app.web_view, TRUE);

    apply_settings_live(&app);

    AlImContext *im_ctx = (AlImContext *)g_object_new(al_im_context_get_type(), NULL);
    im_ctx->app = &app;
    webkit_web_view_set_input_method_context(app.web_view, WEBKIT_INPUT_METHOD_CONTEXT(im_ctx));
    g_object_unref(im_ctx);

    g_signal_connect(app.web_view, "load-changed", G_CALLBACK(on_load_changed), &app);
    g_signal_connect(app.web_view, "load-failed", G_CALLBACK(on_load_failed), &app);
    g_signal_connect(app.web_view, "load-failed-with-tls-errors", G_CALLBACK(on_tls_error), &app);
    g_signal_connect(app.web_view, "notify::estimated-load-progress", G_CALLBACK(on_progress_changed), &app);
    g_signal_connect(app.web_view, "notify::uri", G_CALLBACK(on_uri_changed), &app);
    g_signal_connect(app.web_view, "notify::title", G_CALLBACK(on_title_changed), &app);
    g_signal_connect(app.web_view, "permission-request", G_CALLBACK(on_permission_request), &app);
    g_signal_connect(app.web_view, "decide-policy", G_CALLBACK(on_decide_policy), &app);
    g_signal_connect(app.web_view, "web-process-terminated", G_CALLBACK(on_web_process_terminated), &app);

    app.bar_dirty = true;
    render_top_bar(&app);

    if (argc > 1 && argv[1][0])
        navigate_to_text(&app, argv[1]);
    else
        finish_tab_switch(&app, app.active_tab);

    app.loop = g_main_loop_new(NULL, FALSE);
    g_quit_loop = app.loop;
    signal(SIGTERM, on_term_signal);
    signal(SIGINT, on_term_signal);
    g_timeout_add(16, poll_bps_cb, &app);
    g_main_loop_run(app.loop);
    g_quit_loop = NULL;

    if (app.geo_active)
        geolocation_stop_events(0);
    if (app.web_view) {
        webkit_web_view_terminate_web_process(app.web_view);
        usleep(120000);
    }
    g_main_loop_unref(app.loop);
    virtualkeyboard_hide();
    screen_stop_events(app.screen_ctx);
    g_crash_win = NULL;
    g_crash_screen_ctx = NULL;
    if (app.fs_btn_timer_id) {
        g_source_remove(app.fs_btn_timer_id);
        app.fs_btn_timer_id = 0;
    }
    if (app.fs_exit_fallback_timer_id) {
        g_source_remove(app.fs_exit_fallback_timer_id);
        app.fs_exit_fallback_timer_id = 0;
    }
    if (app.fs_ctrl_hl_timer_id) {
        g_source_remove(app.fs_ctrl_hl_timer_id);
        app.fs_ctrl_hl_timer_id = 0;
    }
    if (app.vid_fs_hl_timer_id) {
        g_source_remove(app.vid_fs_hl_timer_id);
        app.vid_fs_hl_timer_id = 0;
    }
    if (app.fs_btn_win) {
        screen_destroy_window(app.fs_btn_win);
        app.fs_btn_win = NULL;
    }
    if (app.fs_ctrl_win) {
        screen_destroy_window(app.fs_ctrl_win);
        app.fs_ctrl_win = NULL;
    }
    if (app.vid_fs_win) {
        screen_destroy_window(app.vid_fs_win);
        app.vid_fs_win = NULL;
    }
    {
        int vis = 0;
        screen_set_window_property_iv(app.win, SCREEN_PROPERTY_VISIBLE, &vis);
    }
    screen_destroy_window(app.win);
    screen_flush_context(app.screen_ctx, 0);
    screen_destroy_context(app.screen_ctx);
    bps_shutdown();
    {
        const char *tdir = getenv("TMPDIR");
        if (!tdir || !tdir[0])
            tdir = "/var/tmp";
        char p[256];
        snprintf(p, sizeof(p), "%s/v%ld_1.s", tdir, (long)getpid());
        unlink(p);
        snprintf(p, sizeof(p), "%s/v%ld_1.k", tdir, (long)getpid());
        unlink(p);
    }
    sweep_stale_ipc_files();
    _exit(0);
}
