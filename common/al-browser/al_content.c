/* Native WPE WebKit content blockers, lazy image injection, and Reader Mode:
 *   - al-adblock    : compiled DFA filter blocking ad networks, trackers,
 *                     analytics, cookie banners, and common ad slots
 *   - al-blockfonts : compiled DFA filter blocking all remote web fonts (ON by default)
 *   - lazy images   : document-start script adding loading="lazy" + decoding="async"
 *                     without viewport-tiling scroll artifacts
 *   - Reader Mode   : on-demand article extractor + dark high-contrast reader view
 */

#include "al_browser.h"

#include <stdio.h>
#include <string.h>

static const char *AL_ADBLOCK_JSON =
    "["
    /* Major ad networks */
    "{\"trigger\":{\"url-filter\":\"^https?://([^/]+\\\\.)?(doubleclick\\\\.net|googlesyndication\\\\.com|googleadservices\\\\.com|adservice\\\\.google\\\\.|pagead2\\\\.googlesyndication\\\\.com|tpc\\\\.googlesyndication\\\\.com)\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://([^/]+\\\\.)?(adnxs\\\\.com|amazon-adsystem\\\\.com|taboola\\\\.com|outbrain\\\\.com|criteo\\\\.com|criteo\\\\.net|pubmatic\\\\.com|rubiconproject\\\\.com|openx\\\\.net|casalemedia\\\\.com|adsrvr\\\\.org)\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://([^/]+\\\\.)?(moatads\\\\.com|serving-sys\\\\.com|media\\\\.net|popads\\\\.net|zedo\\\\.com|mgid\\\\.com|revcontent\\\\.com|sharethrough\\\\.com|33across\\\\.com|yieldmo\\\\.com|indexww\\\\.com)\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://([^/]+\\\\.)?(spotxchange\\\\.com|smartadserver\\\\.com|bidswitch\\\\.net|adform\\\\.net|teads\\\\.tv|triplelift\\\\.com|lijit\\\\.com|undertone\\\\.com|gumgum\\\\.com|kargo\\\\.com|sovrn\\\\.com|2mdn\\\\.net)\"},\"action\":{\"type\":\"block\"}},"
    /* Analytics, telemetry, pixels & tag managers */
    "{\"trigger\":{\"url-filter\":\"^https?://([^/]+\\\\.)?(google-analytics\\\\.com|googletagmanager\\\\.com|googletagservices\\\\.com|scorecardresearch\\\\.com|quantserve\\\\.com|chartbeat\\\\.com|chartbeat\\\\.net|newrelic\\\\.com|nr-data\\\\.net)\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://([^/]+\\\\.)?(hotjar\\\\.com|fullstory\\\\.com|mixpanel\\\\.com|segment\\\\.io|segment\\\\.com|amplitude\\\\.com|sentry\\\\.io|datadoghq\\\\.com|clarity\\\\.ms|bat\\\\.bing\\\\.com|bugsnag\\\\.com|optimizely\\\\.com)\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://([^/]+\\\\.)?(connect\\\\.facebook\\\\.net|pixel\\\\.facebook\\\\.com|ads\\\\.linkedin\\\\.com|snap\\\\.licdn\\\\.com|analytics\\\\.tiktok\\\\.com|branch\\\\.io|appsflyer\\\\.com|adjust\\\\.com)\",\"load-type\":[\"third-party\"]},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://([^/]+\\\\.)?(omtrdc\\\\.net|demdex\\\\.net|krxd\\\\.net|bluekai\\\\.com|exelator\\\\.com|rlcdn\\\\.com|tapad\\\\.com|liveintent\\\\.com|permutive\\\\.com)\"},\"action\":{\"type\":\"block\"}},"
    /* Consent / cookie walls */
    "{\"trigger\":{\"url-filter\":\"^https?://([^/]+\\\\.)?(onetrust\\\\.com|cookielaw\\\\.org|consensu\\\\.org|trustarc\\\\.com|cookiebot\\\\.com)\",\"load-type\":[\"third-party\"]},\"action\":{\"type\":\"block\"}},"
    /* Common third-party ad paths */
    "{\"trigger\":{\"url-filter\":\"/(pagead|adserver|adsystem|banner_ads|prebid)/\",\"load-type\":[\"third-party\"]},\"action\":{\"type\":\"block\"}},"
    /* Cosmetic hiding for leftover ad containers and consent banners */
    "{\"trigger\":{\"url-filter\":\".*\"},\"action\":{\"type\":\"css-display-none\",\"selector\":\".adsbygoogle,[id^='google_ads_iframe'],[id^='div-gpt-ad'],.taboola,.outbrain,#onetrust-banner-sdk,#CybotCookiebotDialog,.fc-consent-root\"}}"
    "]";

static const char *AL_BLOCKFONTS_JSON =
    "["
    "{\"trigger\":{\"url-filter\":\".*\",\"resource-type\":[\"font\"]},\"action\":{\"type\":\"block\"}}"
    "]";

static const char *AL_LAZY_IMAGES_JS =
    "(function(){"
    "  if (location.protocol === 'al:' || location.protocol === 'about:') return;"
    "  function mark(el){"
    "    if (!el || el.nodeType !== 1) return;"
    "    if (el.tagName === 'IMG'){"
    "      if (!el.getAttribute('loading')) el.setAttribute('loading','lazy');"
    "      if (!el.getAttribute('decoding')) el.setAttribute('decoding','async');"
    "    } else if (el.querySelectorAll){"
    "      var imgs = el.querySelectorAll('img:not([loading])');"
    "      for (var i = 0; i < imgs.length; i++){"
    "        imgs[i].setAttribute('loading','lazy');"
    "        imgs[i].setAttribute('decoding','async');"
    "      }"
    "    }"
    "  }"
    "  document.addEventListener('DOMContentLoaded', function(){ mark(document.documentElement); }, {once:true});"
    "  try {"
    "    var mo = new MutationObserver(function(muts){"
    "      for (var i = 0; i < muts.length; i++){"
    "        var added = muts[i].addedNodes;"
    "        for (var j = 0; j < added.length; j++) mark(added[j]);"
    "      }"
    "    });"
    "    mo.observe(document.documentElement, {childList:true, subtree:true});"
    "  } catch(e) {}"
    "})();";

static const char *AL_READER_MODE_JS =
    "(function(){"
    "  if (location.protocol === 'al:' || location.protocol === 'about:') return;"
    "  var title = document.title || location.hostname || 'Article';"
    "  var src = document.querySelector('article') || document.querySelector('main') || document.querySelector('[role=main]');"
    "  if (!src) {"
    "    var best = document.body, bestScore = 0;"
    "    var cands = document.querySelectorAll('div,section');"
    "    for (var i = 0; i < cands.length; i++) {"
    "      var ps = cands[i].querySelectorAll('p');"
    "      if (ps.length < 2) continue;"
    "      var txtLen = 0;"
    "      for (var j = 0; j < ps.length; j++) txtLen += (ps[j].innerText || '').length;"
    "      if (txtLen > bestScore) { bestScore = txtLen; best = cands[i]; }"
    "    }"
    "    src = best;"
    "  }"
    "  if (!src) return;"
    "  var clone = src.cloneNode(true);"
    "  var junk = clone.querySelectorAll('script,style,noscript,iframe,nav,aside,footer,form,button,svg,canvas,[role=navigation],[role=banner],[role=complementary]');"
    "  for (var k = 0; k < junk.length; k++) junk[k].remove();"
    "  var imgs = clone.querySelectorAll('img');"
    "  for (var m = 0; m < imgs.length; m++) {"
    "    imgs[m].removeAttribute('width'); imgs[m].removeAttribute('height');"
    "    imgs[m].style.maxWidth = '100%'; imgs[m].style.height = 'auto';"
    "    imgs[m].setAttribute('loading','lazy');"
    "  }"
    "  var cleanHtml = clone.innerHTML;"
    "  for (var t = 1; t < 2048; t++) { clearTimeout(t); clearInterval(t); }"
    "  document.head.innerHTML = '<meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">'"
    "    + '<style>body{margin:0 auto;max-width:740px;padding:18px 20px 48px;background:#111827;color:#e5e7eb;font-family:sans-serif;font-size:18px;line-height:1.65;}'"
    "    + 'h1,h2,h3{color:#f9fafb;line-height:1.25;}a{color:#93c5fd;}img{max-width:100%;height:auto;border-radius:6px;margin:10px 0;}'"
    "    + 'pre,code{background:#1f2937;padding:2px 5px;border-radius:4px;overflow-x:auto;}blockquote{border-left:3px solid #60a5fa;margin:12px 0;padding:4px 14px;color:#cbd5e1;}'"
    "    + '.al-rd-hdr{font-size:13px;color:#fb923c;margin-bottom:12px;padding-bottom:8px;border-bottom:1px solid #374151;}'</style>';"
    "  var hdr = document.createElement('div'); hdr.className = 'al-rd-hdr';"
    "  hdr.textContent = 'Reader Mode  |  ' + location.hostname + '  (tap Reader again to reload original)';"
    "  var h1 = document.createElement('h1'); h1.textContent = title;"
    "  document.body.innerHTML = '';"
    "  document.body.appendChild(hdr);"
    "  document.body.appendChild(h1);"
    "  var wrap = document.createElement('div'); wrap.innerHTML = cleanHtml;"
    "  document.body.appendChild(wrap);"
    "  window.scrollTo(0, 0);"
    "})();";

const char *al_reader_mode_script(void)
{
    return AL_READER_MODE_JS;
}

static void on_adblock_saved(GObject *src, GAsyncResult *res, gpointer user_data)
{
    struct al_app *app = (struct al_app *)user_data;
    GError *err = NULL;
    WebKitUserContentFilter *flt = webkit_user_content_filter_store_save_finish(
        WEBKIT_USER_CONTENT_FILTER_STORE(src), res, &err);
    if (err) {
        fprintf(stderr, "[al-browser] adblock filter compile failed: %s\n", err->message);
        g_error_free(err);
        return;
    }
    if (app->filter_adblock)
        webkit_user_content_filter_unref(app->filter_adblock);
    app->filter_adblock = flt;
    if (app->cfg.adblock && app->ucm)
        webkit_user_content_manager_add_filter(app->ucm, app->filter_adblock);
    fprintf(stderr, "[al-browser] native DFA ad/tracker filter ready (active=%d)\n",
            app->cfg.adblock ? 1 : 0);
    fflush(stderr);
}

static void on_fonts_saved(GObject *src, GAsyncResult *res, gpointer user_data)
{
    struct al_app *app = (struct al_app *)user_data;
    GError *err = NULL;
    WebKitUserContentFilter *flt = webkit_user_content_filter_store_save_finish(
        WEBKIT_USER_CONTENT_FILTER_STORE(src), res, &err);
    if (err) {
        fprintf(stderr, "[al-browser] font-block filter compile failed: %s\n", err->message);
        g_error_free(err);
        return;
    }
    if (app->filter_fonts)
        webkit_user_content_filter_unref(app->filter_fonts);
    app->filter_fonts = flt;
    if (app->cfg.block_fonts && app->ucm)
        webkit_user_content_manager_add_filter(app->ucm, app->filter_fonts);
    fprintf(stderr, "[al-browser] native DFA web-font blocker ready (active=%d)\n",
            app->cfg.block_fonts ? 1 : 0);
    fflush(stderr);
}

void al_content_init(struct al_app *app)
{
    char fdir[320];
    snprintf(fdir, sizeof(fdir), "%s/filters", app->profile_dir);
    app->filter_store = webkit_user_content_filter_store_new(fdir);

    GBytes *ad_bytes = g_bytes_new_static(AL_ADBLOCK_JSON, strlen(AL_ADBLOCK_JSON));
    webkit_user_content_filter_store_save(app->filter_store, "al-adblock-v1", ad_bytes,
                                          NULL, on_adblock_saved, app);
    g_bytes_unref(ad_bytes);

    GBytes *font_bytes = g_bytes_new_static(AL_BLOCKFONTS_JSON, strlen(AL_BLOCKFONTS_JSON));
    webkit_user_content_filter_store_save(app->filter_store, "al-blockfonts-v1", font_bytes,
                                          NULL, on_fonts_saved, app);
    g_bytes_unref(font_bytes);

    app->lazy_img_script = webkit_user_script_new(
        AL_LAZY_IMAGES_JS,
        WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
        WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
        NULL, NULL);

    al_content_apply(app);
}

void al_content_apply(struct al_app *app)
{
    if (!app->ucm)
        return;

    webkit_user_content_manager_remove_all_filters(app->ucm);
    if (app->cfg.adblock && app->filter_adblock)
        webkit_user_content_manager_add_filter(app->ucm, app->filter_adblock);
    if (app->cfg.block_fonts && app->filter_fonts)
        webkit_user_content_manager_add_filter(app->ucm, app->filter_fonts);

    webkit_user_content_manager_remove_all_scripts(app->ucm);
    if (app->cfg.lazy_images && app->lazy_img_script)
        webkit_user_content_manager_add_script(app->ucm, app->lazy_img_script);
}
