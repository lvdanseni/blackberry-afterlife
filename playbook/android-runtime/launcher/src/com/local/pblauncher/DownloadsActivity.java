package com.local.pblauncher;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.StateListDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.text.TextUtils;
import android.util.DisplayMetrics;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.TimeZone;

/**
 * Clean-room Downloads viewer for Android 4.3 on PlayBook.
 *
 * Handles android.intent.action.VIEW_DOWNLOADS (replacing BB10's broken
 * DownloadProviderUi, which fails with ACCESS_ALL_DOWNLOADS signature denial)
 * and lists files in /sdcard/Download (symlinked to PlayBook shared downloads).
 */
public class DownloadsActivity extends Activity {

    private LinearLayout mListLayout;
    private TextView mCountBadge;
    private float mDensity = 1.0f;
    private final Handler mHandler = new Handler();
    private final SimpleDateFormat mDateFmt = new SimpleDateFormat("MMM d, yyyy h:mm a", Locale.US);
    private String mPendingDeletePath = null;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        DisplayMetrics dm = getResources().getDisplayMetrics();
        if (dm != null && dm.density > 0f) mDensity = dm.density;
        setContentView(buildRootView());
    }

    @Override
    protected void onResume() {
        super.onResume();
        mPendingDeletePath = null;
        reloadFiles();
    }

    private int dp(int v) {
        return Math.max(1, Math.round(v * mDensity));
    }

    private View buildRootView() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        GradientDrawable bg = new GradientDrawable(
                GradientDrawable.Orientation.TL_BR,
                new int[] { 0xFF1A1F4A, 0xFF0E2A47, 0xFF0A4958 });
        root.setBackgroundDrawable(bg);

        root.addView(buildTopBar(), new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        ScrollView scroll = new ScrollView(this);
        scroll.setVerticalScrollBarEnabled(false);
        mListLayout = new LinearLayout(this);
        mListLayout.setOrientation(LinearLayout.VERTICAL);
        mListLayout.setPadding(dp(28), dp(16), dp(28), dp(24));
        scroll.addView(mListLayout, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        root.addView(scroll, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1.0f));
        return root;
    }

    private View buildTopBar() {
        LinearLayout wrap = new LinearLayout(this);
        wrap.setOrientation(LinearLayout.VERTICAL);
        wrap.setBackgroundColor(0x55000000);

        LinearLayout bar = new LinearLayout(this);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setPadding(dp(20), dp(10), dp(20), dp(10));

        TextView title = new TextView(this);
        title.setText("Downloads");
        title.setTextColor(Color.WHITE);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 17);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        bar.addView(title);

        mCountBadge = new TextView(this);
        mCountBadge.setTextColor(0xBBE0F2F1);
        mCountBadge.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f);
        blp.setMargins(dp(12), 0, 0, 0);
        bar.addView(mCountBadge, blp);

        bar.addView(buildPill("Refresh", 0x33FFFFFF, 0x664DA3FF, new View.OnClickListener() {
            public void onClick(View v) {
                mPendingDeletePath = null;
                reloadFiles();
            }
        }));

        View sp = new View(this);
        bar.addView(sp, new LinearLayout.LayoutParams(dp(8), dp(1)));

        bar.addView(buildPill("Close", 0x33FFFFFF, 0x664DA3FF, new View.OnClickListener() {
            public void onClick(View v) {
                finish();
            }
        }));

        wrap.addView(bar, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        View line = new View(this);
        line.setBackgroundColor(0x38FFFFFF);
        wrap.addView(line, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(1)));
        return wrap;
    }

    private TextView buildPill(String text, int normalColor, int pressedColor, View.OnClickListener l) {
        TextView btn = new TextView(this);
        btn.setText(text);
        btn.setTextColor(Color.WHITE);
        btn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        btn.setTypeface(Typeface.DEFAULT_BOLD);
        btn.setGravity(Gravity.CENTER);
        btn.setPadding(dp(12), dp(6), dp(12), dp(6));

        GradientDrawable norm = new GradientDrawable();
        norm.setColor(normalColor);
        norm.setCornerRadius(dp(6));
        norm.setStroke(dp(1), 0x44FFFFFF);

        GradientDrawable press = new GradientDrawable();
        press.setColor(pressedColor);
        press.setCornerRadius(dp(6));
        press.setStroke(dp(1), 0xAA88CCFF);

        StateListDrawable sld = new StateListDrawable();
        sld.addState(new int[] { android.R.attr.state_pressed }, press);
        sld.addState(new int[] {}, norm);
        btn.setBackgroundDrawable(sld);
        btn.setClickable(true);
        btn.setOnClickListener(l);
        return btn;
    }

    private File getDownloadsDir() {
        File dir = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS);
        if (dir != null && dir.exists()) return dir;
        return new File("/sdcard/Download");
    }

    private void reloadFiles() {
        if (mListLayout == null) return;
        mListLayout.removeAllViews();
        mDateFmt.setTimeZone(TimeZone.getDefault());

        File dir = getDownloadsDir();
        File[] raw = (dir != null && dir.isDirectory()) ? dir.listFiles() : null;
        List<File> files = new ArrayList<File>();
        if (raw != null) {
            Arrays.sort(raw, new Comparator<File>() {
                public int compare(File a, File b) {
                    long d = b.lastModified() - a.lastModified();
                    if (d != 0) return (d > 0) ? 1 : -1;
                    return a.getName().compareToIgnoreCase(b.getName());
                }
            });
            for (int i = 0; i < raw.length; i++) {
                if (raw[i] != null && raw[i].isFile() && !raw[i].getName().startsWith(".")) {
                    files.add(raw[i]);
                }
            }
        }

        if (mCountBadge != null) {
            String suffix = (files.size() == 1) ? " file" : " files";
            mCountBadge.setText(files.size() + suffix + "  /sdcard/Download");
        }

        if (files.isEmpty()) {
            TextView empty = new TextView(this);
            empty.setText("No downloaded files yet.");
            empty.setTextColor(0xAAB0C4DE);
            empty.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
            empty.setPadding(dp(8), dp(24), dp(8), dp(8));
            mListLayout.addView(empty);
            return;
        }

        for (int i = 0; i < files.size(); i++) {
            mListLayout.addView(buildFileRow(files.get(i)));
        }
    }

    private View buildFileRow(final File f) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(dp(14), dp(12), dp(14), dp(12));

        GradientDrawable norm = new GradientDrawable();
        norm.setColor(0x22FFFFFF);
        norm.setCornerRadius(dp(8));
        norm.setStroke(dp(1), 0x26FFFFFF);

        GradientDrawable press = new GradientDrawable();
        press.setColor(0x444DA3FF);
        press.setCornerRadius(dp(8));
        press.setStroke(dp(1), 0x8888CCFF);

        StateListDrawable bg = new StateListDrawable();
        bg.addState(new int[] { android.R.attr.state_pressed }, press);
        bg.addState(new int[] {}, norm);
        row.setBackgroundDrawable(bg);

        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rlp.setMargins(0, 0, 0, dp(8));
        row.setLayoutParams(rlp);

        // Type badge (blue for apps/docs/files, orange for media)
        String badgeText = badgeFor(f.getName());
        boolean isMedia = "VIDEO".equals(badgeText) || "AUDIO".equals(badgeText) || "IMAGE".equals(badgeText);
        TextView badge = new TextView(this);
        badge.setText(badgeText);
        badge.setTextColor(Color.WHITE);
        badge.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        badge.setTypeface(Typeface.DEFAULT_BOLD);
        badge.setGravity(Gravity.CENTER);
        badge.setPadding(dp(8), dp(6), dp(8), dp(6));
        GradientDrawable badgeBg = new GradientDrawable();
        badgeBg.setColor(isMedia ? 0xFFD97706 : 0xFF1D6FA5);
        badgeBg.setCornerRadius(dp(6));
        badge.setBackgroundDrawable(badgeBg);
        LinearLayout.LayoutParams bLp = new LinearLayout.LayoutParams(dp(64), ViewGroup.LayoutParams.WRAP_CONTENT);
        bLp.setMargins(0, 0, dp(14), 0);
        row.addView(badge, bLp);

        // Name + metadata column
        LinearLayout info = new LinearLayout(this);
        info.setOrientation(LinearLayout.VERTICAL);
        info.setLayoutParams(new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f));

        TextView name = new TextView(this);
        name.setText(f.getName());
        name.setTextColor(Color.WHITE);
        name.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        name.setTypeface(Typeface.DEFAULT_BOLD);
        name.setSingleLine(true);
        name.setEllipsize(TextUtils.TruncateAt.END);
        info.addView(name);

        TextView meta = new TextView(this);
        meta.setText(formatSize(f.length()) + "   " + mDateFmt.format(new Date(f.lastModified())));
        meta.setTextColor(0xBBCFD8DC);
        meta.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        meta.setSingleLine(true);
        info.addView(meta);
        row.addView(info);

        // Delete button (two-tap confirm: Delete -> Confirm)
        final String path = f.getAbsolutePath();
        final boolean confirming = path.equals(mPendingDeletePath);
        TextView delBtn = buildPill(
                confirming ? "Confirm" : "Delete",
                confirming ? 0xFFD97706 : 0x26FFFFFF,
                0xFFEA580C,
                new View.OnClickListener() {
                    public void onClick(View v) {
                        if (path.equals(mPendingDeletePath)) {
                            mPendingDeletePath = null;
                            if (f.delete()) {
                                Toast.makeText(DownloadsActivity.this, "Deleted " + f.getName(), Toast.LENGTH_SHORT).show();
                            } else {
                                Toast.makeText(DownloadsActivity.this, "Could not delete " + f.getName(), Toast.LENGTH_SHORT).show();
                            }
                            reloadFiles();
                        } else {
                            mPendingDeletePath = path;
                            reloadFiles();
                            mHandler.postDelayed(new Runnable() {
                                public void run() {
                                    if (path.equals(mPendingDeletePath)) {
                                        mPendingDeletePath = null;
                                        reloadFiles();
                                    }
                                }
                            }, 3500);
                        }
                    }
                });
        LinearLayout.LayoutParams dLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        dLp.setMargins(dp(10), 0, 0, 0);
        row.addView(delBtn, dLp);

        row.setClickable(true);
        row.setOnClickListener(new View.OnClickListener() {
            public void onClick(View v) {
                openFile(f);
            }
        });
        return row;
    }

    private void openFile(File f) {
        try {
            Intent intent = new Intent(Intent.ACTION_VIEW);
            intent.setDataAndType(Uri.fromFile(f), mimeFor(f.getName()));
            intent.setFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            startActivity(intent);
        } catch (Throwable t) {
            Toast.makeText(this, "No app available to open " + f.getName(), Toast.LENGTH_SHORT).show();
        }
    }

    private static String extOf(String name) {
        int dot = name.lastIndexOf('.');
        if (dot < 0 || dot + 1 >= name.length()) return "";
        return name.substring(dot + 1).toLowerCase(Locale.US);
    }

    private static String badgeFor(String name) {
        String ext = extOf(name);
        if ("apk".equals(ext)) return "APK";
        if ("mp4".equals(ext) || "mkv".equals(ext) || "webm".equals(ext) || "avi".equals(ext) || "m3u".equals(ext)) return "VIDEO";
        if ("mp3".equals(ext) || "ogg".equals(ext) || "wav".equals(ext) || "m4a".equals(ext) || "3gpp".equals(ext) || "amr".equals(ext)) return "AUDIO";
        if ("jpg".equals(ext) || "jpeg".equals(ext) || "png".equals(ext) || "gif".equals(ext) || "webp".equals(ext)) return "IMAGE";
        if ("pdf".equals(ext) || "txt".equals(ext) || "html".equals(ext) || "htm".equals(ext) || "md".equals(ext)) return "DOC";
        return "FILE";
    }

    private static String mimeFor(String name) {
        String ext = extOf(name);
        if ("apk".equals(ext)) return "application/vnd.android.package-archive";
        if ("mp4".equals(ext)) return "video/mp4";
        if ("mkv".equals(ext)) return "video/x-matroska";
        if ("webm".equals(ext)) return "video/webm";
        if ("avi".equals(ext)) return "video/x-msvideo";
        if ("m3u".equals(ext)) return "audio/x-mpegurl";
        if ("mp3".equals(ext)) return "audio/mpeg";
        if ("ogg".equals(ext)) return "audio/ogg";
        if ("wav".equals(ext)) return "audio/wav";
        if ("m4a".equals(ext)) return "audio/mp4";
        if ("3gpp".equals(ext) || "amr".equals(ext)) return "audio/3gpp";
        if ("jpg".equals(ext) || "jpeg".equals(ext)) return "image/jpeg";
        if ("png".equals(ext)) return "image/png";
        if ("gif".equals(ext)) return "image/gif";
        if ("webp".equals(ext)) return "image/webp";
        if ("pdf".equals(ext)) return "application/pdf";
        if ("html".equals(ext) || "htm".equals(ext)) return "text/html";
        if ("txt".equals(ext) || "md".equals(ext) || "log".equals(ext)) return "text/plain";
        return "*/*";
    }

    private static String formatSize(long bytes) {
        if (bytes < 1024) return bytes + " B";
        if (bytes < 1024L * 1024L) return String.format(Locale.US, "%.1f KB", bytes / 1024.0);
        return String.format(Locale.US, "%.1f MB", bytes / (1024.0 * 1024.0));
    }
}
