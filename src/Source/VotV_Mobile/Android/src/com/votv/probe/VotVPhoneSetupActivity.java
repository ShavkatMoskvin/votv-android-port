package com.votv.probe;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ClipData;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.StatFs;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.text.InputType;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

import com.epicgames.ue4.GameActivity;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

public class VotVPhoneSetupActivity extends Activity {
    private static final int REQ_PICK_FILES = 9101;
    private static final int REQ_PICK_FOLDER = 9102;
    private static final String DEFAULT_RELEASE_URL =
        "https://github.com/ShavkatMoskvin/votv-android-port/releases/download/v0.1.0-beta/";
    private static final String ITCH_URL = "https://mrdrnose.itch.io/votv";
    private static final String TELEGRAM_URL = "https://t.me/votv_android_ru";
    private static final String BOOSTY_URL = "https://boosty.to/votv_android_port_ru";
    private static final String KOFI_URL = "https://ko-fi.com/votvandroidru";
    private static final String BASE_PAK = "VotV-WindowsNoEditor.pak";

    private static final class PakSpec {
        final String name;
        final long minBytes;
        final String sha256;
        final boolean isBase;

        PakSpec(String name, long minBytes, String sha256, boolean isBase) {
            this.name = name;
            this.minBytes = minBytes;
            this.sha256 = sha256;
            this.isBase = isBase;
        }
    }

    private static final PakSpec[] REQUIRED_PAKS = new PakSpec[] {
        new PakSpec(BASE_PAK, 100L * 1024L * 1024L, null, true),
        new PakSpec("VotV-RenderStart_SM5_7_P.pak", 500L * 1024L * 1024L, "e8c9f1baa10f1707eda5da0102764543d6e67ddf74ecb19c886e369afd30da2b", false),
        new PakSpec("VotV-RenderStart_SM5_8_P.pak", 10L * 1024L * 1024L, "33c6d0aeb131144ee41790a6fc4cf2ac885bdc1e8416d33b8222cda59ceeb482", false),
        new PakSpec("VotV-AndroidProbe_P.pak", 10L * 1024L * 1024L, "c047f82af11cfd7a431ad16841b9845d4fa46cd71e2464588524ff3a6b8757c5", false),
        new PakSpec("VotV-RussianFull_99_P.pak", 100L * 1024L, "cfc45658b1b917cfecf01291d1a0d02d30c10157dbb664bcfc4c350d0e8fdedd", false),
        new PakSpec("VotV-Fix_10_P.pak", 10L * 1024L, "cd17929f7ef42fd5d6d1dc7e280e3f4def665f391dedd30ad575b02c69e9a0da", false),
        new PakSpec("VotV-Fix_11_P.pak", 10L * 1024L, "649a2839147ffc50316b98af943cffa0ad35899bb45b9aef55b5463c9dacf169", false),
        new PakSpec("VotV-Fix_12_P.pak", 10L * 1024L, "a1caf7656d2641cc42e2ea2647ccdaf60b688ec5e07ca8ebe217ac5a2e96c7be", false),
        new PakSpec("VotV-ScriptCPU_1_P.pak", 1024L, "ee37e9f5df240e0beafa754af25a7c0dc1be1ec0e2c896e42f641855f0a96de7", false)
    };

    private static final Map<String, PakSpec> PAK_BY_LOWER = new HashMap<String, PakSpec>();
    static {
        for (PakSpec spec : REQUIRED_PAKS) {
            PAK_BY_LOWER.put(spec.name.toLowerCase(Locale.US), spec);
        }
    }

    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private volatile boolean workerBusy = false;
    private volatile boolean cancelRequested = false;
    private boolean ruMode = true;

    private TextView titleView;
    private TextView subtitleView;
    private TextView statusCardView;
    private TextView spaceView;
    private TextView guideView;
    private TextView supportHintView;
    private TextView progressLabelView;
    private ProgressBar progressBar;
    private EditText urlInput;
    private Button langButton;
    private Button pickFilesButton;
    private Button pickFolderButton;
    private Button downloadPatchesButton;
    private Button openItchButton;
    private Button openTgButton;
    private Button openBoostyButton;
    private Button openKofiButton;
    private Button cancelButton;
    private Button launchButton;
    private Button forceLaunchButton;
    private LinearLayout crashBannerLayout;
    private TextView crashBannerTextView;
    private Button shareCrashLogButton;
    private Button shareDiagSmallButton;

    public static File getVotvRootDir(Context ctx) {
        File ext = ctx.getExternalFilesDir(null);
        if (ext == null) {
            ext = ctx.getFilesDir();
        }
        return new File(ext, "UE4Game/VotV");
    }

    public static File getPaksDir(Context ctx) {
        return new File(getVotvRootDir(ctx), "VotV/Content/Paks");
    }

    public static File getSavedDir(Context ctx) {
        return new File(getVotvRootDir(ctx), "VotV/Saved");
    }

    private static String readTextFileSafe(File f, int maxBytes) {
        if (f == null || !f.isFile() || f.length() <= 0) {
            return "";
        }
        FileInputStream in = null;
        try {
            int len = (int) Math.min(f.length(), (long) maxBytes);
            byte[] buf = new byte[len];
            in = new FileInputStream(f);
            int total = 0;
            while (total < len) {
                int r = in.read(buf, total, len - total);
                if (r <= 0) break;
                total += r;
            }
            return new String(buf, 0, total, "UTF-8");
        } catch (Throwable ignored) {
            return "";
        } finally {
            try { if (in != null) in.close(); } catch (IOException ignored) {}
        }
    }

    private static void writeTextFileSafe(File f, String text) {
        FileOutputStream out = null;
        try {
            File parent = f.getParentFile();
            if (parent != null && !parent.exists()) {
                parent.mkdirs();
            }
            out = new FileOutputStream(f, false);
            out.write(text.getBytes("UTF-8"));
            out.flush();
        } catch (Throwable ignored) {
        } finally {
            try { if (out != null) out.close(); } catch (IOException ignored) {}
        }
    }

    private static String readProcMemSummary() {
        String raw = readTextFileSafe(new File("/proc/meminfo"), 4096);
        if (raw.isEmpty()) { return ""; }
        StringBuilder sb = new StringBuilder();
        String[] lines = raw.split("\n");
        for (String line : lines) {
            if (line.startsWith("MemTotal:") || line.startsWith("MemAvailable:") ||
                line.startsWith("SwapTotal:") || line.startsWith("SwapFree:")) {
                if (sb.length() > 0) sb.append(" | ");
                sb.append(line.replaceAll("\\s+", " ").trim());
            }
        }
        return sb.toString();
    }

    private static final class ExitQueryResult {
        long timestamp = 0L;
        int reasonCode = 0;
        boolean abnormal = false;
        String summary = "";
    }

    private static ExitQueryResult queryLatestExitInfo(Context ctx) {
        ExitQueryResult res = new ExitQueryResult();
        if (android.os.Build.VERSION.SDK_INT < 30) {
            return res;
        }
        try {
            android.app.ActivityManager am =
                (android.app.ActivityManager) ctx.getSystemService(Context.ACTIVITY_SERVICE);
            if (am == null) { return res; }
            java.lang.reflect.Method m = android.app.ActivityManager.class.getMethod(
                "getHistoricalProcessExitReasons", String.class, int.class, int.class);
            @SuppressWarnings("unchecked")
            List<?> list = (List<?>) m.invoke(am, ctx.getPackageName(), 0, 5);
            if (list == null || list.isEmpty()) { return res; }
            Object info = list.get(0);
            Class<?> cls = info.getClass();
            int reason = ((Integer) cls.getMethod("getReason").invoke(info)).intValue();
            int status = ((Integer) cls.getMethod("getStatus").invoke(info)).intValue();
            long pssKb = ((Long) cls.getMethod("getPss").invoke(info)).longValue();
            long rssKb = ((Long) cls.getMethod("getRss").invoke(info)).longValue();
            long ts = ((Long) cls.getMethod("getTimestamp").invoke(info)).longValue();
            String desc = (String) cls.getMethod("getDescription").invoke(info);
            String name;
            switch (reason) {
                case 1: name = "EXIT_SELF"; break;
                case 2: name = "SIGNALED"; break;
                case 3: name = "LOW_MEMORY(LMK/OOM)"; break;
                case 4: name = "CRASH_JAVA"; break;
                case 5: name = "CRASH_NATIVE"; break;
                case 6: name = "ANR"; break;
                case 7: name = "INIT_FAILURE"; break;
                case 8: name = "PERMISSION_CHANGE"; break;
                case 9: name = "EXCESSIVE_RESOURCE"; break;
                case 10: name = "USER_REQUESTED"; break;
                case 11: name = "USER_STOPPED"; break;
                case 12: name = "DEPENDENCY_DIED"; break;
                default: name = "OTHER(" + reason + ")"; break;
            }
            res.timestamp = ts;
            res.reasonCode = reason;
            res.abnormal = (reason == 2 || reason == 3 || reason == 4 || reason == 5 ||
                reason == 6 || reason == 7 || reason == 9);
            StringBuilder sb = new StringBuilder();
            sb.append(name);
            if (status != 0) sb.append(" sig=").append(status);
            if (pssKb > 0 || rssKb > 0) {
                sb.append(" pss=").append(pssKb / 1024L).append("MB rss=").append(rssKb / 1024L).append("MB");
            }
            if (desc != null && !desc.isEmpty()) {
                sb.append(" desc=").append(desc.replace('\n', ' ').trim());
            }
            res.summary = sb.toString();
        } catch (Throwable ignored) {}
        return res;
    }

    private static String buildPakInventoryText(Context ctx) {
        File paks = getPaksDir(ctx);
        StringBuilder sb = new StringBuilder();
        for (PakSpec spec : REQUIRED_PAKS) {
            File f = new File(paks, spec.name);
            boolean ok = f.isFile() && f.length() >= spec.minBytes;
            sb.append(ok ? "[OK] " : "[MISSING] ")
              .append(spec.name)
              .append(" (").append(f.isFile() ? formatBytes(f.length()) : "0").append(")\n");
        }
        File cmd = new File(getVotvRootDir(ctx), "UE4CommandLine.txt");
        sb.append(cmd.isFile() ? "[OK] " : "[MISSING] ").append("UE4CommandLine.txt\n");
        return sb.toString();
    }

    private static String buildPreMenuDiagnosticReport(Context ctx, String exitSummary, String nativeCrash, String earlyBoot) {
        String soc = "";
        try {
            if (android.os.Build.VERSION.SDK_INT >= 31) {
                Object v = android.os.Build.class.getField("SOC_MODEL").get(null);
                if (v != null) soc = String.valueOf(v);
            }
        } catch (Throwable ignored) {}
        StringBuilder sb = new StringBuilder();
        sb.append("=== VotV Mobile Boot/Crash Report ===\n");
        sb.append("DEVICE=").append(android.os.Build.MANUFACTURER).append(" ").append(android.os.Build.MODEL)
          .append(" | Android ").append(android.os.Build.VERSION.RELEASE)
          .append(" (SDK ").append(android.os.Build.VERSION.SDK_INT).append(")\n");
        sb.append("SOC=").append(!soc.isEmpty() ? soc : android.os.Build.HARDWARE)
          .append(" | BOARD=").append(android.os.Build.BOARD)
          .append(" | HW=").append(android.os.Build.HARDWARE).append("\n");
        String mem = readProcMemSummary();
        if (!mem.isEmpty()) {
            sb.append("MEM=").append(mem).append("\n");
        }
        if (exitSummary != null && !exitSummary.isEmpty()) {
            sb.append("ANDROID_EXIT=").append(exitSummary).append("\n");
        }
        if (nativeCrash != null && !nativeCrash.isEmpty()) {
            sb.append("\n--- Native Signal Crash ---\n").append(nativeCrash.trim()).append("\n");
        }
        if (earlyBoot != null && !earlyBoot.isEmpty()) {
            sb.append("\n--- Last Boot Stage ---\n").append(earlyBoot.trim()).append("\n");
        }
        sb.append("\n--- Installed Paks ---\n").append(buildPakInventoryText(ctx));
        return sb.toString();
    }

    public static void markJavaBootStart(Context ctx) {
        File saved = getSavedDir(ctx);
        writeTextFileSafe(new File(saved, "VotV_EarlyBoot.txt"),
            "STAGE=JAVA_ONCREATE\nTS=" + System.currentTimeMillis() + "\n");
    }

    public static boolean shouldPauseForPreMenuCrash(Context ctx) {
        try {
            File saved = getSavedDir(ctx);
            File nativeCrashFile = new File(saved, "VotV_NativeCrash.txt");
            File earlyBootFile = new File(saved, "VotV_EarlyBoot.txt");
            String nativeCrash = readTextFileSafe(nativeCrashFile, 4096);
            String earlyBoot = readTextFileSafe(earlyBootFile, 4096);
            boolean hasNativeCrash = !nativeCrash.trim().isEmpty();

            boolean reachedMenu = earlyBoot.contains("STAGE=MENU_LOADED")
                || earlyBoot.contains("STAGE=GAME_LOADED")
                || earlyBoot.contains("STAGE=CLEAN_EXIT");
            boolean hasPreMenuBoot = !earlyBoot.trim().isEmpty() && !reachedMenu;

            ExitQueryResult exitInfo = queryLatestExitInfo(ctx);
            android.content.SharedPreferences prefs =
                ctx.getSharedPreferences("VotVDiagPrefs", Context.MODE_PRIVATE);
            long lastShownTs = prefs.getLong("lastShownCrashTs", 0L);
            boolean newAbnormalExit = exitInfo.abnormal && exitInfo.timestamp > lastShownTs;

            if (hasNativeCrash || (hasPreMenuBoot && newAbnormalExit)) {
                String report = buildPreMenuDiagnosticReport(ctx, exitInfo.summary, nativeCrash, earlyBoot);
                writeTextFileSafe(new File(saved, "VotV_LastPreMenuCrash.txt"), report);
                if (nativeCrashFile.exists()) {
                    nativeCrashFile.delete();
                }
                if (exitInfo.timestamp > lastShownTs) {
                    prefs.edit().putLong("lastShownCrashTs", exitInfo.timestamp).apply();
                }
                return true;
            }
        } catch (Throwable ignored) {}
        return false;
    }

    public static boolean ensureCommandLineAsset(Context ctx) {
        File root = getVotvRootDir(ctx);
        if (!root.exists()) {
            root.mkdirs();
        }
        File target = new File(root, "UE4CommandLine.txt");
        if (target.exists() && target.length() > 32) {
            FileInputStream checkIn = null;
            try {
                byte[] existing = new byte[(int) Math.min(target.length(), 16384L)];
                checkIn = new FileInputStream(target);
                int read = checkIn.read(existing);
                if (read > 0) {
                    String cmdText = new String(existing, 0, read, "UTF-8");
                    if (cmdText.contains("r.Vulkan.DelayAcquireBackBuffer=1") &&
                        cmdText.contains("a.SupportNonVSyncMultipleFrameRates=1") &&
                        cmdText.contains("PakCacheMaxBlockMemory=16")) {
                        return true;
                    }
                }
            } catch (Throwable ignored) {
            } finally {
                try { if (checkIn != null) checkIn.close(); } catch (IOException ignored) {}
            }
        }
        InputStream in = null;
        FileOutputStream out = null;
        File tmp = new File(root, "UE4CommandLine.txt.tmp");
        try {
            in = ctx.getAssets().open("UE4CommandLine.txt");
            out = new FileOutputStream(tmp);
            byte[] buf = new byte[8192];
            int n;
            while ((n = in.read(buf)) > 0) {
                out.write(buf, 0, n);
            }
            out.getFD().sync();
            out.close();
            out = null;
            if (target.exists()) {
                target.delete();
            }
            return tmp.renameTo(target);
        } catch (Throwable t) {
            tmp.delete();
            return false;
        } finally {
            try { if (in != null) in.close(); } catch (IOException ignored) {}
            try { if (out != null) out.close(); } catch (IOException ignored) {}
        }
    }

    public static boolean areAllRequiredFilesPresent(Context ctx) {
        File paks = getPaksDir(ctx);
        if (!paks.isDirectory()) {
            return false;
        }
        for (PakSpec spec : REQUIRED_PAKS) {
            File f = new File(paks, spec.name);
            if (!f.isFile() || f.length() < spec.minBytes) {
                return false;
            }
        }
        return true;
    }

    private String t(String ru, String en) {
        return ruMode ? ru : en;
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        ruMode = Locale.getDefault().getLanguage().toLowerCase(Locale.US).startsWith("ru");
        ensureCommandLineAsset(this);
        File paks = getPaksDir(this);
        if (!paks.exists()) {
            paks.mkdirs();
        }
        buildUi();
        refreshStatus();
    }

    @Override
    public void onBackPressed() {
        if (workerBusy) {
            cancelRequested = true;
            setProgressText(t("Отмена операции...", "Cancelling..."), false);
            return;
        }
        Intent res = new Intent();
        res.putExtra(GameActivity.DOWNLOAD_RETURN_NAME, GameActivity.DOWNLOAD_USER_QUIT);
        setResult(RESULT_CANCELED, res);
        finish();
    }

    private int dp(int v) {
        return Math.round(TypedValue.applyDimension(
            TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics()));
    }

    private GradientDrawable boxBg(int fillColor, int strokeColor, int radiusDp) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(fillColor);
        gd.setCornerRadius(dp(radiusDp));
        gd.setStroke(dp(1), strokeColor);
        return gd;
    }

    private Button makeBtn(String label, int bgColor, int strokeColor, View.OnClickListener listener) {
        Button b = new Button(this);
        b.setText(label);
        b.setAllCaps(false);
        b.setTextColor(0xFFEAF6F2);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        b.setTypeface(Typeface.DEFAULT_BOLD);
        b.setBackground(boxBg(bgColor, strokeColor, 6));
        b.setPadding(dp(12), dp(8), dp(12), dp(8));
        b.setOnClickListener(listener);
        return b;
    }

    private void buildUi() {
        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(0xFF0A1214);
        scroll.setFillViewport(true);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(dp(18), dp(14), dp(18), dp(18));
        scroll.addView(root, new ViewGroup.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        // Top bar
        LinearLayout header = new LinearLayout(this);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout titleCol = new LinearLayout(this);
        titleCol.setOrientation(LinearLayout.VERTICAL);
        titleView = new TextView(this);
        titleView.setTextColor(0xFFFFFFFF);
        titleView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 19);
        titleView.setTypeface(Typeface.DEFAULT_BOLD);
        subtitleView = new TextView(this);
        subtitleView.setTextColor(0xFF7AD6C4);
        subtitleView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        titleCol.addView(titleView);
        titleCol.addView(subtitleView);
        header.addView(titleCol, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        langButton = makeBtn("RU / EN", 0xFF16272B, 0xFF2D6A62, new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                ruMode = !ruMode;
                applyStrings();
                refreshStatus();
            }
        });
        header.addView(langButton);
        root.addView(header);

        // Pre-menu crash banner (shown automatically only when previous launch crashed before menu)
        crashBannerLayout = new LinearLayout(this);
        crashBannerLayout.setOrientation(LinearLayout.VERTICAL);
        crashBannerLayout.setBackground(boxBg(0xFF2D1616, 0xFFB84444, 8));
        crashBannerLayout.setPadding(dp(12), dp(10), dp(12), dp(10));
        LinearLayout.LayoutParams cbLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        cbLp.topMargin = dp(8);
        crashBannerTextView = new TextView(this);
        crashBannerTextView.setTextColor(0xFFFFD8D0);
        crashBannerTextView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        crashBannerLayout.addView(crashBannerTextView);

        shareCrashLogButton = makeBtn("", 0xFF7A2820, 0xFFE36B5B, new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                shareCurrentDiagnosticLog();
            }
        });
        LinearLayout.LayoutParams sclLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        sclLp.topMargin = dp(8);
        crashBannerLayout.addView(shareCrashLogButton, sclLp);
        crashBannerLayout.setVisibility(View.GONE);
        root.addView(crashBannerLayout, cbLp);

        // Two columns on landscape phone
        LinearLayout cols = new LinearLayout(this);
        cols.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams colsLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        colsLp.topMargin = dp(10);
        root.addView(cols, colsLp);

        // Left: Checklist + Guide
        LinearLayout left = new LinearLayout(this);
        left.setOrientation(LinearLayout.VERTICAL);
        left.setBackground(boxBg(0xFF101C1F, 0xFF20383E, 8));
        left.setPadding(dp(12), dp(10), dp(12), dp(10));
        LinearLayout.LayoutParams leftLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.05f);
        leftLp.rightMargin = dp(10);
        cols.addView(left, leftLp);

        statusCardView = new TextView(this);
        statusCardView.setTextColor(0xFFDDEAE6);
        statusCardView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        statusCardView.setTypeface(Typeface.MONOSPACE);
        left.addView(statusCardView);

        spaceView = new TextView(this);
        spaceView.setTextColor(0xFF9AC2BA);
        spaceView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        LinearLayout.LayoutParams spLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        spLp.topMargin = dp(6);
        left.addView(spaceView, spLp);

        guideView = new TextView(this);
        guideView.setTextColor(0xFFB5C9C4);
        guideView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        LinearLayout.LayoutParams gLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        gLp.topMargin = dp(8);
        left.addView(guideView, gLp);

        // Right: Phone-only install actions & launch
        LinearLayout right = new LinearLayout(this);
        right.setOrientation(LinearLayout.VERTICAL);
        right.setBackground(boxBg(0xFF101C1F, 0xFF20383E, 8));
        right.setPadding(dp(12), dp(10), dp(12), dp(10));
        cols.addView(right, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        LinearLayout.LayoutParams btnLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        btnLp.bottomMargin = dp(8);

        pickFilesButton = makeBtn("", 0xFF1A4D43, 0xFF39A88F, new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                openFilesPicker();
            }
        });
        right.addView(pickFilesButton, btnLp);

        pickFolderButton = makeBtn("", 0xFF153835, 0xFF2C7568, new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                openFolderPicker();
            }
        });
        right.addView(pickFolderButton, btnLp);

        urlInput = new EditText(this);
        urlInput.setText(DEFAULT_RELEASE_URL);
        urlInput.setTextColor(0xFFCCE2DC);
        urlInput.setHintTextColor(0xFF6B8580);
        urlInput.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        urlInput.setSingleLine(true);
        urlInput.setInputType(InputType.TYPE_TEXT_VARIATION_URI);
        urlInput.setBackground(boxBg(0xFF0A1315, 0xFF254147, 5));
        urlInput.setPadding(dp(8), dp(6), dp(8), dp(6));
        LinearLayout.LayoutParams urlLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        urlLp.bottomMargin = dp(6);
        right.addView(urlInput, urlLp);

        downloadPatchesButton = makeBtn("", 0xFF1D3E52, 0xFF3C82AB, new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                startPatchDownload();
            }
        });
        right.addView(downloadPatchesButton, btnLp);

        openItchButton = makeBtn("", 0xFF262A2E, 0xFF525A61, new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                openExternalUrl(ITCH_URL);
            }
        });
        right.addView(openItchButton, btnLp);

        supportHintView = new TextView(this);
        supportHintView.setTextColor(0xFF93B3AC);
        supportHintView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
        LinearLayout.LayoutParams shLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        shLp.bottomMargin = dp(4);
        right.addView(supportHintView, shLp);

        LinearLayout linksRow = new LinearLayout(this);
        linksRow.setOrientation(LinearLayout.HORIZONTAL);
        openTgButton = makeBtn("Telegram", 0xFF132D3B, 0xFF3E94C4, new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                openExternalUrl(TELEGRAM_URL);
            }
        });
        LinearLayout.LayoutParams tgLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        tgLp.rightMargin = dp(5);
        linksRow.addView(openTgButton, tgLp);

        openBoostyButton = makeBtn("Boosty", 0xFF382616, 0xFFB87634, new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                openExternalUrl(BOOSTY_URL);
            }
        });
        LinearLayout.LayoutParams boLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        boLp.rightMargin = dp(5);
        linksRow.addView(openBoostyButton, boLp);

        openKofiButton = makeBtn("Ko-fi", 0xFF2A2334, 0xFF7B63A6, new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                openExternalUrl(KOFI_URL);
            }
        });
        LinearLayout.LayoutParams koLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        koLp.rightMargin = dp(5);
        linksRow.addView(openKofiButton, koLp);

        shareDiagSmallButton = makeBtn("", 0xFF3A251B, 0xFFC77B42, new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                shareCurrentDiagnosticLog();
            }
        });
        linksRow.addView(shareDiagSmallButton, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.15f));
        right.addView(linksRow, btnLp);

        progressLabelView = new TextView(this);
        progressLabelView.setTextColor(0xFFEBD397);
        progressLabelView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        right.addView(progressLabelView);

        progressBar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        progressBar.setMax(1000);
        progressBar.setProgress(0);
        LinearLayout.LayoutParams pbLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, dp(10));
        pbLp.topMargin = dp(4);
        pbLp.bottomMargin = dp(8);
        right.addView(progressBar, pbLp);

        LinearLayout bottomRow = new LinearLayout(this);
        bottomRow.setOrientation(LinearLayout.HORIZONTAL);
        cancelButton = makeBtn("", 0xFF4A2020, 0xFF8C3B3B, new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                cancelRequested = true;
            }
        });
        cancelButton.setVisibility(View.GONE);
        LinearLayout.LayoutParams cLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        cLp.rightMargin = dp(6);
        bottomRow.addView(cancelButton, cLp);

        launchButton = makeBtn("", 0xFF1F6638, 0xFF43C46D, new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                finishAndLaunchGame();
            }
        });
        bottomRow.addView(launchButton, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.4f));

        forceLaunchButton = makeBtn("", 0xFF332D19, 0xFF8A7532, new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                confirmForceLaunch();
            }
        });
        LinearLayout.LayoutParams fLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        fLp.leftMargin = dp(6);
        bottomRow.addView(forceLaunchButton, fLp);

        right.addView(bottomRow);
        setContentView(scroll);
        applyStrings();
    }

    private void applyStrings() {
        titleView.setText("VOICES OF THE VOID — MOBILE SETUP");
        subtitleView.setText(t(
            "Установка прямо с телефона без ПК и без ручного доступа к Android/data",
            "Phone-only setup: no PC, no ADB, no manual Android/data access needed"
        ));
        pickFilesButton.setText(t(
            "1. Выбрать .pak / .zip файлы с телефона",
            "1. Pick .pak / .zip files on phone"
        ));
        pickFolderButton.setText(t(
            "2. Выбрать распакованную папку с .pak",
            "2. Pick extracted folder with .pak files"
        ));
        downloadPatchesButton.setText(t(
            "3. Скачать патчи порта (~1.35 ГБ) по Wi-Fi",
            "3. Download port patches (~1.35 GB) over Wi-Fi"
        ));
        openItchButton.setText(t(
            "Открыть оригинал игры (mrdrnose.itch.io/votv)",
            "Open original PC game page (mrdrnose.itch.io/votv)"
        ));
        supportHintView.setText(t(
            "Обновления порта и добровольная поддержка (игра бесплатна):",
            "Port updates & voluntary support (free port, BYOA):"
        ));
        openTgButton.setText(t("Telegram", "Telegram"));
        openBoostyButton.setText(t("Boosty", "Boosty"));
        openKofiButton.setText(t("Ko-fi", "Ko-fi"));
        shareDiagSmallButton.setText(t("Лог", "Log"));
        shareCrashLogButton.setText(t("Отправить лог вылета разработчику", "Share Crash Log with Developer"));
        cancelButton.setText(t("Отмена", "Cancel"));
        launchButton.setText(t("Запустить игру", "Launch Game"));
        forceLaunchButton.setText(t("Запустить как есть", "Force Launch"));
        guideView.setText(t(
            "Как поставить только с телефона:\n"
                + "• Оригинал (~8.17 ГБ): скачай ПК-версию с mrdrnose.itch.io/votv в браузере, распакуй в Download (например через ZArchiver) и выбери VotV-WindowsNoEditor.pak кнопкой 1 или 2.\n"
                + "• Патчи (~1.35 ГБ): нажми кнопку 3 (когда релиз открыт) или скачай файлы/zip в Download и выбери кнопкой 1.\n"
                + "• Приложение само скопирует всё в закрытую папку игры — в Android/data заходить не нужно.",
            "How to install using phone only:\n"
                + "• Base game (~8.17 GB): download the PC archive from mrdrnose.itch.io/votv, extract to Download (e.g. ZArchiver), and pick VotV-WindowsNoEditor.pak with button 1 or 2.\n"
                + "• Port patches (~1.35 GB): tap button 3 (when public) or pick downloaded .pak/.zip files with button 1.\n"
                + "• This app handles protected Android/data storage automatically."
        ));
    }

    private void refreshStatus() {
        File paks = getPaksDir(this);
        StringBuilder sb = new StringBuilder();
        int missingPatches = 0;
        boolean hasBase = false;
        for (PakSpec spec : REQUIRED_PAKS) {
            File f = new File(paks, spec.name);
            boolean ok = f.isFile() && f.length() >= spec.minBytes;
            if (spec.isBase) {
                hasBase = ok;
            } else if (!ok) {
                missingPatches++;
            }
            String sizeStr = f.isFile() ? formatBytes(f.length()) : t("нет", "missing");
            sb.append(ok ? "[OK] " : "[  ] ")
              .append(spec.name)
              .append(" (").append(sizeStr).append(")\n");
        }
        boolean hasCmd = new File(getVotvRootDir(this), "UE4CommandLine.txt").isFile();
        sb.append(hasCmd ? "[OK] " : "[  ] ").append("UE4CommandLine.txt (Vulkan SM5)");
        statusCardView.setText(sb.toString());

        try {
            StatFs sf = new StatFs(getVotvRootDir(this).getAbsolutePath());
            long avail = sf.getAvailableBytes();
            spaceView.setText(t("Свободно на устройстве: ", "Free space: ")
                + formatBytes(avail) + "\n" + paks.getAbsolutePath());
        } catch (Throwable ignored) {}

        boolean ready = hasBase && missingPatches == 0 && !workerBusy;
        launchButton.setEnabled(ready);
        launchButton.setAlpha(ready ? 1.0f : 0.45f);
        forceLaunchButton.setEnabled(hasBase && !workerBusy);
        forceLaunchButton.setAlpha((hasBase && !workerBusy) ? 1.0f : 0.45f);
        pickFilesButton.setEnabled(!workerBusy);
        pickFolderButton.setEnabled(!workerBusy);
        downloadPatchesButton.setEnabled(!workerBusy && missingPatches > 0);
        cancelButton.setVisibility(workerBusy ? View.VISIBLE : View.GONE);

        File crashFile = new File(getSavedDir(this), "VotV_LastPreMenuCrash.txt");
        String crashReport = readTextFileSafe(crashFile, 6144);
        if (!crashReport.trim().isEmpty()) {
            String summary = extractShortCrashLine(crashReport);
            crashBannerTextView.setText(t(
                "Прошлый запуск вылетел до главного меню!\n" + summary
                    + "\nНажми кнопку ниже, чтобы скопировать и отправить лог в Telegram, затем можно снова нажать «Запустить игру».",
                "Previous launch crashed before the main menu!\n" + summary
                    + "\nTap below to copy & share the crash log to Telegram, then tap \"Launch Game\" to retry."
            ));
            crashBannerLayout.setVisibility(View.VISIBLE);
        } else {
            crashBannerLayout.setVisibility(View.GONE);
        }
    }

    private String extractShortCrashLine(String report) {
        String exitLine = "";
        String stageLine = "";
        String modLine = "";
        String gpuLine = "";
        for (String line : report.split("\n")) {
            if (line.startsWith("ANDROID_EXIT=")) exitLine = line.substring("ANDROID_EXIT=".length()).trim();
            else if (line.startsWith("STAGE=")) stageLine = line.substring("STAGE=".length()).trim();
            else if (line.startsWith("MODULE=")) modLine = line.substring("MODULE=".length()).trim();
            else if (line.startsWith("GPU=")) gpuLine = line.substring("GPU=".length()).trim();
        }
        StringBuilder sb = new StringBuilder();
        if (!exitLine.isEmpty()) sb.append(t("Причина: ", "Reason: ")).append(exitLine);
        if (!stageLine.isEmpty()) {
            if (sb.length() > 0) sb.append(" | ");
            sb.append(t("Этап: ", "Stage: ")).append(stageLine);
        }
        if (!modLine.isEmpty() && !modLine.equals("unknown")) {
            int slash = modLine.lastIndexOf('/');
            String shortMod = slash >= 0 ? modLine.substring(slash + 1) : modLine;
            if (sb.length() > 0) sb.append(" | ");
            sb.append("SO: ").append(shortMod);
        }
        if (!gpuLine.isEmpty() && !gpuLine.equals("pending")) {
            if (sb.length() > 0) sb.append(" | ");
            sb.append("GPU: ").append(gpuLine);
        }
        return sb.length() > 0 ? sb.toString() : t("Неизвестный сбой при старте", "Unknown startup crash");
    }

    private void shareCurrentDiagnosticLog() {
        File saved = getSavedDir(this);
        String report = readTextFileSafe(new File(saved, "VotV_LastPreMenuCrash.txt"), 8192);
        if (report.trim().isEmpty()) {
            ExitQueryResult exitInfo = queryLatestExitInfo(this);
            String early = readTextFileSafe(new File(saved, "VotV_EarlyBoot.txt"), 4096);
            String nativeC = readTextFileSafe(new File(saved, "VotV_NativeCrash.txt"), 4096);
            report = buildPreMenuDiagnosticReport(this, exitInfo.summary, nativeC, early);
        }
        writeTextFileSafe(new File(saved, "VotV_DiagReport.txt"), report);
        try {
            android.content.ClipboardManager cm =
                (android.content.ClipboardManager) getSystemService(CLIPBOARD_SERVICE);
            if (cm != null) {
                cm.setPrimaryClip(ClipData.newPlainText("VotV Crash Log", report));
            }
        } catch (Throwable ignored) {}
        setProgressText(t("Лог скопирован в буфер и сохранён в Saved/VotV_DiagReport.txt", "Log copied to clipboard and saved to Saved/VotV_DiagReport.txt"), false);
        try {
            Intent sendIntent = new Intent(Intent.ACTION_SEND);
            sendIntent.setType("text/plain");
            sendIntent.putExtra(Intent.EXTRA_SUBJECT, "VotV Mobile Crash Log (" + android.os.Build.MODEL + ")");
            sendIntent.putExtra(Intent.EXTRA_TEXT, report);
            startActivity(Intent.createChooser(sendIntent, t("Отправить лог", "Share Log")));
        } catch (Throwable ignored) {}
    }

    private void setProgressText(final String msg, final boolean running) {
        mainHandler.post(new Runnable() {
            @Override
            public void run() {
                workerBusy = running;
                progressLabelView.setText(msg);
                refreshStatus();
            }
        });
    }

    private void updateProgressBar(final int permille, final String msg) {
        mainHandler.post(new Runnable() {
            @Override
            public void run() {
                progressBar.setProgress(Math.max(0, Math.min(1000, permille)));
                progressLabelView.setText(msg);
            }
        });
    }

    private void openExternalUrl(String url) {
        try {
            Intent i = new Intent(Intent.ACTION_VIEW, Uri.parse(url));
            i.addCategory(Intent.CATEGORY_BROWSABLE);
            startActivity(i);
        } catch (Throwable ignored) {}
    }

    private void openFilesPicker() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        i.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
        startActivityForResult(i, REQ_PICK_FILES);
    }

    private void openFolderPicker() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        startActivityForResult(i, REQ_PICK_FOLDER);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (resultCode != RESULT_OK || data == null) {
            return;
        }
        if (requestCode == REQ_PICK_FILES) {
            final List<Uri> uris = new ArrayList<Uri>();
            ClipData clip = data.getClipData();
            if (clip != null) {
                for (int i = 0; i < clip.getItemCount(); i++) {
                    Uri u = clip.getItemAt(i).getUri();
                    if (u != null) uris.add(u);
                }
            } else if (data.getData() != null) {
                uris.add(data.getData());
            }
            if (!uris.isEmpty()) {
                runImportUris(uris);
            }
        } else if (requestCode == REQ_PICK_FOLDER) {
            final Uri treeUri = data.getData();
            if (treeUri != null) {
                runImportFolder(treeUri);
            }
        }
    }

    private void runImportFolder(final Uri treeUri) {
        if (workerBusy) return;
        cancelRequested = false;
        setProgressText(t("Сканирование выбранной папки...", "Scanning folder..."), true);
        new Thread(new Runnable() {
            @Override
            public void run() {
                List<Uri> found = new ArrayList<Uri>();
                try {
                    String rootDocId = DocumentsContract.getTreeDocumentId(treeUri);
                    Uri rootDoc = DocumentsContract.buildDocumentUriUsingTree(treeUri, rootDocId);
                    collectDocsRecursive(treeUri, rootDoc, found, 0);
                    importUriListSync(found);
                } catch (final Throwable e) {
                    mainHandler.post(new Runnable() {
                        @Override
                        public void run() {
                            workerBusy = false;
                            progressLabelView.setText(t("Ошибка чтения папки: ", "Folder read error: ") + e.getMessage());
                            refreshStatus();
                        }
                    });
                }
            }
        }, "VotVFolderImport").start();
    }

    private void collectDocsRecursive(Uri treeUri, Uri dirDocUri, List<Uri> out, int depth) {
        if (cancelRequested || depth > 5) return;
        String docId = DocumentsContract.getDocumentId(dirDocUri);
        Uri childrenUri = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, docId);
        Cursor c = null;
        try {
            c = getContentResolver().query(childrenUri, new String[] {
                DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE
            }, null, null, null);
            if (c == null) return;
            while (c.moveToNext() && !cancelRequested) {
                String id = c.getString(0);
                String name = c.getString(1);
                String mime = c.getString(2);
                Uri child = DocumentsContract.buildDocumentUriUsingTree(treeUri, id);
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(mime)) {
                    collectDocsRecursive(treeUri, child, out, depth + 1);
                } else if (name != null) {
                    String lower = name.toLowerCase(Locale.US);
                    if (PAK_BY_LOWER.containsKey(lower) || lower.endsWith(".zip")) {
                        out.add(child);
                    }
                }
            }
        } finally {
            if (c != null) c.close();
        }
    }

    private void runImportUris(final List<Uri> uris) {
        if (workerBusy) return;
        cancelRequested = false;
        setProgressText(t("Импорт выбранных файлов...", "Importing selected files..."), true);
        new Thread(new Runnable() {
            @Override
            public void run() {
                importUriListSync(uris);
            }
        }, "VotVUriImport").start();
    }

    private void importUriListSync(List<Uri> uris) {
        int imported = 0;
        int skipped = 0;
        String lastError = null;
        ContentResolver cr = getContentResolver();
        File paksDir = getPaksDir(this);
        paksDir.mkdirs();

        for (Uri uri : uris) {
            if (cancelRequested) break;
            String name = queryDisplayName(cr, uri);
            long size = querySize(cr, uri);
            String lower = name != null ? name.toLowerCase(Locale.US) : "";
            try {
                if (lower.endsWith(".zip")) {
                    imported += importZipStream(cr, uri, paksDir);
                } else {
                    PakSpec spec = PAK_BY_LOWER.get(lower);
                    if (spec == null) {
                        skipped++;
                        continue;
                    }
                    InputStream raw = cr.openInputStream(uri);
                    if (raw == null) throw new IOException("Cannot open URI");
                    copyStreamToPak(raw, size, paksDir, spec.name);
                    imported++;
                }
            } catch (Throwable t) {
                lastError = (name != null ? name + ": " : "") + t.getMessage();
            }
        }

        final int fImported = imported;
        final int fSkipped = skipped;
        final String fErr = lastError;
        mainHandler.post(new Runnable() {
            @Override
            public void run() {
                workerBusy = false;
                if (cancelRequested) {
                    progressLabelView.setText(t("Импорт отменён.", "Import cancelled."));
                } else if (fErr != null) {
                    progressLabelView.setText(t("Ошибка: ", "Error: ") + fErr);
                } else if (fImported == 0 && fSkipped > 0) {
                    progressLabelView.setText(t(
                        "Подходящие .pak/.zip файлы не найдены среди выбранных.",
                        "No matching .pak/.zip files found in selection."
                    ));
                } else {
                    progressBar.setProgress(1000);
                    progressLabelView.setText(t("Импортировано файлов: ", "Imported files: ") + fImported);
                }
                refreshStatus();
                if (areAllRequiredFilesPresent(VotVPhoneSetupActivity.this)) {
                    progressLabelView.setText(t("Все файлы готовы! Нажмите «Запустить игру».", "All files ready! Tap Launch Game."));
                }
            }
        });
    }

    private int importZipStream(ContentResolver cr, Uri zipUri, File paksDir) throws IOException {
        int count = 0;
        ZipInputStream zis = null;
        try {
            InputStream raw = cr.openInputStream(zipUri);
            if (raw == null) throw new IOException("Cannot open ZIP");
            zis = new ZipInputStream(new BufferedInputStream(raw, 65536));
            ZipEntry ze;
            while ((ze = zis.getNextEntry()) != null && !cancelRequested) {
                if (ze.isDirectory()) continue;
                String baseName = new File(ze.getName()).getName();
                PakSpec spec = PAK_BY_LOWER.get(baseName.toLowerCase(Locale.US));
                if (spec == null) continue;
                writeAtomicFromUnclosedStream(zis, ze.getSize(), paksDir, spec.name, null);
                count++;
                zis.closeEntry();
            }
        } finally {
            if (zis != null) try { zis.close(); } catch (IOException ignored) {}
        }
        return count;
    }

    private void startPatchDownload() {
        if (workerBusy) return;
        cancelRequested = false;
        String baseUrlRaw = urlInput.getText().toString().trim();
        if (!baseUrlRaw.endsWith("/")) baseUrlRaw += "/";
        final String baseUrl = baseUrlRaw;
        final boolean verifyReleaseSha = baseUrl.equals(DEFAULT_RELEASE_URL);
        setProgressText(t("Подключение к серверу...", "Connecting..."), true);

        new Thread(new Runnable() {
            @Override
            public void run() {
                File paksDir = getPaksDir(VotVPhoneSetupActivity.this);
                paksDir.mkdirs();
                String errorMsg = null;
                int downloaded = 0;
                for (PakSpec spec : REQUIRED_PAKS) {
                    if (spec.isBase || cancelRequested) continue;
                    File dest = new File(paksDir, spec.name);
                    if (dest.isFile() && dest.length() >= spec.minBytes) continue;
                    try {
                        downloadFileResumable(baseUrl + spec.name, paksDir, spec.name, verifyReleaseSha ? spec.sha256 : null);
                        downloaded++;
                    } catch (Throwable e) {
                        errorMsg = e.getMessage();
                        break;
                    }
                }
                final int fDl = downloaded;
                final String fErr = errorMsg;
                mainHandler.post(new Runnable() {
                    @Override
                    public void run() {
                        workerBusy = false;
                        if (cancelRequested) {
                            progressLabelView.setText(t("Скачивание остановлено (прогресс сохранён).", "Download paused (partial files kept)."));
                        } else if (fErr != null) {
                            progressLabelView.setText(fErr);
                        } else {
                            progressBar.setProgress(1000);
                            progressLabelView.setText(t("Скачано патчей: ", "Downloaded patches: ") + fDl);
                        }
                        refreshStatus();
                    }
                });
            }
        }, "VotVPatchDownloader").start();
    }

    private void downloadFileResumable(String fileUrl, File paksDir, String targetName, String expectedSha256) throws Exception {
        File tmp = new File(paksDir, targetName + ".part");
        File dest = new File(paksDir, targetName);
        long existing = tmp.isFile() ? tmp.length() : 0L;

        HttpURLConnection conn = openWithRedirects(fileUrl, existing);
        try {
            int code = conn.getResponseCode();
            if (code == 404 || code == 403) {
                throw new IOException(t(
                    "HTTP " + code + ": релиз недоступен (если репозиторий пока приватный — выберите .pak/.zip с телефона кнопкой 1).",
                    "HTTP " + code + ": release unreachable (if repo is private, pick .pak/.zip locally with button 1)."
                ));
            }
            boolean resuming = (code == 206 && existing > 0);
            if (!resuming && code != 200) {
                if (code == 416 && existing > 0) {
                    tmp.delete();
                    existing = 0;
                    conn.disconnect();
                    conn = openWithRedirects(fileUrl, 0);
                    code = conn.getResponseCode();
                }
                if (code != 200) {
                    throw new IOException("HTTP " + code + " (" + targetName + ")");
                }
            }
            long contentLen = conn.getContentLengthLong();
            long totalLen = resuming && contentLen > 0 ? (existing + contentLen) : contentLen;
            if (!resuming) {
                existing = 0;
            }

            InputStream in = new BufferedInputStream(conn.getInputStream(), 131072);
            FileOutputStream fos = new FileOutputStream(tmp, resuming);
            BufferedOutputStream bos = new BufferedOutputStream(fos, 131072);
            byte[] buf = new byte[131072];
            long copied = existing;
            long lastUi = 0L;
            try {
                int n;
                while ((n = in.read(buf)) > 0) {
                    if (cancelRequested) {
                        bos.flush();
                        return;
                    }
                    bos.write(buf, 0, n);
                    copied += n;
                    long now = System.currentTimeMillis();
                    if (now - lastUi > 150) {
                        lastUi = now;
                        int pct = totalLen > 0 ? (int) ((copied * 1000L) / totalLen) : 0;
                        String msg = t("Скачивание ", "Downloading ") + targetName + ": "
                            + formatBytes(copied) + (totalLen > 0 ? (" / " + formatBytes(totalLen)) : "");
                        updateProgressBar(pct, msg);
                    }
                }
                bos.flush();
                fos.getFD().sync();
            } finally {
                try { bos.close(); } catch (IOException ignored) {}
                try { in.close(); } catch (IOException ignored) {}
            }
        } finally {
            conn.disconnect();
        }

        if (cancelRequested) return;
        if (expectedSha256 != null) {
            updateProgressBar(995, t("Проверка SHA-256: ", "Verifying SHA-256: ") + targetName);
            String actual = sha256Hex(tmp);
            if (!expectedSha256.equalsIgnoreCase(actual)) {
                tmp.delete();
                throw new IOException(t("Повреждённый файл (SHA-256): ", "SHA-256 mismatch: ") + targetName);
            }
        }
        if (dest.exists()) dest.delete();
        if (!tmp.renameTo(dest)) {
            throw new IOException("Rename failed: " + targetName);
        }
    }

    private static HttpURLConnection openWithRedirects(String urlStr, long rangeStart) throws IOException {
        String current = urlStr;
        for (int hops = 0; hops < 8; hops++) {
            HttpURLConnection c = (HttpURLConnection) new URL(current).openConnection();
            c.setInstanceFollowRedirects(false);
            c.setConnectTimeout(15000);
            c.setReadTimeout(30000);
            c.setRequestProperty("User-Agent", "VotV-Mobile-Setup/1.0");
            if (rangeStart > 0) {
                c.setRequestProperty("Range", "bytes=" + rangeStart + "-");
            }
            int code = c.getResponseCode();
            if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
                String next = c.getHeaderField("Location");
                c.disconnect();
                if (next == null) throw new IOException("Empty redirect location");
                current = new URL(new URL(current), next).toString();
                continue;
            }
            return c;
        }
        throw new IOException("Too many redirects");
    }

    private void copyStreamToPak(InputStream in, long totalLen, File paksDir, String targetName) throws IOException {
        try {
            writeAtomicFromUnclosedStream(in, totalLen, paksDir, targetName, null);
        } finally {
            try { in.close(); } catch (IOException ignored) {}
        }
    }

    private void writeAtomicFromUnclosedStream(InputStream in, long totalLen, File paksDir, String targetName, String expectedSha) throws IOException {
        File tmp = new File(paksDir, targetName + ".tmp");
        File dest = new File(paksDir, targetName);
        if (tmp.exists()) tmp.delete();

        FileOutputStream fos = new FileOutputStream(tmp);
        BufferedOutputStream bos = new BufferedOutputStream(fos, 131072);
        byte[] buf = new byte[131072];
        long copied = 0;
        long lastUi = 0;
        try {
            int n;
            while ((n = in.read(buf)) > 0) {
                if (cancelRequested) {
                    bos.close();
                    tmp.delete();
                    return;
                }
                bos.write(buf, 0, n);
                copied += n;
                long now = System.currentTimeMillis();
                if (now - lastUi > 150) {
                    lastUi = now;
                    int pct = totalLen > 0 ? (int) ((copied * 1000L) / totalLen) : 0;
                    String msg = t("Копирование ", "Copying ") + targetName + ": "
                        + formatBytes(copied) + (totalLen > 0 ? (" / " + formatBytes(totalLen)) : "");
                    updateProgressBar(pct, msg);
                }
            }
            bos.flush();
            fos.getFD().sync();
            bos.close();
            bos = null;
            if (dest.exists()) dest.delete();
            if (!tmp.renameTo(dest)) {
                throw new IOException("Failed to move " + targetName);
            }
        } finally {
            if (bos != null) try { bos.close(); } catch (IOException ignored) {}
            if (tmp.exists()) tmp.delete();
        }
    }

    private static String sha256Hex(File f) throws Exception {
        MessageDigest md = MessageDigest.getInstance("SHA-256");
        InputStream in = new BufferedInputStream(new FileInputStream(f), 131072);
        byte[] buf = new byte[131072];
        try {
            int n;
            while ((n = in.read(buf)) > 0) {
                md.update(buf, 0, n);
            }
        } finally {
            in.close();
        }
        byte[] digest = md.digest();
        StringBuilder sb = new StringBuilder(digest.length * 2);
        for (byte b : digest) {
            sb.append(String.format(Locale.US, "%02x", b & 0xff));
        }
        return sb.toString();
    }

    private static String queryDisplayName(ContentResolver cr, Uri uri) {
        Cursor c = null;
        try {
            c = cr.query(uri, new String[] { OpenableColumns.DISPLAY_NAME }, null, null, null);
            if (c != null && c.moveToFirst()) {
                return c.getString(0);
            }
        } catch (Throwable ignored) {
        } finally {
            if (c != null) c.close();
        }
        return uri.getLastPathSegment();
    }

    private static long querySize(ContentResolver cr, Uri uri) {
        Cursor c = null;
        try {
            c = cr.query(uri, new String[] { OpenableColumns.SIZE }, null, null, null);
            if (c != null && c.moveToFirst() && !c.isNull(0)) {
                return c.getLong(0);
            }
        } catch (Throwable ignored) {
        } finally {
            if (c != null) c.close();
        }
        return -1L;
    }

    private static String formatBytes(long bytes) {
        if (bytes >= 1024L * 1024L * 1024L) {
            return String.format(Locale.US, "%.2f GB", bytes / (1024.0 * 1024.0 * 1024.0));
        }
        if (bytes >= 1024L * 1024L) {
            return String.format(Locale.US, "%.1f MB", bytes / (1024.0 * 1024.0));
        }
        return (bytes / 1024L) + " KB";
    }

    private void confirmForceLaunch() {
        new AlertDialog.Builder(this)
            .setTitle(t("Не все патчи найдены", "Missing patch files"))
            .setMessage(t(
                "Часть .pak файлов отсутствует. Без SM5_7/SM5_8 графика и вода могут отображаться плитками. Всё равно запустить?",
                "Some .pak files are missing. Without SM5_7/SM5_8 textures or water may fall back to grid tiles. Launch anyway?"
            ))
            .setPositiveButton(t("Запустить", "Launch"), new android.content.DialogInterface.OnClickListener() {
                @Override
                public void onClick(android.content.DialogInterface d, int which) {
                    finishAndLaunchGame();
                }
            })
            .setNegativeButton(t("Отмена", "Cancel"), null)
            .show();
    }

    private void finishAndLaunchGame() {
        ensureCommandLineAsset(this);
        File crashFile = new File(getSavedDir(this), "VotV_LastPreMenuCrash.txt");
        if (crashFile.exists()) {
            crashFile.delete();
        }
        markJavaBootStart(this);
        Intent res = new Intent();
        res.putExtra(GameActivity.DOWNLOAD_RETURN_NAME, GameActivity.DOWNLOAD_COMPLETED_OK);
        setResult(RESULT_OK, res);
        finish();
    }
}
