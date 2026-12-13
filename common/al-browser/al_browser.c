/* al-browser (Afterlife Browser): Minimal, low-RAM standalone WPE WebKit 2.36.8
 * browser for BlackBerry 10 phones (Leap, Z30, Z10, Q10, Q5, Classic, Passport)
 * and BlackBerry PlayBook.
 *
 * Queries display dimensions dynamically via libscreen, renders a scaled Cairo
 * top bar (Back, Forward, Reload/Stop, URL bar, Home), and composites WebKit's
 * GLES 2.0 surface directly into a hardware-accelerated SCREEN_CHILD_WINDOW.
 */

#include <cairo.h>
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <glib.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/keycodes.h>
#include <sys/time.h>
#include <ucontext.h>
#include <unistd.h>

#include <bps/bps.h>
#include <bps/navigator.h>
#include <bps/screen.h>
#include <bps/virtualkeyboard.h>
#include <screen/screen.h>

#include <wpe/webkit.h>
#include <wpe/wpe.h>

#include "al_wpe_backend.h"

static const char *HOME_HTML =
    "<!doctype html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>AL Browser</title>"
    "<style>"
    "*{box-sizing:border-box;}"
    "body{margin:0;padding:20px;font-family:sans-serif;background:#111827;color:#f3f4f6;}"
    "h1{font-size:20px;margin:0 0 14px 0;font-weight:600;color:#f9fafb;}"
    ".badge{display:inline-block;font-size:12px;padding:3px 8px;border-radius:6px;"
    "background:#1e3a5f;color:#93c5fd;margin-left:8px;vertical-align:middle;font-weight:500;}"
    ".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(190px,1fr));gap:10px;max-width:940px;}"
    "a{display:block;padding:14px 15px;border-radius:10px;background:#1f2937;"
    "color:#93c5fd;text-decoration:none;font-size:17px;font-weight:600;"
    "border:1px solid #374151;}"
    "a span{display:block;font-size:12px;color:#9ca3af;font-weight:400;margin-top:4px;}"
    "p{margin-top:16px;color:#9ca3af;font-size:13px;line-height:1.45;}"
    "</style></head><body>"
    "<h1>AL Browser<span class='badge'>TLS 1.3</span></h1>"
    "<div class='grid'>"
    "<a href='https://www.google.com/'>Google<span>www.google.com</span></a>"
    "<a href='https://duckduckgo.com/'>DuckDuckGo<span>duckduckgo.com</span></a>"
    "<a href='https://en.wikipedia.org/'>Wikipedia<span>en.wikipedia.org</span></a>"
    "<a href='https://www.howsmyssl.com/'>How's My SSL?<span>Check TLS 1.3 + cipher</span></a>"
    "<a href='https://fast.com/'>fast.com<span>Internet speed test</span></a>"
    "<a href='https://lite.cnn.com/'>CNN Lite<span>Fast text news</span></a>"
    "</div>"
    "<p>Tap the address bar above (or swipe down from the top bezel) to enter a URL or search.</p>"
    "</body></html>";

static const char *AL_UA_MOBILE =
    "Mozilla/5.0 (iPhone; CPU iPhone OS 16_6 like Mac OS X) "
    "AppleWebKit/605.1.15 (KHTML, like Gecko) Version/16.6 Mobile/15E148 Safari/604.1";

static const char *AL_UA_DESKTOP =
    "Mozilla/5.0 (X11; Linux armv7l) "
    "AppleWebKit/605.1.15 (KHTML, like Gecko) Version/16.6 Safari/605.1.15";

struct al_app {
    GMainLoop *loop;
    screen_context_t screen_ctx;
    screen_window_t win;
    char group_name[64];

    /* Dynamic display and toolbar geometry */
    int screen_w;
    int screen_h;
    int top_bar_h;
    int btn_w;
    int url_x;
    int url_w;
    int mode_x;
    int home_x;
    double ui_scale;
    double page_zoom;
    bool desktop_mode;
    bool bg_cleared;

    struct wpe_view_backend *wpe_backend;
    WebKitWebView *web_view;

    int kb_height;
    bool editing_url;
    bool is_loading;
    double progress;
    bool can_back;
    bool can_forward;
    char url_buf[1024];
    char edit_buf[1024];

    /* Top bar touch tracking */
    bool bar_touch_active;
    int bar_touch_id;

    /* Webpage single-finger tap + coalesced 60fps smooth drag + momentum */
    bool web_touch_active;
    int web_touch_id;
    bool web_dragging;
    bool touch_moved_pending;
    bool allow_x;
    bool allow_y;
    int32_t touch_start_x;
    int32_t touch_start_y;
    int32_t touch_last_x;
    int32_t touch_last_y;
    int32_t touch_cur_x;
    int32_t touch_cur_y;

    bool momentum_active;
    double mom_vx;
    double mom_vy;
    int32_t mom_anchor_x;
    int32_t mom_anchor_y;

    int active_btn; /* -1 none, 0=<, 1=>, 2=R/X, 3=H, 4=M/D */
    bool bar_dirty;
};

static uint32_t now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint32_t)(tv.tv_sec * 1000u + tv.tv_usec / 1000u);
}

static bool is_bb10_os(void)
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
        /* Target ~1024 CSS px wide across the screen in Desktop mode */
        double z = (double)app->screen_w / 1024.0;
        if (z < 0.65) z = 0.65;
        if (z > 2.0) z = 2.0;
        return z;
    }

    /* Mobile mode: target ~390 CSS px wide on phones, ~640 CSS px on landscape tablet */
    double target_css = (!is_bb10_os() && app->screen_w >= 1000) ? 640.0 : 390.0;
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
        /* PlayBook landscape 1024x600: default to Desktop mode */
        app->ui_scale = 1.0;
        app->top_bar_h = 48;
        app->btn_w = 60;
        app->desktop_mode = true;
    } else {
        /* BB10 phones (Leap/Z30/Z10/Q10/Classic/Passport): default to Mobile mode */
        double s = (double)min_dim / 540.0;
        if (s < 1.0) s = 1.0;
        if (s > 2.25) s = 2.25;
        app->ui_scale = s;
        app->top_bar_h = (int)(52.0 * s + 0.5);
        app->btn_w = (int)(50.0 * s + 0.5);
        app->desktop_mode = false;
    }

    app->page_zoom = compute_zoom_for_mode(app);

    int pad = (int)(6.0 * app->ui_scale + 0.5);
    app->url_x = app->btn_w * 3 + pad;
    app->home_x = w - app->btn_w;
    app->mode_x = app->home_x - app->btn_w;
    app->url_w = app->mode_x - app->url_x - pad;
    if (app->url_w < 120)
        app->url_w = 120;
}

static void apply_view_mode(struct al_app *app)
{
    app->page_zoom = compute_zoom_for_mode(app);
    if (!app->web_view)
        return;
    WebKitSettings *settings = webkit_web_view_get_settings(app->web_view);
    if (settings)
        webkit_settings_set_user_agent(settings, app->desktop_mode ? AL_UA_DESKTOP : AL_UA_MOBILE);
    webkit_web_view_set_zoom_level(app->web_view, app->page_zoom);
    fprintf(stderr, "[al-browser] mode=%s zoom=%.2f\n",
            app->desktop_mode ? "desktop" : "mobile", app->page_zoom);
    fflush(stderr);
    app->bar_dirty = true;
}

/* Immediately halt active fetches and JS timers on the current page.
 * When jettison_dom is true, also drop the old DOM and clear in-memory caches
 * before starting the next navigation so RAM and CPU stay lean. */
static void halt_current_page(struct al_app *app, bool jettison_dom)
{
    if (!app->web_view)
        return;
    webkit_web_view_stop_loading(app->web_view);
    app->is_loading = false;
    app->progress = 0.0;

    if (jettison_dom) {
        webkit_web_view_run_javascript(
            app->web_view,
            "try{window.stop();for(var i=1;i<2048;i++){clearTimeout(i);clearInterval(i);}"
            "if(document.body)document.body.innerHTML='';}catch(e){}",
            NULL, NULL, NULL);
        WebKitWebContext *ctx = webkit_web_view_get_context(app->web_view);
        if (ctx)
            webkit_web_context_clear_cache(ctx);
    } else {
        webkit_web_view_run_javascript(
            app->web_view,
            "try{window.stop();for(var i=1;i<2048;i++){clearTimeout(i);clearInterval(i);}}catch(e){}",
            NULL, NULL, NULL);
    }
    app->bar_dirty = true;
}

static void update_web_geometry(struct al_app *app)
{
    /* Keep the EGL child window fixed below the top bar; the virtual keyboard
     * renders as a system overlay above it, avoiding GPU surface resize stalls. */
    (void)app;
}

static void load_home(struct al_app *app)
{
    app->editing_url = false;
    virtualkeyboard_hide();
    halt_current_page(app, true);
    webkit_web_view_load_html(app->web_view, HOME_HTML, "about:home");
    snprintf(app->url_buf, sizeof(app->url_buf), "about:home");
    app->bar_dirty = true;
}

static void navigate_to_text(struct al_app *app, const char *raw)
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
        snprintf(target, sizeof(target), "https://www.google.com/search?q=%s",
                 escaped ? escaped : raw);
        g_free(escaped);
    }

    app->editing_url = false;
    virtualkeyboard_hide();
    halt_current_page(app, true);
    webkit_web_view_load_uri(app->web_view, target);
    g_strlcpy(app->url_buf, target, sizeof(app->url_buf));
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
};

static void draw_button(cairo_t *cr, struct al_app *app, int x, int w,
                        enum al_btn_icon icon, bool enabled, bool pressed)
{
    double s = app->ui_scale;
    double pad_x = 4.0 * s;
    double pad_y = 6.0 * s;

    if (pressed && enabled)
        cairo_set_source_rgb(cr, 0.96, 0.62, 0.15); /* orange tap feedback */
    else
        cairo_set_source_rgb(cr, enabled ? 0.22 : 0.14, enabled ? 0.27 : 0.17, enabled ? 0.35 : 0.22);
    cairo_rectangle(cr, x + pad_x, pad_y, w - 2.0 * pad_x, app->top_bar_h - 2.0 * pad_y);
    cairo_fill(cr);

    if (pressed && enabled)
        cairo_set_source_rgb(cr, 0.05, 0.07, 0.11);
    else if (icon == ICON_MOBILE)
        cairo_set_source_rgb(cr, 0.45, 0.72, 0.98); /* blue accent for Mobile mode */
    else if (icon == ICON_DESKTOP)
        cairo_set_source_rgb(cr, 0.96, 0.62, 0.15); /* orange accent for Desktop mode */
    else
        cairo_set_source_rgb(cr, enabled ? 0.95 : 0.45, enabled ? 0.96 : 0.48, enabled ? 0.98 : 0.52);

    double cx = x + w / 2.0;
    double cy = app->top_bar_h / 2.0;
    cairo_save(cr);
    cairo_set_line_width(cr, 2.5 * s);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    switch (icon) {
    case ICON_BACK:
        cairo_move_to(cr, cx + 7.5 * s, cy);
        cairo_line_to(cr, cx - 6.5 * s, cy);
        cairo_move_to(cr, cx - 0.5 * s, cy - 6.5 * s);
        cairo_line_to(cr, cx - 7.0 * s, cy);
        cairo_line_to(cr, cx - 0.5 * s, cy + 6.5 * s);
        cairo_stroke(cr);
        break;
    case ICON_FORWARD:
        cairo_move_to(cr, cx - 7.5 * s, cy);
        cairo_line_to(cr, cx + 6.5 * s, cy);
        cairo_move_to(cr, cx + 0.5 * s, cy - 6.5 * s);
        cairo_line_to(cr, cx + 7.0 * s, cy);
        cairo_line_to(cr, cx + 0.5 * s, cy + 6.5 * s);
        cairo_stroke(cr);
        break;
    case ICON_REFRESH: {
        double r = 8.2 * s;
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, r, 0.65, 5.45);
        cairo_stroke(cr);
        double ax = cx + r * 0.672;
        double ay = cy - r * 0.741;
        cairo_move_to(cr, ax - 5.5 * s, ay - 0.8 * s);
        cairo_line_to(cr, ax + 1.0 * s, ay + 0.8 * s);
        cairo_line_to(cr, ax - 0.8 * s, ay - 5.5 * s);
        cairo_close_path(cr);
        cairo_fill(cr);
        break;
    }
    case ICON_STOP:
        cairo_move_to(cr, cx - 6.5 * s, cy - 6.5 * s);
        cairo_line_to(cr, cx + 6.5 * s, cy + 6.5 * s);
        cairo_move_to(cr, cx + 6.5 * s, cy - 6.5 * s);
        cairo_line_to(cr, cx - 6.5 * s, cy + 6.5 * s);
        cairo_stroke(cr);
        break;
    case ICON_HOME:
        cairo_move_to(cr, cx - 10.0 * s, cy - 0.5 * s);
        cairo_line_to(cr, cx, cy - 9.5 * s);
        cairo_line_to(cr, cx + 10.0 * s, cy - 0.5 * s);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - 7.0 * s, cy - 1.5 * s);
        cairo_line_to(cr, cx - 7.0 * s, cy + 9.0 * s);
        cairo_line_to(cr, cx - 2.2 * s, cy + 9.0 * s);
        cairo_line_to(cr, cx - 2.2 * s, cy + 3.0 * s);
        cairo_line_to(cr, cx + 2.2 * s, cy + 3.0 * s);
        cairo_line_to(cr, cx + 2.2 * s, cy + 9.0 * s);
        cairo_line_to(cr, cx + 7.0 * s, cy + 9.0 * s);
        cairo_line_to(cr, cx + 7.0 * s, cy - 1.5 * s);
        cairo_stroke(cr);
        break;
    case ICON_MOBILE:
        /* Smartphone outline + home indicator dot */
        cairo_rectangle(cr, cx - 5.5 * s, cy - 9.5 * s, 11.0 * s, 19.0 * s);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - 1.5 * s, cy + 6.2 * s);
        cairo_line_to(cr, cx + 1.5 * s, cy + 6.2 * s);
        cairo_stroke(cr);
        break;
    case ICON_DESKTOP:
        /* Monitor screen + stand */
        cairo_rectangle(cr, cx - 9.5 * s, cy - 8.5 * s, 19.0 * s, 13.0 * s);
        cairo_stroke(cr);
        cairo_move_to(cr, cx, cy + 4.5 * s);
        cairo_line_to(cr, cx, cy + 9.0 * s);
        cairo_move_to(cr, cx - 5.0 * s, cy + 9.0 * s);
        cairo_line_to(cr, cx + 5.0 * s, cy + 9.0 * s);
        cairo_stroke(cr);
        break;
    }

    cairo_restore(cr);
}

static void render_top_bar(struct al_app *app)
{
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

    double s = app->ui_scale;
    double pad_y = 6.0 * s;

    if (!app->bg_cleared) {
        /* Clear the entire backing buffer once to dark slate while WebProcess starts */
        cairo_set_source_rgb(cr, 0.067, 0.094, 0.153);
        cairo_rectangle(cr, 0, 0, app->screen_w, app->screen_h);
        cairo_fill(cr);
    }

    /* Top bar background (dark slate) */
    cairo_set_source_rgb(cr, 0.09, 0.12, 0.18);
    cairo_rectangle(cr, 0, 0, app->screen_w, app->top_bar_h);
    cairo_fill(cr);

    /* Subtle bottom divider */
    cairo_set_source_rgb(cr, 0.22, 0.28, 0.38);
    cairo_rectangle(cr, 0, app->top_bar_h - 1, app->screen_w, 1);
    cairo_fill(cr);

    /* Buttons: Back, Forward, Reload/Stop, Mobile/Desktop toggle, Home */
    draw_button(cr, app, 0, app->btn_w, ICON_BACK, app->can_back, app->active_btn == 0);
    draw_button(cr, app, app->btn_w, app->btn_w, ICON_FORWARD, app->can_forward, app->active_btn == 1);
    draw_button(cr, app, app->btn_w * 2, app->btn_w,
                app->is_loading ? ICON_STOP : ICON_REFRESH, true, app->active_btn == 2);
    draw_button(cr, app, app->mode_x, app->btn_w,
                app->desktop_mode ? ICON_DESKTOP : ICON_MOBILE, true, app->active_btn == 4);
    draw_button(cr, app, app->home_x, app->btn_w, ICON_HOME, true, app->active_btn == 3);

    /* URL box (orange highlight border when editing, blue progress bar when loading) */
    cairo_set_source_rgb(cr, 0.05, 0.07, 0.11);
    cairo_rectangle(cr, app->url_x, pad_y, app->url_w, app->top_bar_h - 2.0 * pad_y);
    cairo_fill(cr);

    if (app->editing_url)
        cairo_set_source_rgb(cr, 0.96, 0.62, 0.15); /* orange focus ring */
    else
        cairo_set_source_rgb(cr, 0.25, 0.35, 0.50);
    cairo_set_line_width(cr, app->editing_url ? 2.5 * s : 1.0 * s);
    cairo_rectangle(cr, app->url_x + 0.5, pad_y + 0.5,
                    app->url_w - 1.0, app->top_bar_h - 2.0 * pad_y - 1.0);
    cairo_stroke(cr);

    /* Loading progress bar in blue */
    if (app->is_loading && app->progress > 0.0 && app->progress < 1.0) {
        double ph = 3.0 * s;
        cairo_set_source_rgb(cr, 0.23, 0.51, 0.96);
        cairo_rectangle(cr, app->url_x + 2.0, app->top_bar_h - pad_y - ph,
                        (app->url_w - 4.0) * app->progress, ph);
        cairo_fill(cr);
    }

    /* URL text (clipped to box) */
    cairo_save(cr);
    double tpad = 10.0 * s;
    cairo_rectangle(cr, app->url_x + tpad, pad_y, app->url_w - 2.0 * tpad, app->top_bar_h - 2.0 * pad_y);
    cairo_clip(cr);
    cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    double font_px = 18.0 * s;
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
    if (event == WEBKIT_LOAD_STARTED && !app->editing_url)
        virtualkeyboard_hide();
    app->can_back = webkit_web_view_can_go_back(view);
    app->can_forward = webkit_web_view_can_go_forward(view);
    const char *uri = webkit_web_view_get_uri(view);
    const char *title = webkit_web_view_get_title(view);
    if (uri && uri[0])
        snprintf(app->url_buf, sizeof(app->url_buf), "%s", uri);
    fprintf(stderr, "[al-browser] load-changed event=%d uri=%s title=%s\n",
            (int)event, uri ? uri : "(null)", title ? title : "(null)");
    fflush(stderr);
    if (event == WEBKIT_LOAD_FINISHED && (getenv("AL_DUMP") || getenv("PB_DUMP"))) {
        const char *d = getenv("AL_DUMP_DELAY");
        if (!d) d = getenv("PB_DUMP_DELAY");
        int delay_s = d ? atoi(d) : 0;
        if (delay_s > 0)
            g_timeout_add_seconds((guint)delay_s, delayed_js_dump_cb, view);
        else
            delayed_js_dump_cb(view);
    }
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
        snprintf(app->url_buf, sizeof(app->url_buf), "%s", uri);
    app->can_back = webkit_web_view_can_go_back(view);
    app->can_forward = webkit_web_view_can_go_forward(view);
    app->bar_dirty = true;
}

static gboolean on_web_process_terminated(WebKitWebView *view,
                                          WebKitWebProcessTerminationReason reason,
                                          gpointer user_data)
{
    (void)view;
    (void)user_data;
    fprintf(stderr, "[al-browser] WebProcess terminated (reason=%d)\n", (int)reason);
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
            halt_current_page(app, false);
            webkit_web_view_reload(app->web_view);
        }
    } else if (x >= app->home_x) {
        app->active_btn = 3;
        load_home(app);
    } else if (x >= app->mode_x) {
        app->active_btn = 4;
        app->desktop_mode = !app->desktop_mode;
        apply_view_mode(app);
        if (strncmp(app->url_buf, "about:", 6) != 0 && app->url_buf[0]) {
            halt_current_page(app, true);
            webkit_web_view_load_uri(app->web_view, app->url_buf);
        }
    } else {
        /* Tapping the URL bar immediately halts active fetches and timers */
        app->active_btn = -1;
        halt_current_page(app, false);
        app->editing_url = true;
        app->edit_buf[0] = '\0';
        virtualkeyboard_change_options(VIRTUALKEYBOARD_LAYOUT_URL, VIRTUALKEYBOARD_ENTER_GO);
        virtualkeyboard_show();
        app->bar_dirty = true;
        return;
    }
    app->bar_dirty = true;
    render_top_bar(app);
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

        /* Route ongoing top-bar touch regardless of where finger moves/lifts. */
        if (app->bar_touch_active && id == app->bar_touch_id) {
            if (type == SCREEN_EVENT_MTOUCH_RELEASE)
                app->bar_touch_active = false;
            return;
        }

        /* Route ongoing webpage touch even if finger drags into top bar. */
        if (app->web_touch_active && id == app->web_touch_id) {
            int32_t wy = pos[1] - app->top_bar_h;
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

        /* Only start new interactions on MTOUCH_TOUCH. */
        if (type != SCREEN_EVENT_MTOUCH_TOUCH)
            return;

        if (pos[1] < app->top_bar_h) {
            app->bar_touch_active = true;
            app->bar_touch_id = id;
            handle_bar_tap(app, pos[0]);
            return;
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
            app->bar_dirty = true;
        }

        int32_t wy = pos[1] - app->top_bar_h;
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
            if (code == VIRTUALKEYBOARD_EVENT_VISIBLE || code == VIRTUALKEYBOARD_EVENT_INFO) {
                app->kb_height = virtualkeyboard_event_get_height(ev);
                update_web_geometry(app);
            } else if (code == VIRTUALKEYBOARD_EVENT_HIDDEN) {
                app->kb_height = 0;
                update_web_geometry(app);
            }
        } else if (domain == navigator_get_domain()) {
            unsigned int code = bps_event_get_code(ev);
            if (code == NAVIGATOR_EXIT) {
                g_main_loop_quit(app->loop);
                return G_SOURCE_REMOVE;
            } else if (code == NAVIGATOR_BACK) {
                if (webkit_web_view_can_go_back(app->web_view))
                    webkit_web_view_go_back(app->web_view);
            } else if (code == NAVIGATOR_SWIPE_DOWN) {
                handle_bar_tap(app, app->url_x + 10);
            } else if (code == NAVIGATOR_LOW_MEMORY) {
                WebKitWebContext *ctx = webkit_web_view_get_context(app->web_view);
                if (ctx)
                    webkit_web_context_clear_cache(ctx);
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

static void on_term_signal(int sig)
{
    (void)sig;
    if (g_quit_loop)
        g_main_loop_quit(g_quit_loop);
}

static void on_crash_signal(int sig, siginfo_t *si, void *uctx)
{
    (void)si;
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

    struct al_app app;
    memset(&app, 0, sizeof(app));
    app.active_btn = -1;

    /* Ensure TLS uses the best available CA bundle on BB10 or PlayBook. */
    if (!getenv("SSL_CERT_DIR")) {
        if (access("/var/rootdata/cacerts", R_OK | X_OK) == 0)
            setenv("SSL_CERT_DIR", "/var/rootdata/cacerts", 0);
        else if (access("/var/tls102/certs", R_OK | X_OK) == 0)
            setenv("SSL_CERT_DIR", "/var/tls102/certs", 0);
        else if (access("/etc/openssl/certs", R_OK | X_OK) == 0)
            setenv("SSL_CERT_DIR", "/etc/openssl/certs", 0);
    }

    sweep_stale_ipc_files();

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

    screen_display_t disp = NULL;
    int disp_size[2] = {0, 0};
    if (screen_get_window_property_pv(app.win, SCREEN_PROPERTY_DISPLAY, (void **)&disp) == 0 && disp)
        screen_get_display_property_iv(disp, SCREEN_PROPERTY_SIZE, disp_size);

    if (disp_size[0] > 0 && disp_size[1] > 0) {
        app.screen_w = disp_size[0];
        app.screen_h = disp_size[1];
    } else if (is_bb10_os()) {
        app.screen_w = 720;
        app.screen_h = 1280;
    } else {
        app.screen_w = 1024;
        app.screen_h = 600;
    }
    compute_layout(&app);
    fprintf(stderr, "[al-browser] display=%dx%d bar=%d btn=%d scale=%.2f zoom=%.2f\n",
            app.screen_w, app.screen_h, app.top_bar_h, app.btn_w, app.ui_scale, app.page_zoom);

    snprintf(app.group_name, sizeof(app.group_name), "al-wpe-%d", (int)getpid());
    setenv("AL_WPE_GROUP", app.group_name, 1);
    screen_create_window_group(app.win, app.group_name);

    int usage = SCREEN_USAGE_WRITE | SCREEN_USAGE_NATIVE;
    int format = SCREEN_FORMAT_RGBA8888;
    int size[2] = { app.screen_w, app.screen_h };
    int sens = SCREEN_SENSITIVITY_ALWAYS;
    screen_set_window_property_iv(app.win, SCREEN_PROPERTY_USAGE, &usage);
    screen_set_window_property_iv(app.win, SCREEN_PROPERTY_FORMAT, &format);
    screen_set_window_property_iv(app.win, SCREEN_PROPERTY_SIZE, size);
    screen_set_window_property_iv(app.win, SCREEN_PROPERTY_BUFFER_SIZE, size);
    screen_set_window_property_iv(app.win, SCREEN_PROPERTY_SENSITIVITY, &sens);
    screen_create_window_buffers(app.win, 1);

    screen_request_events(app.screen_ctx);
    navigator_request_events(0);
    virtualkeyboard_request_events(0);

    if (!wpe_loader_init("libWPEBackend-al.so") &&
        !wpe_loader_init("libWPEBackend-playbook.so")) {
        fprintf(stderr, "[al-browser] wpe_loader_init failed\n");
        return 1;
    }

    app.wpe_backend = wpe_view_backend_create();
    al_wpe_view_set_window_group(app.wpe_backend, app.group_name, 0, app.top_bar_h,
                                 (uint32_t)app.screen_w, (uint32_t)(app.screen_h - app.top_bar_h));

    WebKitWebViewBackend *wk_backend = webkit_web_view_backend_new(
        app.wpe_backend, (GDestroyNotify)wpe_view_backend_destroy, app.wpe_backend);

    guint mem_limit = is_bb10_os() ? 360 : 220;
    const char *env_ram = getenv("PHY_RAM_SIZE_KB");
    if (env_ram && atoi(env_ram) >= 2800000)
        mem_limit = 512; /* 3 GB BB10 devices (Passport) */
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

    WebKitWebContext *ctx = WEBKIT_WEB_CONTEXT(g_object_new(
        WEBKIT_TYPE_WEB_CONTEXT,
        "memory-pressure-settings", mps,
        NULL));
    webkit_memory_pressure_settings_free(mps);
    webkit_web_context_set_cache_model(ctx, WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER);

    WebKitSettings *settings = webkit_settings_new_with_settings(
        "enable-javascript", TRUE,
        "enable-page-cache", FALSE,
        "enable-smooth-scrolling", FALSE,
        "enable-webgl", FALSE,
        "enable-webaudio", FALSE,
        "enable-developer-extras", FALSE,
        "user-agent", app.desktop_mode ? AL_UA_DESKTOP : AL_UA_MOBILE,
        NULL);

    app.web_view = WEBKIT_WEB_VIEW(g_object_new(
        WEBKIT_TYPE_WEB_VIEW,
        "backend", wk_backend,
        "web-context", ctx,
        "settings", settings,
        NULL));
    g_object_unref(settings);

    apply_view_mode(&app);

    AlImContext *im_ctx = (AlImContext *)g_object_new(al_im_context_get_type(), NULL);
    im_ctx->app = &app;
    webkit_web_view_set_input_method_context(app.web_view, WEBKIT_INPUT_METHOD_CONTEXT(im_ctx));
    g_object_unref(im_ctx);

    g_signal_connect(app.web_view, "load-changed", G_CALLBACK(on_load_changed), &app);
    g_signal_connect(app.web_view, "load-failed", G_CALLBACK(on_load_failed), &app);
    g_signal_connect(app.web_view, "load-failed-with-tls-errors", G_CALLBACK(on_tls_error), &app);
    g_signal_connect(app.web_view, "notify::estimated-load-progress", G_CALLBACK(on_progress_changed), &app);
    g_signal_connect(app.web_view, "notify::uri", G_CALLBACK(on_uri_changed), &app);
    g_signal_connect(app.web_view, "web-process-terminated", G_CALLBACK(on_web_process_terminated), &app);

    app.bar_dirty = true;
    render_top_bar(&app);

    if (argc > 1 && argv[1][0])
        navigate_to_text(&app, argv[1]);
    else
        load_home(&app);

    app.loop = g_main_loop_new(NULL, FALSE);
    g_quit_loop = app.loop;
    signal(SIGTERM, on_term_signal);
    signal(SIGINT, on_term_signal);
    g_timeout_add(16, poll_bps_cb, &app);
    g_main_loop_run(app.loop);
    g_quit_loop = NULL;

    g_main_loop_unref(app.loop);
    virtualkeyboard_hide();
    screen_stop_events(app.screen_ctx);
    screen_destroy_window(app.win);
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
