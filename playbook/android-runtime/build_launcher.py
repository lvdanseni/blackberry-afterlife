#!/usr/bin/env python3
"""Build clean-room PlayBook-styled dynamic Android 4.3 Launcher APK (PBLauncher.apk).

Compiles launcher/src/com/local/pblauncher/LauncherActivity.java against minimal
clean-room Android API 18 compile-time stubs (zero external Android SDK platform
jar download needed), converts bytecode to classes.dex with dx, packages with
aapt against BB10's framework-res.apk, signs with a local debug keystore (v1
SHA1withRSA for Android 4.3), and zipaligns into out/PBLauncher.apk.
"""
import base64
import hashlib
import os
import shutil
import subprocess
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
PLAYBOOK_DIR = os.path.abspath(os.path.join(HERE, ".."))
LAUNCHER_DIR = os.path.join(HERE, "launcher")
BUILD_TOOLS = os.path.join(PLAYBOOK_DIR, "sdk/android-sdk/build-tools/23.0.3")
AAPT = os.path.join(BUILD_TOOLS, "aapt")
DX = os.path.join(BUILD_TOOLS, "dx")
ZIPALIGN = os.path.join(BUILD_TOOLS, "zipalign")

DEFAULT_FRAMEWORK_RES = os.path.join(
    PLAYBOOK_DIR,
    "analysis/bb10rt/bb10-apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/framework/framework-res.apk",
)
FRAMEWORK_RES = os.environ.get("BB10_FRAMEWORK_RES", DEFAULT_FRAMEWORK_RES)

OUT_DIR = os.path.join(HERE, "out")
WORK_DIR = os.path.join(OUT_DIR, "launcher")
STUB_SRC = os.path.join(WORK_DIR, "stubs-src")
STUB_CLS = os.path.join(WORK_DIR, "stubs-cls")
APP_CLS = os.path.join(WORK_DIR, "app-cls")
RES_DIR = os.path.join(WORK_DIR, "res")
CERT_PEM = os.path.join(WORK_DIR, "debug.crt")
KEY_PEM = os.path.join(WORK_DIR, "debug.key")
OUT_APK = os.path.join(OUT_DIR, "PBLauncher.apk")

# Minimal compile-time signatures for standard public Android API 18 classes
# referenced by LauncherActivity.java (stripped from the APK; Android provides
# the real runtime classes in framework.jar).
ANDROID_STUBS = {
    "android/R.java": """
package android;
public final class R {
    public static final class attr {
        public static final int state_pressed = 0x010100a7;
    }
}
""",
    "android/os/Bundle.java": """
package android.os;
public class Bundle {}
""",
    "android/os/Environment.java": """
package android.os;
import java.io.File;
public class Environment {
    public static String DIRECTORY_DOWNLOADS = "Download";
    public static File getExternalStoragePublicDirectory(String type) { return null; }
}
""",
    "android/os/Handler.java": """
package android.os;
public class Handler {
    public Handler() {}
    public boolean postDelayed(Runnable r, long delayMillis) { return false; }
    public void removeCallbacks(Runnable r) {}
}
""",
    "android/net/Uri.java": """
package android.net;
import java.io.File;
public abstract class Uri {
    public static Uri parse(String uriString) { return null; }
    public static Uri fromFile(File file) { return null; }
    public String getPath() { return null; }
    public String getSchemeSpecificPart() { return null; }
}
""",
    "android/util/DisplayMetrics.java": """
package android.util;
public class DisplayMetrics {
    public float density;
    public int widthPixels;
    public int heightPixels;
}
""",
    "android/util/TypedValue.java": """
package android.util;
public class TypedValue {
    public static final int COMPLEX_UNIT_SP = 2;
}
""",
    "android/content/res/Resources.java": """
package android.content.res;
import android.util.DisplayMetrics;
public class Resources {
    public DisplayMetrics getDisplayMetrics() { return null; }
}
""",
    "android/content/ComponentName.java": """
package android.content;
public final class ComponentName {
    public ComponentName(String pkg, String cls) {}
}
""",
    "android/content/Intent.java": """
package android.content;
import android.net.Uri;
public class Intent {
    public static final String ACTION_MAIN = "android.intent.action.MAIN";
    public static final String ACTION_VIEW = "android.intent.action.VIEW";
    public static final String ACTION_PACKAGE_ADDED = "android.intent.action.PACKAGE_ADDED";
    public static final String ACTION_PACKAGE_REMOVED = "android.intent.action.PACKAGE_REMOVED";
    public static final String ACTION_PACKAGE_REPLACED = "android.intent.action.PACKAGE_REPLACED";
    public static final String ACTION_PACKAGE_CHANGED = "android.intent.action.PACKAGE_CHANGED";
    public static final String CATEGORY_LAUNCHER = "android.intent.category.LAUNCHER";
    public static final int FLAG_ACTIVITY_NEW_TASK = 0x10000000;
    public static final int FLAG_ACTIVITY_RESET_TASK_IF_NEEDED = 0x00200000;
    public Intent(String action) {}
    public Intent(String action, Uri uri) {}
    public Intent addCategory(String category) { return this; }
    public Intent setComponent(ComponentName component) { return this; }
    public Intent setData(Uri data) { return this; }
    public Intent setDataAndType(Uri data, String type) { return this; }
    public Intent setFlags(int flags) { return this; }
    public String getAction() { return null; }
    public Uri getData() { return null; }
}
""",
    "android/content/IntentFilter.java": """
package android.content;
public class IntentFilter {
    public IntentFilter() {}
    public void addAction(String action) {}
    public void addDataScheme(String scheme) {}
}
""",
    "android/content/BroadcastReceiver.java": """
package android.content;
public abstract class BroadcastReceiver {
    public abstract void onReceive(Context context, Intent intent);
}
""",
    "android/content/Context.java": """
package android.content;
import android.content.pm.PackageManager;
import android.content.res.Resources;
public abstract class Context {
    public Resources getResources() { return null; }
    public PackageManager getPackageManager() { return null; }
    public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter) { return null; }
    public void unregisterReceiver(BroadcastReceiver receiver) {}
    public void startActivity(Intent intent) {}
}
""",
    "android/content/pm/ApplicationInfo.java": """
package android.content.pm;
public class ApplicationInfo {
    public static final int FLAG_SYSTEM = 1;
    public int flags;
}
""",
    "android/content/pm/ActivityInfo.java": """
package android.content.pm;
public class ActivityInfo {
    public String packageName;
    public String name;
    public ApplicationInfo applicationInfo;
}
""",
    "android/content/pm/ResolveInfo.java": """
package android.content.pm;
import android.graphics.drawable.Drawable;
public class ResolveInfo {
    public ActivityInfo activityInfo;
    public CharSequence loadLabel(PackageManager pm) { return null; }
    public Drawable loadIcon(PackageManager pm) { return null; }
}
""",
    "android/content/pm/PackageManager.java": """
package android.content.pm;
import android.content.Intent;
import java.util.List;
public abstract class PackageManager {
    public abstract List<ResolveInfo> queryIntentActivities(Intent intent, int flags);
}
""",
    "android/graphics/Color.java": """
package android.graphics;
public class Color {
    public static final int WHITE = 0xFFFFFFFF;
}
""",
    "android/graphics/Typeface.java": """
package android.graphics;
public class Typeface {
    public static final Typeface DEFAULT_BOLD = null;
}
""",
    "android/graphics/drawable/Drawable.java": """
package android.graphics.drawable;
public abstract class Drawable {}
""",
    "android/graphics/drawable/GradientDrawable.java": """
package android.graphics.drawable;
public class GradientDrawable extends Drawable {
    public static final int OVAL = 1;
    public enum Orientation { TL_BR }
    public GradientDrawable() {}
    public GradientDrawable(Orientation orientation, int[] colors) {}
    public void setShape(int shape) {}
    public void setColor(int argb) {}
    public void setCornerRadius(float radius) {}
    public void setStroke(int width, int color) {}
}
""",
    "android/graphics/drawable/StateListDrawable.java": """
package android.graphics.drawable;
public class StateListDrawable extends Drawable {
    public StateListDrawable() {}
    public void addState(int[] stateSet, Drawable drawable) {}
}
""",
    "android/text/TextUtils.java": """
package android.text;
public class TextUtils {
    public enum TruncateAt { END }
}
""",
    "android/view/Gravity.java": """
package android.view;
public class Gravity {
    public static final int CENTER = 0x11;
    public static final int CENTER_VERTICAL = 0x10;
    public static final int CENTER_HORIZONTAL = 0x01;
    public static final int RIGHT = 0x05;
}
""",
    "android/view/View.java": """
package android.view;
import android.content.Context;
import android.graphics.drawable.Drawable;
public class View {
    public static final int VISIBLE = 0;
    public static final int GONE = 8;
    public interface OnClickListener {
        void onClick(View v);
    }
    public interface OnLongClickListener {
        boolean onLongClick(View v);
    }
    public View(Context context) {}
    public void setLayoutParams(ViewGroup.LayoutParams params) {}
    public void setPadding(int left, int top, int right, int bottom) {}
    public void setBackgroundColor(int color) {}
    public void setBackgroundDrawable(Drawable d) {}
    public void setClickable(boolean clickable) {}
    public void setLongClickable(boolean longClickable) {}
    public void setOnClickListener(OnClickListener l) {}
    public void setOnLongClickListener(OnLongClickListener l) {}
    public void setVerticalScrollBarEnabled(boolean enabled) {}
    public void setVisibility(int visibility) {}
}
""",
    "android/view/ViewGroup.java": """
package android.view;
import android.content.Context;
public abstract class ViewGroup extends View {
    public static class LayoutParams {
        public static final int MATCH_PARENT = -1;
        public static final int WRAP_CONTENT = -2;
        public LayoutParams(int width, int height) {}
    }
    public static class MarginLayoutParams extends LayoutParams {
        public MarginLayoutParams(int width, int height) { super(width, height); }
        public void setMargins(int left, int top, int right, int bottom) {}
    }
    public ViewGroup(Context context) { super(context); }
    public void addView(View child) {}
    public void addView(View child, LayoutParams params) {}
    public void removeAllViews() {}
}
""",
    "android/widget/LinearLayout.java": """
package android.widget;
import android.content.Context;
import android.view.ViewGroup;
public class LinearLayout extends ViewGroup {
    public static final int HORIZONTAL = 0;
    public static final int VERTICAL = 1;
    public static class LayoutParams extends ViewGroup.MarginLayoutParams {
        public LayoutParams(int width, int height) { super(width, height); }
        public LayoutParams(int width, int height, float weight) { super(width, height); }
    }
    public LinearLayout(Context context) { super(context); }
    public void setOrientation(int orientation) {}
    public void setGravity(int gravity) {}
}
""",
    "android/widget/FrameLayout.java": """
package android.widget;
import android.content.Context;
import android.view.ViewGroup;
public class FrameLayout extends ViewGroup {
    public FrameLayout(Context context) { super(context); }
}
""",
    "android/widget/ScrollView.java": """
package android.widget;
import android.content.Context;
public class ScrollView extends FrameLayout {
    public ScrollView(Context context) { super(context); }
}
""",
    "android/widget/ImageView.java": """
package android.widget;
import android.content.Context;
import android.graphics.drawable.Drawable;
import android.view.View;
public class ImageView extends View {
    public enum ScaleType { FIT_CENTER }
    public ImageView(Context context) { super(context); }
    public void setScaleType(ScaleType scaleType) {}
    public void setImageDrawable(Drawable drawable) {}
}
""",
    "android/widget/TextView.java": """
package android.widget;
import android.content.Context;
import android.graphics.Typeface;
import android.text.TextUtils;
import android.view.View;
public class TextView extends View {
    public TextView(Context context) { super(context); }
    public void setText(CharSequence text) {}
    public void setTextColor(int color) {}
    public void setTextSize(int unit, float size) {}
    public void setTypeface(Typeface tf) {}
    public void setGravity(int gravity) {}
    public void setSingleLine(boolean singleLine) {}
    public void setEllipsize(TextUtils.TruncateAt where) {}
    public void setShadowLayer(float radius, float dx, float dy, int color) {}
}
""",
    "android/widget/Toast.java": """
package android.widget;
import android.content.Context;
public class Toast {
    public static final int LENGTH_SHORT = 0;
    public static Toast makeText(Context context, CharSequence text, int duration) { return null; }
    public void show() {}
}
""",
    "android/app/Activity.java": """
package android.app;
import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import android.view.View;
public class Activity extends Context {
    public static final int RESULT_CANCELED = 0;
    public static final int RESULT_OK = -1;
    protected void onCreate(Bundle savedInstanceState) {}
    protected void onResume() {}
    protected void onPause() {}
    protected void onDestroy() {}
    public void onBackPressed() {}
    public Intent getIntent() { return null; }
    public void setResult(int resultCode) {}
    public void setContentView(View view) {}
    public void finish() {}
}
""",
}


def find_java_prefix():
    """Return command prefix to run JDK tools (direct or via mise)."""
    try:
        r = subprocess.run(["javac", "-version"], capture_output=True, text=True)
        if r.returncode == 0:
            return []
    except FileNotFoundError:
        pass
    if shutil.which("mise"):
        return ["mise", "x", "java@temurin-21.0.13+9.0.LTS", "--"]
    raise RuntimeError("No working javac found on PATH or via mise")


def run(cmd):
    print("+", " ".join(cmd), flush=True)
    subprocess.run(cmd, check=True)


def downgrade_classfile_to_java7(class_dir):
    """Downgrade Java 8 classfile major version (52) to Java 7 (51) for dx 1.11."""
    for root, _, files in os.walk(class_dir):
        for fn in files:
            if not fn.endswith(".class"):
                continue
            p = os.path.join(root, fn)
            b = bytearray(open(p, "rb").read())
            if len(b) > 8 and b[6] == 0 and b[7] == 52:
                b[7] = 51
                open(p, "wb").write(b)


def sign_apk_v1_android43(unsigned_apk, signed_apk, cert_pem, key_pem):
    """Sign APK with classic Android JAR v1 PKCS#7 (no signedAttrs, rsaEncryption OID).

    JDK 17+ jarsigner adds id-aa-CMSAlgorithmProtection signedAttrs and uses the
    sha1WithRSAEncryption OID in SignerInfo.digestEncryptionAlgorithm, which
    Android 4.3's Apache Harmony JarUtils.verifySignature() rejects. OpenSSL
    `smime -sign -noattr -md sha1 -outform DER -binary` emits the exact classic
    PKCS#7 format expected by Android 4.3.
    """
    if not (os.path.exists(cert_pem) and os.path.exists(key_pem)):
        run([
            "openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
            "-sha1", "-days", "10000",
            "-subj", "/CN=PBLauncher/O=Local/C=US",
            "-keyout", key_pem, "-out", cert_pem,
        ])

    manifest_lines = ["Manifest-Version: 1.0", "Created-By: PBLauncher"]
    sf_entries = []

    with zipfile.ZipFile(unsigned_apk, "r") as zin:
        items = [(info, zin.read(info.filename)) for info in zin.infolist()
                 if not info.filename.startswith("META-INF/")]

    for info, data in items:
        b64 = base64.b64encode(hashlib.sha1(data).digest()).decode("ascii")
        entry = f"Name: {info.filename}\r\nSHA1-Digest: {b64}\r\n\r\n"
        manifest_lines.append("")
        manifest_lines.append(f"Name: {info.filename}")
        manifest_lines.append(f"SHA1-Digest: {b64}")
        sf_b64 = base64.b64encode(hashlib.sha1(entry.encode("utf-8")).digest()).decode("ascii")
        sf_entries.append(f"Name: {info.filename}\r\nSHA1-Digest: {sf_b64}\r\n")

    manifest_bytes = ("\r\n".join(manifest_lines) + "\r\n\r\n").encode("utf-8")
    manifest_sha1 = base64.b64encode(hashlib.sha1(manifest_bytes).digest()).decode("ascii")
    sf_bytes = (
        f"Signature-Version: 1.0\r\n"
        f"Created-By: PBLauncher\r\n"
        f"SHA1-Digest-Manifest: {manifest_sha1}\r\n\r\n"
        + "\r\n".join(sf_entries)
        + "\r\n"
    ).encode("utf-8")

    sf_tmp = os.path.join(WORK_DIR, "CERT.SF")
    rsa_tmp = os.path.join(WORK_DIR, "CERT.RSA")
    with open(sf_tmp, "wb") as f:
        f.write(sf_bytes)
    run([
        "openssl", "smime", "-sign", "-binary", "-noattr",
        "-md", "sha1", "-outform", "DER",
        "-signer", cert_pem, "-inkey", key_pem,
        "-in", sf_tmp, "-out", rsa_tmp,
    ])
    with open(rsa_tmp, "rb") as f:
        rsa_bytes = f.read()

    with zipfile.ZipFile(signed_apk, "w", compression=zipfile.ZIP_DEFLATED) as zout:
        for info, data in items:
            zout.writestr(info, data)
        zout.writestr("META-INF/MANIFEST.MF", manifest_bytes)
        zout.writestr("META-INF/CERT.SF", sf_bytes)
        zout.writestr("META-INF/CERT.RSA", rsa_bytes)


def make_downloads_icon_png():
    """Generate a clean-room 86x86 blue rounded-tile Downloads icon PNG."""
    import struct
    import zlib
    w = h = 86
    r = 16
    rows = []
    for y in range(h):
        row = bytearray([0])
        for x in range(w):
            # Rounded square mask
            dx = 0
            dy = 0
            if x < r:
                dx = r - x
            elif x >= w - r:
                dx = x - (w - 1 - r)
            if y < r:
                dy = r - y
            elif y >= h - r:
                dy = y - (h - 1 - r)
            if dx * dx + dy * dy > r * r:
                row.extend((0, 0, 0, 0))
                continue
            # Smooth vertical blue/teal gradient matching PBLauncher
            t = y / (h - 1.0)
            cr = int(28 + (14 - 28) * t)
            cg = int(130 + (82 - 130) * t)
            cb = int(206 + (148 - 206) * t)
            # Subtle top border highlight
            if y == 1 or (y < 3 and x > r and x < w - r):
                cr = min(255, cr + 40)
                cg = min(255, cg + 40)
                cb = min(255, cb + 40)
            # White downward arrow shaft + triangle + tray bar
            in_shaft = (36 <= x <= 49) and (18 <= y <= 46)
            in_head = (42 <= y <= 60) and (abs(x - 42.5) <= (60 - y) * 1.15)
            in_tray = ((22 <= x <= 63) and (64 <= y <= 70)) or (
                (22 <= x <= 28 or 57 <= x <= 63) and (56 <= y <= 70)
            )
            if in_shaft or in_head or in_tray:
                row.extend((255, 255, 255, 255))
            else:
                row.extend((cr, cg, cb, 255))
        rows.append(bytes(row))

    def chunk(tag, data):
        return (
            struct.pack(">I", len(data))
            + tag
            + data
            + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
        )

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    raw = zlib.compress(b"".join(rows), 9)
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", raw)
        + chunk(b"IEND", b"")
    )


def main():
    if not os.path.exists(FRAMEWORK_RES):
        sys.exit(f"Missing framework-res.apk at {FRAMEWORK_RES} (set BB10_FRAMEWORK_RES)")

    java_prefix = find_java_prefix()

    for d in (STUB_SRC, STUB_CLS, APP_CLS, os.path.join(RES_DIR, "drawable-mdpi")):
        if os.path.exists(d):
            shutil.rmtree(d)
        os.makedirs(d, exist_ok=True)

    # 1. Write & compile minimal Android API 18 stubs
    stub_files = []
    for rel, code in ANDROID_STUBS.items():
        p = os.path.join(STUB_SRC, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write(code.lstrip("\n"))
        stub_files.append(p)

    run(java_prefix + ["javac", "--release", "8", "-Xlint:-options", "-d", STUB_CLS] + stub_files)

    # 2. Compile LauncherActivity.java, DownloadsActivity.java, and InstallActivity.java against stubs
    app_javas = [
        os.path.join(LAUNCHER_DIR, "src/com/local/pblauncher/LauncherActivity.java"),
        os.path.join(LAUNCHER_DIR, "src/com/local/pblauncher/DownloadsActivity.java"),
        os.path.join(LAUNCHER_DIR, "src/com/local/pblauncher/InstallActivity.java"),
    ]
    run(java_prefix + [
        "javac", "--release", "8", "-Xlint:-options",
        "-cp", STUB_CLS, "-d", APP_CLS, *app_javas,
    ])
    downgrade_classfile_to_java7(APP_CLS)

    # 3. Dex compiled app classes
    dex_path = os.path.join(WORK_DIR, "classes.dex")
    run(java_prefix + [DX, "--dex", f"--output={dex_path}", APP_CLS])

    # 4. Generate clean-room launcher & Downloads icons
    sys.path.insert(0, HERE)
    import package_bar
    icon_path = os.path.join(RES_DIR, "drawable-mdpi/ic_launcher.png")
    with open(icon_path, "wb") as f:
        f.write(package_bar.make_icon_png())

    dl_icon_path = os.path.join(RES_DIR, "drawable-mdpi/ic_downloads.png")
    with open(dl_icon_path, "wb") as f:
        f.write(make_downloads_icon_png())

    # 5. Package manifest + resources via aapt
    unsigned_apk = os.path.join(WORK_DIR, "PBLauncher.unsigned.apk")
    manifest = os.path.join(LAUNCHER_DIR, "AndroidManifest.xml")
    run([
        AAPT, "package", "-f",
        "-M", manifest,
        "-S", RES_DIR,
        "-I", FRAMEWORK_RES,
        "-F", unsigned_apk,
    ])

    # Add classes.dex to APK zip
    with zipfile.ZipFile(unsigned_apk, "a", compression=zipfile.ZIP_DEFLATED) as zf:
        zf.write(dex_path, "classes.dex")

    # 6. V1-sign APK with Android 4.3-compatible PKCS#7 (no signedAttrs)
    signed_apk = os.path.join(WORK_DIR, "PBLauncher.signed.apk")
    sign_apk_v1_android43(unsigned_apk, signed_apk, CERT_PEM, KEY_PEM)

    # 7. Zipalign final APK
    run([ZIPALIGN, "-f", "4", signed_apk, OUT_APK])
    print(f"\nBuilt {OUT_APK} ({os.path.getsize(OUT_APK)} bytes)")


if __name__ == "__main__":
    main()
