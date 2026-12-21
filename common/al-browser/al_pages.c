/* Built-in al:// pages (al://home, al://tabs, al://history, al://settings)
 * and trusted-origin JS-to-C bridge.
 *
 * Security:
 *   - Every user-controlled string (titles, URLs, hosts) is HTML-escaped.
 *   - The JS message handler ONLY accepts commands when the active WebView URI
 *     starts with "al://", so external websites can never touch browser state.
 */

#include "al_browser.h"

#include <gio/gio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void append_escaped(GString *s, const char *txt)
{
    if (!txt)
        return;
    for (const char *p = txt; *p; p++) {
        switch (*p) {
        case '&':  g_string_append(s, "&amp;"); break;
        case '<':  g_string_append(s, "&lt;"); break;
        case '>':  g_string_append(s, "&gt;"); break;
        case '"':  g_string_append(s, "&quot;"); break;
        case '\'': g_string_append(s, "&#39;"); break;
        default:   g_string_append_c(s, *p); break;
        }
    }
}

static bool is_safe_nav_url(const char *url)
{
    if (!url || !url[0])
        return false;
    return strncmp(url, "https://", 8) == 0 ||
           strncmp(url, "http://", 7) == 0 ||
           strncmp(url, "al://", 5) == 0;
}

static const char *AL_PAGE_CSS =
    "*{box-sizing:border-box;}"
    "body{margin:0;padding:16px 18px 36px;font-family:sans-serif;background:#111827;color:#f3f4f6;}"
    ".nav{display:flex;flex-wrap:wrap;gap:8px;margin-bottom:16px;padding-bottom:12px;border-bottom:1px solid #374151;align-items:center;}"
    ".nav a{padding:8px 14px;border-radius:8px;background:#1f2937;color:#e5e7eb;text-decoration:none;font-size:15px;font-weight:600;border:1px solid #374151;}"
    ".nav a.act{background:#1d4ed8;color:#fff;border-color:#3b82f6;}"
    ".brand{font-size:18px;font-weight:700;color:#f9fafb;margin-right:auto;}"
    ".badge{display:inline-block;font-size:11px;padding:2px 7px;border-radius:5px;background:#1e3a5f;color:#93c5fd;margin-left:6px;vertical-align:middle;}"
    ".badge.org{background:#431407;color:#fb923c;}"
    ".msg{padding:10px 14px;margin-bottom:14px;border-radius:8px;background:#1e3a5f;border:1px solid #3b82f6;color:#dbeafe;font-size:14px;}"
    "h2{font-size:15px;text-transform:uppercase;letter-spacing:0.05em;color:#9ca3af;margin:18px 0 8px 0;}"
    ".grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(175px,1fr));gap:10px;max-width:980px;}"
    ".tile{display:block;padding:12px 14px;border-radius:10px;background:#1f2937;color:#93c5fd;text-decoration:none;font-size:15px;font-weight:600;border:1px solid #374151;position:relative;}"
    ".tile span{display:block;font-size:12px;color:#9ca3af;font-weight:400;margin-top:3px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;}"
    ".sform{display:flex;gap:8px;max-width:720px;margin-bottom:14px;}"
    ".sform input{flex:1;padding:10px 12px;border-radius:8px;border:1px solid #4b5563;background:#0b1120;color:#f9fafb;font-size:16px;}"
    ".btn{padding:9px 14px;border-radius:8px;border:1px solid #3b82f6;background:#1d4ed8;color:#fff;font-size:14px;font-weight:600;cursor:pointer;}"
    ".btn.sec{background:#1f2937;border-color:#4b5563;color:#e5e7eb;}"
    ".btn.warn{background:#431407;border-color:#f97316;color:#fdba74;}"
    ".list{display:flex;flex-direction:column;gap:8px;max-width:920px;}"
    ".row{display:flex;align-items:center;gap:10px;padding:11px 14px;border-radius:10px;background:#1f2937;border:1px solid #374151;}"
    ".row.act{border-color:#3b82f6;background:#172554;}"
    ".row-main{flex:1;min-width:0;text-decoration:none;color:inherit;}"
    ".row-title{font-size:15px;font-weight:600;color:#f9fafb;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;}"
    ".row-sub{font-size:12px;color:#9ca3af;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;margin-top:2px;}"
    ".set-row{display:flex;align-items:center;justify-content:space-between;gap:12px;padding:12px 14px;border-radius:10px;background:#1f2937;border:1px solid #374151;}"
    ".set-lbl{font-size:15px;font-weight:600;color:#f9fafb;}"
    ".set-desc{font-size:12px;color:#9ca3af;margin-top:2px;}"
    ".segs{display:flex;gap:6px;flex-wrap:wrap;}"
    ".seg{padding:7px 11px;border-radius:7px;border:1px solid #4b5563;background:#111827;color:#d1d5db;font-size:13px;font-weight:600;}"
    ".seg.on{background:#1d4ed8;border-color:#60a5fa;color:#fff;}"
    ".seg.on-org{background:#9a3412;border-color:#fb923c;color:#fff;}"
    ".empty{color:#9ca3af;font-size:14px;padding:10px 0;}";

static void append_header(GString *s, const struct al_app *app, const char *page_title, const char *active_nav)
{
    g_string_append_printf(
        s,
        "<!doctype html><html><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>%s - AL Browser</title><style>%s</style>"
        "<script>function alCmd(c){try{window.webkit.messageHandlers.al.postMessage(c);}catch(e){}}</script>"
        "</head><body>"
        "<div class='nav'>"
        "<div class='brand'>AL Browser<span class='badge'>TLS 1.3</span></div>"
        "<a href='al://home' class='%s'>Home</a>"
        "<a href='al://tabs' class='%s'>Tabs (%d)</a>"
        "<a href='al://history' class='%s'>History</a>"
        "<a href='al://settings' class='%s'>Settings</a>"
        "</div>",
        page_title, AL_PAGE_CSS,
        strcmp(active_nav, "home") == 0 ? "act" : "",
        strcmp(active_nav, "tabs") == 0 ? "act" : "", app->tab_count,
        strcmp(active_nav, "history") == 0 ? "act" : "",
        strcmp(active_nav, "settings") == 0 ? "act" : "");

    if (app->status_msg[0]) {
        g_string_append(s, "<div class='msg'>");
        append_escaped(s, app->status_msg);
        g_string_append(s, "</div>");
    }
}

static void append_default_tile(GString *s, const char *name, const char *sub,
                                const char *url)
{
    g_string_append(s, "<a class='tile' href='");
    append_escaped(s, url);
    g_string_append(s, "'>");
    append_escaped(s, name);
    g_string_append(s, "<span>");
    append_escaped(s, sub);
    g_string_append(s, "</span></a>");
}

static char *render_home_html(const struct al_app *app)
{
    GString *s = g_string_sized_new(8192);
    append_header(s, app, "Home", "home");

    const char *se_name = (app->cfg.search_engine == AL_SEARCH_DDG_LITE) ? "DuckDuckGo Lite" :
                          (app->cfg.search_engine == AL_SEARCH_DDG)      ? "DuckDuckGo" : "Google";
    g_string_append_printf(
        s,
        "<form class='sform' onsubmit=\"event.preventDefault();"
        "var q=document.getElementById('q').value;if(q)alCmd('search:'+q);\">"
        "<input id='q' type='text' placeholder='Search with %s or enter URL...'>"
        "<button class='btn' type='submit'>Go</button></form>",
        se_name);

    /* User bookmarks */
    g_string_append(s, "<h2>Your Bookmarks</h2>");
    if (app->bookmark_count == 0) {
        g_string_append(s, "<div class='empty'>No saved bookmarks yet. Tap the Star button in the top bar while on any site to save it here.</div>");
    } else {
        g_string_append(s, "<div class='list'>");
        for (int i = 0; i < app->bookmark_count; i++) {
            g_string_append(s, "<div class='row'><a class='row-main' href='");
            append_escaped(s, app->bookmarks[i].url);
            g_string_append(s, "'><div class='row-title'>");
            append_escaped(s, app->bookmarks[i].title);
            g_string_append(s, "</div><div class='row-sub'>");
            append_escaped(s, app->bookmarks[i].url);
            g_string_append_printf(
                s,
                "</div></a><button class='btn sec' onclick=\"alCmd('bm_del:%d')\">Remove</button></div>",
                i);
        }
        g_string_append(s, "</div>");
    }

    /* Categorized default bookmarks */
    g_string_append(s, "<h2>Search</h2><div class='grid'>");
    append_default_tile(s, "DuckDuckGo Lite", "lite.duckduckgo.com", "https://lite.duckduckgo.com/lite/");
    append_default_tile(s, "Google", "www.google.com", "https://www.google.com/");
    g_string_append(s, "</div>");

    g_string_append(s, "<h2>Social &amp; Media</h2><div class='grid'>");
    append_default_tile(s, "YouTube", "m.youtube.com", "https://m.youtube.com/");
    append_default_tile(s, "WhatsApp Web", "web.whatsapp.com", "https://web.whatsapp.com/");
    append_default_tile(s, "Facebook", "m.facebook.com", "https://m.facebook.com/");
    append_default_tile(s, "Instagram", "instagram.com", "https://www.instagram.com/");
    g_string_append(s, "</div>");

    g_string_append(s, "<h2>Reading &amp; News</h2><div class='grid'>");
    append_default_tile(s, "Wikipedia", "en.m.wikipedia.org", "https://en.m.wikipedia.org/");
    append_default_tile(s, "Hacker News", "news.ycombinator.com", "https://news.ycombinator.com/");
    append_default_tile(s, "Reddit", "www.reddit.com", "https://www.reddit.com/");
    append_default_tile(s, "CNN Lite", "lite.cnn.com", "https://lite.cnn.com/");
    append_default_tile(s, "Internet Archive", "archive.org", "https://archive.org/");
    g_string_append(s, "</div>");

    g_string_append(s, "<h2>Diagnostics</h2><div class='grid'>");
    append_default_tile(s, "How's My SSL?", "howsmyssl.com", "https://www.howsmyssl.com/");
    append_default_tile(s, "Fast.com", "fast.com", "https://fast.com/");
    g_string_append(s, "</div>");

    g_string_append(s, "<h2>Test Videos</h2><div class='grid'>");
    append_default_tile(s, "NASA: The Sun in 4K", "m.youtube.com", "https://m.youtube.com/watch?v=6tmbeLTHC_0");
    append_default_tile(s, "Monterey Bay: Jellyfish", "m.youtube.com", "https://m.youtube.com/watch?v=GluZA66XSFM");
    append_default_tile(s, "Monterey Bay: Kelp Forest", "m.youtube.com", "https://m.youtube.com/watch?v=J2UyOTS3UCE");
    g_string_append(s, "</div>");

    g_string_append_printf(
        s,
        "<p style='margin-top:18px;color:#9ca3af;font-size:12px;'>"
        "Active protections: Ad/Tracker Blocker <b>%s</b> &middot; Web Fonts Blocked <b>%s</b> &middot; "
        "Lazy Images <b>%s</b> &middot; Zero-RAM Tabs: <b>%d/%d</b></p></body></html>",
        app->cfg.adblock ? "ON" : "OFF",
        app->cfg.block_fonts ? "ON" : "OFF",
        app->cfg.lazy_images ? "ON" : "OFF",
        app->tab_count, AL_MAX_TABS);

    return g_string_free(s, FALSE);
}

static char *render_tabs_html(const struct al_app *app)
{
    GString *s = g_string_sized_new(4096);
    append_header(s, app, "Tabs", "tabs");

    g_string_append_printf(
        s,
        "<div style='display:flex;gap:10px;margin-bottom:14px;flex-wrap:wrap;'>"
        "<button class='btn' onclick=\"alCmd('tab_new')\" %s>+ New Tab</button>"
        "<button class='btn sec' onclick=\"alCmd('tab_close_others')\">Close Background Tabs</button>"
        "</div>"
        "<p style='color:#9ca3af;font-size:13px;margin:0 0 12px 0;'>"
        "Zero-RAM tabs: only the active tab stays loaded in WebKit (~220 MB budget). "
        "Background tabs save their URL and scroll position and use ~0 RAM.</p>"
        "<div class='list'>",
        app->tab_count >= AL_MAX_TABS ? "disabled" : "");

    for (int i = 0; i < app->tab_count; i++) {
        bool act = (i == app->active_tab);
        g_string_append_printf(s, "<div class='row%s'>", act ? " act" : "");
        g_string_append_printf(s, "<a class='row-main' href='#' onclick=\"event.preventDefault();alCmd('tab_switch:%d')\">", i);
        g_string_append(s, "<div class='row-title'>");
        append_escaped(s, app->tabs[i].title[0] ? app->tabs[i].title : "Tab");
        if (act)
            g_string_append(s, "<span class='badge'>Active</span>");
        g_string_append_printf(s, "<span class='badge%s'>%s</span>",
                               app->tabs[i].desktop_mode ? " org" : "",
                               app->tabs[i].desktop_mode ? "Desktop" : "Mobile");
        g_string_append(s, "</div><div class='row-sub'>");
        append_escaped(s, app->tabs[i].url);
        g_string_append_printf(
            s,
            "</div></a><button class='btn warn' onclick=\"alCmd('tab_close:%d')\">Close</button></div>",
            i);
    }

    g_string_append(s, "</div></body></html>");
    return g_string_free(s, FALSE);
}

static char *render_history_html(const struct al_app *app)
{
    GString *s = g_string_sized_new(8192);
    append_header(s, app, "History", "history");

    g_string_append(
        s,
        "<div style='display:flex;gap:10px;margin-bottom:14px;max-width:920px;flex-wrap:wrap;'>"
        "<input id='hf' type='text' placeholder='Filter history...' "
        "oninput=\"var q=this.value.toLowerCase();var rows=document.querySelectorAll('.hrow');"
        "for(var i=0;i<rows.length;i++){rows[i].style.display=rows[i].dataset.s.indexOf(q)>=0?'flex':'none';}\" "
        "style='flex:1;min-width:180px;padding:9px 12px;border-radius:8px;border:1px solid #4b5563;background:#0b1120;color:#f9fafb;font-size:15px;'>"
        "<button class='btn warn' onclick=\"alCmd('clear_history')\">Clear History</button>"
        "</div>");

    if (app->history_count == 0) {
        g_string_append(s, "<div class='empty'>History is empty.</div>");
    } else {
        g_string_append(s, "<div class='list'>");
        for (int i = 0; i < app->history_count; i++) {
            char tbuf[32] = "";
            time_t t = (time_t)app->history[i].ts;
            struct tm tm_val;
            if (t > 0 && localtime_r(&t, &tm_val))
                strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M", &tm_val);

            char *lower_t = g_ascii_strdown(app->history[i].title, -1);
            char *lower_u = g_ascii_strdown(app->history[i].url, -1);
            g_string_append(s, "<div class='row hrow' data-s='");
            append_escaped(s, lower_t);
            g_string_append_c(s, ' ');
            append_escaped(s, lower_u);
            g_free(lower_t);
            g_free(lower_u);
            g_string_append(s, "'><a class='row-main' href='");
            append_escaped(s, app->history[i].url);
            g_string_append(s, "'><div class='row-title'>");
            append_escaped(s, app->history[i].title);
            g_string_append(s, "</div><div class='row-sub'>");
            if (tbuf[0]) {
                append_escaped(s, tbuf);
                g_string_append(s, " &middot; ");
            }
            append_escaped(s, app->history[i].url);
            g_string_append(s, "</div></a></div>");
        }
        g_string_append(s, "</div>");
    }

    g_string_append(s, "</body></html>");
    return g_string_free(s, FALSE);
}

static void append_toggle_row(GString *s, const char *label, const char *desc,
                              const char *key, bool val, bool orange_when_on)
{
    g_string_append_printf(
        s,
        "<div class='set-row'><div><div class='set-lbl'>%s</div><div class='set-desc'>%s</div></div>"
        "<div class='segs'>"
        "<button class='seg%s' onclick=\"alCmd('set:%s=1')\">ON</button>"
        "<button class='seg%s' onclick=\"alCmd('set:%s=0')\">OFF</button>"
        "</div></div>",
        label, desc,
        val ? (orange_when_on ? " on-org" : " on") : "", key,
        !val ? " on" : "", key);
}

static char *render_settings_html(const struct al_app *app)
{
    GString *s = g_string_sized_new(8192);
    append_header(s, app, "Settings", "settings");

    g_string_append(s, "<h2>Performance &amp; Content Blocking</h2><div class='list'>");
    append_toggle_row(s, "Ad &amp; Tracker Blocker",
                      "Blocks ad networks, analytics, pixels &amp; consent walls at network level (DFA filter)",
                      "adblock", app->cfg.adblock, false);
    append_toggle_row(s, "Block Heavy Web Fonts",
                      "Skips downloading remote web fonts to save RAM &amp; speed up rendering (recommended)",
                      "block_fonts", app->cfg.block_fonts, false);
    append_toggle_row(s, "Lazy Image Loading",
                      "Defers decoding offscreen images until you scroll near them (no tiling artifacts)",
                      "lazy_images", app->cfg.lazy_images, false);
    append_toggle_row(s, "JavaScript",
                      "Turn OFF for maximum speed on text-only sites",
                      "javascript", app->cfg.javascript, false);
    g_string_append_printf(
        s,
        "<div class='set-row'><div><div class='set-lbl'>Max Video Quality</div>"
        "<div class='set-desc'>Signals preferred max H.264 resolution &amp; 30fps cap to video sites (PlayBook Ducati excels at 360p-480p)</div></div>"
        "<div class='segs'>"
        "<button class='seg%s' onclick=\"alCmd('set:max_video_res=360')\">360p</button>"
        "<button class='seg%s' onclick=\"alCmd('set:max_video_res=480')\">480p</button>"
        "<button class='seg%s' onclick=\"alCmd('set:max_video_res=720')\">720p</button>"
        "<button class='seg%s' onclick=\"alCmd('set:max_video_res=0')\">Auto</button>"
        "</div></div>",
        app->cfg.max_video_res == 360 ? " on" : "",
        app->cfg.max_video_res == 480 ? " on" : "",
        app->cfg.max_video_res == 720 ? " on" : "",
        app->cfg.max_video_res == 0 ? " on-org" : "");
    g_string_append(s, "</div>");

    g_string_append(s, "<h2>Search &amp; View</h2><div class='list'>");
    g_string_append_printf(
        s,
        "<div class='set-row'><div><div class='set-lbl'>Default Search Engine</div>"
        "<div class='set-desc'>Used when typing keywords in the address bar or Home search</div></div>"
        "<div class='segs'>"
        "<button class='seg%s' onclick=\"alCmd('set:search=0')\">DDG Lite</button>"
        "<button class='seg%s' onclick=\"alCmd('set:search=1')\">DuckDuckGo</button>"
        "<button class='seg%s' onclick=\"alCmd('set:search=2')\">Google</button>"
        "</div></div>",
        app->cfg.search_engine == AL_SEARCH_DDG_LITE ? " on" : "",
        app->cfg.search_engine == AL_SEARCH_DDG ? " on" : "",
        app->cfg.search_engine == AL_SEARCH_GOOGLE ? " on" : "");

    g_string_append_printf(
        s,
        "<div class='set-row'><div><div class='set-lbl'>Default View Mode</div>"
        "<div class='set-desc'>Mobile keeps sites lightweight; per-site overrides (e.g. WhatsApp Web) are remembered</div></div>"
        "<div class='segs'>"
        "<button class='seg%s' onclick=\"alCmd('set:desktop=0')\">Mobile</button>"
        "<button class='seg%s' onclick=\"alCmd('set:desktop=1')\">Desktop</button>"
        "</div></div>",
        !app->cfg.default_desktop ? " on" : "",
        app->cfg.default_desktop ? " on-org" : "");
    g_string_append(s, "</div>");

    g_string_append(s, "<h2>Cookies, Privacy &amp; Sensors</h2><div class='list'>");
    g_string_append_printf(
        s,
        "<div class='set-row'><div><div class='set-lbl'>Cookie Policy</div>"
        "<div class='set-desc'>Cookies persist across restarts under %s</div></div>"
        "<div class='segs'>"
        "<button class='seg%s' onclick=\"alCmd('set:cookies=0')\">Block 3rd-Party</button>"
        "<button class='seg%s' onclick=\"alCmd('set:cookies=1')\">Accept All</button>"
        "<button class='seg%s' onclick=\"alCmd('set:cookies=2')\">Block All</button>"
        "</div></div>",
        app->profile_dir,
        app->cfg.cookie_policy == AL_COOKIE_NO_THIRD_PARTY ? " on" : "",
        app->cfg.cookie_policy == AL_COOKIE_ALL ? " on-org" : "",
        app->cfg.cookie_policy == AL_COOKIE_NEVER ? " on" : "");

    append_toggle_row(s, "GPS / Geolocation",
                      "Share device GPS fix via BlackBerry BPS when a website requests location",
                      "gps", app->cfg.allow_gps, true);
    append_toggle_row(s, "Camera &amp; Microphone",
                      "Allow websites to access the device camera and microphone when requested",
                      "media", app->cfg.allow_media, true);
    g_string_append(s, "</div>");

    g_string_append_printf(
        s,
        "<h2>Clear Browsing Data</h2>"
        "<div style='display:flex;gap:10px;flex-wrap:wrap;margin-top:8px;'>"
        "<button class='btn sec' onclick=\"alCmd('clear_cache')\">Clear Cache</button>"
        "<button class='btn warn' onclick=\"alCmd('clear_cookies')\">Clear Cookies &amp; Site Data</button>"
        "<button class='btn warn' onclick=\"alCmd('clear_history')\">Clear History</button>"
        "</div>"
        "<div class='empty' style='margin-top:18px;'>AL Browser &middot; Build %s</div>"
        "</body></html>",
        AL_BROWSER_BUILD_DATE);

    return g_string_free(s, FALSE);
}

static char *render_crashed_html(struct al_app *app)
{
    GString *s = g_string_sized_new(2048);
    append_header(s, app, "Page Crashed", "");
    g_string_append(s, "<div style='margin-top:20px;padding:18px;border-radius:12px;"
                       "background:#1f2937;border:1px solid #374151'>");
    if (app->crashed_reason == WEBKIT_WEB_PROCESS_EXCEEDED_MEMORY_LIMIT)
        g_string_append(s, "<h2 style='color:#f59e0b;margin:0 0 8px 0;font-size:20px'>Page Ran Out of Memory</h2>");
    else
        g_string_append(s, "<h2 style='color:#f59e0b;margin:0 0 8px 0;font-size:20px'>Page Crashed</h2>");
    g_string_append(s, "<p style='color:#9ca3af;font-size:14px;margin:0 0 14px 0'>"
                       "The web renderer stopped unexpectedly. Your bookmarks and settings are intact.</p>");
    if (app->crashed_url[0]) {
        g_string_append(s, "<div style='background:#111827;border:1px solid #374151;border-radius:8px;"
                           "padding:10px 12px;font-size:13px;color:#cbd5e1;word-break:break-all;margin-bottom:16px'>");
        append_escaped(s, app->crashed_url);
        g_string_append(s, "</div>");
    }
    g_string_append(s, "<div style='display:flex;gap:10px;flex-wrap:wrap'>");
    if (app->crashed_url[0] && strncmp(app->crashed_url, "al://", 5) != 0)
        g_string_append(s, "<button class='btn' onclick=\"alCmd('reload_crashed')\">Reload Page</button>");
    g_string_append(s, "<a class='btn sec' style='text-decoration:none;display:inline-block' href='al://home'>Go Home</a>");
    g_string_append(s, "</div></div></body></html>");
    return g_string_free(s, FALSE);
}

char *al_pages_render_html(struct al_app *app, const char *page_url)
{
    char *html = NULL;
    if (page_url && strncmp(page_url, "al://crashed", 12) == 0)
        html = render_crashed_html(app);
    else if (page_url && strncmp(page_url, "al://tabs", 9) == 0)
        html = render_tabs_html(app);
    else if (page_url && strncmp(page_url, "al://history", 12) == 0)
        html = render_history_html(app);
    else if (page_url && strncmp(page_url, "al://settings", 13) == 0)
        html = render_settings_html(app);
    else
        html = render_home_html(app);

    /* Clear one-shot status banner after rendering it */
    app->status_msg[0] = '\0';
    return html;
}

static void on_al_uri_scheme(WebKitURISchemeRequest *req, gpointer user_data)
{
    struct al_app *app = (struct al_app *)user_data;
    const char *uri = webkit_uri_scheme_request_get_uri(req);
    char *html = al_pages_render_html(app, uri);
    gsize len = strlen(html);
    GInputStream *stream = g_memory_input_stream_new_from_data(html, (gssize)len, g_free);
    webkit_uri_scheme_request_finish(req, stream, (gint64)len, "text/html");
    g_object_unref(stream);
}

static void on_data_cleared(GObject *src, GAsyncResult *res, gpointer user_data)
{
    struct al_app *app = (struct al_app *)user_data;
    GError *err = NULL;
    webkit_website_data_manager_clear_finish(WEBKIT_WEBSITE_DATA_MANAGER(src), res, &err);
    if (err) {
        snprintf(app->status_msg, sizeof(app->status_msg), "Clear failed: %s", err->message);
        g_error_free(err);
    }
    const char *uri = webkit_web_view_get_uri(app->web_view);
    if (uri && strncmp(uri, "al://settings", 13) == 0)
        load_al_page(app, "al://settings");
}

static void on_al_script_message(WebKitUserContentManager *ucm,
                                 WebKitJavascriptResult *js_res,
                                 gpointer user_data)
{
    (void)ucm;
    struct al_app *app = (struct al_app *)user_data;
    /* Trust boundary: ONLY allow internal al:// pages to send commands */
    const char *cur_uri = webkit_web_view_get_uri(app->web_view);
    if (!cur_uri || strncmp(cur_uri, "al://", 5) != 0)
        return;

    JSCValue *val = webkit_javascript_result_get_js_value(js_res);
    if (!val || !jsc_value_is_string(val))
        return;
    gchar *cmd = jsc_value_to_string(val);
    if (!cmd)
        return;

    if (strncmp(cmd, "search:", 7) == 0) {
        navigate_to_text(app, cmd + 7);
    } else if (strcmp(cmd, "reload_crashed") == 0) {
        if (app->crashed_url[0] && is_safe_nav_url(app->crashed_url))
            navigate_to_url(app, app->crashed_url);
        else
            load_al_page(app, "al://home");
    } else if (strncmp(cmd, "open:", 5) == 0) {
        if (is_safe_nav_url(cmd + 5))
            navigate_to_url(app, cmd + 5);
    } else if (strncmp(cmd, "bm_del:", 7) == 0) {
        al_bookmark_remove(app, atoi(cmd + 7));
        snprintf(app->status_msg, sizeof(app->status_msg), "Bookmark removed.");
        load_al_page(app, "al://home");
    } else if (strcmp(cmd, "tab_new") == 0) {
        create_new_tab(app, "al://home", true);
    } else if (strncmp(cmd, "tab_switch:", 11) == 0) {
        switch_to_tab(app, atoi(cmd + 11));
    } else if (strncmp(cmd, "tab_close:", 10) == 0) {
        close_tab_at(app, atoi(cmd + 10));
        load_al_page(app, "al://tabs");
    } else if (strcmp(cmd, "tab_close_others") == 0) {
        close_other_tabs(app);
        snprintf(app->status_msg, sizeof(app->status_msg), "Closed background tabs.");
        load_al_page(app, "al://tabs");
    } else if (strcmp(cmd, "clear_history") == 0) {
        al_history_clear(app);
        snprintf(app->status_msg, sizeof(app->status_msg), "Browsing history cleared.");
        load_al_page(app, strncmp(cur_uri, "al://settings", 13) == 0 ? "al://settings" : "al://history");
    } else if (strcmp(cmd, "clear_cache") == 0) {
        if (app->web_ctx)
            webkit_web_context_clear_cache(app->web_ctx);
        if (app->data_mgr) {
            snprintf(app->status_msg, sizeof(app->status_msg), "Memory & disk cache cleared.");
            webkit_website_data_manager_clear(
                app->data_mgr,
                WEBKIT_WEBSITE_DATA_MEMORY_CACHE | WEBKIT_WEBSITE_DATA_DISK_CACHE,
                0, NULL, on_data_cleared, app);
        }
    } else if (strcmp(cmd, "clear_cookies") == 0) {
        if (app->data_mgr) {
            snprintf(app->status_msg, sizeof(app->status_msg), "Cookies & site storage cleared.");
            webkit_website_data_manager_clear(
                app->data_mgr,
                WEBKIT_WEBSITE_DATA_ALL,
                0, NULL, on_data_cleared, app);
        }
    } else if (strncmp(cmd, "set:", 4) == 0) {
        const char *kv = cmd + 4;
        if (strncmp(kv, "adblock=", 8) == 0)        app->cfg.adblock = (atoi(kv + 8) != 0);
        else if (strncmp(kv, "block_fonts=", 12) == 0) app->cfg.block_fonts = (atoi(kv + 12) != 0);
        else if (strncmp(kv, "lazy_images=", 12) == 0) app->cfg.lazy_images = (atoi(kv + 12) != 0);
        else if (strncmp(kv, "javascript=", 11) == 0)  app->cfg.javascript = (atoi(kv + 11) != 0);
        else if (strncmp(kv, "search=", 7) == 0)       app->cfg.search_engine = atoi(kv + 7);
        else if (strncmp(kv, "desktop=", 8) == 0) {
            app->cfg.default_desktop = (atoi(kv + 8) != 0);
            app->desktop_mode = app->cfg.default_desktop;
        } else if (strncmp(kv, "cookies=", 8) == 0)    app->cfg.cookie_policy = atoi(kv + 8);
        else if (strncmp(kv, "gps=", 4) == 0)          app->cfg.allow_gps = (atoi(kv + 4) != 0);
        else if (strncmp(kv, "media=", 6) == 0)        app->cfg.allow_media = (atoi(kv + 6) != 0);
        else if (strncmp(kv, "max_video_res=", 14) == 0) {
            int v = atoi(kv + 14);
            if (v == 0 || v == 360 || v == 480 || v == 720)
                app->cfg.max_video_res = v;
        }

        al_settings_save(app);
        apply_settings_live(app);
        snprintf(app->status_msg, sizeof(app->status_msg), "Settings saved.");
        load_al_page(app, "al://settings");
    }

    g_free(cmd);
}

void al_pages_register(struct al_app *app)
{
    webkit_web_context_register_uri_scheme(app->web_ctx, "al", on_al_uri_scheme, app, NULL);
    webkit_user_content_manager_register_script_message_handler(app->ucm, "al");
    g_signal_connect(app->ucm, "script-message-received::al",
                     G_CALLBACK(on_al_script_message), app);
}
