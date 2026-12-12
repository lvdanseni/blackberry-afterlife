/* pb-browser: Minimal, low-RAM standalone WPE WebKit 2.36.8 browser for
 * BlackBerry PlayBook (1024x600, QNX 6.5, PowerVR SGX540 GLES 2.0).
 *
 * Uses libscreen + Cairo for a single 48px top bar (Back, Forward, Reload/Stop,
 * URL bar, Home) and libWPEBackend-playbook.so so WPEWebProcess composites
 * directly into a hardware-accelerated SCREEN_CHILD_WINDOW below the bar.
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

#include "pb_wpe_backend.h"

#define SCREEN_W   1024
#define SCREEN_H   600
#define TOP_BAR_H  48

#define BTN_W      64
#define URL_X      (BTN_W * 3 + 6)
#define URL_W      (SCREEN_W - URL_X - BTN_W - 6)
#define HOME_X     (SCREEN_W - BTN_W)

#define MAX_TOUCHES 10

static const char *HOME_HTML =
    "<!doctype html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>PB Browser</title>"
    "<style>"
    "body{margin:0;padding:24px 28px;font-family:sans-serif;background:#111827;color:#f3f4f6;}"
    "h1{font-size:22px;margin:0 0 16px 0;font-weight:600;}"
    ".grid{display:grid;grid-template-columns:repeat(3,1fr);gap:12px;max-width:940px;}"
    "a{display:block;padding:16px 16px;border-radius:10px;background:#1f2937;"
    "color:#93c5fd;text-decoration:none;font-size:19px;font-weight:600;"
    "border:1px solid #374151;}"
    "a span{display:block;font-size:13px;color:#9ca3af;font-weight:400;margin-top:4px;}"
    "p{margin-top:18px;color:#9ca3af;font-size:14px;}"
    "</style></head><body>"
    "<h1>PB Browser (WPE WebKit + TLS 1.3 / ML-KEM)</h1>"
    "<div class='grid'>"
    "<a href='https://www.google.com/'>Google<span>www.google.com</span></a>"
    "<a href='https://duckduckgo.com/'>DuckDuckGo<span>duckduckgo.com</span></a>"
    "<a href='https://fast.com/'>fast.com<span>Internet speed test</span></a>"
    "<a href='https://www.howsmyssl.com/'>How's My SSL?<span>Check TLS 1.3 + cipher</span></a>"
    "<a href='https://en.wikipedia.org/'>Wikipedia<span>en.wikipedia.org</span></a>"
    "<a href='https://browserbench.org/'>BrowserBench<span>browserbench.org</span></a>"
    "</div>"
    "<p>Tap the address bar above (or swipe down from the top bezel) to enter any URL.</p>"
    "</body></html>";

struct pb_app {
    GMainLoop *loop;
    screen_context_t screen_ctx;
    screen_window_t win;
    char group_name[64];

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

    int active_btn; /* -1 none, 0=<, 1=>, 2=R/X, 3=H */
    bool bar_dirty;
};

static uint32_t now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint32_t)(tv.tv_sec * 1000u + tv.tv_usec / 1000u);
}

static void update_web_geometry(struct pb_app *app)
{
    /* Keep the PowerVR SGX540 EGL child window fixed at 1024x552; PlayBook's
     * virtual keyboard renders as a system overlay above it, and avoiding live
     * wsegl resizes prevents squished output and reflow stalls. */
    (void)app;
}

static void load_home(struct pb_app *app)
{
    app->editing_url = false;
    virtualkeyboard_hide();
    webkit_web_view_load_html(app->web_view, HOME_HTML, "about:home");
    snprintf(app->url_buf, sizeof(app->url_buf), "about:home");
    app->bar_dirty = true;
}

static void navigate_to_text(struct pb_app *app, const char *raw)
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
    webkit_web_view_load_uri(app->web_view, target);
    g_strlcpy(app->url_buf, target, sizeof(app->url_buf));
    app->bar_dirty = true;
}

/* ---------- Cairo Top Bar Renderer ---------- */

enum pb_btn_icon {
    ICON_BACK = 0,
    ICON_FORWARD = 1,
    ICON_REFRESH = 2,
    ICON_STOP = 3,
    ICON_HOME = 4,
};

static void draw_button(cairo_t *cr, int x, int w, enum pb_btn_icon icon, bool enabled, bool pressed)
{
    if (pressed && enabled)
        cairo_set_source_rgb(cr, 0.96, 0.62, 0.15); /* orange tap feedback */
    else
        cairo_set_source_rgb(cr, enabled ? 0.22 : 0.14, enabled ? 0.27 : 0.17, enabled ? 0.35 : 0.22);
    cairo_rectangle(cr, x + 4, 6, w - 8, TOP_BAR_H - 12);
    cairo_fill(cr);

    if (pressed && enabled)
        cairo_set_source_rgb(cr, 0.05, 0.07, 0.11);
    else
        cairo_set_source_rgb(cr, enabled ? 0.95 : 0.45, enabled ? 0.96 : 0.48, enabled ? 0.98 : 0.52);

    double cx = x + w / 2.0;
    double cy = TOP_BAR_H / 2.0;
    cairo_save(cr);
    cairo_set_line_width(cr, 2.5);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    switch (icon) {
    case ICON_BACK:
        cairo_move_to(cr, cx + 7.5, cy);
        cairo_line_to(cr, cx - 6.5, cy);
        cairo_move_to(cr, cx - 0.5, cy - 6.5);
        cairo_line_to(cr, cx - 7.0, cy);
        cairo_line_to(cr, cx - 0.5, cy + 6.5);
        cairo_stroke(cr);
        break;
    case ICON_FORWARD:
        cairo_move_to(cr, cx - 7.5, cy);
        cairo_line_to(cr, cx + 6.5, cy);
        cairo_move_to(cr, cx + 0.5, cy - 6.5);
        cairo_line_to(cr, cx + 7.0, cy);
        cairo_line_to(cr, cx + 0.5, cy + 6.5);
        cairo_stroke(cr);
        break;
    case ICON_REFRESH: {
        /* Classic clockwise circular refresh arrow */
        double r = 8.2;
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, r, 0.65, 5.45);
        cairo_stroke(cr);
        /* Arrowhead at the upper-right end of the arc (angle ~5.45 rad = -48 deg) */
        double ax = cx + r * 0.672;
        double ay = cy - r * 0.741;
        cairo_move_to(cr, ax - 5.5, ay - 0.8);
        cairo_line_to(cr, ax + 1.0, ay + 0.8);
        cairo_line_to(cr, ax - 0.8, ay - 5.5);
        cairo_close_path(cr);
        cairo_fill(cr);
        break;
    }
    case ICON_STOP:
        cairo_move_to(cr, cx - 6.5, cy - 6.5);
        cairo_line_to(cr, cx + 6.5, cy + 6.5);
        cairo_move_to(cr, cx + 6.5, cy - 6.5);
        cairo_line_to(cr, cx - 6.5, cy + 6.5);
        cairo_stroke(cr);
        break;
    case ICON_HOME:
        /* Roof */
        cairo_move_to(cr, cx - 10.0, cy - 0.5);
        cairo_line_to(cr, cx, cy - 9.5);
        cairo_line_to(cr, cx + 10.0, cy - 0.5);
        cairo_stroke(cr);
        /* Walls + floor + door */
        cairo_move_to(cr, cx - 7.0, cy - 1.5);
        cairo_line_to(cr, cx - 7.0, cy + 9.0);
        cairo_line_to(cr, cx - 2.2, cy + 9.0);
        cairo_line_to(cr, cx - 2.2, cy + 3.0);
        cairo_line_to(cr, cx + 2.2, cy + 3.0);
        cairo_line_to(cr, cx + 2.2, cy + 9.0);
        cairo_line_to(cr, cx + 7.0, cy + 9.0);
        cairo_line_to(cr, cx + 7.0, cy - 1.5);
        cairo_stroke(cr);
        break;
    }

    cairo_restore(cr);
}

static void render_top_bar(struct pb_app *app)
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
        (unsigned char *)ptr, CAIRO_FORMAT_ARGB32, SCREEN_W, SCREEN_H, stride);
    cairo_t *cr = cairo_create(surf);

    /* Top bar background (dark slate) */
    cairo_set_source_rgb(cr, 0.09, 0.12, 0.18);
    cairo_rectangle(cr, 0, 0, SCREEN_W, TOP_BAR_H);
    cairo_fill(cr);

    /* Subtle bottom divider */
    cairo_set_source_rgb(cr, 0.22, 0.28, 0.38);
    cairo_rectangle(cr, 0, TOP_BAR_H - 1, SCREEN_W, 1);
    cairo_fill(cr);

    /* Buttons: Back, Forward, Reload/Stop, Home */
    draw_button(cr, 0, BTN_W, ICON_BACK, app->can_back, app->active_btn == 0);
    draw_button(cr, BTN_W, BTN_W, ICON_FORWARD, app->can_forward, app->active_btn == 1);
    draw_button(cr, BTN_W * 2, BTN_W, app->is_loading ? ICON_STOP : ICON_REFRESH, true, app->active_btn == 2);
    draw_button(cr, HOME_X, BTN_W, ICON_HOME, true, app->active_btn == 3);

    /* URL box (orange highlight border when editing, blue progress bar when loading) */
    cairo_set_source_rgb(cr, 0.05, 0.07, 0.11);
    cairo_rectangle(cr, URL_X, 6, URL_W, TOP_BAR_H - 12);
    cairo_fill(cr);

    if (app->editing_url)
        cairo_set_source_rgb(cr, 0.96, 0.62, 0.15); /* orange focus ring */
    else
        cairo_set_source_rgb(cr, 0.25, 0.35, 0.50);
    cairo_set_line_width(cr, app->editing_url ? 2.5 : 1.0);
    cairo_rectangle(cr, URL_X + 0.5, 6.5, URL_W - 1, TOP_BAR_H - 13);
    cairo_stroke(cr);

    /* Loading progress bar in blue */
    if (app->is_loading && app->progress > 0.0 && app->progress < 1.0) {
        cairo_set_source_rgb(cr, 0.23, 0.51, 0.96);
        cairo_rectangle(cr, URL_X + 2, TOP_BAR_H - 9, (URL_W - 4) * app->progress, 3);
        cairo_fill(cr);
    }

    /* URL text (clipped to box) */
    cairo_save(cr);
    cairo_rectangle(cr, URL_X + 10, 6, URL_W - 20, TOP_BAR_H - 12);
    cairo_clip(cr);
    cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 18.0);
    cairo_set_source_rgb(cr, 0.94, 0.96, 0.99);

    const char *text = app->editing_url ? app->edit_buf : app->url_buf;
    char display[1030];
    if (app->editing_url)
        snprintf(display, sizeof(display), "%s|", text);
    else
        snprintf(display, sizeof(display), "%s", text);
    cairo_move_to(cr, URL_X + 12, 30);
    cairo_show_text(cr, display);
    cairo_restore(cr);

    cairo_destroy(cr);
    cairo_surface_destroy(surf);

    int dirty[4] = { 0, 0, SCREEN_W, TOP_BAR_H };
    screen_post_window(app->win, buf, 1, dirty, 0);
    app->bar_dirty = false;
}

/* ---------- WebKit Input Method Context (Page Virtual Keyboard) ---------- */

typedef struct {
    WebKitInputMethodContext parent;
    struct pb_app *app;
} PbImContext;

typedef struct {
    WebKitInputMethodContextClass parent_class;
} PbImContextClass;

G_DEFINE_TYPE(PbImContext, pb_im_context, WEBKIT_TYPE_INPUT_METHOD_CONTEXT)

static void pb_im_focus_in(WebKitInputMethodContext *context)
{
    PbImContext *self = (PbImContext *)context;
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

static void pb_im_focus_out(WebKitInputMethodContext *context)
{
    PbImContext *self = (PbImContext *)context;
    if (self->app && !self->app->editing_url)
        virtualkeyboard_hide();
}

static void pb_im_context_init(PbImContext *self)
{
    (void)self;
}

static void pb_im_context_class_init(PbImContextClass *klass)
{
    WebKitInputMethodContextClass *im_class = WEBKIT_INPUT_METHOD_CONTEXT_CLASS(klass);
    im_class->notify_focus_in = pb_im_focus_in;
    im_class->notify_focus_out = pb_im_focus_out;
}

/* ---------- WebKit Signals ---------- */

static void on_js_dump_done(GObject *obj, GAsyncResult *res, gpointer user_data)
{
    (void)user_data;
    GError *err = NULL;
    WebKitJavascriptResult *js = webkit_web_view_run_javascript_finish(WEBKIT_WEB_VIEW(obj), res, &err);
    if (err) {
        fprintf(stderr, "[pb-browser] JS dump error: %s\n", err->message);
        g_error_free(err);
        return;
    }
    if (js) {
        JSCValue *val = webkit_javascript_result_get_js_value(js);
        if (val && jsc_value_is_string(val)) {
            gchar *s = jsc_value_to_string(val);
            fprintf(stderr, "[pb-browser] PAGE TEXT:\n%s\n--- END PAGE TEXT ---\n", s ? s : "");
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
    struct pb_app *app = (struct pb_app *)user_data;
    app->is_loading = (event != WEBKIT_LOAD_FINISHED);
    if (event == WEBKIT_LOAD_STARTED && !app->editing_url)
        virtualkeyboard_hide();
    app->can_back = webkit_web_view_can_go_back(view);
    app->can_forward = webkit_web_view_can_go_forward(view);
    const char *uri = webkit_web_view_get_uri(view);
    const char *title = webkit_web_view_get_title(view);
    if (uri && uri[0])
        snprintf(app->url_buf, sizeof(app->url_buf), "%s", uri);
    fprintf(stderr, "[pb-browser] load-changed event=%d uri=%s title=%s\n",
            (int)event, uri ? uri : "(null)", title ? title : "(null)");
    fflush(stderr);
    if (event == WEBKIT_LOAD_FINISHED && getenv("PB_DUMP")) {
        const char *d = getenv("PB_DUMP_DELAY");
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
    fprintf(stderr, "[pb-browser] load-failed event=%d uri=%s err=%s\n",
            (int)event, failing_uri ? failing_uri : "(null)",
            error ? error->message : "(null)");
    fflush(stderr);
    return FALSE;
}

static gboolean on_tls_error(WebKitWebView *view, const gchar *failing_uri,
                             GTlsCertificate *cert, GTlsCertificateFlags errors, gpointer user_data)
{
    (void)view; (void)cert; (void)user_data;
    fprintf(stderr, "[pb-browser] load-failed-with-tls-errors uri=%s flags=0x%x\n",
            failing_uri ? failing_uri : "(null)", (unsigned)errors);
    fflush(stderr);
    return FALSE;
}

static void on_progress_changed(WebKitWebView *view, GParamSpec *pspec, gpointer user_data)
{
    (void)pspec;
    struct pb_app *app = (struct pb_app *)user_data;
    app->progress = webkit_web_view_get_estimated_load_progress(view);
    app->bar_dirty = true;
}

static void on_uri_changed(WebKitWebView *view, GParamSpec *pspec, gpointer user_data)
{
    (void)pspec;
    struct pb_app *app = (struct pb_app *)user_data;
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
    fprintf(stderr, "[pb-browser] WebProcess terminated (reason=%d)\n", (int)reason);
    return FALSE;
}

/* ---------- Input Handling ---------- */

static gboolean clear_btn_highlight_cb(gpointer user_data)
{
    struct pb_app *app = (struct pb_app *)user_data;
    if (app->active_btn != -1) {
        app->active_btn = -1;
        app->bar_dirty = true;
    }
    return G_SOURCE_REMOVE;
}

static void handle_bar_tap(struct pb_app *app, int x)
{
    if (x < BTN_W) {
        app->active_btn = 0;
        if (webkit_web_view_can_go_back(app->web_view))
            webkit_web_view_go_back(app->web_view);
    } else if (x < BTN_W * 2) {
        app->active_btn = 1;
        if (webkit_web_view_can_go_forward(app->web_view))
            webkit_web_view_go_forward(app->web_view);
    } else if (x < BTN_W * 3) {
        app->active_btn = 2;
        if (app->is_loading)
            webkit_web_view_stop_loading(app->web_view);
        else
            webkit_web_view_reload(app->web_view);
    } else if (x >= HOME_X) {
        app->active_btn = 3;
        load_home(app);
    } else {
        app->active_btn = -1;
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

static void send_axis_2d(struct pb_app *app, int32_t anchor_x, int32_t anchor_y, double dx, double dy)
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

static void send_pointer_click(struct pb_app *app, int32_t x, int32_t y)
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

static void flush_web_touch_drag(struct pb_app *app)
{
    if (!app->web_touch_active || !app->touch_moved_pending)
        return;
    app->touch_moved_pending = false;

    int32_t total_dx = app->touch_cur_x - app->touch_start_x;
    int32_t total_dy = app->touch_cur_y - app->touch_start_y;
    int32_t adx = total_dx < 0 ? -total_dx : total_dx;
    int32_t ady = total_dy < 0 ? -total_dy : total_dy;

    if (!app->web_dragging) {
        if (adx < 10 && ady < 10)
            return;
        app->web_dragging = true;
        app->allow_x = (adx >= ady / 2);
        app->allow_y = (ady >= adx / 2);
        if (!app->allow_x && !app->allow_y) {
            app->allow_x = true;
            app->allow_y = true;
        }
    }

    if (adx >= 32)
        app->allow_x = true;
    if (ady >= 32)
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

static void handle_screen_event(struct pb_app *app, screen_event_t sev)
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
            int32_t wy = pos[1] - TOP_BAR_H;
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
                    if (abs_d(app->mom_vx) > 2.5 || abs_d(app->mom_vy) > 2.5) {
                        if (app->mom_vx > 65.0) app->mom_vx = 65.0;
                        if (app->mom_vx < -65.0) app->mom_vx = -65.0;
                        if (app->mom_vy > 65.0) app->mom_vy = 65.0;
                        if (app->mom_vy < -65.0) app->mom_vy = -65.0;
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

        if (pos[1] < TOP_BAR_H) {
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

        int32_t wy = pos[1] - TOP_BAR_H;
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
    struct pb_app *app = (struct pb_app *)user_data;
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
                handle_bar_tap(app, URL_X + 10);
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
    /* Remove leftover /dev/shmem/WK2Shm.<deadpid>.* from any crashed run. */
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
    fprintf(stderr, "[pb-browser] Caught signal %d pc=%p lr=%p sp=%p\n",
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
    struct pb_app app;
    memset(&app, 0, sizeof(app));
    app.active_btn = -1;

    /* Ensure TLS uses our persisted PlayBook CA bundle. */
    if (!getenv("SSL_CERT_DIR"))
        setenv("SSL_CERT_DIR", "/var/tls102/certs", 0);

    sweep_stale_ipc_files();

    if (bps_initialize() != BPS_SUCCESS) {
        fprintf(stderr, "[pb-browser] bps_initialize failed\n");
        return 1;
    }

    if (screen_create_context(&app.screen_ctx, SCREEN_APPLICATION_CONTEXT) != 0) {
        fprintf(stderr, "[pb-browser] screen_create_context failed: %s\n", strerror(errno));
        return 1;
    }
    if (screen_create_window(&app.win, app.screen_ctx) != 0) {
        fprintf(stderr, "[pb-browser] screen_create_window failed: %s\n", strerror(errno));
        return 1;
    }

    snprintf(app.group_name, sizeof(app.group_name), "pb-wpe-%d", (int)getpid());
    setenv("PB_WPE_GROUP", app.group_name, 1);
    screen_create_window_group(app.win, app.group_name);

    int usage = SCREEN_USAGE_WRITE | SCREEN_USAGE_NATIVE;
    int format = SCREEN_FORMAT_RGBA8888;
    int size[2] = { SCREEN_W, SCREEN_H };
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

    if (!wpe_loader_init("libWPEBackend-playbook.so")) {
        fprintf(stderr, "[pb-browser] wpe_loader_init(libWPEBackend-playbook.so) failed\n");
        return 1;
    }

    app.wpe_backend = wpe_view_backend_create();
    pb_wpe_view_set_window_group(app.wpe_backend, app.group_name, 0, TOP_BAR_H,
                                 SCREEN_W, SCREEN_H - TOP_BAR_H);

    WebKitWebViewBackend *wk_backend = webkit_web_view_backend_new(
        app.wpe_backend, (GDestroyNotify)wpe_view_backend_destroy, app.wpe_backend);

    WebKitMemoryPressureSettings *mps = webkit_memory_pressure_settings_new();
    webkit_memory_pressure_settings_set_memory_limit(mps, 220);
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
    /* Lowest-RAM cache policy for 1 GB PlayBook. */
    webkit_web_context_set_cache_model(ctx, WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER);

    WebKitSettings *settings = webkit_settings_new_with_settings(
        "enable-javascript", TRUE,
        "enable-page-cache", FALSE,
        "enable-smooth-scrolling", FALSE,
        "enable-webgl", FALSE,
        "enable-webaudio", FALSE,
        "enable-developer-extras", FALSE,
        NULL);

    app.web_view = WEBKIT_WEB_VIEW(g_object_new(
        WEBKIT_TYPE_WEB_VIEW,
        "backend", wk_backend,
        "web-context", ctx,
        "settings", settings,
        NULL));
    g_object_unref(settings);

    PbImContext *im_ctx = (PbImContext *)g_object_new(pb_im_context_get_type(), NULL);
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
    /* Unlink our own view IPC files before _exit(0); closing our IPC sockets
     * makes WPEWebProcess and WPENetworkProcess exit cleanly via didClose()
     * without hitting PowerVR SGX540 GL teardown segfaults. */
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
