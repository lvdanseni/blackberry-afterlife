package com.local.pblauncher;

import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.StateListDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.text.TextUtils;
import android.util.DisplayMetrics;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.FileOutputStream;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.Date;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.TimeZone;

/**
 * Clean-room PlayBook-styled dynamic Android 4.3 Home Launcher.
 *
 * Dynamically discovers all launchable Android apps via PackageManager,
 * separates user-installed APKs from built-in system apps, displays each
 * app's native icon in a 6-column PlayBook-style grid, and auto-refreshes
 * whenever packages are installed or removed.
 */
public class LauncherActivity extends Activity {

    private static final int COLUMNS = 6;
    private static final Set<String> HIDDEN_PACKAGES = new HashSet<String>();
    static {
        HIDDEN_PACKAGES.add("com.local.pblauncher");
        HIDDEN_PACKAGES.add("com.qnx.android.app.launcher");
        HIDDEN_PACKAGES.add("com.android.providers.downloads.ui");
    }

    private static final String[][] EXTRA_MAIN_ACTIVITIES = new String[][] {
        // Built-in Android 4.3 Sound Recorder declares ACTION_MAIN without CATEGORY_LAUNCHER
        { "com.android.soundrecorder", "com.android.soundrecorder.SoundRecorder" },
        // Clean-room Downloads viewer replacing BB10's signature-mismatched DownloadProviderUi
        { "com.local.pblauncher", "com.local.pblauncher.DownloadsActivity" },
    };

    private static final String[] BUILTIN_ORDER = new String[] {
        "com.android.browser",
        "com.android.calculator2",
        "com.android.quicksearchbox",
        "com.android.soundrecorder",
        "com.android.gallery3d",
        "com.android.videoeditor",
        "com.android.contacts",
        "com.local.pblauncher",
        "com.android.development",
        "com.android.settings",
    };

    private static int builtinRank(String pkg) {
        for (int i = 0; i < BUILTIN_ORDER.length; i++) {
            if (BUILTIN_ORDER[i].equals(pkg)) return i;
        }
        return BUILTIN_ORDER.length;
    }

    private LinearLayout mContentLayout;
    private TextView mClockText;
    private TextView mDateText;
    private TextView mCountBadge;
    private float mDensity = 1.0f;
    private String mLastLaunchedPkg = null;

    private final Handler mHandler = new Handler();
    private final SimpleDateFormat mTimeFmt = new SimpleDateFormat("h:mm a", Locale.US);
    private final SimpleDateFormat mDateFmt = new SimpleDateFormat("EEE, MMM d, yyyy", Locale.US);

    private final Runnable mClockTick = new Runnable() {
        public void run() {
            updateClock();
            mHandler.postDelayed(this, 15000);
        }
    };

    private final BroadcastReceiver mPkgReceiver = new BroadcastReceiver() {
        public void onReceive(Context context, Intent intent) {
            reloadApps();
        }
    };

    private final BroadcastReceiver mTimeReceiver = new BroadcastReceiver() {
        public void onReceive(Context context, Intent intent) {
            updateClock();
        }
    };

    private static class AppEntry {
        final String label;
        final String pkg;
        final String cls;
        final Drawable icon;
        final boolean isSystem;

        AppEntry(String label, String pkg, String cls, Drawable icon, boolean isSystem) {
            this.label = label;
            this.pkg = pkg;
            this.cls = cls;
            this.icon = icon;
            this.isSystem = isSystem;
        }
    }

    private int dp(int v) {
        return (int) (v * mDensity + 0.5f);
    }

    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        DisplayMetrics dm = getResources().getDisplayMetrics();
        mDensity = dm.density;

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setLayoutParams(new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));

        // PlayBook-inspired deep indigo-to-teal gradient wallpaper
        GradientDrawable bg = new GradientDrawable(
                GradientDrawable.Orientation.TL_BR,
                new int[] { 0xFF281062, 0xFF0E2954, 0xFF074E5A });
        root.setBackgroundDrawable(bg);

        root.addView(buildTopBar());

        ScrollView scroll = new ScrollView(this);
        scroll.setLayoutParams(new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1.0f));
        scroll.setVerticalScrollBarEnabled(false);

        mContentLayout = new LinearLayout(this);
        mContentLayout.setOrientation(LinearLayout.VERTICAL);
        mContentLayout.setPadding(dp(22), dp(14), dp(22), dp(22));
        scroll.addView(mContentLayout, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));

        root.addView(scroll);
        setContentView(root);

        IntentFilter filter = new IntentFilter();
        filter.addAction(Intent.ACTION_PACKAGE_ADDED);
        filter.addAction(Intent.ACTION_PACKAGE_REMOVED);
        filter.addAction(Intent.ACTION_PACKAGE_REPLACED);
        filter.addAction(Intent.ACTION_PACKAGE_CHANGED);
        filter.addDataScheme("package");
        registerReceiver(mPkgReceiver, filter);

        IntentFilter timeFilter = new IntentFilter();
        timeFilter.addAction("android.intent.action.TIMEZONE_CHANGED");
        timeFilter.addAction("android.intent.action.TIME_SET");
        registerReceiver(mTimeReceiver, timeFilter);

        reloadApps();
    }

    protected void onResume() {
        super.onResume();
        // Single-app RAM efficiency on 1 GB PlayBook: when returning to Home,
        // ask android43_ctl to force-stop the previous foreground app so it does
        // not linger in Dalvik/native RAM.
        if (mLastLaunchedPkg != null) {
            String pkgToStop = mLastLaunchedPkg;
            mLastLaunchedPkg = null;
            requestStopPackage(pkgToStop);
        }
        updateClock();
        mHandler.removeCallbacks(mClockTick);
        mHandler.postDelayed(mClockTick, 15000);
    }

    private void requestStopPackage(String pkg) {
        FileOutputStream fos = null;
        try {
            fos = new FileOutputStream("/tmp/android43_stop");
            fos.write((pkg + "\n").getBytes("UTF-8"));
            fos.flush();
        } catch (Exception ignored) {
        } finally {
            if (fos != null) {
                try { fos.close(); } catch (Exception ignored) {}
            }
        }
    }

    protected void onPause() {
        super.onPause();
        mHandler.removeCallbacks(mClockTick);
    }

    protected void onDestroy() {
        super.onDestroy();
        try {
            unregisterReceiver(mPkgReceiver);
        } catch (IllegalArgumentException ignored) {
        }
        try {
            unregisterReceiver(mTimeReceiver);
        } catch (IllegalArgumentException ignored) {
        }
    }

    public void onBackPressed() {
        // Stay on Home screen when Back is pressed here
    }

    private View buildTopBar() {
        LinearLayout barWrap = new LinearLayout(this);
        barWrap.setOrientation(LinearLayout.VERTICAL);
        barWrap.setBackgroundColor(0x40000000);

        LinearLayout bar = new LinearLayout(this);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setPadding(dp(20), dp(6), dp(20), dp(6));

        // Left: Android 4.3 badge + installed count
        LinearLayout left = new LinearLayout(this);
        left.setOrientation(LinearLayout.HORIZONTAL);
        left.setGravity(Gravity.CENTER_VERTICAL);
        left.setLayoutParams(new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f));

        View dot = new View(this);
        GradientDrawable dotBg = new GradientDrawable();
        dotBg.setShape(GradientDrawable.OVAL);
        dotBg.setColor(0xFFA4C639);
        dot.setBackgroundDrawable(dotBg);
        LinearLayout.LayoutParams dotLp = new LinearLayout.LayoutParams(dp(10), dp(10));
        dotLp.setMargins(0, 0, dp(8), 0);
        left.addView(dot, dotLp);

        TextView title = new TextView(this);
        title.setText("Android 4.3");
        title.setTextColor(Color.WHITE);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        left.addView(title);

        mCountBadge = new TextView(this);
        mCountBadge.setTextColor(0xBBE0F2F1);
        mCountBadge.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        LinearLayout.LayoutParams badgeLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        badgeLp.setMargins(dp(10), 0, 0, 0);
        left.addView(mCountBadge, badgeLp);
        bar.addView(left);

        // Center: PlayBook-style clock & date
        LinearLayout center = new LinearLayout(this);
        center.setOrientation(LinearLayout.VERTICAL);
        center.setGravity(Gravity.CENTER);
        center.setLayoutParams(new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        mClockText = new TextView(this);
        mClockText.setTextColor(Color.WHITE);
        mClockText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 19);
        mClockText.setTypeface(Typeface.DEFAULT_BOLD);
        mClockText.setGravity(Gravity.CENTER);
        center.addView(mClockText);

        mDateText = new TextView(this);
        mDateText.setTextColor(0xCCE0E8F0);
        mDateText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        mDateText.setGravity(Gravity.CENTER);
        center.addView(mDateText);
        bar.addView(center);

        // Right: Settings & Refresh pills
        LinearLayout right = new LinearLayout(this);
        right.setOrientation(LinearLayout.HORIZONTAL);
        right.setGravity(Gravity.RIGHT | Gravity.CENTER_VERTICAL);
        right.setLayoutParams(new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f));

        right.addView(buildTopPill("Settings", new View.OnClickListener() {
            public void onClick(View v) {
                launchComponent("com.android.settings", "com.android.settings.Settings");
            }
        }));

        View spacer = new View(this);
        right.addView(spacer, new LinearLayout.LayoutParams(dp(8), dp(1)));

        right.addView(buildTopPill("Refresh", new View.OnClickListener() {
            public void onClick(View v) {
                reloadApps();
                Toast.makeText(LauncherActivity.this, "Apps refreshed", Toast.LENGTH_SHORT).show();
            }
        }));
        bar.addView(right);

        barWrap.addView(bar, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        // Subtle PlayBook top-bar divider line
        View line = new View(this);
        line.setBackgroundColor(0x38FFFFFF);
        barWrap.addView(line, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(1)));

        updateClock();
        return barWrap;
    }

    private View buildTopPill(String text, View.OnClickListener onClick) {
        TextView btn = new TextView(this);
        btn.setText(text);
        btn.setTextColor(Color.WHITE);
        btn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        btn.setTypeface(Typeface.DEFAULT_BOLD);
        btn.setGravity(Gravity.CENTER);
        btn.setPadding(dp(12), dp(6), dp(12), dp(6));
        btn.setBackgroundDrawable(makePillBg(0x33FFFFFF, 0x664DA3FF, dp(6)));
        btn.setClickable(true);
        btn.setOnClickListener(onClick);
        return btn;
    }

    private StateListDrawable makePillBg(int normalColor, int pressedColor, int radiusPx) {
        GradientDrawable norm = new GradientDrawable();
        norm.setColor(normalColor);
        norm.setCornerRadius(radiusPx);
        norm.setStroke(dp(1), 0x44FFFFFF);

        GradientDrawable press = new GradientDrawable();
        press.setColor(pressedColor);
        press.setCornerRadius(radiusPx);
        press.setStroke(dp(1), 0xAA88CCFF);

        StateListDrawable sld = new StateListDrawable();
        sld.addState(new int[] { android.R.attr.state_pressed }, press);
        sld.addState(new int[] {}, norm);
        return sld;
    }

    private StateListDrawable makeTileBg() {
        GradientDrawable norm = new GradientDrawable();
        norm.setColor(0x00000000);
        norm.setCornerRadius(dp(12));

        GradientDrawable press = new GradientDrawable();
        press.setColor(0x44FFFFFF);
        press.setCornerRadius(dp(12));
        press.setStroke(dp(1), 0x88FFFFFF);

        StateListDrawable sld = new StateListDrawable();
        sld.addState(new int[] { android.R.attr.state_pressed }, press);
        sld.addState(new int[] {}, norm);
        return sld;
    }

    private void updateClock() {
        TimeZone tz = TimeZone.getDefault();
        mTimeFmt.setTimeZone(tz);
        mDateFmt.setTimeZone(tz);
        Date now = new Date();
        if (mClockText != null) mClockText.setText(mTimeFmt.format(now));
        if (mDateText != null) mDateText.setText(mDateFmt.format(now));
    }

    private void reloadApps() {
        PackageManager pm = getPackageManager();
        Intent query = new Intent(Intent.ACTION_MAIN, null);
        query.addCategory(Intent.CATEGORY_LAUNCHER);

        List<ResolveInfo> infos = pm.queryIntentActivities(query, 0);
        List<AppEntry> userApps = new ArrayList<AppEntry>();
        List<AppEntry> sysApps = new ArrayList<AppEntry>();
        Set<String> seen = new HashSet<String>();

        for (int i = 0; i < infos.size(); i++) {
            ResolveInfo ri = infos.get(i);
            ActivityInfo ai = ri.activityInfo;
            if (ai == null || ai.packageName == null) continue;
            if (HIDDEN_PACKAGES.contains(ai.packageName)) continue;
            if (ai.packageName.startsWith("com.rim.")) continue;

            String key = ai.packageName + "/" + ai.name;
            if (seen.contains(key)) continue;
            seen.add(key);

            CharSequence cs = ri.loadLabel(pm);
            String label = (cs != null && cs.length() > 0) ? cs.toString() : ai.packageName;
            Drawable icon = ri.loadIcon(pm);

            boolean isSys = (ai.applicationInfo != null)
                    && ((ai.applicationInfo.flags & ApplicationInfo.FLAG_SYSTEM) != 0);

            AppEntry entry = new AppEntry(label, ai.packageName, ai.name, icon, isSys);
            if (isSys) {
                sysApps.add(entry);
            } else {
                userApps.add(entry);
            }
        }

        // Include built-in ACTION_MAIN utilities that omit CATEGORY_LAUNCHER
        for (int i = 0; i < EXTRA_MAIN_ACTIVITIES.length; i++) {
            String epkg = EXTRA_MAIN_ACTIVITIES[i][0];
            String ecls = EXTRA_MAIN_ACTIVITIES[i][1];
            String key = epkg + "/" + ecls;
            if (seen.contains(key)) continue;
            Intent extra = new Intent(Intent.ACTION_MAIN);
            extra.setComponent(new ComponentName(epkg, ecls));
            List<ResolveInfo> extraInfos = pm.queryIntentActivities(extra, 0);
            if (extraInfos != null && !extraInfos.isEmpty()) {
                ResolveInfo ri = extraInfos.get(0);
                ActivityInfo ai = ri.activityInfo;
                if (ai != null) {
                    seen.add(key);
                    CharSequence cs = ri.loadLabel(pm);
                    String label = (cs != null && cs.length() > 0) ? cs.toString() : "Sound Recorder";
                    Drawable icon = ri.loadIcon(pm);
                    sysApps.add(new AppEntry(label, ai.packageName, ai.name, icon, true));
                }
            }
        }

        Comparator<AppEntry> byLabel = new Comparator<AppEntry>() {
            public int compare(AppEntry a, AppEntry b) {
                boolean aLast = "org.fdroid.fdroid".equals(a.pkg);
                boolean bLast = "org.fdroid.fdroid".equals(b.pkg);
                if (aLast != bLast) return aLast ? 1 : -1;
                return a.label.compareToIgnoreCase(b.label);
            }
        };
        Collections.sort(userApps, byLabel);
        Collections.sort(sysApps, new Comparator<AppEntry>() {
            public int compare(AppEntry a, AppEntry b) {
                int ra = builtinRank(a.pkg);
                int rb = builtinRank(b.pkg);
                if (ra != rb) return ra - rb;
                return a.label.compareToIgnoreCase(b.label);
            }
        });

        mContentLayout.removeAllViews();

        if (mCountBadge != null) {
            mCountBadge.setText(userApps.size() + " installed, " + sysApps.size() + " built-in");
        }

        // Section 1: Installed (user) apps on top shelf
        addSectionHeader("INSTALLED APPS", "Long-press any icon for App Info / Uninstall");
        if (userApps.isEmpty()) {
            TextView empty = new TextView(this);
            empty.setText("No third-party APKs installed yet. Push an APK via a43 pm install.");
            empty.setTextColor(0xAAD0E4EE);
            empty.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
            empty.setPadding(dp(8), dp(10), dp(8), dp(14));
            mContentLayout.addView(empty);
        } else {
            addAppGrid(userApps);
        }

        // PlayBook-style shelf hairline separator
        View sep = new View(this);
        sep.setBackgroundColor(0x38FFFFFF);
        LinearLayout.LayoutParams sepLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(1));
        sepLp.setMargins(dp(4), dp(10), dp(4), dp(12));
        mContentLayout.addView(sep, sepLp);

        // Section 2: Built-in Android 4.3 system apps
        addSectionHeader("BUILT-IN APPS", "Swipe down from top bezel for Back / Keyboard / Volume");
        addAppGrid(sysApps);
    }

    private void addSectionHeader(String titleText, String hintText) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(dp(8), dp(2), dp(8), dp(8));

        TextView title = new TextView(this);
        title.setText(titleText);
        title.setTextColor(0xCC9AD8FF);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        row.addView(title);

        TextView hint = new TextView(this);
        hint.setText(hintText);
        hint.setTextColor(0x88D8E8F0);
        hint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        hint.setGravity(Gravity.RIGHT);
        hint.setLayoutParams(new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f));
        row.addView(hint);

        mContentLayout.addView(row);
    }

    private void addAppGrid(List<AppEntry> apps) {
        int count = apps.size();
        for (int i = 0; i < count; i += COLUMNS) {
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setLayoutParams(new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

            for (int col = 0; col < COLUMNS; col++) {
                int idx = i + col;
                LinearLayout.LayoutParams cellLp = new LinearLayout.LayoutParams(
                        0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f);
                cellLp.setMargins(dp(4), dp(4), dp(4), dp(8));

                if (idx < count) {
                    row.addView(buildAppTile(apps.get(idx)), cellLp);
                } else {
                    View empty = new View(this);
                    row.addView(empty, cellLp);
                }
            }
            mContentLayout.addView(row);
        }
    }

    private View buildAppTile(final AppEntry app) {
        LinearLayout tile = new LinearLayout(this);
        tile.setOrientation(LinearLayout.VERTICAL);
        tile.setGravity(Gravity.CENTER_HORIZONTAL);
        tile.setPadding(dp(6), dp(10), dp(6), dp(10));
        tile.setBackgroundDrawable(makeTileBg());
        tile.setClickable(true);
        tile.setLongClickable(true);

        ImageView iv = new ImageView(this);
        iv.setScaleType(ImageView.ScaleType.FIT_CENTER);
        if (app.icon != null) {
            iv.setImageDrawable(app.icon);
        }
        int iconSize = dp(68);
        LinearLayout.LayoutParams ivLp = new LinearLayout.LayoutParams(iconSize, iconSize);
        ivLp.setMargins(0, 0, 0, dp(6));
        tile.addView(iv, ivLp);

        TextView tv = new TextView(this);
        tv.setText(app.label);
        tv.setTextColor(Color.WHITE);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        tv.setGravity(Gravity.CENTER_HORIZONTAL);
        tv.setSingleLine(true);
        tv.setEllipsize(TextUtils.TruncateAt.END);
        tv.setShadowLayer(2.5f, 0f, 1.5f, 0xCC000000);
        tile.addView(tv, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        tile.setOnClickListener(new View.OnClickListener() {
            public void onClick(View v) {
                launchComponent(app.pkg, app.cls);
            }
        });

        tile.setOnLongClickListener(new View.OnLongClickListener() {
            public boolean onLongClick(View v) {
                openAppInfo(app.pkg);
                return true;
            }
        });

        return tile;
    }

    private void launchComponent(String pkg, String cls) {
        try {
            Intent intent = new Intent(Intent.ACTION_MAIN);
            if ("com.local.pblauncher".equals(pkg)) {
                // Launch in-package utilities (e.g. DownloadsActivity) inside this task;
                // FLAG_ACTIVITY_NEW_TASK | RESET_TASK_IF_NEEDED on a singleTask launcher
                // simply refocuses LauncherActivity and silently drops the launch.
                intent.setComponent(new ComponentName(pkg, cls));
            } else {
                intent.addCategory(Intent.CATEGORY_LAUNCHER);
                intent.setComponent(new ComponentName(pkg, cls));
                intent.setFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_RESET_TASK_IF_NEEDED);
                mLastLaunchedPkg = pkg;
            }
            startActivity(intent);
        } catch (Exception e) {
            Toast.makeText(this, "Could not open " + pkg, Toast.LENGTH_SHORT).show();
        }
    }

    private void openAppInfo(String pkg) {
        try {
            Intent intent = new Intent("android.settings.APPLICATION_DETAILS_SETTINGS");
            intent.setData(Uri.parse("package:" + pkg));
            intent.setFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            startActivity(intent);
        } catch (Exception e) {
            Toast.makeText(this, "App info unavailable for " + pkg, Toast.LENGTH_SHORT).show();
        }
    }
}
