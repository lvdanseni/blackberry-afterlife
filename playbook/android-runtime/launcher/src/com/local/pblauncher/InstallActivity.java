package com.local.pblauncher;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.FileReader;

/**
 * Clean-room APK Installer & Uninstaller for PlayBook Android 4.3.
 *
 * Replaces BB10's com.android.packageinstaller (which delegates to BB10's
 * missing native sys.apkinstaller invoke service and fails on PlayBook).
 * Dispatches sanitized install/uninstall requests to android43_ctl via
 * /tmp/android43_install_req and polls /tmp/android43_install_res.
 */
public class InstallActivity extends Activity {
    private static final String REQ_FILE = "/tmp/android43_install_req";
    private static final String RES_FILE = "/tmp/android43_install_res";
    private static final int POLL_MS = 250;
    private static final int MAX_POLLS = 240; // 60 seconds

    private final Handler handler = new Handler();
    private TextView titleView;
    private TextView statusView;
    private TextView closeBtn;
    private boolean isUninstall = false;
    private String displayName = "";
    private int polls = 0;
    private boolean finished = false;

    private final Runnable pollTask = new Runnable() {
        public void run() {
            if (finished) return;
            File res = new File(RES_FILE);
            if (res.exists() && res.length() > 0) {
                String line = readFirstLine(res);
                if (line.length() > 0) {
                    try { res.delete(); } catch (Throwable ignored) {}
                    if ("OK".equals(line)) {
                        finished = true;
                        String msg = isUninstall ? ("Uninstalled " + displayName) : ("Installed " + displayName);
                        Toast.makeText(InstallActivity.this, msg, Toast.LENGTH_SHORT).show();
                        setResult(RESULT_OK);
                        finish();
                        return;
                    } else {
                        showFailure(line);
                        return;
                    }
                }
            }
            polls++;
            if (polls >= MAX_POLLS) {
                showFailure("Timed out waiting for installer service");
                return;
            }
            int dots = (polls % 3) + 1;
            String suffix = dots == 1 ? "." : (dots == 2 ? ".." : "...");
            statusView.setText((isUninstall ? "Uninstalling" : "Installing") + suffix);
            handler.postDelayed(this, POLL_MS);
        }
    };

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(0xEE0B1218);

        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setGravity(Gravity.CENTER_HORIZONTAL);
        card.setPadding(dp(28), dp(24), dp(28), dp(24));
        GradientDrawable cardBg = new GradientDrawable();
        cardBg.setColor(0xFF16222E);
        cardBg.setCornerRadius(dp(12));
        cardBg.setStroke(dp(1), 0xFF2B4257);
        card.setBackgroundDrawable(cardBg);

        titleView = new TextView(this);
        titleView.setTextColor(Color.WHITE);
        titleView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
        titleView.setTypeface(Typeface.DEFAULT_BOLD);
        titleView.setGravity(Gravity.CENTER);
        card.addView(titleView);

        statusView = new TextView(this);
        statusView.setTextColor(0xFF7EC8FF);
        statusView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        statusView.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        slp.setMargins(0, dp(12), 0, dp(16));
        card.addView(statusView, slp);

        closeBtn = new TextView(this);
        closeBtn.setText("Close");
        closeBtn.setTextColor(Color.WHITE);
        closeBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        closeBtn.setTypeface(Typeface.DEFAULT_BOLD);
        closeBtn.setGravity(Gravity.CENTER);
        closeBtn.setPadding(dp(28), dp(10), dp(28), dp(10));
        GradientDrawable btnBg = new GradientDrawable();
        btnBg.setColor(0xFFD97706);
        btnBg.setCornerRadius(dp(8));
        closeBtn.setBackgroundDrawable(btnBg);
        closeBtn.setClickable(true);
        closeBtn.setVisibility(View.GONE);
        closeBtn.setOnClickListener(new View.OnClickListener() {
            public void onClick(View v) {
                setResult(RESULT_CANCELED);
                finish();
            }
        });
        card.addView(closeBtn);

        FrameLayout.LayoutParams clp = new FrameLayout.LayoutParams(
                dp(460), ViewGroup.LayoutParams.WRAP_CONTENT);
        // Center card inside FrameLayout via wrapper LinearLayout
        LinearLayout center = new LinearLayout(this);
        center.setOrientation(LinearLayout.VERTICAL);
        center.setGravity(Gravity.CENTER);
        center.addView(card, new LinearLayout.LayoutParams(dp(460), ViewGroup.LayoutParams.WRAP_CONTENT));
        root.addView(center, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        setContentView(root);

        startRequest();
    }

    private void startRequest() {
        Intent intent = getIntent();
        String action = intent != null ? intent.getAction() : null;
        Uri data = intent != null ? intent.getData() : null;
        if (data == null) {
            showFailure("No package or APK specified");
            return;
        }

        String reqLine;
        if ("android.intent.action.UNINSTALL_PACKAGE".equals(action)
                || "android.intent.action.DELETE".equals(action)) {
            isUninstall = true;
            String pkg = data.getSchemeSpecificPart();
            if (pkg == null || pkg.length() < 3) {
                showFailure("Invalid package name");
                return;
            }
            displayName = pkg;
            titleView.setText("Uninstalling " + displayName);
            statusView.setText("Uninstalling...");
            reqLine = "uninstall " + pkg + "\n";
        } else {
            isUninstall = false;
            String path = data.getPath();
            if (path == null || path.length() < 5) {
                showFailure("Invalid APK file path");
                return;
            }
            File f = new File(path);
            displayName = f.getName();
            if (displayName.endsWith(".apk")) {
                displayName = displayName.substring(0, displayName.length() - 4);
            }
            titleView.setText("Installing " + displayName);
            statusView.setText("Installing...");
            reqLine = "install " + path + "\n";
        }

        try {
            File oldRes = new File(RES_FILE);
            if (oldRes.exists()) oldRes.delete();
            FileOutputStream fos = new FileOutputStream(REQ_FILE);
            fos.write(reqLine.getBytes("UTF-8"));
            fos.close();
        } catch (Throwable t) {
            showFailure("Failed to contact installer service: " + t.getMessage());
            return;
        }

        handler.postDelayed(pollTask, POLL_MS);
    }

    private void showFailure(String msg) {
        finished = true;
        statusView.setTextColor(0xFFFFB067);
        statusView.setText(msg);
        closeBtn.setVisibility(View.VISIBLE);
    }

    private static String readFirstLine(File f) {
        BufferedReader br = null;
        try {
            br = new BufferedReader(new FileReader(f));
            String s = br.readLine();
            return s != null ? s.trim() : "";
        } catch (Throwable ignored) {
            return "";
        } finally {
            if (br != null) {
                try { br.close(); } catch (Throwable ignored) {}
            }
        }
    }

    @Override
    protected void onDestroy() {
        finished = true;
        handler.removeCallbacks(pollTask);
        super.onDestroy();
    }
}
