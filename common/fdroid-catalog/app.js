(() => {
  "use strict";

  const TOKEN = document.querySelector('meta[name="catalog-token"]')?.content || "";
  const PAGE_SIZE = 60;

  const SDK_LABELS = {
    1: "1 (1.0)", 2: "2 (1.1)", 3: "3 (1.5)", 4: "4 (1.6)", 5: "5 (2.0)",
    6: "6 (2.0.1)", 7: "7 (2.1)", 8: "8 (2.2)", 9: "9 (2.3)", 10: "10 (2.3.3)",
    11: "11 (3.0)", 12: "12 (3.1)", 13: "13 (3.2)", 14: "14 (4.0)",
    15: "15 (4.0.3)", 16: "16 (4.1)", 17: "17 (4.2)", 18: "18 (4.3)"
  };

  const SIZE_BUCKETS = [
    { id: "tiny", label: "< 512 KB", min: 0, max: 512 * 1024 },
    { id: "small", label: "512 KB - 2 MB", min: 512 * 1024, max: 2 * 1024 * 1024 },
    { id: "medium", label: "2 - 10 MB", min: 2 * 1024 * 1024, max: 10 * 1024 * 1024 },
    { id: "large", label: "10 - 30 MB", min: 10 * 1024 * 1024, max: 30 * 1024 * 1024 },
    { id: "huge", label: "30+ MB", min: 30 * 1024 * 1024, max: Infinity }
  ];

  const PERM_GROUPS = [
    { id: "network", label: "No Internet / Network" },
    { id: "location", label: "No Location (GPS / Net)" },
    { id: "camera", label: "No Camera" },
    { id: "mic", label: "No Microphone" },
    { id: "contacts", label: "No Contacts" },
    { id: "phone_sms", label: "No Phone / SMS" },
    { id: "bluetooth", label: "No Bluetooth" },
    { id: "nfc", label: "No NFC" },
    { id: "storage", label: "No External Storage" },
    { id: "boot", label: "No Run at Boot" },
    { id: "overlay", label: "No System Overlay" },
    { id: "accounts", label: "No Device Accounts" }
  ];

  const FEATURE_EXCLUDES = [
    { id: "android.software.live_wallpaper", label: "Live Wallpaper" },
    { id: "android.hardware.nfc", label: "NFC Hardware" },
    { id: "android.hardware.camera", label: "Camera Hardware" },
    { id: "android.hardware.location.gps", label: "GPS Hardware" },
    { id: "android.hardware.usb.host", label: "USB Host" }
  ];

  const STAR_TIERS = [
    { id: "any", label: "Any (include unrated)", min: -1 },
    { id: "has", label: "Has star data", min: 0 },
    { id: "50", label: "50+ stars", min: 50 },
    { id: "100", label: "100+ stars", min: 100 },
    { id: "500", label: "500+ stars", min: 500 },
    { id: "1000", label: "1,000+ stars", min: 1000 },
    { id: "5000", label: "5,000+ stars", min: 5000 }
  ];

  const SOURCE_STATUSES = [
    { id: "ok", label: "Live repo" },
    { id: "archived", label: "Archived repo" },
    { id: "missing", label: "Missing / Dead (404)" },
    { id: "legacy_host", label: "Legacy host (Google Code / SWH)" },
    { id: "other_host", label: "Other forge / host" },
    { id: "no_source", label: "No source URL" }
  ];

  const PRESETS = [
    { id: "saved", label: "Saved Locally" },
    { id: "popular", label: "500+ Stars" },
    { id: "fdhits", label: "F-Droid Popular" },
    { id: "active", label: "Active Repo" },
    { id: "recent", label: "Updated 2024+" },
    { id: "offline", label: "Offline Only" },
    { id: "zeroperms", label: "Zero Perms" },
    { id: "clean", label: "No Anti-Features" },
    { id: "purejava", label: "Pure Java" },
    { id: "playbook", label: "PlayBook-Friendly" },
    { id: "shots", label: "Has Screenshots" }
  ];

  const state = {
    meta: null,
    apps: [],
    local: { folders: { common: [], leap: [], playbook: [] }, byPkg: {}, counts: {}, totalFiles: 0 },
    target: localStorage.getItem("fdroid_target") || "common",
    view: localStorage.getItem("fdroid_view") || "cards",
    theme: localStorage.getItem("fdroid_theme") || "dark",
    page: 1,
    filtered: [],
    allCategories: [],
    allAntiFeatures: [],
    allLicenses: [],
    catShowAll: false,
    catSearch: "",
    openPkg: null,
    jobs: [],
    completedJobIds: new Set(),
    jobsPollTimer: null,
    jobsHidden: false,
    filters: defaultFilters()
  };

  function defaultFilters() {
    return {
      q: "",
      sort: "updated_desc",
      localMode: "all", // all | saved | unsaved | common | leap | playbook
      repos: new Set(),
      cats: new Set(),
      updMinYear: 0,
      updMaxYear: 0,
      addMinYear: 0,
      addMaxYear: 0,
      sizes: new Set(),
      excludePermGroups: new Set(),
      afMode: "any", // any | clean | exclude | include
      afs: new Set(),
      runtime: "any", // any | java | native
      targetSdkTier: "any", // any | modern | mid | classic
      minSdkFrom: 1,
      minSdkTo: 18,
      excludeFeatures: new Set(),
      licenses: new Set(),
      onlyOffline: false,
      onlyZeroPerms: false,
      onlyActive: false,
      onlyPlayBook: false,
      onlyShots: false,
      starTier: "any",
      onlyFdHits: false,
      hideArchivedRepo: false,
      hideDeadRepos: false,
      srcStatuses: new Set(),
      minReleases: 0,
      onlyTrans: false,
      onlyDonate: false
    };
  }

  const $ = (id) => document.getElementById(id);

  function esc(str) {
    return String(str == null ? "" : str)
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;")
      .replace(/'/g, "&#39;");
  }

  function fmtSize(bytes) {
    if (!bytes || bytes <= 0) return "0 B";
    if (bytes < 1024) return `${bytes} B`;
    if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(0)} KB`;
    if (bytes < 1024 * 1024 * 1024) return `${(bytes / (1024 * 1024)).toFixed(bytes < 10 * 1024 * 1024 ? 2 : 1)} MB`;
    return `${(bytes / (1024 * 1024 * 1024)).toFixed(2)} GB`;
  }

  function fmtStars(n) {
    if (n == null) return "--";
    if (n >= 10000) return `${(n / 1000).toFixed(1)}k`;
    if (n >= 1000) return `${(n / 1000).toFixed(1)}k`;
    return String(n);
  }

  function initials(name) {
    const words = String(name || "?").trim().split(/\s+/).filter(Boolean);
    if (words.length >= 2) return (words[0][0] + words[1][0]).toUpperCase();
    return String(name || "?").slice(0, 2).toUpperCase();
  }

  function renderIcon(app, cls = "app-icon") {
    if (app.icon) {
      const fb = app.iconFb ? ` data-fb="${esc(app.iconFb)}"` : "";
      return `<img class="${cls}" src="${esc(app.icon)}"${fb} data-init="${esc(initials(app.name))}" alt="" loading="lazy" decoding="async" referrerpolicy="no-referrer">`;
    }
    return `<div class="${cls} icon-fallback" aria-hidden="true">${esc(initials(app.name))}</div>`;
  }

  function sizeBucketId(bytes) {
    for (const b of SIZE_BUCKETS) {
      if (bytes >= b.min && bytes < b.max) return b.id;
    }
    return "huge";
  }

  function getSavedMatches(pkg) {
    return state.local.byPkg[pkg] || [];
  }

  function getSavedFolders(pkg) {
    const m = getSavedMatches(pkg);
    return [...new Set(m.map((x) => x.target))];
  }

  function buildSearchHaystack(app) {
    return `${app.name} ${app.pkg} ${app.summary} ${app.author} ${app.license} ${app.cats.join(" ")}`.toLowerCase();
  }

  function applyTheme(theme) {
    state.theme = theme === "light" ? "light" : "dark";
    document.documentElement.setAttribute("data-theme", state.theme);
    localStorage.setItem("fdroid_theme", state.theme);
    $("themeIcon").textContent = state.theme === "dark" ? "Light" : "Dark";
  }

  function setTarget(target) {
    if (!["common", "leap", "playbook"].includes(target)) target = "common";
    state.target = target;
    localStorage.setItem("fdroid_target", target);
    document.querySelectorAll("#targetSegmented .seg-btn").forEach((btn) => {
      btn.classList.toggle("active", btn.dataset.target === target);
    });
    if (state.meta) {
      renderResults();
      if (state.openPkg) openDetail(state.openPkg, false);
    }
  }

  function setView(view) {
    state.view = view === "table" ? "table" : "cards";
    localStorage.setItem("fdroid_view", state.view);
    document.querySelectorAll("#viewSegmented .seg-btn").forEach((btn) => {
      btn.classList.toggle("active", btn.dataset.view === state.view);
    });
    if (state.meta) renderResults();
  }

  function matchesFilters(app, skipKey = null) {
    const f = state.filters;

    if (skipKey !== "q" && f.q) {
      const terms = f.q.toLowerCase().trim().split(/\s+/).filter(Boolean);
      for (const t of terms) {
        if (!app._hay.includes(t)) return false;
      }
    }

    if (skipKey !== "local" && f.localMode !== "all") {
      const folders = getSavedFolders(app.pkg);
      if (f.localMode === "saved" && folders.length === 0) return false;
      if (f.localMode === "unsaved" && folders.length > 0) return false;
      if (["common", "leap", "playbook"].includes(f.localMode) && !folders.includes(f.localMode)) return false;
    }

    if (skipKey !== "repos" && f.repos.size > 0) {
      if (!app.repoIds.some((rid) => f.repos.has(rid))) return false;
    }

    if (skipKey !== "active" && f.onlyActive && !app.active) return false;

    if (skipKey !== "cats" && f.cats.size > 0) {
      if (!app.cats.some((c) => f.cats.has(c))) return false;
    }

    if (skipKey !== "dates") {
      if (f.updMinYear && app.updatedYr < f.updMinYear) return false;
      if (f.updMaxYear && app.updatedYr > f.updMaxYear) return false;
      if (f.addMinYear && app.addedYr < f.addMinYear) return false;
      if (f.addMaxYear && app.addedYr > f.addMaxYear) return false;
    }

    if (skipKey !== "sizes" && f.sizes.size > 0) {
      if (!f.sizes.has(app._sizeBucket)) return false;
    }

    if (f.onlyOffline && !app.offline) return false;
    if (f.onlyZeroPerms && !app.zeroPerms) return false;

    if (skipKey !== "perms" && f.excludePermGroups.size > 0) {
      for (const pg of f.excludePermGroups) {
        if (pg === "network") {
          if (!app.offline) return false;
        } else if (app.permGroups.includes(pg)) {
          return false;
        }
      }
    }

    if (skipKey !== "afs") {
      if (f.afMode === "clean" && !app.clean) return false;
      if (f.afMode === "exclude" && f.afs.size > 0) {
        if (app.afs.some((a) => f.afs.has(a))) return false;
      }
      if (f.afMode === "include" && f.afs.size > 0) {
        if (!app.afs.some((a) => f.afs.has(a))) return false;
      }
    }

    if (f.runtime === "java" && !app.pureJava) return false;
    if (f.runtime === "native" && app.pureJava) return false;

    if (f.targetSdkTier === "modern" && app.targetSdk < 26) return false;
    if (f.targetSdkTier === "mid" && (app.targetSdk < 21 || app.targetSdk > 25)) return false;
    if (f.targetSdkTier === "classic" && app.targetSdk > 20) return false;

    if (app.minSdk < f.minSdkFrom || app.minSdk > f.minSdkTo) return false;

    if (f.excludeFeatures.size > 0) {
      for (const ft of f.excludeFeatures) {
        if (app.feats.includes(ft)) return false;
      }
    }

    if (f.onlyPlayBook && !app.pbFriendly) return false;
    if (f.onlyShots && !app.hasShots) return false;

    if (skipKey !== "licenses" && f.licenses.size > 0) {
      if (!f.licenses.has(app.licFam)) return false;
    }

    if (skipKey !== "stars") {
      if (f.starTier === "has" && app.stars == null) return false;
      if (f.starTier !== "any" && f.starTier !== "has") {
        const minS = Number(f.starTier);
        if (app.stars == null || app.stars < minS) return false;
      }
      if (f.onlyFdHits && !(app.fdHits > 0)) return false;
      if (f.hideArchivedRepo && app.repoArch === true) return false;
    }

    if (skipKey !== "source") {
      if (f.srcStatuses.size > 0 && !f.srcStatuses.has(app.srcStatus)) return false;
      if (f.hideDeadRepos && ["missing", "archived", "legacy_host"].includes(app.srcStatus)) return false;
      if (f.minReleases > 0 && app.apkCount < f.minReleases) return false;
      if (f.onlyTrans && !app.hasTrans) return false;
      if (f.onlyDonate && !app.hasDonate) return false;
    }

    return true;
  }

  function sortApps(list) {
    const mode = state.filters.sort;
    list.sort((a, b) => {
      switch (mode) {
        case "updated_desc": return b.updated.localeCompare(a.updated) || a.name.localeCompare(b.name);
        case "pop_desc": return (b.popScore || 0) - (a.popScore || 0) || (b.stars ?? -1) - (a.stars ?? -1) || b.updated.localeCompare(a.updated);
        case "fdhits_desc": {
          const ha = a.fdHits != null ? 1 : 0;
          const hb = b.fdHits != null ? 1 : 0;
          if (ha !== hb) return hb - ha;
          return (b.fdHits ?? 0) - (a.fdHits ?? 0) || (b.fdViews ?? 0) - (a.fdViews ?? 0) || (b.stars ?? 0) - (a.stars ?? 0);
        }
        case "stars_desc": {
          const ha = a.stars != null ? 1 : 0;
          const hb = b.stars != null ? 1 : 0;
          if (ha !== hb) return hb - ha;
          return (b.stars ?? 0) - (a.stars ?? 0) || b.updated.localeCompare(a.updated);
        }
        case "stars_asc": {
          const ha = a.stars != null ? 1 : 0;
          const hb = b.stars != null ? 1 : 0;
          if (ha !== hb) return hb - ha;
          return (a.stars ?? 0) - (b.stars ?? 0) || b.updated.localeCompare(a.updated);
        }
        case "updated_asc": return a.updated.localeCompare(b.updated) || a.name.localeCompare(b.name);
        case "added_desc": return b.added.localeCompare(a.added) || a.name.localeCompare(b.name);
        case "added_asc": return a.added.localeCompare(b.added) || a.name.localeCompare(b.name);
        case "name_asc": return a.name.localeCompare(b.name, undefined, { sensitivity: "base" });
        case "name_desc": return b.name.localeCompare(a.name, undefined, { sensitivity: "base" });
        case "size_asc": return a.size - b.size || a.name.localeCompare(b.name);
        case "size_desc": return b.size - a.size || a.name.localeCompare(b.name);
        case "perms_asc": return a.permCount - b.permCount || b.updated.localeCompare(a.updated);
        case "versions_desc": return b.apkCount - a.apkCount || b.updated.localeCompare(a.updated);
        default: return 0;
      }
    });
  }

  function recompute(resetPage = true) {
    const out = [];
    for (const app of state.apps) {
      if (matchesFilters(app)) out.push(app);
    }
    sortApps(out);
    state.filtered = out;
    if (resetPage) state.page = 1;
    renderPresets();
    renderSidebarFacets();
    renderActivePills();
    renderResults();
  }

  function isPresetActive(id) {
    const f = state.filters;
    switch (id) {
      case "saved": return f.localMode === "saved";
      case "popular": return f.starTier === "500";
      case "fdhits": return f.onlyFdHits;
      case "active": return f.onlyActive;
      case "recent": return f.updMinYear === 2024 && !f.updMaxYear;
      case "offline": return f.onlyOffline;
      case "zeroperms": return f.onlyZeroPerms;
      case "clean": return f.afMode === "clean";
      case "purejava": return f.runtime === "java";
      case "playbook": return f.onlyPlayBook;
      case "shots": return f.onlyShots;
      default: return false;
    }
  }

  function togglePreset(id) {
    const f = state.filters;
    const on = !isPresetActive(id);
    switch (id) {
      case "saved": f.localMode = on ? "saved" : "all"; break;
      case "popular": f.starTier = on ? "500" : "any"; break;
      case "fdhits": f.onlyFdHits = on; break;
      case "active": f.onlyActive = on; break;
      case "recent":
        f.updMinYear = on ? 2024 : 0;
        f.updMaxYear = 0;
        $("updMinYear").value = String(f.updMinYear);
        $("updMaxYear").value = "0";
        break;
      case "offline": f.onlyOffline = on; break;
      case "zeroperms": f.onlyZeroPerms = on; break;
      case "clean":
        f.afMode = on ? "clean" : "any";
        $("afMode").value = f.afMode;
        break;
      case "purejava":
        f.runtime = on ? "java" : "any";
        $("runtimeFilter").value = f.runtime;
        break;
      case "playbook": f.onlyPlayBook = on; break;
      case "shots": f.onlyShots = on; break;
    }
    recompute();
  }

  function renderPresets() {
    $("presetsRow").innerHTML = PRESETS.map((p) => {
      const act = isPresetActive(p.id) ? " active" : "";
      return `<button type="button" class="preset-chip${act}" data-preset="${p.id}">${esc(p.label)}</button>`;
    }).join("");
  }

  function renderSidebarFacets() {
    const f = state.filters;

    // 1. Local Folder options
    const localBase = state.apps.filter((a) => matchesFilters(a, "local"));
    const localCounts = { all: localBase.length, saved: 0, unsaved: 0, common: 0, leap: 0, playbook: 0 };
    for (const a of localBase) {
      const fl = getSavedFolders(a.pkg);
      if (fl.length > 0) localCounts.saved++;
      else localCounts.unsaved++;
      for (const k of fl) localCounts[k]++;
    }
    const localOpts = [
      ["all", "All apps"],
      ["saved", "Saved locally (any)"],
      ["unsaved", "Not saved yet"],
      ["common", "In common/apks"],
      ["leap", "In leap/apks"],
      ["playbook", "In playbook/apks"]
    ];
    $("localFilterList").innerHTML = `<div class="check-list">${localOpts.map(([val, lbl]) => `
      <label class="check-row${localCounts[val] === 0 && f.localMode !== val ? " zero" : ""}">
        <span class="check-left">
          <input type="radio" name="localMode" value="${val}"${f.localMode === val ? " checked" : ""}>
          <span class="check-label">${esc(lbl)}</span>
        </span>
        <span class="check-count">${localCounts[val]}</span>
      </label>
    `).join("")}</div>`;

    // 1b. Popularity (Stars & F-Droid)
    const starsAvail = Boolean(state.meta?.stars?.available);
    const fdAvail = Boolean(state.meta?.fdroidMetrics?.available);
    $("starsSelectedHint").textContent = (f.starTier !== "any" || f.onlyFdHits || f.hideArchivedRepo) ? "(active)" : "";
    const starBase = state.apps.filter((a) => matchesFilters(a, "stars"));
    const fdHitsCount = starBase.filter((a) => a.fdHits > 0).length;
    const archCount = starBase.filter((a) => a.repoArch === true).length;
    const tierCounts = {};
    for (const t of STAR_TIERS) {
      if (t.id === "any") tierCounts[t.id] = starBase.length;
      else if (t.id === "has") tierCounts[t.id] = starBase.filter((a) => a.stars != null).length;
      else tierCounts[t.id] = starBase.filter((a) => a.stars != null && a.stars >= t.min).length;
    }
    const fdWeeks = (state.meta?.fdroidMetrics?.weeks || []).length;
    $("starsFilterList").innerHTML = `
      ${starsAvail ? `
      <div class="check-list">
        ${STAR_TIERS.map((t) => `
          <label class="check-row${tierCounts[t.id] === 0 && f.starTier !== t.id ? " zero" : ""}">
            <span class="check-left">
              <input type="radio" name="starTier" value="${t.id}"${f.starTier === t.id ? " checked" : ""}>
              <span class="check-label">${esc(t.label)}</span>
            </span>
            <span class="check-count">${tierCounts[t.id]}</span>
          </label>
        `).join("")}
      </div>` : `<div class="muted-text">Run <code>fetch_stars.py</code> to load star counts.</div>`}
      <div class="check-list spaced-top">
        ${fdAvail ? `
        <label class="check-row${fdHitsCount === 0 && !f.onlyFdHits ? " zero" : ""}">
          <span class="check-left">
            <input type="checkbox" data-facet="fdHits"${f.onlyFdHits ? " checked" : ""}>
            <span class="check-label">Has F-Droid hits (${fdWeeks}w)</span>
          </span>
          <span class="check-count">${fdHitsCount}</span>
        </label>` : ""}
        <label class="check-row">
          <span class="check-left">
            <input type="checkbox" data-facet="hideArch"${f.hideArchivedRepo ? " checked" : ""}>
            <span class="check-label">Hide archived repos</span>
          </span>
          <span class="check-count">${archCount}</span>
        </label>
      </div>
      <button id="fetchMetricsBtn" class="btn-link small-btn" type="button">
        ${fdAvail ? `Refresh F-Droid hits (${fdWeeks}w loaded)` : "Fetch F-Droid server hits (~4s)"}
      </button>`;

    // 1c. Source & Maturity
    const srcBase = state.apps.filter((a) => matchesFilters(a, "source"));
    const srcCounts = {};
    let rel10 = 0, rel25 = 0, transCnt = 0, donateCnt = 0, deadCnt = 0;
    for (const a of srcBase) {
      srcCounts[a.srcStatus] = (srcCounts[a.srcStatus] || 0) + 1;
      if (a.apkCount >= 10) rel10++;
      if (a.apkCount >= 25) rel25++;
      if (a.hasTrans) transCnt++;
      if (a.hasDonate) donateCnt++;
      if (["missing", "archived", "legacy_host"].includes(a.srcStatus)) deadCnt++;
    }
    const srcActiveCount = f.srcStatuses.size + (f.hideDeadRepos ? 1 : 0) + (f.minReleases ? 1 : 0) + (f.onlyTrans ? 1 : 0) + (f.onlyDonate ? 1 : 0);
    $("sourceSelectedHint").textContent = srcActiveCount ? `(${srcActiveCount})` : "";
    $("sourceMaturityList").innerHTML = `
      <div class="check-list">
        <label class="check-row">
          <span class="check-left">
            <input type="checkbox" data-facet="hideDead"${f.hideDeadRepos ? " checked" : ""}>
            <span class="check-label">Hide dead, legacy &amp; archived</span>
          </span>
          <span class="check-count">${deadCnt}</span>
        </label>
      </div>
      <div class="range-block spaced-top">
        <label class="range-label">Source Host Status</label>
        <div class="check-list">
          ${SOURCE_STATUSES.map((s) => {
            const c = srcCounts[s.id] || 0;
            const checked = f.srcStatuses.has(s.id);
            return `
              <label class="check-row${c === 0 && !checked ? " zero" : ""}">
                <span class="check-left">
                  <input type="checkbox" data-facet="srcStatus" value="${s.id}"${checked ? " checked" : ""}>
                  <span class="check-label">${esc(s.label)}</span>
                </span>
                <span class="check-count">${c}</span>
              </label>`;
          }).join("")}
        </div>
      </div>
      <div class="range-block spaced-top">
        <label class="range-label">Project Maturity</label>
        <div class="check-list">
          <label class="check-row">
            <span class="check-left">
              <input type="checkbox" data-facet="minRel" value="10"${f.minReleases === 10 ? " checked" : ""}>
              <span class="check-label">10+ compatible releases</span>
            </span>
            <span class="check-count">${rel10}</span>
          </label>
          <label class="check-row">
            <span class="check-left">
              <input type="checkbox" data-facet="minRel" value="25"${f.minReleases === 25 ? " checked" : ""}>
              <span class="check-label">25+ compatible releases</span>
            </span>
            <span class="check-count">${rel25}</span>
          </label>
          <label class="check-row">
            <span class="check-left">
              <input type="checkbox" data-facet="onlyTrans"${f.onlyTrans ? " checked" : ""}>
              <span class="check-label">Has community translations</span>
            </span>
            <span class="check-count">${transCnt}</span>
          </label>
          <label class="check-row">
            <span class="check-left">
              <input type="checkbox" data-facet="onlyDonate"${f.onlyDonate ? " checked" : ""}>
              <span class="check-label">Has donation link</span>
            </span>
            <span class="check-count">${donateCnt}</span>
          </label>
        </div>
      </div>`;

    // 2. Repositories
    const repoBase = state.apps.filter((a) => matchesFilters(a, "repos"));
    const repoCounts = {};
    for (const a of repoBase) {
      for (const rid of a.repoIds) repoCounts[rid] = (repoCounts[rid] || 0) + 1;
    }
    $("repoFilterList").innerHTML = `<div class="check-list">${(state.meta?.repos || []).map((r) => {
      const c = repoCounts[r.id] || 0;
      const checked = f.repos.has(r.id);
      return `
        <label class="check-row${c === 0 && !checked ? " zero" : ""}">
          <span class="check-left">
            <input type="checkbox" data-facet="repo" value="${r.id}"${checked ? " checked" : ""}>
            <span class="check-label">${esc(r.name)}</span>
          </span>
          <span class="check-count">${c}</span>
        </label>`;
    }).join("")}</div>`;

    // 3. Categories
    const catBase = state.apps.filter((a) => matchesFilters(a, "cats"));
    const catCounts = {};
    for (const a of catBase) {
      for (const c of a.cats) catCounts[c] = (catCounts[c] || 0) + 1;
    }
    const cq = state.catSearch.toLowerCase().trim();
    const sortedCats = state.allCategories
      .filter((c) => !cq || c.toLowerCase().includes(cq))
      .sort((a, b) => {
        const sa = f.cats.has(a) ? 1 : 0;
        const sb = f.cats.has(b) ? 1 : 0;
        if (sa !== sb) return sb - sa;
        return (catCounts[b] || 0) - (catCounts[a] || 0) || a.localeCompare(b);
      });
    const visibleCats = (state.catShowAll || cq) ? sortedCats : sortedCats.slice(0, 14);
    $("catSelectedHint").textContent = f.cats.size ? `(${f.cats.size})` : "";
    $("catFilterList").innerHTML = visibleCats.map((cat) => {
      const c = catCounts[cat] || 0;
      const checked = f.cats.has(cat);
      return `
        <label class="check-row${c === 0 && !checked ? " zero" : ""}">
          <span class="check-left">
            <input type="checkbox" data-facet="cat" value="${esc(cat)}"${checked ? " checked" : ""}>
            <span class="check-label" title="${esc(cat)}">${esc(cat)}</span>
          </span>
          <span class="check-count">${c}</span>
        </label>`;
    }).join("");
    const moreBtn = $("catShowMore");
    if (cq || sortedCats.length <= 14) {
      moreBtn.classList.add("hidden");
    } else {
      moreBtn.classList.remove("hidden");
      moreBtn.textContent = state.catShowAll ? "Show fewer categories" : `Show all ${sortedCats.length} categories`;
    }

    // 4. Size buckets
    const sizeBase = state.apps.filter((a) => matchesFilters(a, "sizes"));
    const sizeCounts = {};
    for (const a of sizeBase) sizeCounts[a._sizeBucket] = (sizeCounts[a._sizeBucket] || 0) + 1;
    $("sizeFilterList").innerHTML = `<div class="check-list">${SIZE_BUCKETS.map((b) => {
      const c = sizeCounts[b.id] || 0;
      const checked = f.sizes.has(b.id);
      return `
        <label class="check-row${c === 0 && !checked ? " zero" : ""}">
          <span class="check-left">
            <input type="checkbox" data-facet="size" value="${b.id}"${checked ? " checked" : ""}>
            <span class="check-label">${esc(b.label)}</span>
          </span>
          <span class="check-count">${c}</span>
        </label>`;
    }).join("")}</div>`;

    // 5. Exclude Permissions
    const permBase = state.filtered;
    $("permSelectedHint").textContent = f.excludePermGroups.size ? `(${f.excludePermGroups.size})` : "";
    $("permFilterList").innerHTML = `<div class="check-list">${PERM_GROUPS.map((pg) => {
      const checked = f.excludePermGroups.has(pg.id);
      let withoutCount = 0;
      for (const a of permBase) {
        if (pg.id === "network") {
          if (a.offline) withoutCount++;
        } else if (!a.permGroups.includes(pg.id)) {
          withoutCount++;
        }
      }
      return `
        <label class="check-row">
          <span class="check-left">
            <input type="checkbox" data-facet="perm" value="${pg.id}"${checked ? " checked" : ""}>
            <span class="check-label">${esc(pg.label)}</span>
          </span>
          <span class="check-count">${withoutCount}</span>
        </label>`;
    }).join("")}</div>`;

    // 6. Anti-Features
    const afBase = state.apps.filter((a) => matchesFilters(a, "afs"));
    const afCounts = {};
    for (const a of afBase) {
      for (const af of a.afs) afCounts[af] = (afCounts[af] || 0) + 1;
    }
    $("afSelectedHint").textContent = f.afMode === "clean" ? "(clean)" : (f.afs.size ? `(${f.afs.size})` : "");
    const disableAfChecks = f.afMode === "any" || f.afMode === "clean";
    $("afFilterList").innerHTML = state.allAntiFeatures.map((af) => {
      const c = afCounts[af] || 0;
      const checked = f.afs.has(af);
      return `
        <label class="check-row${disableAfChecks ? " zero" : ""}" title="${esc(state.meta?.antiFeatureDescriptions?.[af] || af)}">
          <span class="check-left">
            <input type="checkbox" data-facet="af" value="${esc(af)}"${checked ? " checked" : ""}>
            <span class="check-label">${esc(af)}</span>
          </span>
          <span class="check-count">${c}</span>
        </label>`;
    }).join("");

    // 7. Feature Excludes
    $("featExcludeList").innerHTML = FEATURE_EXCLUDES.map((ft) => {
      const checked = f.excludeFeatures.has(ft.id);
      return `
        <label class="check-row">
          <span class="check-left">
            <input type="checkbox" data-facet="feat" value="${esc(ft.id)}"${checked ? " checked" : ""}>
            <span class="check-label">${esc(ft.label)}</span>
          </span>
        </label>`;
    }).join("");

    // 8. Licenses
    const licBase = state.apps.filter((a) => matchesFilters(a, "licenses"));
    const licCounts = {};
    for (const a of licBase) licCounts[a.licFam] = (licCounts[a.licFam] || 0) + 1;
    $("licSelectedHint").textContent = f.licenses.size ? `(${f.licenses.size})` : "";
    $("licFilterList").innerHTML = `<div class="check-list">${state.allLicenses.map((lic) => {
      const c = licCounts[lic] || 0;
      const checked = f.licenses.has(lic);
      return `
        <label class="check-row${c === 0 && !checked ? " zero" : ""}">
          <span class="check-left">
            <input type="checkbox" data-facet="lic" value="${esc(lic)}"${checked ? " checked" : ""}>
            <span class="check-label">${esc(lic)}</span>
          </span>
          <span class="check-count">${c}</span>
        </label>`;
    }).join("")}</div>`;
  }

  function renderActivePills() {
    const f = state.filters;
    const pills = [];
    if (f.q) pills.push({ label: `Search: "${f.q}"`, clear: () => { f.q = ""; $("searchInput").value = ""; $("searchClear").classList.add("hidden"); } });
    if (f.localMode !== "all") pills.push({ label: `Local: ${f.localMode}`, clear: () => { f.localMode = "all"; } });
    if (f.onlyActive) pills.push({ label: "Active Repo", clear: () => { f.onlyActive = false; } });
    for (const rid of f.repos) {
      const r = state.meta?.repos?.find((x) => x.id === rid);
      pills.push({ label: `Repo: ${r ? r.name : rid}`, clear: () => f.repos.delete(rid) });
    }
    for (const c of f.cats) pills.push({ label: `Category: ${c}`, clear: () => f.cats.delete(c) });
    if (f.updMinYear || f.updMaxYear) {
      pills.push({
        label: `Updated: ${f.updMinYear || "any"}-${f.updMaxYear || "any"}`,
        clear: () => { f.updMinYear = 0; f.updMaxYear = 0; $("updMinYear").value = "0"; $("updMaxYear").value = "0"; }
      });
    }
    if (f.addMinYear || f.addMaxYear) {
      pills.push({
        label: `Added: ${f.addMinYear || "any"}-${f.addMaxYear || "any"}`,
        clear: () => { f.addMinYear = 0; f.addMaxYear = 0; $("addMinYear").value = "0"; $("addMaxYear").value = "0"; }
      });
    }
    for (const s of f.sizes) {
      const b = SIZE_BUCKETS.find((x) => x.id === s);
      pills.push({ label: `Size: ${b ? b.label : s}`, clear: () => f.sizes.delete(s) });
    }
    if (f.onlyOffline) pills.push({ label: "Offline Only", clear: () => { f.onlyOffline = false; } });
    if (f.onlyZeroPerms) pills.push({ label: "Zero Perms", clear: () => { f.onlyZeroPerms = false; } });
    for (const pg of f.excludePermGroups) {
      const p = PERM_GROUPS.find((x) => x.id === pg);
      pills.push({ label: p ? p.label : `No ${pg}`, clear: () => f.excludePermGroups.delete(pg) });
    }
    if (f.afMode === "clean") pills.push({ label: "No Anti-Features", clear: () => { f.afMode = "any"; $("afMode").value = "any"; } });
    if ((f.afMode === "exclude" || f.afMode === "include") && f.afs.size > 0) {
      for (const af of f.afs) {
        pills.push({ label: `${f.afMode === "exclude" ? "No" : "Has"} ${af}`, clear: () => f.afs.delete(af) });
      }
    }
    if (f.runtime !== "any") pills.push({ label: f.runtime === "java" ? "Pure Java" : "Native ARM", clear: () => { f.runtime = "any"; $("runtimeFilter").value = "any"; } });
    if (f.targetSdkTier !== "any") pills.push({ label: `targetSdk: ${f.targetSdkTier}`, clear: () => { f.targetSdkTier = "any"; $("targetSdkFilter").value = "any"; } });
    if (f.minSdkFrom > 1 || f.minSdkTo < 18) {
      pills.push({
        label: `minSdk: ${f.minSdkFrom}-${f.minSdkTo}`,
        clear: () => { f.minSdkFrom = 1; f.minSdkTo = 18; $("minSdkFrom").value = "1"; $("minSdkTo").value = "18"; }
      });
    }
    for (const ft of f.excludeFeatures) {
      const item = FEATURE_EXCLUDES.find((x) => x.id === ft);
      pills.push({ label: `No ${item ? item.label : ft}`, clear: () => f.excludeFeatures.delete(ft) });
    }
    if (f.onlyPlayBook) pills.push({ label: "PlayBook-Friendly", clear: () => { f.onlyPlayBook = false; } });
    if (f.onlyShots) pills.push({ label: "Has Screenshots", clear: () => { f.onlyShots = false; } });
    for (const lic of f.licenses) pills.push({ label: `License: ${lic}`, clear: () => f.licenses.delete(lic) });
    if (f.starTier !== "any") {
      const t = STAR_TIERS.find((x) => x.id === f.starTier);
      pills.push({ label: t ? t.label : `${f.starTier}+ stars`, clear: () => { f.starTier = "any"; } });
    }
    if (f.onlyFdHits) pills.push({ label: "Has F-Droid Hits", clear: () => { f.onlyFdHits = false; } });
    if (f.hideArchivedRepo) pills.push({ label: "Hide archived repos", clear: () => { f.hideArchivedRepo = false; } });
    if (f.hideDeadRepos) pills.push({ label: "Hide dead/legacy/archived", clear: () => { f.hideDeadRepos = false; } });
    for (const st of f.srcStatuses) {
      const item = SOURCE_STATUSES.find((x) => x.id === st);
      pills.push({ label: `Source: ${item ? item.label : st}`, clear: () => f.srcStatuses.delete(st) });
    }
    if (f.minReleases) pills.push({ label: `${f.minReleases}+ releases`, clear: () => { f.minReleases = 0; } });
    if (f.onlyTrans) pills.push({ label: "Has Translations", clear: () => { f.onlyTrans = false; } });
    if (f.onlyDonate) pills.push({ label: "Has Donate Link", clear: () => { f.onlyDonate = false; } });

    const container = $("activePills");
    container.innerHTML = pills.map((p, i) => `
      <span class="active-pill">${esc(p.label)} <button type="button" data-pill-idx="${i}" aria-label="Remove filter">&times;</button></span>
    `).join("");
    container.querySelectorAll("button[data-pill-idx]").forEach((btn) => {
      btn.addEventListener("click", () => {
        pills[Number(btn.dataset.pillIdx)].clear();
        recompute();
      });
    });
  }

  function activeJobFor(apkName, target) {
    return state.jobs.find((j) => j.apkName === apkName && j.target === target && j.status === "downloading");
  }

  function renderSaveButton(app, compact = false) {
    const savedInTarget = getSavedMatches(app.pkg).some((m) => m.target === state.target);
    const job = activeJobFor(app.apkName, state.target);
    if (job) {
      const pct = job.totalBytes ? Math.min(99, Math.round((job.downloadedBytes / job.totalBytes) * 100)) : 0;
      return `<button type="button" class="btn btn-secondary btn-sm" disabled>${pct}%</button>`;
    }
    const cls = savedInTarget ? "btn btn-saved btn-sm" : "btn btn-primary btn-sm";
    const lbl = savedInTarget ? `Saved (${state.target})` : (compact ? "Save" : `Save to ${state.target}`);
    return `<button type="button" class="${cls}" data-save-pkg="${esc(app.pkg)}" data-repo-id="${app.apkRepoId}" data-apk-name="${esc(app.apkName)}">${esc(lbl)}</button>`;
  }

  function renderResults() {
    const total = state.filtered.length;
    const totalAll = state.apps.length;
    const totalPages = Math.max(1, Math.ceil(total / PAGE_SIZE));
    if (state.page > totalPages) state.page = totalPages;

    const start = (state.page - 1) * PAGE_SIZE;
    const slice = state.filtered.slice(start, start + PAGE_SIZE);

    $("resultsCount").textContent = total === totalAll
      ? `Showing ${total.toLocaleString()} compatible apps`
      : `Showing ${total.toLocaleString()} of ${totalAll.toLocaleString()} apps`;

    const container = $("resultsContainer");
    if (slice.length === 0) {
      container.innerHTML = `
        <div class="empty-state">
          <p>No apps match your current filters.</p>
          <button type="button" class="btn btn-secondary" id="emptyResetBtn">Reset filters</button>
        </div>`;
      $("emptyResetBtn")?.addEventListener("click", resetAllFilters);
      $("paginationBar").classList.add("hidden");
      return;
    }

    if (state.view === "cards") {
      container.innerHTML = `<div class="cards-grid">${slice.map((app) => {
        const savedFolders = getSavedFolders(app.pkg);
        const savedBadge = savedFolders.length
          ? `<span class="badge badge-blue">Saved: ${esc(savedFolders.join(", "))}</span>`
          : "";
        const repoBadge = app.active
          ? `<span class="badge badge-blue">Active</span>`
          : `<span class="badge">Archive</span>`;
        const catBadges = app.cats.slice(0, 2).map((c) => {
          const act = state.filters.cats.has(c) ? " badge-blue" : "";
          return `<button type="button" class="badge badge-btn${act}" data-filter-cat="${esc(c)}" title="Filter by ${esc(c)}">${esc(c)}</button>`;
        }).join("");
        const offlineBadge = app.offline ? `<span class="badge">Offline</span>` : "";
        const highApiBadge = app.targetSdk >= 31
          ? `<span class="badge badge-orange" title="Targets Android 12+ (API ${app.targetSdk}) - test on Android 4.3 after downloading">API ${app.targetSdk}</span>`
          : "";
        const afBadge = app.afs.length ? `<span class="badge badge-orange" title="${esc(app.afs.join(", "))}">${app.afs.length} flag${app.afs.length > 1 ? "s" : ""}</span>` : "";
        const starPill = app.stars != null
          ? `<span class="star-pill${app.stars >= 500 ? " high" : ""}" title="${app.stars.toLocaleString()} stars${app.forks != null ? `, ${app.forks.toLocaleString()} forks` : ""} (${esc(app.forge || "repo")})">&#9733; ${fmtStars(app.stars)}</span>`
          : "";
        const fdPill = app.fdHits != null
          ? `<span class="star-pill${app.fdHits >= 1000 ? " high" : ""}" title="${app.fdHits.toLocaleString()} F-Droid server APK downloads (4 weeks)">&darr; ${fmtStars(app.fdHits)}</span>`
          : "";
        const srcBadge = app.srcStatus === "archived"
          ? `<span class="badge badge-orange" title="Upstream source repository is archived">Repo Archived</span>`
          : app.srcStatus === "missing"
            ? `<span class="badge badge-orange" title="Upstream repository returned 404">Dead Repo</span>`
            : app.srcStatus === "legacy_host"
              ? `<span class="badge badge-orange" title="Source points to a retired or archive host (${esc(app.forge || "legacy")})">Legacy Host</span>`
              : "";

        return `
          <article class="app-card${savedFolders.length ? " is-saved" : ""}" data-open-pkg="${esc(app.pkg)}">
            <div class="card-top">
              ${renderIcon(app, "app-icon")}
              <div class="card-head">
                <div class="card-title-row">
                  <h3 class="card-title" title="${esc(app.name)}">${esc(app.name)}</h3>
                  <span class="metric-pills">${starPill}${fdPill}</span>
                </div>
                <div class="card-pkg" title="${esc(app.pkg)}">${esc(app.pkg)}</div>
              </div>
            </div>
            <p class="card-summary" title="${esc(app.summary)}">${esc(app.summary)}</p>
            <div class="badges-row">
              ${savedBadge}
              ${repoBadge}
              ${catBadges}
              ${offlineBadge}
              ${highApiBadge}
              ${afBadge}
              ${srcBadge}
            </div>
            <div class="card-footer">
              <div class="card-meta" title="v${esc(app.ver)} | ${fmtSize(app.size)} | Updated ${esc(app.updated)}">
                v${esc(app.ver)} &middot; ${fmtSize(app.size)} &middot; ${esc(app.updated)}
              </div>
              ${renderSaveButton(app, false)}
            </div>
          </article>`;
      }).join("")}</div>`;
    } else {
      container.innerHTML = `
        <div class="table-wrap">
          <table class="apps-table">
            <thead>
              <tr>
                <th>App</th>
                <th>Category</th>
                <th>Stars</th>
                <th>F-Droid/4w</th>
                <th>Updated</th>
                <th>Version</th>
                <th>Size</th>
                <th>Status</th>
                <th>Action</th>
              </tr>
            </thead>
            <tbody>
              ${slice.map((app) => {
                const savedFolders = getSavedFolders(app.pkg);
                const statusBadges = [
                  savedFolders.length ? `<span class="badge badge-blue">${esc(savedFolders.join(","))}</span>` : "",
                  app.active ? `<span class="badge badge-blue">Active</span>` : `<span class="badge">Archive</span>`,
                  app.offline ? `<span class="badge">Offline</span>` : "",
                  app.targetSdk >= 31 ? `<span class="badge badge-orange" title="Targets Android 12+ (API ${app.targetSdk}) - test on 4.3">API ${app.targetSdk}</span>` : "",
                  app.afs.length ? `<span class="badge badge-orange">${app.afs.length} flag</span>` : ""
                ].filter(Boolean).join(" ");
                return `
                  <tr data-open-pkg="${esc(app.pkg)}">
                    <td>
                      <div class="tbl-app-cell">
                        ${renderIcon(app, "app-icon app-icon-sm")}
                        <div class="tbl-app-text">
                          <div class="tbl-app-name">${esc(app.name)}</div>
                          <div class="tbl-app-sum">${esc(app.summary)}</div>
                        </div>
                      </div>
                    </td>
                    <td>${app.cats[0] ? `<button type="button" class="badge badge-btn${state.filters.cats.has(app.cats[0]) ? " badge-blue" : ""}" data-filter-cat="${esc(app.cats[0])}" title="Filter by ${esc(app.cats[0])}">${esc(app.cats[0])}</button>` : ""}</td>
                    <td class="num-cell" title="${app.stars != null ? `${app.stars.toLocaleString()} stars (${esc(app.forge || "repo")})` : "No repo star data"}">${app.stars != null ? `&#9733; ${fmtStars(app.stars)}` : "--"}</td>
                    <td class="num-cell" title="${app.fdHits != null ? `${app.fdHits.toLocaleString()} F-Droid server APK downloads (4w)` : "No recent F-Droid origin hits"}">${app.fdHits != null ? `&darr; ${fmtStars(app.fdHits)}` : "--"}</td>
                    <td class="num-cell">${esc(app.updated)}</td>
                    <td class="num-cell">v${esc(app.ver)}</td>
                    <td class="num-cell">${fmtSize(app.size)}</td>
                    <td><div class="badges-row">${statusBadges}</div></td>
                    <td>${renderSaveButton(app, true)}</td>
                  </tr>`;
              }).join("")}
            </tbody>
          </table>
        </div>`;
    }

    wireImageFallbacks(container);

    const pag = $("paginationBar");
    if (totalPages > 1) {
      pag.classList.remove("hidden");
      $("prevPageBtn").disabled = state.page <= 1;
      $("nextPageBtn").disabled = state.page >= totalPages;
      $("pageInfo").textContent = `Page ${state.page} of ${totalPages} (${start + 1}-${Math.min(start + PAGE_SIZE, total)} of ${total.toLocaleString()})`;
    } else {
      pag.classList.add("hidden");
    }
  }

  function wireImageFallbacks(root) {
    root.querySelectorAll("img.app-icon").forEach((img) => {
      img.addEventListener("error", () => {
        const fb = img.dataset.fb;
        if (fb && img.src !== fb) {
          img.removeAttribute("data-fb");
          img.src = fb;
          return;
        }
        const div = document.createElement("div");
        div.className = `${img.className} icon-fallback`;
        div.setAttribute("aria-hidden", "true");
        div.textContent = img.dataset.init || "?";
        img.replaceWith(div);
      });
    });
  }

  async function openDetail(pkg, pushScroll = true) {
    state.openPkg = pkg;
    closeLocalDrawer(false);
    $("drawerBackdrop").classList.remove("hidden");
    $("detailDrawer").classList.remove("hidden");
    if (pushScroll) {
      $("detailContent").innerHTML = `<div class="muted-text" style="padding:20px">Loading app metadata...</div>`;
    }

    try {
      const resp = await fetch(`/api/app/${encodeURIComponent(pkg)}`);
      if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
      const d = await resp.json();
      renderDetail(d);
    } catch (err) {
      $("detailContent").innerHTML = `
        <div class="drawer-top">
          <h2>Error loading app</h2>
          <button class="drawer-close" type="button" id="detailCloseBtn">&times;</button>
        </div>
        <p class="muted-text">${esc(err.message)}</p>`;
      $("detailCloseBtn")?.addEventListener("click", closeDrawers);
    }
  }

  function renderCompatBadge(compat) {
    if (!compat) return "";
    if (compat.status === "fail") {
      return `<span class="badge badge-alert" title="${esc((compat.issues || []).map((i) => i.message).join(" "))}">${esc(compat.label || "Incompatible")}</span>`;
    }
    if (compat.status === "warn") {
      return `<span class="badge badge-orange" title="${esc((compat.issues || []).map((i) => i.message).join(" "))}">${esc(compat.label || "Check")}</span>`;
    }
    return `<span class="badge badge-blue" title="Static ELF/ABI/symbol checks passed">${esc(compat.label || "Compatible")}</span>`;
  }

  function renderCompatIssues(compat, showInfo = true) {
    if (!compat || !Array.isArray(compat.issues) || compat.issues.length === 0) return "";
    const list = showInfo ? compat.issues : compat.issues.filter((i) => i.severity !== "info");
    if (list.length === 0) return "";
    return `<ul class="compat-issues">${list.map((i) => `
      <li class="compat-issue compat-${esc(i.severity)}">${esc(i.message)}</li>
    `).join("")}</ul>`;
  }

  function renderDetail(d) {
    const app = d.app;
    const latest = d.apks[0];
    const afDescs = state.meta?.antiFeatureDescriptions || {};

    const savedBadges = d.localMatches.length
      ? d.localMatches.map((m) => `<span class="badge badge-blue">Saved in ${esc(m.target)}/apks (${esc(m.filename)})</span> ${renderCompatBadge(m.compat)}`).join(" ")
      : `<span class="badge">Not saved locally</span>`;

    const compatNotes = [];
    for (const m of d.localMatches) {
      if (m.compat && m.compat.issues && m.compat.issues.length) {
        compatNotes.push(`
          <div class="compat-callout ${m.compat.status === "fail" ? "is-fail" : m.compat.status === "warn" ? "is-warn" : "is-ok"}">
            <div class="compat-callout-title">APK Binary Check (${esc(m.filename)}): ${esc(m.compat.label)}</div>
            ${renderCompatIssues(m.compat, true)}
          </div>`);
      }
    }
    if (compatNotes.length === 0 && app.targetSdk >= 31) {
      compatNotes.push(`
        <div class="compat-callout is-warn">
          <div class="compat-callout-title">High Target API (targetSdk ${app.targetSdk})</div>
          <div class="muted-text" style="color:var(--text)">Targets Android 12+ while declaring minSdk ${app.minSdk}. Saving locally runs an automatic ELF/ABI/symbol check; still verify UI and runtime behavior on Android 4.3.</div>
        </div>`);
    }
    const compatBlock = compatNotes.join("");

    const linkEntries = [
      ["F-Droid Page", d.links.fdroid],
      ["Source Code", d.links.source],
      ["Website", d.links.website],
      ["Issue Tracker", d.links.tracker],
      ["Changelog", d.links.changelog],
      ["Donate", d.links.donate]
    ].filter(([, u]) => !!u);

    const afBlock = app.afs.length ? `
      <div class="af-callout">
        <div class="af-callout-title">Anti-Features (${app.afs.length})</div>
        <ul>
          ${app.afs.map((af) => `<li><strong>${esc(af)}:</strong> ${esc(afDescs[af] || "Flagged by F-Droid.")}</li>`).join("")}
        </ul>
      </div>` : "";

    const shotsBlock = d.screenshots.length ? `
      <div class="detail-section">
        <h3>Screenshots (${d.screenshots.length})</h3>
        <div class="shots-strip">
          ${d.screenshots.map((u) => `<img class="shot-thumb" src="${esc(u)}" alt="Screenshot" loading="lazy" referrerpolicy="no-referrer" data-lightbox="${esc(u)}">`).join("")}
        </div>
      </div>` : "";

    const whatsNewBlock = d.whatsNew ? `
      <div class="detail-section">
        <h3>What's New</h3>
        <div class="whats-new-box">${esc(d.whatsNew)}</div>
      </div>` : "";

    const perms = latest?.permissions || [];
    const permsBlock = `
      <div class="detail-section">
        <h3>Permissions (${perms.length}) &amp; Hardware</h3>
        <div class="badges-row" style="margin-bottom:8px">
          ${app.offline ? `<span class="badge badge-blue">Offline (no INTERNET)</span>` : `<span class="badge">Uses Internet</span>`}
          ${app.pureJava ? `<span class="badge badge-blue">Pure Java / Dalvik</span>` : `<span class="badge">Native: ${esc(app.abis.join(", "))}</span>`}
          ${app.pbFriendly ? `<span class="badge badge-blue">PlayBook-Friendly</span>` : `<span class="badge badge-orange">Requires Phone/SMS, NFC, or Live Wallpaper</span>`}
        </div>
        ${perms.length ? `
          <div class="perm-list">
            ${perms.map((p) => `<span class="badge" title="${esc(p)}">${esc(p)}</span>`).join("")}
          </div>` : `<div class="muted-text">Requests zero Android permissions.</div>`}
        ${latest?.features?.length ? `
          <div class="muted-text" style="margin-top:8px">Hardware features: ${esc(latest.features.join(", "))}</div>` : ""}
      </div>`;

    $("detailContent").innerHTML = `
      <div class="drawer-top">
        <div class="drawer-title-group">
          ${renderIcon(app, "app-icon app-icon-lg")}
          <div style="min-width:0">
            <h2>${esc(app.name)}</h2>
            <div style="display:flex;align-items:center;gap:6px;flex-wrap:wrap">
              <button type="button" class="copy-chip" data-copy="${esc(app.pkg)}" title="Copy package name">${esc(app.pkg)}</button>
              ${app.author ? `<span class="muted-text">by ${esc(app.author)}</span>` : ""}
            </div>
            <div class="badges-row" style="margin-top:7px">${savedBadges}</div>
          </div>
        </div>
        <button class="drawer-close" type="button" id="detailCloseBtn" aria-label="Close">&times;</button>
      </div>

      <p style="margin:0 0 12px;color:var(--text-muted)">${esc(app.summary)}</p>

      ${latest ? (() => {
        const latestSaved = d.localMatches.some((m) => m.target === state.target && (m.sha256 === latest.hash || m.filename === latest.apkName));
        const btnCls = latestSaved ? "btn btn-saved" : "btn btn-primary";
        const btnTxt = latestSaved
          ? `Saved v${latest.version} in ${state.target}/apks`
          : `Save v${latest.version} to ${state.target}/apks (${fmtSize(latest.size)})`;
        return `
      <div class="drawer-actions">
        <button type="button" class="${btnCls}" data-save-pkg="${esc(app.pkg)}" data-repo-id="${latest.repoId}" data-apk-name="${esc(latest.apkName)}">
          ${esc(btnTxt)}
        </button>
        <a class="btn btn-secondary" href="${esc(latest.downloadUrl)}" target="_blank" rel="noopener noreferrer">Browser Download</a>
      </div>`;
      })() : ""}

      <div class="meta-grid">
        <div class="meta-box">
          <div class="meta-box-label">Latest Compatible</div>
          <div class="meta-box-val">v${esc(app.ver)} (${app.vc})</div>
        </div>
        <div class="meta-box">
          <div class="meta-box-label">Last Updated</div>
          <div class="meta-box-val">${esc(app.updated || "Unknown")}</div>
        </div>
        <div class="meta-box">
          <div class="meta-box-label">First Added</div>
          <div class="meta-box-val">${esc(app.added || "Unknown")}</div>
        </div>
        <div class="meta-box">
          <div class="meta-box-label">License</div>
          <div class="meta-box-val" title="${esc(app.license)}">${esc(app.license)}</div>
        </div>
        <div class="meta-box">
          <div class="meta-box-label">Android API</div>
          <div class="meta-box-val">min ${app.minSdk} / target ${app.targetSdk || "?"}</div>
        </div>
        <div class="meta-box">
          <div class="meta-box-label">Repository</div>
          <div class="meta-box-val" title="${esc(app.repoName)}">${esc(app.repoName)}</div>
        </div>
        <div class="meta-box">
          <div class="meta-box-label">Repo Stars</div>
          <div class="meta-box-val" title="${app.stars != null ? `${app.stars.toLocaleString()} stars, ${(app.forks || 0).toLocaleString()} forks on ${app.forge || "repo"}` : "No GitHub/GitLab/Codeberg match"}">${app.stars != null ? `&#9733; ${app.stars.toLocaleString()} (${esc(app.forge || "repo")})` : "Not indexed"}</div>
        </div>
        <div class="meta-box">
          <div class="meta-box-label">F-Droid Hits (4w)</div>
          <div class="meta-box-val" title="${app.fdHits != null || app.fdViews != null ? `${(app.fdHits || 0).toLocaleString()} APK hits, ${(app.fdViews || 0).toLocaleString()} page/API views on originserver.f-droid.org` : "Not in recent 4-week originserver logs"}">${app.fdHits != null ? `&darr; ${app.fdHits.toLocaleString()} APKs` : (app.fdViews != null ? `${app.fdViews.toLocaleString()} views` : "--")}</div>
        </div>
        <div class="meta-box">
          <div class="meta-box-label">Source Status</div>
          <div class="meta-box-val" style="${["archived", "missing", "legacy_host"].includes(app.srcStatus) ? "color:var(--warn-text)" : ""}">${esc((SOURCE_STATUSES.find((x) => x.id === app.srcStatus)?.label) || app.srcStatus || "Unknown")}</div>
        </div>
        <div class="meta-box">
          <div class="meta-box-label">Releases / Polish</div>
          <div class="meta-box-val">${app.apkCount} APK${app.apkCount === 1 ? "" : "s"}${app.hasTrans ? " · i18n" : ""}${app.hasDonate ? " · donate" : ""}</div>
        </div>
      </div>

      ${app.cats.length ? `
        <div class="detail-section">
          <h3>Categories</h3>
          <div class="badges-row">${app.cats.map((c) => {
            const act = state.filters.cats.has(c) ? " badge-blue" : "";
            return `<button type="button" class="badge badge-btn${act}" data-filter-cat="${esc(c)}" title="Filter by ${esc(c)}">${esc(c)}</button>`;
          }).join("")}</div>
        </div>` : ""}

      ${compatBlock}
      ${afBlock}
      ${shotsBlock}

      <div class="detail-section">
        <h3>Description</h3>
        <div class="desc-body">${d.descriptionHtml}</div>
      </div>

      ${whatsNewBlock}
      ${permsBlock}

      <div class="detail-section">
        <h3>Links</h3>
        <div class="links-row">
          ${linkEntries.map(([lbl, u]) => `<a class="link-pill" href="${esc(u)}" target="_blank" rel="noopener noreferrer">${esc(lbl)}</a>`).join("")}
        </div>
      </div>

      <div class="detail-section">
        <h3>Compatible APKs (${d.apks.length})</h3>
        <div class="table-wrap">
          <table class="versions-table">
            <thead>
              <tr>
                <th>Version</th>
                <th>Added</th>
                <th>Size</th>
                <th>Repo</th>
                <th>SHA-256</th>
                <th>Download</th>
              </tr>
            </thead>
            <tbody>
              ${d.apks.map((k) => {
                const isSavedHere = d.localMatches.some((m) => m.target === state.target && (m.sha256 === k.hash || m.filename === k.apkName));
                const btnCls = isSavedHere ? "btn btn-saved btn-sm" : "btn btn-primary btn-sm";
                const btnLbl = isSavedHere ? `Saved` : `Save`;
                const flags = k.antiFeatures.length ? ` <span class="badge badge-orange" title="${esc(k.antiFeatures.join(", "))}">${esc(k.antiFeatures.join(", "))}</span>` : "";
                return `
                  <tr>
                    <td>
                      <strong>v${esc(k.version)}</strong> <span class="mono-sm">(${k.vercode})</span>${flags}
                      <div class="mono-sm">API ${k.minSdk}${k.targetSdk ? `->${k.targetSdk}` : ""}${k.abis.length ? ` | ${esc(k.abis.join(","))}` : ""}</div>
                    </td>
                    <td class="num-cell">${esc(k.added || "")}</td>
                    <td class="num-cell">${fmtSize(k.size)}</td>
                    <td>${esc(k.repoName)}</td>
                    <td>
                      ${k.hash ? `<button type="button" class="copy-chip" data-copy="${esc(k.hash)}" title="Copy full SHA-256">${esc(k.hash.slice(0, 10))}...</button>` : ""}
                    </td>
                    <td>
                      <div style="display:flex;gap:5px;align-items:center">
                        <button type="button" class="${btnCls}" data-save-pkg="${esc(app.pkg)}" data-repo-id="${k.repoId}" data-apk-name="${esc(k.apkName)}">${btnLbl}</button>
                        <a class="btn btn-secondary btn-sm" href="${esc(k.downloadUrl)}" target="_blank" rel="noopener noreferrer" title="Download via browser">DL</a>
                      </div>
                    </td>
                  </tr>`;
              }).join("")}
            </tbody>
          </table>
        </div>
      </div>
    `;

    wireImageFallbacks($("detailContent"));
    $("detailCloseBtn")?.addEventListener("click", closeDrawers);
    $("detailContent").querySelectorAll("[data-lightbox]").forEach((img) => {
      img.addEventListener("click", () => openLightbox(img.dataset.lightbox));
    });
    $("detailContent").querySelectorAll("[data-copy]").forEach((btn) => {
      btn.addEventListener("click", async () => {
        const val = btn.dataset.copy;
        try {
          await navigator.clipboard.writeText(val);
          const orig = btn.textContent;
          btn.textContent = "Copied";
          setTimeout(() => { btn.textContent = orig; }, 1100);
        } catch (_) {}
      });
    });
  }

  function openLocalDrawer() {
    closeDetailDrawer(false);
    $("drawerBackdrop").classList.remove("hidden");
    $("localDrawer").classList.remove("hidden");
    renderLocalDrawer();
  }

  function renderLocalDrawer() {
    const folders = state.local.folders || {};
    const cc = state.local.compatCounts || { ok: 0, warn: 0, fail: 0 };
    const compatParts = [];
    if (cc.ok) compatParts.push(`${cc.ok} compatible`);
    if (cc.warn) compatParts.push(`${cc.warn} check`);
    if (cc.fail) compatParts.push(`${cc.fail} incompatible`);
    const compatSummary = compatParts.length ? ` | ${compatParts.join(", ")}` : "";
    const sections = [
      ["common", "common/apks (Both BB10 & PlayBook)"],
      ["leap", "leap/apks (BlackBerry 10 only)"],
      ["playbook", "playbook/apks (PlayBook only)"]
    ];
    $("localDrawerContent").innerHTML = `
      <div class="drawer-top">
        <div>
          <h2 style="margin:0 0 3px">Local APKs Inventory</h2>
          <div class="muted-text">${state.local.totalFiles || 0} files across 3 folders (${state.local.matchedPackages || 0} matched in F-Droid catalog${esc(compatSummary)})</div>
        </div>
        <div style="display:flex;gap:6px;align-items:center">
          <button class="btn btn-secondary btn-sm" type="button" id="rescanLocalBtn">Rescan</button>
          <button class="drawer-close" type="button" id="localCloseBtn" aria-label="Close">&times;</button>
        </div>
      </div>
      ${sections.map(([key, title]) => {
        const files = folders[key] || [];
        const totalBytes = files.reduce((acc, x) => acc + (x.size || 0), 0);
        return `
          <div class="folder-group">
            <h3 style="margin:0 0 8px;font-size:12.5px;text-transform:uppercase;letter-spacing:0.04em;color:var(--text-muted)">
              ${esc(title)} &middot; ${files.length} file${files.length === 1 ? "" : "s"} (${fmtSize(totalBytes)})
            </h3>
            ${files.length === 0 ? `<div class="muted-text">Empty</div>` : files.map((file) => {
              const c = file.compat;
              const archInfo = c ? (c.pureJava ? " &middot; pure Java" : ` &middot; ${esc(c.selectedAbi || "no ARMv7")} (${c.soCount} .so, ${c.nativeMb} MB)`) : "";
              const issuesHtml = renderCompatIssues(c, true);
              return `
              <div class="folder-file${c?.status === "fail" ? " compat-row-fail" : c?.status === "warn" ? " compat-row-warn" : ""}">
                <div class="folder-file-row">
                  <div class="folder-file-main">
                    <div class="folder-file-name" title="${esc(file.filename)}">
                      ${file.appName ? `${esc(file.appName)} <span class="muted-text">(${esc(file.filename)})</span>` : esc(file.filename)}
                    </div>
                    <div class="muted-text">
                      ${fmtSize(file.size)}
                      ${file.version ? ` &middot; v${esc(file.version)}` : ""}
                      ${archInfo}
                      ${file.matchKind ? ` &middot; matched by ${esc(file.matchKind)}` : " &middot; custom / outside F-Droid"}
                    </div>
                  </div>
                  <div style="display:flex;align-items:center;gap:6px;flex-shrink:0">
                    ${c ? renderCompatBadge(c) : `<span class="badge badge-blue">Saved</span>`}
                    ${file.pkg ? `<button type="button" class="btn btn-secondary btn-sm" data-open-pkg="${esc(file.pkg)}">Details</button>` : `<span class="badge">Custom</span>`}
                  </div>
                </div>
                ${issuesHtml}
              </div>`;
            }).join("")}
          </div>`;
      }).join("")}
    `;
    $("localCloseBtn")?.addEventListener("click", closeDrawers);
    $("rescanLocalBtn")?.addEventListener("click", async () => {
      await fetchLocal();
      renderLocalDrawer();
      recompute(false);
    });
  }

  function closeDetailDrawer(hideBackdrop = true) {
    state.openPkg = null;
    $("detailDrawer").classList.add("hidden");
    if (hideBackdrop) $("drawerBackdrop").classList.add("hidden");
  }

  function closeLocalDrawer(hideBackdrop = true) {
    $("localDrawer").classList.add("hidden");
    if (hideBackdrop) $("drawerBackdrop").classList.add("hidden");
  }

  function closeDrawers() {
    closeDetailDrawer(false);
    closeLocalDrawer(false);
    $("drawerBackdrop").classList.add("hidden");
    $("sidebar").classList.remove("open");
  }

  function openLightbox(url) {
    $("lightboxImg").src = url;
    $("lightbox").classList.remove("hidden");
  }

  function closeLightbox() {
    $("lightbox").classList.add("hidden");
    $("lightboxImg").src = "";
  }

  async function triggerDownload(repoId, apkName, target) {
    state.jobsHidden = false;
    try {
      const resp = await fetch("/api/download", {
        method: "POST",
        headers: {
          "Content-Type": "application/json",
          "X-Catalog-Token": TOKEN
        },
        body: JSON.stringify({ repoId: Number(repoId), apkName, target })
      });
      const data = await resp.json();
      if (!resp.ok) throw new Error(data.error || `HTTP ${resp.status}`);
      await pollJobs();
      startJobsPolling();
    } catch (err) {
      alert(`Download failed: ${err.message}`);
    }
  }

  function startJobsPolling() {
    if (state.jobsPollTimer) return;
    state.jobsPollTimer = setInterval(pollJobs, 300);
  }

  async function pollJobs() {
    try {
      const resp = await fetch("/api/jobs");
      if (!resp.ok) return;
      const data = await resp.json();
      state.jobs = data.jobs || [];
      let newlyCompleted = false;
      for (const j of state.jobs) {
        if (j.status === "done" && !state.completedJobIds.has(j.id)) {
          state.completedJobIds.add(j.id);
          newlyCompleted = true;
        }
      }
      const nowActive = state.jobs.some((j) => j.status === "downloading");
      renderJobsDock();

      if (newlyCompleted) {
        await fetchLocal();
        recompute(false);
        if (state.openPkg) openDetail(state.openPkg, false);
        if (!$("localDrawer").classList.contains("hidden")) renderLocalDrawer();
      }
      if (!nowActive && state.jobsPollTimer) {
        clearInterval(state.jobsPollTimer);
        state.jobsPollTimer = null;
      } else if (nowActive) {
        renderResults();
      }
    } catch (_) {}
  }

  function renderJobsDock() {
    const dock = $("jobsDock");
    if (state.jobsHidden || state.jobs.length === 0) {
      dock.classList.add("hidden");
      return;
    }
    dock.classList.remove("hidden");
    const activeCount = state.jobs.filter((j) => j.status === "downloading").length;
    $("jobsTitle").textContent = activeCount > 0 ? `Downloading (${activeCount})` : "Downloads";
    $("jobsList").innerHTML = state.jobs.slice(0, 8).map((j) => {
      const pct = j.status === "done"
        ? 100
        : (j.totalBytes ? Math.min(99, Math.round((j.downloadedBytes / j.totalBytes) * 100)) : 10);
      let sub = "";
      let badgeCls = j.status === "error" ? "badge-orange" : "badge-blue";
      let badgeTxt = j.status === "done" ? "OK" : j.status === "error" ? "Error" : `${pct}%`;
      if (j.status === "downloading") {
        sub = `${fmtSize(j.downloadedBytes)} / ${fmtSize(j.totalBytes)} -> ${j.target}/apks`;
      } else if (j.status === "done") {
        const baseMsg = j.alreadyExists
          ? `Already in ${j.target}/apks (SHA-256 verified)`
          : `Saved to ${j.target}/apks (${j.verified ? "SHA-256 verified" : "saved"})`;
        if (j.compat?.status === "fail") {
          badgeCls = "badge-alert";
          badgeTxt = "Incompatible";
          const firstIss = (j.compat.issues || []).find((i) => i.severity === "fail")?.message || "Failed Android 4.3 binary check";
          sub = `${baseMsg} | ${firstIss}`;
        } else if (j.compat?.status === "warn") {
          badgeCls = "badge-orange";
          badgeTxt = "Check";
          const firstIss = (j.compat.issues || []).find((i) => i.severity === "warn")?.message || "Check compatibility on device";
          sub = `${baseMsg} | ${firstIss}`;
        } else {
          badgeTxt = "Compatible";
          sub = `${baseMsg} | Binary OK`;
        }
      } else {
        sub = `Failed: ${j.error || "Unknown error"}`;
      }
      const isWarnBar = j.status === "error" || j.compat?.status === "fail" || j.compat?.status === "warn";
      return `
        <div class="job-item">
          <div class="job-top">
            <span class="job-name" title="${esc(j.apkName)}">${esc(j.appName)} v${esc(j.version)}</span>
            <span class="badge ${badgeCls}">${badgeTxt}</span>
          </div>
          <div class="job-bar"><div class="job-bar-fill${isWarnBar ? " err" : ""}" style="width:${j.status === "error" ? 100 : pct}%"></div></div>
          <div class="job-sub${isWarnBar ? " err" : ""}">${esc(sub)}</div>
        </div>`;
    }).join("");
  }

  function populateRangeSelects() {
    const updYears = [...new Set(state.apps.map((a) => a.updatedYr).filter((y) => y > 0))].sort((a, b) => a - b);
    const addYears = [...new Set(state.apps.map((a) => a.addedYr).filter((y) => y > 0))].sort((a, b) => a - b);

    function fillYears(selId, years, anyLabel) {
      $(selId).innerHTML = `<option value="0">${anyLabel}</option>` + years.map((y) => `<option value="${y}">${y}</option>`).join("");
    }
    fillYears("updMinYear", updYears, "Min");
    fillYears("updMaxYear", [...updYears].reverse(), "Max");
    fillYears("addMinYear", addYears, "Min");
    fillYears("addMaxYear", [...addYears].reverse(), "Max");

    const sdkOpts = Object.entries(SDK_LABELS).map(([k, v]) => `<option value="${k}">${v}</option>`).join("");
    $("minSdkFrom").innerHTML = sdkOpts;
    $("minSdkTo").innerHTML = sdkOpts;
    $("minSdkFrom").value = "1";
    $("minSdkTo").value = "18";
  }

  function resetAllFilters() {
    state.filters = defaultFilters();
    $("searchInput").value = "";
    $("searchClear").classList.add("hidden");
    $("sortSelect").value = "updated_desc";
    $("updMinYear").value = "0";
    $("updMaxYear").value = "0";
    $("addMinYear").value = "0";
    $("addMaxYear").value = "0";
    $("afMode").value = "any";
    $("runtimeFilter").value = "any";
    $("targetSdkFilter").value = "any";
    $("minSdkFrom").value = "1";
    $("minSdkTo").value = "18";
    $("catSearch").value = "";
    state.catSearch = "";
    recompute();
  }

  async function fetchLocal() {
    const resp = await fetch("/api/local");
    if (!resp.ok) return;
    state.local = await resp.json();
    $("localCountBadge").textContent = String(state.local.totalFiles || 0);
    updateHeaderStats();
  }

  function updateHeaderStats() {
    if (!state.meta) return;
    const savedCount = Object.keys(state.local.byPkg || {}).length;
    $("headerStats").textContent = `${state.meta.totalApps.toLocaleString()} apps | ${state.meta.totalApks.toLocaleString()} APKs | ${savedCount} saved`;
  }

  async function loadCatalog() {
    const [catResp, locResp] = await Promise.all([fetch("/api/catalog"), fetch("/api/local")]);
    if (!catResp.ok) throw new Error(`Catalog HTTP ${catResp.status}`);
    const cat = await catResp.json();
    state.meta = cat.meta;
    state.apps = (cat.apps || []).map((a) => ({
      ...a,
      _hay: buildSearchHaystack(a),
      _sizeBucket: sizeBucketId(a.size)
    }));

    const catSet = new Set();
    const afSet = new Set();
    const licCounts = {};
    for (const a of state.apps) {
      for (const c of a.cats) catSet.add(c);
      for (const af of a.afs) afSet.add(af);
      licCounts[a.licFam] = (licCounts[a.licFam] || 0) + 1;
    }
    state.allCategories = [...catSet].sort((a, b) => a.localeCompare(b));
    state.allAntiFeatures = [...afSet].sort((a, b) => a.localeCompare(b));
    state.allLicenses = Object.keys(licCounts).sort((a, b) => licCounts[b] - licCounts[a]);

    if (locResp.ok) {
      state.local = await locResp.json();
      $("localCountBadge").textContent = String(state.local.totalFiles || 0);
    }

    populateRangeSelects();
    updateHeaderStats();
    recompute();
  }

  function bindEvents() {
    // Theme toggle
    $("themeToggle").addEventListener("click", () => applyTheme(state.theme === "dark" ? "light" : "dark"));

    // Save target segmented control
    $("targetSegmented").addEventListener("click", (e) => {
      const btn = e.target.closest(".seg-btn");
      if (btn) setTarget(btn.dataset.target);
    });

    // View mode segmented control
    $("viewSegmented").addEventListener("click", (e) => {
      const btn = e.target.closest(".seg-btn");
      if (btn) setView(btn.dataset.view);
    });

    // Search input
    let searchTimer = null;
    $("searchInput").addEventListener("input", (e) => {
      const val = e.target.value;
      $("searchClear").classList.toggle("hidden", !val);
      clearTimeout(searchTimer);
      searchTimer = setTimeout(() => {
        state.filters.q = val;
        recompute();
      }, 60);
    });

    $("searchClear").addEventListener("click", () => {
      $("searchInput").value = "";
      $("searchClear").classList.add("hidden");
      state.filters.q = "";
      recompute();
      $("searchInput").focus();
    });

    // Sort select
    $("sortSelect").addEventListener("change", (e) => {
      state.filters.sort = e.target.value;
      recompute();
    });

    // Presets
    $("presetsRow").addEventListener("click", (e) => {
      const btn = e.target.closest(".preset-chip");
      if (btn) togglePreset(btn.dataset.preset);
    });

    // Sidebar filter delegation
    $("sidebar").addEventListener("change", (e) => {
      const el = e.target;
      const f = state.filters;

      if (el.name === "localMode") {
        f.localMode = el.value;
        recompute();
        return;
      }
      if (el.name === "starTier") {
        f.starTier = el.value;
        recompute();
        return;
      }

      const facet = el.dataset.facet;
      if (facet === "repo") {
        const id = Number(el.value);
        if (el.checked) f.repos.add(id); else f.repos.delete(id);
        recompute();
      } else if (facet === "cat") {
        if (el.checked) f.cats.add(el.value); else f.cats.delete(el.value);
        recompute();
      } else if (facet === "size") {
        if (el.checked) f.sizes.add(el.value); else f.sizes.delete(el.value);
        recompute();
      } else if (facet === "perm") {
        if (el.checked) f.excludePermGroups.add(el.value); else f.excludePermGroups.delete(el.value);
        recompute();
      } else if (facet === "af") {
        if (f.afMode === "any" || f.afMode === "clean") {
          f.afMode = "exclude";
          $("afMode").value = "exclude";
        }
        if (el.checked) f.afs.add(el.value); else f.afs.delete(el.value);
        recompute();
      } else if (facet === "feat") {
        if (el.checked) f.excludeFeatures.add(el.value); else f.excludeFeatures.delete(el.value);
        recompute();
      } else if (facet === "lic") {
        if (el.checked) f.licenses.add(el.value); else f.licenses.delete(el.value);
        recompute();
      } else if (facet === "hideArch") {
        f.hideArchivedRepo = el.checked;
        recompute();
      } else if (facet === "fdHits") {
        f.onlyFdHits = el.checked;
        recompute();
      } else if (facet === "hideDead") {
        f.hideDeadRepos = el.checked;
        recompute();
      } else if (facet === "srcStatus") {
        if (el.checked) f.srcStatuses.add(el.value); else f.srcStatuses.delete(el.value);
        recompute();
      } else if (facet === "minRel") {
        const v = Number(el.value);
        f.minReleases = el.checked ? v : (f.minReleases === v ? 0 : f.minReleases);
        recompute();
      } else if (facet === "onlyTrans") {
        f.onlyTrans = el.checked;
        recompute();
      } else if (facet === "onlyDonate") {
        f.onlyDonate = el.checked;
        recompute();
      }
    });

    // Fetch F-Droid metrics button inside sidebar
    $("sidebar").addEventListener("click", async (e) => {
      const btn = e.target.closest("#fetchMetricsBtn");
      if (!btn) return;
      btn.disabled = true;
      btn.textContent = "Fetching F-Droid hits...";
      try {
        const resp = await fetch("/api/fetch-metrics", {
          method: "POST",
          headers: {
            "Content-Type": "application/json",
            "X-Catalog-Token": TOKEN
          },
          body: JSON.stringify({ weeks: 4 })
        });
        const data = await resp.json();
        if (!resp.ok) throw new Error(data.error || `HTTP ${resp.status}`);
        await loadCatalog();
      } catch (err) {
        alert(`F-Droid metrics fetch failed: ${err.message}`);
        btn.disabled = false;
        btn.textContent = "Retry F-Droid hits fetch";
      }
    });

    $("catSearch").addEventListener("input", (e) => {
      state.catSearch = e.target.value;
      renderSidebarFacets();
    });

    $("catShowMore").addEventListener("click", () => {
      state.catShowAll = !state.catShowAll;
      renderSidebarFacets();
    });

    // Year & compatibility selects
    $("updMinYear").addEventListener("change", (e) => { state.filters.updMinYear = Number(e.target.value); recompute(); });
    $("updMaxYear").addEventListener("change", (e) => { state.filters.updMaxYear = Number(e.target.value); recompute(); });
    $("addMinYear").addEventListener("change", (e) => { state.filters.addMinYear = Number(e.target.value); recompute(); });
    $("addMaxYear").addEventListener("change", (e) => { state.filters.addMaxYear = Number(e.target.value); recompute(); });
    $("afMode").addEventListener("change", (e) => { state.filters.afMode = e.target.value; recompute(); });
    $("runtimeFilter").addEventListener("change", (e) => { state.filters.runtime = e.target.value; recompute(); });
    $("targetSdkFilter").addEventListener("change", (e) => { state.filters.targetSdkTier = e.target.value; recompute(); });
    $("minSdkFrom").addEventListener("change", (e) => { state.filters.minSdkFrom = Number(e.target.value); recompute(); });
    $("minSdkTo").addEventListener("change", (e) => { state.filters.minSdkTo = Number(e.target.value); recompute(); });

    $("resetAllBtn").addEventListener("click", resetAllFilters);

    // Click delegation for Save buttons, category filter badges, and opening Detail drawer
    document.body.addEventListener("click", (e) => {
      const catBtn = e.target.closest("[data-filter-cat]");
      if (catBtn) {
        e.stopPropagation();
        const cat = catBtn.dataset.filterCat;
        const f = state.filters;
        if (f.cats.size === 1 && f.cats.has(cat)) {
          f.cats.clear();
        } else {
          f.cats = new Set([cat]);
        }
        if (state.openPkg) closeDrawers();
        recompute();
        window.scrollTo({ top: 0, behavior: "smooth" });
        return;
      }
      const saveBtn = e.target.closest("[data-save-pkg]");
      if (saveBtn) {
        e.stopPropagation();
        triggerDownload(saveBtn.dataset.repoId, saveBtn.dataset.apkName, state.target);
        return;
      }
      const openEl = e.target.closest("[data-open-pkg]");
      if (openEl && !e.target.closest("a, button")) {
        openDetail(openEl.dataset.openPkg);
        return;
      }
      if (openEl && openEl.tagName === "BUTTON") {
        openDetail(openEl.dataset.openPkg);
      }
    });

    // Pagination
    $("prevPageBtn").addEventListener("click", () => {
      if (state.page > 1) {
        state.page--;
        renderResults();
        window.scrollTo({ top: 0, behavior: "smooth" });
      }
    });
    $("nextPageBtn").addEventListener("click", () => {
      state.page++;
      renderResults();
      window.scrollTo({ top: 0, behavior: "smooth" });
    });

    // Drawers & mobile sidebar
    $("localDrawerBtn").addEventListener("click", openLocalDrawer);
    $("drawerBackdrop").addEventListener("click", closeDrawers);
    $("sidebarToggle").addEventListener("click", () => $("sidebar").classList.toggle("open"));
    $("lightbox").addEventListener("click", (e) => {
      if (e.target === $("lightbox") || e.target === $("lightboxClose")) closeLightbox();
    });
    $("jobsDismiss").addEventListener("click", () => {
      state.jobsHidden = true;
      $("jobsDock").classList.add("hidden");
    });

    // Rebuild DB button
    $("rebuildBtn").addEventListener("click", async () => {
      const btn = $("rebuildBtn");
      btn.disabled = true;
      btn.textContent = "Rebuilding...";
      try {
        const resp = await fetch("/api/rebuild", {
          method: "POST",
          headers: {
            "Content-Type": "application/json",
            "X-Catalog-Token": TOKEN
          },
          body: JSON.stringify({ fresh: true })
        });
        const data = await resp.json();
        if (!resp.ok) throw new Error(data.error || `HTTP ${resp.status}`);
        await loadCatalog();
      } catch (err) {
        alert(`Catalog rebuild failed: ${err.message}`);
      } finally {
        btn.disabled = false;
        btn.textContent = "Refresh DB";
      }
    });

    // Keyboard shortcuts: / focuses search, Esc closes overlays
    document.addEventListener("keydown", (e) => {
      if (e.key === "Escape") {
        if (!$("lightbox").classList.contains("hidden")) {
          closeLightbox();
        } else {
          closeDrawers();
        }
      } else if (e.key === "/" && !["INPUT", "TEXTAREA", "SELECT"].includes(document.activeElement?.tagName || "")) {
        e.preventDefault();
        $("searchInput").focus();
      }
    });
  }

  async function init() {
    applyTheme(state.theme);
    setTarget(state.target);
    setView(state.view);
    bindEvents();
    try {
      await loadCatalog();
      if (window.location.hash === "#local") openLocalDrawer();
    } catch (err) {
      $("resultsContainer").innerHTML = `<div class="empty-state"><p>Failed to load catalog: ${esc(err.message)}</p></div>`;
    }
  }

  init();
})();
