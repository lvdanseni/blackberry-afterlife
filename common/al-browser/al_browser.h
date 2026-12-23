#ifndef AL_BROWSER_H
#define AL_BROWSER_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include <glib.h>
#include <screen/screen.h>
#include <wpe/webkit.h>
#include <wpe/wpe.h>

#ifndef AL_BROWSER_BUILD_DATE
#define AL_BROWSER_BUILD_DATE __DATE__
#endif

#define AL_MAX_TABS      16
#define AL_MAX_BOOKMARKS 128
#define AL_MAX_HISTORY   250
#define AL_MAX_SITES     128

enum al_search_engine {
    AL_SEARCH_DDG_LITE = 0,
    AL_SEARCH_DDG      = 1,
    AL_SEARCH_GOOGLE   = 2,
};

enum al_cookie_policy {
    AL_COOKIE_NO_THIRD_PARTY = 0,
    AL_COOKIE_ALL            = 1,
    AL_COOKIE_NEVER          = 2,
};

struct al_settings {
    int search_engine;    /* enum al_search_engine */
    bool adblock;         /* Native WebKit DFA ad & tracker filter */
    bool block_fonts;     /* Block heavy web fonts (ON by default) */
    bool lazy_images;     /* Inject loading=lazy + decoding=async */
    bool default_desktop; /* Default view mode (false = Mobile) */
    bool javascript;      /* Enable JavaScript */
    int cookie_policy;    /* enum al_cookie_policy */
    bool allow_gps;       /* Allow Geolocation via BPS GPS (OFF by default) */
    bool allow_media;     /* Allow camera/mic permission (OFF by default) */
    int max_video_res;    /* Max video height cap: 360, 480, 720, or 0 (Auto) */
};

struct al_tab {
    char url[1024];
    char title[256];
    int scroll_y;
    bool desktop_mode;
};

struct al_bookmark {
    char title[256];
    char url[1024];
};

struct al_history_entry {
    long long ts;
    char title[256];
    char url[1024];
};

struct al_site_pref {
    char host[192];
    bool desktop_mode;
};

struct al_app {
    GMainLoop *loop;
    screen_context_t screen_ctx;
    screen_window_t win;
    screen_window_t fs_btn_win;
    int fs_btn_x;
    int fs_btn_y;
    int fs_btn_w;
    int fs_btn_h;
    bool fs_btn_visible;
    bool fs_btn_pressed;
    guint fs_btn_timer_id;
    guint fs_exit_fallback_timer_id;

    /* Native bottom fullscreen playback bar (allocated once, cropped on rotate) */
    screen_window_t fs_ctrl_win;
    int fs_ctrl_buf_w;
    int fs_ctrl_h;
    int fs_scrub_x0;
    int fs_scrub_w;
    int fs_scrub_row_h;
    int fs_ctrl_active_btn; /* -1 none, 0=-10s, 1=play/pause, 2=+10s, 3=mute */
    bool fs_scrub_active;
    int fs_scrub_id;
    double fs_scrub_ratio;
    guint fs_ctrl_hl_timer_id;
    int last_ctrl_sec;
    int last_ctrl_dur;
    bool last_ctrl_paused;
    bool last_ctrl_muted;

    /* Native inline floating [ Fullscreen ] pill shown when a video is visible */
    screen_window_t vid_fs_win;
    int vid_fs_x;
    int vid_fs_y;
    int vid_fs_w;
    int vid_fs_h;
    bool vid_fs_visible;
    bool vid_fs_pressed;
    guint vid_fs_hl_timer_id;
    bool fs_transition_busy;
    gint64 fs_touch_lockout_until_us;

    /* Live HTML5 video state reported by AL_MEDIA_UI_JS */
    bool vid_has_visible;
    bool vid_paused;
    bool vid_muted;
    double vid_time;
    double vid_duration;

    char group_name[64];
    char profile_dir[256];

    /* Dynamic display and toolbar geometry */
    int native_w;
    int native_h;
    int orientation;
    int screen_w;
    int screen_h;
    int top_bar_h;
    int btn_w;
    int url_x;
    int url_w;
    int reader_x;
    int star_x;
    int tabs_x;
    int mode_x;
    int home_x;
    double ui_scale;
    double page_zoom;
    bool desktop_mode;
    bool in_fullscreen;
    bool reader_active;
    bool bg_cleared;

    struct wpe_view_backend *wpe_backend;
    WebKitWebContext *web_ctx;
    WebKitWebsiteDataManager *data_mgr;
    WebKitUserContentManager *ucm;
    WebKitUserContentFilterStore *filter_store;
    WebKitUserContentFilter *filter_adblock;
    WebKitUserContentFilter *filter_fonts;
    WebKitUserScript *compat_script;
    WebKitUserScript *media_cap_script;
    WebKitUserScript *media_ui_script;
    WebKitUserScript *lazy_img_script;
    WebKitGeolocationManager *geo_mgr;
    WebKitWebView *web_view;

    bool geo_active;

    /* Persistent profile state */
    struct al_settings cfg;
    struct al_tab tabs[AL_MAX_TABS];
    int tab_count;
    int active_tab;
    int pending_scroll_y;
    int pending_switch_tab;
    bool switching_tab;

    struct al_bookmark bookmarks[AL_MAX_BOOKMARKS];
    int bookmark_count;

    struct al_history_entry history[AL_MAX_HISTORY];
    int history_count;

    struct al_site_pref sites[AL_MAX_SITES];
    int site_count;

    char status_msg[160];
    char crashed_url[1024];
    int crashed_reason;

    int kb_height;
    bool editing_url;
    bool is_loading;
    double progress;
    bool can_back;
    bool can_forward;
    char url_buf[1024];
    char title_buf[256];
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

    int active_btn; /* -1 none, 0=<, 1=>, 2=R/X, 3=Home, 4=Mode, 5=Tabs, 6=Star, 7=Reader */
    bool bar_dirty;
};

/* Helpers implemented in al_browser.c */
bool is_bb10_os(void);
void halt_current_page(struct al_app *app, bool jettison_dom);
void apply_view_mode(struct al_app *app);
void apply_settings_live(struct al_app *app);
void navigate_to_url(struct al_app *app, const char *url);
void navigate_to_text(struct al_app *app, const char *raw);
void load_al_page(struct al_app *app, const char *page_url);
void switch_to_tab(struct al_app *app, int index);
int create_new_tab(struct al_app *app, const char *url, bool make_active);
void close_tab_at(struct al_app *app, int index);
void close_other_tabs(struct al_app *app);
void toggle_reader_mode(struct al_app *app);

/* Profile & state management (al_profile.c) */
void al_profile_init(struct al_app *app);
void al_settings_save(const struct al_app *app);
void al_tabs_save(const struct al_app *app);
void al_bookmarks_save(const struct al_app *app);
void al_history_save(const struct al_app *app);
void al_sites_save(const struct al_app *app);

bool al_extract_host(const char *url, char *out, size_t out_sz);
bool al_site_lookup_desktop(const struct al_app *app, const char *url, bool *out_desktop);
void al_site_set_desktop(struct al_app *app, const char *url, bool desktop);

int al_bookmark_find(const struct al_app *app, const char *url);
bool al_bookmark_toggle(struct al_app *app, const char *title, const char *url);
void al_bookmark_remove(struct al_app *app, int idx);

void al_history_record(struct al_app *app, const char *title, const char *url);
void al_history_clear(struct al_app *app);

/* Native WebKit content filters & scripts (al_content.c) */
void al_content_init(struct al_app *app);
void al_content_apply(struct al_app *app);
const char *al_reader_mode_script(void);

/* Internal al:// pages and JS bridge (al_pages.c) */
void al_pages_register(struct al_app *app);
char *al_pages_render_html(struct al_app *app, const char *page_url);

#endif /* AL_BROWSER_H */
