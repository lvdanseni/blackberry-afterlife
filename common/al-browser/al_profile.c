/* Persistent profile storage for AL Browser (/var/albrowser/profile/):
 *   - settings.ini  : user preferences (adblock, font block, search, cookies, GPS)
 *   - bookmarks.tsv : starred user bookmarks
 *   - tabs.tsv      : zero-RAM frozen tabs (url, title, scroll_y, desktop_mode)
 *   - history.tsv   : capped visit log (up to AL_MAX_HISTORY entries)
 *   - sites.tsv     : per-domain Mobile/Desktop preferences
 */

#include "al_browser.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void sanitize_field(const char *src, char *dst, size_t dst_sz)
{
    if (!dst || dst_sz == 0)
        return;
    size_t j = 0;
    if (src) {
        for (size_t i = 0; src[i] && j + 1 < dst_sz; i++) {
            unsigned char c = (unsigned char)src[i];
            if (c == '\t' || c == '\r' || c == '\n')
                c = ' ';
            if (c >= 0x20)
                dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
}

static void ensure_dir(const char *path)
{
    if (!path || !path[0])
        return;
    char tmp[320];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

static FILE *open_atomic(const char *path, char *tmp_out, size_t tmp_sz)
{
    snprintf(tmp_out, tmp_sz, "%s.tmp", path);
    return fopen(tmp_out, "w");
}

static void commit_atomic(FILE *fp, const char *tmp_path, const char *final_path)
{
    if (!fp)
        return;
    fflush(fp);
    int rc = ferror(fp);
    fclose(fp);
    if (rc == 0)
        rename(tmp_path, final_path);
    else
        unlink(tmp_path);
}

bool al_extract_host(const char *url, char *out, size_t out_sz)
{
    if (!url || !out || out_sz < 2)
        return false;
    const char *p = strstr(url, "://");
    if (!p)
        return false;
    p += 3;
    const char *slash = strpbrk(p, "/:?#");
    size_t len = slash ? (size_t)(slash - p) : strlen(p);
    if (len == 0 || len >= out_sz)
        return false;
    for (size_t i = 0; i < len; i++)
        out[i] = (char)tolower((unsigned char)p[i]);
    out[len] = '\0';
    return true;
}

/* ---------- Settings ---------- */

static void al_settings_defaults(struct al_settings *cfg)
{
    cfg->search_engine = AL_SEARCH_DDG_LITE;
    cfg->adblock = true;
    cfg->block_fonts = true;     /* Block heavy web fonts by default */
    cfg->lazy_images = true;     /* Lazy-load offscreen images */
    cfg->default_desktop = false;/* Mobile-first on both PlayBook & BB10 */
    cfg->javascript = true;
    cfg->cookie_policy = AL_COOKIE_NO_THIRD_PARTY;
    cfg->allow_gps = false;      /* Opt-in GPS for privacy */
    cfg->allow_media = false;    /* Opt-in camera/mic for privacy */
}

static void al_settings_load(struct al_app *app)
{
    al_settings_defaults(&app->cfg);
    char path[320];
    snprintf(path, sizeof(path), "%s/settings.ini", app->profile_dir);
    FILE *fp = fopen(path, "r");
    if (!fp)
        return;
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        char *eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq = '\0';
        char *val = eq + 1;
        size_t vl = strlen(val);
        while (vl > 0 && (val[vl - 1] == '\n' || val[vl - 1] == '\r' || val[vl - 1] == ' '))
            val[--vl] = '\0';

        if (strcmp(line, "search_engine") == 0) {
            int v = atoi(val);
            if (v >= 0 && v <= AL_SEARCH_GOOGLE)
                app->cfg.search_engine = v;
        } else if (strcmp(line, "adblock") == 0) {
            app->cfg.adblock = (atoi(val) != 0);
        } else if (strcmp(line, "block_fonts") == 0) {
            app->cfg.block_fonts = (atoi(val) != 0);
        } else if (strcmp(line, "lazy_images") == 0) {
            app->cfg.lazy_images = (atoi(val) != 0);
        } else if (strcmp(line, "default_desktop") == 0) {
            app->cfg.default_desktop = (atoi(val) != 0);
        } else if (strcmp(line, "javascript") == 0) {
            app->cfg.javascript = (atoi(val) != 0);
        } else if (strcmp(line, "cookie_policy") == 0) {
            int v = atoi(val);
            if (v >= 0 && v <= AL_COOKIE_NEVER)
                app->cfg.cookie_policy = v;
        } else if (strcmp(line, "allow_gps") == 0) {
            app->cfg.allow_gps = (atoi(val) != 0);
        } else if (strcmp(line, "allow_media") == 0) {
            app->cfg.allow_media = (atoi(val) != 0);
        }
    }
    fclose(fp);
}

void al_settings_save(const struct al_app *app)
{
    char path[320], tmp[340];
    snprintf(path, sizeof(path), "%s/settings.ini", app->profile_dir);
    FILE *fp = open_atomic(path, tmp, sizeof(tmp));
    if (!fp)
        return;
    fprintf(fp,
            "search_engine=%d\n"
            "adblock=%d\n"
            "block_fonts=%d\n"
            "lazy_images=%d\n"
            "default_desktop=%d\n"
            "javascript=%d\n"
            "cookie_policy=%d\n"
            "allow_gps=%d\n"
            "allow_media=%d\n",
            app->cfg.search_engine,
            app->cfg.adblock ? 1 : 0,
            app->cfg.block_fonts ? 1 : 0,
            app->cfg.lazy_images ? 1 : 0,
            app->cfg.default_desktop ? 1 : 0,
            app->cfg.javascript ? 1 : 0,
            app->cfg.cookie_policy,
            app->cfg.allow_gps ? 1 : 0,
            app->cfg.allow_media ? 1 : 0);
    commit_atomic(fp, tmp, path);
}

/* ---------- Per-Site Mobile/Desktop Preferences ---------- */

static void al_sites_load(struct al_app *app)
{
    app->site_count = 0;
    char path[320];
    snprintf(path, sizeof(path), "%s/sites.tsv", app->profile_dir);
    FILE *fp = fopen(path, "r");
    if (!fp) {
        /* Pre-seed WhatsApp Web to Desktop mode (blocks mobile User-Agents) */
        g_strlcpy(app->sites[0].host, "web.whatsapp.com", sizeof(app->sites[0].host));
        app->sites[0].desktop_mode = true;
        app->site_count = 1;
        return;
    }
    char line[320];
    while (fgets(line, sizeof(line), fp) && app->site_count < AL_MAX_SITES) {
        char *tab = strchr(line, '\t');
        if (!tab)
            continue;
        *tab = '\0';
        if (!line[0])
            continue;
        g_strlcpy(app->sites[app->site_count].host, line, sizeof(app->sites[0].host));
        app->sites[app->site_count].desktop_mode = (atoi(tab + 1) != 0);
        app->site_count++;
    }
    fclose(fp);
}

void al_sites_save(const struct al_app *app)
{
    char path[320], tmp[340];
    snprintf(path, sizeof(path), "%s/sites.tsv", app->profile_dir);
    FILE *fp = open_atomic(path, tmp, sizeof(tmp));
    if (!fp)
        return;
    for (int i = 0; i < app->site_count; i++)
        fprintf(fp, "%s\t%d\n", app->sites[i].host, app->sites[i].desktop_mode ? 1 : 0);
    commit_atomic(fp, tmp, path);
}

bool al_site_lookup_desktop(const struct al_app *app, const char *url, bool *out_desktop)
{
    char host[192];
    if (!al_extract_host(url, host, sizeof(host)))
        return false;
    for (int i = 0; i < app->site_count; i++) {
        if (strcmp(app->sites[i].host, host) == 0) {
            if (out_desktop)
                *out_desktop = app->sites[i].desktop_mode;
            return true;
        }
    }
    return false;
}

void al_site_set_desktop(struct al_app *app, const char *url, bool desktop)
{
    char host[192];
    if (!al_extract_host(url, host, sizeof(host)))
        return;
    for (int i = 0; i < app->site_count; i++) {
        if (strcmp(app->sites[i].host, host) == 0) {
            app->sites[i].desktop_mode = desktop;
            al_sites_save(app);
            return;
        }
    }
    if (app->site_count >= AL_MAX_SITES) {
        memmove(&app->sites[0], &app->sites[1], sizeof(app->sites[0]) * (AL_MAX_SITES - 1));
        app->site_count = AL_MAX_SITES - 1;
    }
    g_strlcpy(app->sites[app->site_count].host, host, sizeof(app->sites[0].host));
    app->sites[app->site_count].desktop_mode = desktop;
    app->site_count++;
    al_sites_save(app);
}

/* ---------- Bookmarks ---------- */

static void al_bookmarks_load(struct al_app *app)
{
    app->bookmark_count = 0;
    char path[320];
    snprintf(path, sizeof(path), "%s/bookmarks.tsv", app->profile_dir);
    FILE *fp = fopen(path, "r");
    if (!fp)
        return;
    char line[1400];
    while (fgets(line, sizeof(line), fp) && app->bookmark_count < AL_MAX_BOOKMARKS) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';
        char *tab = strchr(line, '\t');
        if (!tab || !tab[1])
            continue;
        *tab = '\0';
        g_strlcpy(app->bookmarks[app->bookmark_count].title, line[0] ? line : tab + 1,
                  sizeof(app->bookmarks[0].title));
        g_strlcpy(app->bookmarks[app->bookmark_count].url, tab + 1,
                  sizeof(app->bookmarks[0].url));
        app->bookmark_count++;
    }
    fclose(fp);
}

void al_bookmarks_save(const struct al_app *app)
{
    char path[320], tmp[340];
    snprintf(path, sizeof(path), "%s/bookmarks.tsv", app->profile_dir);
    FILE *fp = open_atomic(path, tmp, sizeof(tmp));
    if (!fp)
        return;
    for (int i = 0; i < app->bookmark_count; i++) {
        char t[256], u[1024];
        sanitize_field(app->bookmarks[i].title, t, sizeof(t));
        sanitize_field(app->bookmarks[i].url, u, sizeof(u));
        fprintf(fp, "%s\t%s\n", t[0] ? t : u, u);
    }
    commit_atomic(fp, tmp, path);
}

int al_bookmark_find(const struct al_app *app, const char *url)
{
    if (!url || !url[0])
        return -1;
    for (int i = 0; i < app->bookmark_count; i++) {
        if (strcmp(app->bookmarks[i].url, url) == 0)
            return i;
    }
    return -1;
}

bool al_bookmark_toggle(struct al_app *app, const char *title, const char *url)
{
    if (!url || (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0))
        return false;
    int idx = al_bookmark_find(app, url);
    if (idx >= 0) {
        al_bookmark_remove(app, idx);
        return false;
    }
    if (app->bookmark_count >= AL_MAX_BOOKMARKS)
        return false;
    char clean_title[256], clean_url[1024];
    sanitize_field((title && title[0]) ? title : url, clean_title, sizeof(clean_title));
    sanitize_field(url, clean_url, sizeof(clean_url));
    /* Insert newest bookmark at the top */
    memmove(&app->bookmarks[1], &app->bookmarks[0],
            sizeof(app->bookmarks[0]) * (size_t)app->bookmark_count);
    g_strlcpy(app->bookmarks[0].title, clean_title, sizeof(app->bookmarks[0].title));
    g_strlcpy(app->bookmarks[0].url, clean_url, sizeof(app->bookmarks[0].url));
    app->bookmark_count++;
    al_bookmarks_save(app);
    return true;
}

void al_bookmark_remove(struct al_app *app, int idx)
{
    if (idx < 0 || idx >= app->bookmark_count)
        return;
    memmove(&app->bookmarks[idx], &app->bookmarks[idx + 1],
            sizeof(app->bookmarks[0]) * (size_t)(app->bookmark_count - idx - 1));
    app->bookmark_count--;
    al_bookmarks_save(app);
}

/* ---------- Zero-RAM Frozen Tabs ---------- */

static void al_tabs_load(struct al_app *app)
{
    app->tab_count = 0;
    app->active_tab = 0;
    char path[320];
    snprintf(path, sizeof(path), "%s/tabs.tsv", app->profile_dir);
    FILE *fp = fopen(path, "r");
    if (fp) {
        char line[1500];
        while (fgets(line, sizeof(line), fp) && app->tab_count < AL_MAX_TABS) {
            size_t len = strlen(line);
            while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
                line[--len] = '\0';
            char *f1 = strchr(line, '\t');
            if (!f1) continue;
            *f1++ = '\0';
            char *f2 = strchr(f1, '\t');
            if (!f2) continue;
            *f2++ = '\0';
            char *f3 = strchr(f2, '\t');
            if (!f3) continue;
            *f3++ = '\0';
            char *f4 = strchr(f3, '\t');
            if (!f4) continue;
            *f4++ = '\0';

            if (!f4[0])
                continue;
            int idx = app->tab_count++;
            if (atoi(line) != 0)
                app->active_tab = idx;
            app->tabs[idx].desktop_mode = (atoi(f1) != 0);
            app->tabs[idx].scroll_y = atoi(f2);
            if (app->tabs[idx].scroll_y < 0)
                app->tabs[idx].scroll_y = 0;
            g_strlcpy(app->tabs[idx].title, f3[0] ? f3 : "Tab", sizeof(app->tabs[0].title));
            g_strlcpy(app->tabs[idx].url, f4, sizeof(app->tabs[0].url));
        }
        fclose(fp);
    }

    if (app->tab_count == 0) {
        app->tab_count = 1;
        app->active_tab = 0;
        g_strlcpy(app->tabs[0].url, "al://home", sizeof(app->tabs[0].url));
        g_strlcpy(app->tabs[0].title, "Home", sizeof(app->tabs[0].title));
        app->tabs[0].scroll_y = 0;
        app->tabs[0].desktop_mode = app->cfg.default_desktop;
    }
    if (app->active_tab >= app->tab_count)
        app->active_tab = 0;
}

void al_tabs_save(const struct al_app *app)
{
    char path[320], tmp[340];
    snprintf(path, sizeof(path), "%s/tabs.tsv", app->profile_dir);
    FILE *fp = open_atomic(path, tmp, sizeof(tmp));
    if (!fp)
        return;
    for (int i = 0; i < app->tab_count; i++) {
        char t[256], u[1024];
        sanitize_field(app->tabs[i].title, t, sizeof(t));
        sanitize_field(app->tabs[i].url, u, sizeof(u));
        fprintf(fp, "%d\t%d\t%d\t%s\t%s\n",
                (i == app->active_tab) ? 1 : 0,
                app->tabs[i].desktop_mode ? 1 : 0,
                app->tabs[i].scroll_y,
                t[0] ? t : "Tab",
                u[0] ? u : "al://home");
    }
    commit_atomic(fp, tmp, path);
}

/* ---------- History ---------- */

static void al_history_load(struct al_app *app)
{
    app->history_count = 0;
    char path[320];
    snprintf(path, sizeof(path), "%s/history.tsv", app->profile_dir);
    FILE *fp = fopen(path, "r");
    if (!fp)
        return;
    char line[1500];
    while (fgets(line, sizeof(line), fp) && app->history_count < AL_MAX_HISTORY) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';
        char *f1 = strchr(line, '\t');
        if (!f1) continue;
        *f1++ = '\0';
        char *f2 = strchr(f1, '\t');
        if (!f2 || !f2[1]) continue;
        *f2++ = '\0';
        int idx = app->history_count++;
        app->history[idx].ts = atoll(line);
        g_strlcpy(app->history[idx].title, f1[0] ? f1 : f2, sizeof(app->history[0].title));
        g_strlcpy(app->history[idx].url, f2, sizeof(app->history[0].url));
    }
    fclose(fp);
}

void al_history_save(const struct al_app *app)
{
    char path[320], tmp[340];
    snprintf(path, sizeof(path), "%s/history.tsv", app->profile_dir);
    FILE *fp = open_atomic(path, tmp, sizeof(tmp));
    if (!fp)
        return;
    for (int i = 0; i < app->history_count; i++) {
        char t[256], u[1024];
        sanitize_field(app->history[i].title, t, sizeof(t));
        sanitize_field(app->history[i].url, u, sizeof(u));
        fprintf(fp, "%lld\t%s\t%s\n", app->history[i].ts, t[0] ? t : u, u);
    }
    commit_atomic(fp, tmp, path);
}

void al_history_record(struct al_app *app, const char *title, const char *url)
{
    if (!url || (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0))
        return;
    char clean_title[256], clean_url[1024];
    sanitize_field((title && title[0]) ? title : url, clean_title, sizeof(clean_title));
    sanitize_field(url, clean_url, sizeof(clean_url));

    /* Deduplicate against most recent entry (update title/timestamp in place) */
    if (app->history_count > 0 && strcmp(app->history[0].url, clean_url) == 0) {
        app->history[0].ts = (long long)time(NULL);
        if (title && title[0])
            g_strlcpy(app->history[0].title, clean_title, sizeof(app->history[0].title));
        al_history_save(app);
        return;
    }

    int move_n = app->history_count < AL_MAX_HISTORY ? app->history_count : (AL_MAX_HISTORY - 1);
    if (move_n > 0) {
        memmove(&app->history[1], &app->history[0],
                sizeof(app->history[0]) * (size_t)move_n);
    }
    app->history[0].ts = (long long)time(NULL);
    g_strlcpy(app->history[0].title, clean_title, sizeof(app->history[0].title));
    g_strlcpy(app->history[0].url, clean_url, sizeof(app->history[0].url));
    if (app->history_count < AL_MAX_HISTORY)
        app->history_count++;
    al_history_save(app);
}

void al_history_clear(struct al_app *app)
{
    app->history_count = 0;
    al_history_save(app);
}

/* ---------- Init ---------- */

void al_profile_init(struct al_app *app)
{
    const char *env_prof = getenv("AL_PROFILE_DIR");
    const char *xdg_data = getenv("XDG_DATA_HOME");
    if (env_prof && env_prof[0]) {
        g_strlcpy(app->profile_dir, env_prof, sizeof(app->profile_dir));
    } else if (xdg_data && xdg_data[0] && access(xdg_data, W_OK) == 0) {
        snprintf(app->profile_dir, sizeof(app->profile_dir), "%s/albrowser", xdg_data);
    } else if (access("/var/albrowser", W_OK) == 0) {
        g_strlcpy(app->profile_dir, "/var/albrowser/profile", sizeof(app->profile_dir));
    } else {
        const char *home = getenv("HOME");
        snprintf(app->profile_dir, sizeof(app->profile_dir), "%s/.albrowser",
                 (home && home[0]) ? home : "/var/tmp");
    }

    ensure_dir(app->profile_dir);
    char sub[320];
    snprintf(sub, sizeof(sub), "%s/data", app->profile_dir);
    ensure_dir(sub);
    snprintf(sub, sizeof(sub), "%s/cache", app->profile_dir);
    ensure_dir(sub);
    snprintf(sub, sizeof(sub), "%s/filters", app->profile_dir);
    ensure_dir(sub);

    al_settings_load(app);
    al_sites_load(app);
    al_bookmarks_load(app);
    al_tabs_load(app);
    al_history_load(app);
}
