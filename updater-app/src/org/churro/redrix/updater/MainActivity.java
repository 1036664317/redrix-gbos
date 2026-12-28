package org.churro.redrix.updater;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.AlertDialog;
import android.app.DownloadManager;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.content.res.ColorStateList;
import android.content.res.Configuration;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.net.Uri;
import android.os.BatteryManager;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.provider.OpenableColumns;
import android.provider.Settings;
import android.text.InputType;
import android.util.TypedValue;
import android.view.Display;
import android.view.Gravity;
import android.view.View;
import android.view.Window;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.Proxy;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

public class MainActivity extends Activity {
    private static final String DAEMON_BASE = "http://127.0.0.1:18080";
    private static final String PREFS = "redrix_ota_prefs";
    private static final String KEY_REPO = "github_repo";
    private static final String KEY_MIRROR = "github_mirror";
    private static final String KEY_AUDIO_PRESET = "audio_preset";
    private static final String KEY_POWER_MODE = "power_mode";
    private static final String KEY_TOUCHPAD_FORCE = "touchpad_force";
    private static final String KEY_DISPLAY_COLOR = "display_color";
    private static final String DEFAULT_REPO = "1036664317/redrix-gbos";
    private static final int REQ_PICK_GOTA = 1001;

    private final Handler ui = new Handler(Looper.getMainLooper());
    private final ExecutorService bg = Executors.newSingleThreadExecutor();
    private final ExecutorService pollBg = Executors.newSingleThreadExecutor();

    private SharedPreferences prefs;
    private volatile boolean transferring = false;
    private volatile boolean daemonWaking = false;
    private String lastInstalledBuild = "";

    private int colBg, colSurface, colSurfaceVar, colOnSurface, colOnSurfaceVar;
    private int colPrimary, colOnPrimary, colTonal, colOnTonal, colAccentGreen, colAccentWarn, colError;

    private TextView tvTilePowerVal, tvTilePowerSub;
    private TextView tvTileBatVal, tvTileBatSub;
    private TextView tvTileDispVal, tvTileDispSub;
    private TextView tvHwMemMode;
    private Button btnPowerSave, btnPowerBalanced, btnPowerPerf;
    private String currentPowerMode = "balanced";
    private Button btnAudioBalanced, btnAudioStock, btnAudioVocal, btnAudioCinema;
    private String currentAudioPreset = "balanced";
    private Button btnTpLight, btnTpNormal, btnTpFirm;
    private String currentTouchpadForce = "light";
    private Button btnColorSrgb, btnColorVivid, btnColorWarm, btnColorCinema;
    private String currentDisplayColor = "srgb";
    private int lastCpuTempC = -1;

    private LinearLayout updateDetailBox;
    private Button btnToggleUpdate;
    private TextView tvUpdateSummary;
    private TextView tvDaemonState, tvFingerprint, tvLastResult, tvProgressMsg;
    private ProgressBar progressBar;

    private LinearLayout cardStaged, stagedEntriesBox;
    private TextView tvStagedSummary;
    private Button btnReboot, btnClear;

    private EditText etRepo, etMirror;
    private Button btnCheckGithub, btnPickLocal;
    private TextView tvReleaseInfo;
    private LinearLayout releaseAssetsBox;

    private final Runnable pollTask = new Runnable() {
        @Override
        public void run() {
            refreshHardwareDashboard();
            refreshDaemonStatus();
            ui.postDelayed(this, 1800);
        }
    };

    private void initMaterial3Colors() {
        boolean dark = (getResources().getConfiguration().uiMode & Configuration.UI_MODE_NIGHT_MASK)
                == Configuration.UI_MODE_NIGHT_YES;
        if (dark) {
            colBg = getColor(android.R.color.system_neutral1_900);
            colSurface = getColor(android.R.color.system_neutral1_800);
            colSurfaceVar = getColor(android.R.color.system_neutral1_700);
            colOnSurface = getColor(android.R.color.system_neutral1_50);
            colOnSurfaceVar = getColor(android.R.color.system_neutral1_300);
            colPrimary = getColor(android.R.color.system_accent1_200);
            colOnPrimary = getColor(android.R.color.system_accent1_900);
            colTonal = getColor(android.R.color.system_accent2_700);
            colOnTonal = getColor(android.R.color.system_accent2_100);
            colAccentGreen = 0xFF81C784;
            colAccentWarn = 0xFFFFD54F;
            colError = 0xFFF2B8B5;
        } else {
            colBg = getColor(android.R.color.system_neutral1_50);
            colSurface = getColor(android.R.color.system_neutral1_0);
            colSurfaceVar = getColor(android.R.color.system_neutral1_100);
            colOnSurface = getColor(android.R.color.system_neutral1_900);
            colOnSurfaceVar = getColor(android.R.color.system_neutral1_600);
            colPrimary = getColor(android.R.color.system_accent1_600);
            colOnPrimary = getColor(android.R.color.system_neutral1_0);
            colTonal = getColor(android.R.color.system_accent2_100);
            colOnTonal = getColor(android.R.color.system_accent2_800);
            colAccentGreen = 0xFF1B873F;
            colAccentWarn = 0xFFB26A00;
            colError = 0xFFB3261E;
        }
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        initMaterial3Colors();
        prefs = getSharedPreferences(PREFS, MODE_PRIVATE);
        buildUi();
        refreshHardwareDashboard();
        refreshDaemonStatus();
    }

    @Override
    protected void onResume() {
        super.onResume();
        wakeDaemonOnDemand(false);
        ui.removeCallbacks(pollTask);
        ui.postDelayed(pollTask, 250);
    }

    @Override
    protected void onStop() {
        super.onStop();
        ui.removeCallbacks(pollTask);
        if (!transferring && !isChangingConfigurations()) {
            shutdownDaemonAsync();
        }
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        ui.removeCallbacks(pollTask);
        if (!transferring && !isChangingConfigurations()) {
            shutdownDaemonAsync();
        }
        bg.shutdown();
        pollBg.shutdown();
    }

    private String getSystemProp(String key, String defVal) {
        try {
            Class<?> sp = Class.forName("android.os.SystemProperties");
            String v = (String) sp.getMethod("get", String.class, String.class).invoke(null, key, defVal);
            if (v != null && !v.isEmpty()) return v;
        } catch (Throwable ignored) {}
        return defVal;
    }

    private void setSystemProp(String key, String val) {
        try {
            Class<?> sp = Class.forName("android.os.SystemProperties");
            sp.getMethod("set", String.class, String.class).invoke(null, key, val);
            return;
        } catch (Throwable ignored) {}
        try {
            Process p = new ProcessBuilder("/system/bin/setprop", key, val).start();
            p.waitFor();
        } catch (Throwable ignored) {}
    }

    private void triggerInitStartDaemon() {
        // Trigger init: on property:redrix.ota.active=1 -> start vendor.redrix.otad
        setSystemProp("redrix.ota.active", "1");
    }

    private boolean ensureDaemonReadySync() {
        try {
            httpGetString(DAEMON_BASE + "/api/status", 1200);
            return true;
        } catch (Exception ignored) {}
        triggerInitStartDaemon();
        for (int i = 0; i < 20; i++) {
            try { Thread.sleep(100); } catch (InterruptedException ignored) {}
            try {
                httpGetString(DAEMON_BASE + "/api/status", 1200);
                return true;
            } catch (Exception ignored) {}
        }
        return false;
    }

    private void wakeDaemonOnDemand(boolean showMsg) {
        if (daemonWaking) return;
        daemonWaking = true;
        pollBg.execute(() -> {
            try {
                if (showMsg) {
                    ui.post(() -> {
                        tvDaemonState.setText("状态：正在按需唤醒 redrix_otad 引擎...");
                        tvDaemonState.setTextColor(0xFF38BDF8);
                    });
                }
                ensureDaemonReadySync();
            } finally {
                daemonWaking = false;
            }
            refreshDaemonStatus();
        });
    }

    private void shutdownDaemonAsync() {
        new Thread(() -> {
            try {
                httpPostEmpty(DAEMON_BASE + "/api/shutdown");
            } catch (Exception ignored) {}
        }).start();
    }

    private int dp(int v) {
        return (int) TypedValue.applyDimension(
                TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics());
    }

    private GradientDrawable roundBg(int fillColor, int strokeColor, int radiusDp) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fillColor);
        d.setCornerRadius(dp(radiusDp));
        if (strokeColor != 0) d.setStroke(dp(1), strokeColor);
        return d;
    }

    private Drawable rippleBg(int fillColor, int fgColor, int radiusDp) {
        int rippleColor = (fgColor & 0x00FFFFFF) | 0x38000000;
        GradientDrawable content = roundBg(fillColor, 0, radiusDp);
        GradientDrawable mask = roundBg(Color.WHITE, 0, radiusDp);
        return new RippleDrawable(ColorStateList.valueOf(rippleColor), content, mask);
    }

    private LinearLayout makeCard(LinearLayout parent, String title) {
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setBackground(roundBg(colSurface, 0, 22));
        card.setPadding(dp(18), dp(15), dp(18), dp(15));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.bottomMargin = dp(12);
        card.setLayoutParams(lp);

        if (title != null && !title.isEmpty()) {
            TextView tv = new TextView(this);
            tv.setText(title);
            tv.setTextColor(colOnSurface);
            tv.setTextSize(14.5f);
            tv.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
            LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            tlp.bottomMargin = dp(10);
            tv.setLayoutParams(tlp);
            card.addView(tv);
        }

        parent.addView(card);
        return card;
    }

    private TextView makeInfoText(LinearLayout parent, String text, int color) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextColor(color);
        tv.setTextSize(13.5f);
        tv.setLineSpacing(dp(3), 1f);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.bottomMargin = dp(4);
        tv.setLayoutParams(lp);
        parent.addView(tv);
        return tv;
    }

    private EditText makeInput(LinearLayout parent, String hint, String value) {
        EditText et = new EditText(this);
        et.setHint(hint);
        et.setText(value);
        et.setSingleLine(true);
        et.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        et.setTextColor(colOnSurface);
        et.setHintTextColor(colOnSurfaceVar);
        et.setTextSize(14);
        et.setBackground(roundBg(colSurfaceVar, 0, 14));
        et.setPadding(dp(14), dp(10), dp(14), dp(10));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.bottomMargin = dp(10);
        et.setLayoutParams(lp);
        parent.addView(et);
        return et;
    }

    private Button makeButton(String text, int bgColor, int fgColor) {
        Button b = new Button(this);
        b.setText(text);
        b.setAllCaps(false);
        b.setStateListAnimator(null);
        b.setTextColor(fgColor);
        b.setTextSize(14);
        b.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        b.setBackground(rippleBg(bgColor, fgColor, 20));
        b.setPadding(dp(18), dp(10), dp(18), dp(10));
        b.setMinHeight(dp(40));
        return b;
    }

    private LinearLayout makeMetricTile(LinearLayout row, String label, boolean addLeftMargin) {
        LinearLayout tile = new LinearLayout(this);
        tile.setOrientation(LinearLayout.VERTICAL);
        tile.setBackground(roundBg(colSurfaceVar, 0, 18));
        tile.setPadding(dp(16), dp(14), dp(16), dp(14));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        if (addLeftMargin) lp.leftMargin = dp(10);
        tile.setLayoutParams(lp);

        TextView tvLbl = new TextView(this);
        tvLbl.setText(label);
        tvLbl.setTextColor(colOnSurfaceVar);
        tvLbl.setTextSize(12);
        tile.addView(tvLbl);

        row.addView(tile);
        return tile;
    }

    private TextView addMetricBigValue(LinearLayout tile, String initVal, int color) {
        TextView tv = new TextView(this);
        tv.setText(initVal);
        tv.setTextColor(color);
        tv.setTextSize(24);
        tv.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(4);
        tv.setLayoutParams(lp);
        tile.addView(tv);
        return tv;
    }

    private TextView addMetricSubValue(LinearLayout tile, String initSub) {
        TextView tv = new TextView(this);
        tv.setText(initSub);
        tv.setTextColor(colOnSurfaceVar);
        tv.setTextSize(12);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(2);
        tv.setLayoutParams(lp);
        tile.addView(tv);
        return tv;
    }

    private Button makePowerButton(LinearLayout row, String label, String key, boolean addLeftMargin) {
        Button b = makeButton(label, Color.TRANSPARENT, colOnSurfaceVar);
        b.setTextSize(13.5f);
        b.setPadding(dp(8), dp(9), dp(8), dp(9));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        if (addLeftMargin) lp.leftMargin = dp(4);
        b.setLayoutParams(lp);
        b.setOnClickListener(v -> applyPowerMode(key));
        row.addView(b);
        return b;
    }

    private Button makeTouchpadButton(LinearLayout row, String label, String key, boolean addLeftMargin) {
        Button b = makeButton(label, Color.TRANSPARENT, colOnSurfaceVar);
        b.setTextSize(13.5f);
        b.setPadding(dp(8), dp(9), dp(8), dp(9));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        if (addLeftMargin) lp.leftMargin = dp(4);
        b.setLayoutParams(lp);
        b.setOnClickListener(v -> applyTouchpadForce(key));
        row.addView(b);
        return b;
    }

    private Button makePresetButton(LinearLayout row, String label, String key, boolean addLeftMargin) {
        Button b = makeButton(label, Color.TRANSPARENT, colOnSurfaceVar);
        b.setTextSize(13.5f);
        b.setPadding(dp(6), dp(9), dp(6), dp(9));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        if (addLeftMargin) lp.leftMargin = dp(4);
        b.setLayoutParams(lp);
        b.setOnClickListener(v -> applyAudioPreset(key));
        row.addView(b);
        return b;
    }

    private void buildUi() {
        ScrollView sv = new ScrollView(this);
        sv.setBackgroundColor(colBg);
        sv.setFillViewport(true);

        LinearLayout outer = new LinearLayout(this);
        outer.setOrientation(LinearLayout.VERTICAL);
        outer.setGravity(Gravity.CENTER_HORIZONTAL);
        outer.setPadding(dp(16), dp(16), dp(16), dp(20));
        sv.addView(outer);

        int screenW = getResources().getDisplayMetrics().widthPixels;
        boolean wide = screenW >= dp(680);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        int maxW = Math.min(screenW - dp(32), dp(1040));
        root.setLayoutParams(new LinearLayout.LayoutParams(
                Math.max(maxW, dp(320)), LinearLayout.LayoutParams.WRAP_CONTENT));
        outer.addView(root);

        TextView title = new TextView(this);
        title.setText("Redrix 控制中心");
        title.setTextColor(colOnSurface);
        title.setTextSize(24);
        title.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        tlp.bottomMargin = dp(12);
        title.setLayoutParams(tlp);
        root.addView(title);

        // Card 1: Hardware Dashboard (full width)
        LinearLayout cHw = makeCard(root, "硬件状态");
        LinearLayout metricRow = new LinearLayout(this);
        metricRow.setOrientation(LinearLayout.HORIZONTAL);
        metricRow.setLayoutParams(new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        cHw.addView(metricRow);

        LinearLayout tPower = makeMetricTile(metricRow, "实时功率", false);
        tvTilePowerVal = addMetricBigValue(tPower, "- W", colPrimary);
        tvTilePowerSub = addMetricSubValue(tPower, "-");

        LinearLayout tBat = makeMetricTile(metricRow, "电池电量", true);
        tvTileBatVal = addMetricBigValue(tBat, "-%", colAccentGreen);
        tvTileBatSub = addMetricSubValue(tBat, "- V · - mAh");

        LinearLayout tDisp = makeMetricTile(metricRow, "屏幕与温控", true);
        tvTileDispVal = addMetricBigValue(tDisp, "60 Hz", colOnSurface);
        tvTileDispSub = addMetricSubValue(tDisp, "温控正常");

        tvHwMemMode = makeInfoText(cHw, "内存：- · 调度：-", colOnSurfaceVar);
        LinearLayout.LayoutParams mlp = (LinearLayout.LayoutParams) tvHwMemMode.getLayoutParams();
        mlp.topMargin = dp(10);
        tvHwMemMode.setLayoutParams(mlp);

        LinearLayout hwBtns = new LinearLayout(this);
        hwBtns.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams hblp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        hblp.topMargin = dp(8);
        hwBtns.setLayoutParams(hblp);

        Button btnBatSettings = makeButton("电池与充电", colTonal, colOnTonal);
        btnBatSettings.setOnClickListener(v -> openSettingsAction(Intent.ACTION_POWER_USAGE_SUMMARY));
        hwBtns.addView(btnBatSettings);

        Button btnSaverSettings = makeButton("省电模式", colTonal, colOnTonal);
        LinearLayout.LayoutParams bslp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        bslp.leftMargin = dp(8);
        btnSaverSettings.setLayoutParams(bslp);
        btnSaverSettings.setOnClickListener(v -> openSettingsAction(Settings.ACTION_BATTERY_SAVER_SETTINGS));
        hwBtns.addView(btnSaverSettings);

        Button btnDispSettings = makeButton("显示与亮度", colTonal, colOnTonal);
        LinearLayout.LayoutParams bdlp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        bdlp.leftMargin = dp(8);
        btnDispSettings.setLayoutParams(bdlp);
        btnDispSettings.setOnClickListener(v -> openSettingsAction(Settings.ACTION_DISPLAY_SETTINGS));
        hwBtns.addView(btnDispSettings);
        cHw.addView(hwBtns);

        // Middle Bento Row: Power Mode + B&O Speaker Sound Profile (2-column on desktop)
        LinearLayout bentoParent = root;
        if (wide) {
            LinearLayout bentoRow = new LinearLayout(this);
            bentoRow.setOrientation(LinearLayout.HORIZONTAL);
            bentoRow.setLayoutParams(new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
            root.addView(bentoRow);
            bentoParent = bentoRow;
        }

        // Card 2A: CPU Power Mode
        LinearLayout cPower = makeCard(bentoParent, "调度模式");
        if (wide) {
            LinearLayout.LayoutParams clp2 = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f);
            clp2.bottomMargin = dp(12);
            clp2.rightMargin = dp(6);
            cPower.setLayoutParams(clp2);
        }
        LinearLayout powerRow = new LinearLayout(this);
        powerRow.setOrientation(LinearLayout.HORIZONTAL);
        powerRow.setBackground(roundBg(colSurfaceVar, 0, 22));
        powerRow.setPadding(dp(4), dp(4), dp(4), dp(4));
        powerRow.setLayoutParams(new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        cPower.addView(powerRow);

        btnPowerSave = makePowerButton(powerRow, "省电", "powersave", false);
        btnPowerBalanced = makePowerButton(powerRow, "平衡", "balanced", true);
        btnPowerPerf = makePowerButton(powerRow, "性能", "performance", true);

        currentPowerMode = getSystemProp("persist.redrix.power.mode",
                prefs.getString(KEY_POWER_MODE, "balanced"));
        updatePowerModeButtons();

        // Card 2B: B&O Speaker Sound Profile
        LinearLayout cAudio = makeCard(bentoParent, "扬声器音效");
        if (wide) {
            LinearLayout.LayoutParams clp3 = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1.35f);
            clp3.bottomMargin = dp(12);
            clp3.leftMargin = dp(6);
            cAudio.setLayoutParams(clp3);
        }
        LinearLayout audioRow = new LinearLayout(this);
        audioRow.setOrientation(LinearLayout.HORIZONTAL);
        audioRow.setBackground(roundBg(colSurfaceVar, 0, 22));
        audioRow.setPadding(dp(4), dp(4), dp(4), dp(4));
        audioRow.setLayoutParams(new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        cAudio.addView(audioRow);

        btnAudioBalanced = makePresetButton(audioRow, "均衡通透", "balanced", false);
        btnAudioStock = makePresetButton(audioRow, "原厂 B&O", "stock", true);
        btnAudioVocal = makePresetButton(audioRow, "人声清晰", "vocal", true);
        btnAudioCinema = makePresetButton(audioRow, "电影澎湃", "cinema", true);

        currentAudioPreset = getSystemProp("persist.redrix.audio.preset",
                prefs.getString(KEY_AUDIO_PRESET, "balanced"));
        updateAudioPresetButtons();

        // Second Bento Row: Haptic Touchpad Force + BOE0A76 Hardware Display Color (2-column on desktop)
        LinearLayout bentoParent2 = root;
        if (wide) {
            LinearLayout bentoRow2 = new LinearLayout(this);
            bentoRow2.setOrientation(LinearLayout.HORIZONTAL);
            bentoRow2.setLayoutParams(new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
            root.addView(bentoRow2);
            bentoParent2 = bentoRow2;
        }

        // Card 2C: Haptic Touchpad Force Preset
        LinearLayout cTouchpad = makeCard(bentoParent2, "触控板力度（重启生效）");
        if (wide) {
            LinearLayout.LayoutParams clp4 = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f);
            clp4.bottomMargin = dp(12);
            clp4.rightMargin = dp(6);
            cTouchpad.setLayoutParams(clp4);
        }
        LinearLayout tpRow = new LinearLayout(this);
        tpRow.setOrientation(LinearLayout.HORIZONTAL);
        tpRow.setBackground(roundBg(colSurfaceVar, 0, 22));
        tpRow.setPadding(dp(4), dp(4), dp(4), dp(4));
        tpRow.setLayoutParams(new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        cTouchpad.addView(tpRow);

        btnTpLight = makeTouchpadButton(tpRow, "轻脆", "light", false);
        btnTpNormal = makeTouchpadButton(tpRow, "标准", "normal", true);
        btnTpFirm = makeTouchpadButton(tpRow, "沉稳", "firm", true);

        currentTouchpadForce = getSystemProp("persist.redrix.touchpad.force",
                prefs.getString(KEY_TOUCHPAD_FORCE, "light"));
        updateTouchpadButtons();

        // Card 2D: BOE0A76 Hardware CTM Display Color Preset
        LinearLayout cColor = makeCard(bentoParent2, "屏幕色彩");
        if (wide) {
            LinearLayout.LayoutParams clp5 = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1.35f);
            clp5.bottomMargin = dp(12);
            clp5.leftMargin = dp(6);
            cColor.setLayoutParams(clp5);
        }
        LinearLayout colorRow = new LinearLayout(this);
        colorRow.setOrientation(LinearLayout.HORIZONTAL);
        colorRow.setBackground(roundBg(colSurfaceVar, 0, 22));
        colorRow.setPadding(dp(4), dp(4), dp(4), dp(4));
        colorRow.setLayoutParams(new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        cColor.addView(colorRow);

        btnColorSrgb = makeColorButton(colorRow, "原彩", "srgb", false);
        btnColorVivid = makeColorButton(colorRow, "通透", "vivid", true);
        btnColorWarm = makeColorButton(colorRow, "暖白", "warm", true);
        btnColorCinema = makeColorButton(colorRow, "影院", "cinema", true);

        currentDisplayColor = getSystemProp("persist.redrix.display.color",
                prefs.getString(KEY_DISPLAY_COLOR, "srgb"));
        updateDisplayColorButtons();

        // Card 3: Staged OTA ready to install (auto-visible only when an update is ready)
        cardStaged = makeCard(root, "更新已就绪");
        cardStaged.setVisibility(View.GONE);
        tvStagedSummary = makeInfoText(cardStaged, "", colAccentGreen);
        stagedEntriesBox = new LinearLayout(this);
        stagedEntriesBox.setOrientation(LinearLayout.VERTICAL);
        cardStaged.addView(stagedEntriesBox);

        LinearLayout stagedBtns = new LinearLayout(this);
        stagedBtns.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams sblp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        sblp.topMargin = dp(12);
        stagedBtns.setLayoutParams(sblp);

        btnReboot = makeButton("立即重启安装", colPrimary, colOnPrimary);
        btnReboot.setOnClickListener(v -> confirmAndReboot());
        stagedBtns.addView(btnReboot);

        btnClear = makeButton("取消", colTonal, colOnTonal);
        LinearLayout.LayoutParams clp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        clp.leftMargin = dp(10);
        btnClear.setLayoutParams(clp);
        btnClear.setOnClickListener(v -> clearStaged());
        stagedBtns.addView(btnClear);
        cardStaged.addView(stagedBtns);

        // Card 4: Compact Collapsible System Update Menu
        LinearLayout cUpdate = makeCard(root, null);
        LinearLayout updTopRow = new LinearLayout(this);
        updTopRow.setOrientation(LinearLayout.HORIZONTAL);
        updTopRow.setGravity(Gravity.CENTER_VERTICAL);
        updTopRow.setLayoutParams(new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        cUpdate.addView(updTopRow);

        LinearLayout updTitleCol = new LinearLayout(this);
        updTitleCol.setOrientation(LinearLayout.VERTICAL);
        updTitleCol.setLayoutParams(new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        updTopRow.addView(updTitleCol);

        TextView tvUpdTitle = new TextView(this);
        tvUpdTitle.setText("系统更新");
        tvUpdTitle.setTextColor(colOnSurface);
        tvUpdTitle.setTextSize(15);
        tvUpdTitle.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        updTitleCol.addView(tvUpdTitle);

        tvUpdateSummary = new TextView(this);
        tvUpdateSummary.setText("检查新版本与本地更新");
        tvUpdateSummary.setTextColor(colOnSurfaceVar);
        tvUpdateSummary.setTextSize(12.5f);
        updTitleCol.addView(tvUpdateSummary);

        btnCheckGithub = makeButton("检查新版本", colPrimary, colOnPrimary);
        btnCheckGithub.setOnClickListener(v -> {
            setUpdatePanelExpanded(true);
            checkGithubRelease();
        });
        updTopRow.addView(btnCheckGithub);

        btnToggleUpdate = makeButton("展开", colTonal, colOnTonal);
        LinearLayout.LayoutParams tglp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        tglp.leftMargin = dp(8);
        btnToggleUpdate.setLayoutParams(tglp);
        btnToggleUpdate.setOnClickListener(v -> setUpdatePanelExpanded(updateDetailBox.getVisibility() != View.VISIBLE));
        updTopRow.addView(btnToggleUpdate);

        // Collapsible update details (collapsed by default)
        updateDetailBox = new LinearLayout(this);
        updateDetailBox.setOrientation(LinearLayout.VERTICAL);
        updateDetailBox.setVisibility(View.GONE);
        LinearLayout.LayoutParams udlp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        udlp.topMargin = dp(14);
        updateDetailBox.setLayoutParams(udlp);
        cUpdate.addView(updateDetailBox);

        tvReleaseInfo = makeInfoText(updateDetailBox, "", colOnSurfaceVar);
        releaseAssetsBox = new LinearLayout(this);
        releaseAssetsBox.setOrientation(LinearLayout.VERTICAL);
        updateDetailBox.addView(releaseAssetsBox);

        tvDaemonState = makeInfoText(updateDetailBox, "", colOnSurfaceVar);
        LinearLayout.LayoutParams dslp = (LinearLayout.LayoutParams) tvDaemonState.getLayoutParams();
        dslp.topMargin = dp(10);
        tvDaemonState.setLayoutParams(dslp);
        tvFingerprint = makeInfoText(updateDetailBox, "系统版本：-", colOnSurfaceVar);
        tvLastResult = makeInfoText(updateDetailBox, "上次安装：-", colOnSurfaceVar);
        tvProgressMsg = makeInfoText(updateDetailBox, "", colOnSurfaceVar);

        progressBar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        progressBar.setMax(100);
        progressBar.setProgress(0);
        LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(8));
        plp.topMargin = dp(4);
        plp.bottomMargin = dp(12);
        progressBar.setLayoutParams(plp);
        updateDetailBox.addView(progressBar);

        makeInfoText(updateDetailBox, "更新源仓库", colOnSurfaceVar);
        etRepo = makeInput(updateDetailBox, DEFAULT_REPO, prefs.getString(KEY_REPO, DEFAULT_REPO));
        makeInfoText(updateDetailBox, "镜像前缀（可选）", colOnSurfaceVar);
        etMirror = makeInput(updateDetailBox, "留空直连，例如 https://ghfast.top/", prefs.getString(KEY_MIRROR, ""));

        btnPickLocal = makeButton("选择本地 .gota 文件", colTonal, colOnTonal);
        btnPickLocal.setOnClickListener(v -> pickLocalGota());
        updateDetailBox.addView(btnPickLocal);

        setContentView(sv);
    }

    private void setUpdatePanelExpanded(boolean expand) {
        updateDetailBox.setVisibility(expand ? View.VISIBLE : View.GONE);
        btnToggleUpdate.setText(expand ? "收起" : "展开");
    }

    private void updatePowerModeButtons() {
        Button[] btns = {btnPowerSave, btnPowerBalanced, btnPowerPerf};
        String[] keys = {"powersave", "balanced", "performance"};
        for (int i = 0; i < btns.length; i++) {
            boolean active = keys[i].equals(currentPowerMode);
            int fg = active ? colOnPrimary : colOnSurfaceVar;
            btns[i].setBackground(rippleBg(active ? colPrimary : Color.TRANSPARENT, fg, 18));
            btns[i].setTextColor(fg);
        }
    }

    private void applyPowerMode(String key) {
        if (key.equals(currentPowerMode)) return;
        currentPowerMode = key;
        prefs.edit().putString(KEY_POWER_MODE, key).apply();
        updatePowerModeButtons();
        refreshHardwareDashboard();
        bg.execute(() -> {
            setSystemProp("persist.redrix.power.mode", key);
            RedrixWidgetProvider.refreshAllWidgets(getApplicationContext());
        });
    }

    private void updateTouchpadButtons() {
        Button[] btns = {btnTpLight, btnTpNormal, btnTpFirm};
        String[] keys = {"light", "normal", "firm"};
        for (int i = 0; i < btns.length; i++) {
            boolean active = keys[i].equals(currentTouchpadForce);
            int fg = active ? colOnPrimary : colOnSurfaceVar;
            btns[i].setBackground(rippleBg(active ? colPrimary : Color.TRANSPARENT, fg, 18));
            btns[i].setTextColor(fg);
        }
    }

    private void applyTouchpadForce(String key) {
        if (key.equals(currentTouchpadForce)) return;
        currentTouchpadForce = key;
        prefs.edit().putString(KEY_TOUCHPAD_FORCE, key).apply();
        updateTouchpadButtons();
        bg.execute(() -> setSystemProp("persist.redrix.touchpad.force", key));
    }

    private Button makeColorButton(LinearLayout row, String label, String key, boolean leftGap) {
        Button b = new Button(this);
        b.setText(label);
        b.setAllCaps(false);
        b.setTextSize(13f);
        b.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        b.setPadding(dp(4), dp(9), dp(4), dp(9));
        b.setMinHeight(0);
        b.setMinimumHeight(0);
        b.setStateListAnimator(null);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        if (leftGap) lp.leftMargin = dp(4);
        b.setLayoutParams(lp);
        b.setOnClickListener(v -> applyDisplayColor(key));
        row.addView(b);
        return b;
    }

    private void updateDisplayColorButtons() {
        Button[] btns = {btnColorSrgb, btnColorVivid, btnColorWarm, btnColorCinema};
        String[] keys = {"srgb", "vivid", "warm", "cinema"};
        for (int i = 0; i < btns.length; i++) {
            boolean active = keys[i].equals(currentDisplayColor);
            int fg = active ? colOnPrimary : colOnSurfaceVar;
            btns[i].setBackground(rippleBg(active ? colPrimary : Color.TRANSPARENT, fg, 20));
            btns[i].setTextColor(fg);
        }
    }

    private void applyDisplayColor(String key) {
        if (key.equals(currentDisplayColor)) return;
        currentDisplayColor = key;
        prefs.edit().putString(KEY_DISPLAY_COLOR, key).apply();
        updateDisplayColorButtons();
        bg.execute(() -> setSystemProp("persist.redrix.display.color", key));
    }

    private void updateAudioPresetButtons() {
        Button[] btns = {btnAudioBalanced, btnAudioStock, btnAudioVocal, btnAudioCinema};
        String[] keys = {"balanced", "stock", "vocal", "cinema"};
        for (int i = 0; i < btns.length; i++) {
            boolean active = keys[i].equals(currentAudioPreset);
            int fg = active ? colOnPrimary : colOnSurfaceVar;
            btns[i].setBackground(rippleBg(active ? colPrimary : Color.TRANSPARENT, fg, 20));
            btns[i].setTextColor(fg);
        }
    }

    private void applyAudioPreset(String key) {
        if (key.equals(currentAudioPreset)) return;
        currentAudioPreset = key;
        prefs.edit().putString(KEY_AUDIO_PRESET, key).apply();
        updateAudioPresetButtons();
        bg.execute(() -> setSystemProp("persist.redrix.audio.preset", key));
    }

    private void openSettingsAction(String action) {
        try {
            startActivity(new Intent(action));
        } catch (Throwable t) {
            try {
                startActivity(new Intent(Settings.ACTION_SETTINGS));
            } catch (Throwable ignored) {}
        }
    }

    private void refreshHardwareDashboard() {
        try {
            Intent bat = registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
            BatteryManager bm = (BatteryManager) getSystemService(Context.BATTERY_SERVICE);
            int level = -1, scale = 100, voltageMv = 0, status = BatteryManager.BATTERY_STATUS_UNKNOWN;
            if (bat != null) {
                level = bat.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
                scale = bat.getIntExtra(BatteryManager.EXTRA_SCALE, 100);
                voltageMv = bat.getIntExtra(BatteryManager.EXTRA_VOLTAGE, 0);
                status = bat.getIntExtra(BatteryManager.EXTRA_STATUS, BatteryManager.BATTERY_STATUS_UNKNOWN);
            }
            int pct = (level >= 0 && scale > 0) ? (level * 100 / scale) : -1;
            String stLabel;
            int powerColor = colPrimary;
            if (status == BatteryManager.BATTERY_STATUS_CHARGING) {
                stLabel = "充电中";
                powerColor = colAccentGreen;
            } else if (status == BatteryManager.BATTERY_STATUS_FULL) {
                stLabel = "已充满";
                powerColor = colAccentGreen;
            } else if (status == BatteryManager.BATTERY_STATUS_NOT_CHARGING) {
                stLabel = "80% 护电池暂停";
                powerColor = colAccentWarn;
            } else {
                stLabel = "放电中";
            }

            String wattsStr = "- W";
            String powerSub = stLabel;
            String batSub = (voltageMv > 0 ? String.format(Locale.US, "%.2f V", voltageMv / 1000.0) : "- V");
            if (bm != null) {
                int curRaw = bm.getIntProperty(BatteryManager.BATTERY_PROPERTY_CURRENT_NOW);
                int counterUah = bm.getIntProperty(BatteryManager.BATTERY_PROPERTY_CHARGE_COUNTER);
                if (curRaw != Integer.MIN_VALUE && curRaw != 0 && voltageMv > 0) {
                    double amps = Math.abs(curRaw) > 20000
                            ? (Math.abs((double) curRaw) / 1_000_000.0)
                            : (Math.abs((double) curRaw) / 1_000.0);
                    double watts = amps * (voltageMv / 1000.0);
                    wattsStr = String.format(Locale.US, "%.1f W", watts);
                    if (status != BatteryManager.BATTERY_STATUS_CHARGING
                            && status != BatteryManager.BATTERY_STATUS_FULL
                            && status != BatteryManager.BATTERY_STATUS_NOT_CHARGING
                            && counterUah > 0 && amps > 0.05) {
                        double hrs = (counterUah / 1_000_000.0) / amps;
                        if (hrs >= 1.0) {
                            powerSub = String.format(Locale.US, "约 %.1f 小时", hrs);
                        } else {
                            powerSub = String.format(Locale.US, "约 %d 分钟", Math.max(1, (int) Math.round(hrs * 60.0)));
                        }
                    }
                }
                if (counterUah > 0 && pct >= 5) {
                    double estFullMah = (counterUah / 1000.0) / (pct / 100.0);
                    int healthPct = (int) Math.min(100, Math.round(estFullMah / 6500.0 * 100.0));
                    batSub = String.format(Locale.US, "健康度 %d%% · %.2f V", healthPct, voltageMv / 1000.0);
                } else if (counterUah > 0) {
                    batSub += String.format(Locale.US, " · %d mAh", counterUah / 1000);
                }
            }
            tvTilePowerVal.setText(wattsStr);
            tvTilePowerVal.setTextColor(powerColor);
            tvTilePowerSub.setText(powerSub);

            tvTileBatVal.setText(pct >= 0 ? (pct + "%") : "-%");
            tvTileBatVal.setTextColor(pct >= 0 && pct <= 20 ? colError : colAccentGreen);
            tvTileBatSub.setText(batSub);
            RedrixWidgetProvider.refreshAllWidgets(getApplicationContext());

            float hz = 60.0f;
            Display disp = getDisplay();
            if (disp != null) {
                hz = disp.getRefreshRate();
            }
            PowerManager pm = (PowerManager) getSystemService(Context.POWER_SERVICE);
            boolean saver = pm != null && pm.isPowerSaveMode();
            String thermal = "温控正常";
            if (pm != null) {
                int th = pm.getCurrentThermalStatus();
                if (th >= PowerManager.THERMAL_STATUS_SEVERE) {
                    thermal = "温度偏高";
                } else if (th >= PowerManager.THERMAL_STATUS_MODERATE) {
                    thermal = "温热";
                } else if (th >= PowerManager.THERMAL_STATUS_LIGHT) {
                    thermal = "微温";
                }
            }
            tvTileDispVal.setText(String.format(Locale.US, "%.0f Hz", hz));
            tvTileDispSub.setText(lastCpuTempC > 0
                    ? String.format(Locale.US, "%d°C · %s", lastCpuTempC, thermal)
                    : thermal);

            String memStr = "";
            ActivityManager am = (ActivityManager) getSystemService(Context.ACTIVITY_SERVICE);
            if (am != null) {
                ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
                am.getMemoryInfo(mi);
                double totalGb = mi.totalMem / 1073741824.0;
                double usedGb = (mi.totalMem - mi.availMem) / 1073741824.0;
                memStr = String.format(Locale.US, "内存：%.1f / %.1f GB · ", usedGb, totalGb);
            }
            String modeStr;
            if (saver || "powersave".equals(currentPowerMode)) {
                modeStr = "省电（8核 E 核）";
            } else if ("performance".equals(currentPowerMode)) {
                modeStr = "性能";
            } else {
                modeStr = "平衡";
            }
            tvHwMemMode.setText(memStr + "调度：" + modeStr);
        } catch (Throwable ignored) {}
    }

    private void refreshDaemonStatus() {
        pollBg.execute(() -> {
            try {
                String body = httpGetString(DAEMON_BASE + "/api/status", 3000);
                JSONObject d = new JSONObject(body);
                ui.post(() -> applyStatusJson(d));
            } catch (Exception e) {
                android.util.Log.e("RedrixUpdater", "refreshDaemonStatus failed", e);
                final String err = e.getClass().getSimpleName() + ": " + e.getMessage();
                ui.post(() -> {
                    if (!transferring) {
                        tvDaemonState.setText("状态：未连接到本地 OTA 引擎 [" + err + "]");
                        tvDaemonState.setTextColor(0xFFEF4444);
                    }
                });
            }
        });
    }

    private void applyStatusJson(JSONObject d) {
        int cpuTemp = d.optInt("cpu_temp_c", -1);
        if (cpuTemp > 0) {
            lastCpuTempC = cpuTemp;
            refreshHardwareDashboard();
        }
        tvFingerprint.setText("系统版本：" + d.optString("fingerprint", "-"));
        JSONObject lr = d.optJSONObject("last_result");
        if (lr != null && lr.optBoolean("present", false)) {
            lastInstalledBuild = lr.optString("build_id", "");
            tvLastResult.setText("上次安装：" + lr.optString("status") + " · " + lastInstalledBuild
                    + " (" + lr.optString("message") + ")");
        } else {
            tvLastResult.setText("上次安装：尚无 OTA 安装记录");
        }

        if (!transferring) {
            String st = d.optString("state", "idle");
            String msg = d.optString("message", "");
            long done = d.optLong("bytes_done", 0);
            long total = d.optLong("bytes_total", 0);
            tvDaemonState.setText("状态：[" + st + "] " + msg);
            if ("ready".equals(st)) tvDaemonState.setTextColor(0xFF22C55E);
            else if ("error".equals(st)) tvDaemonState.setTextColor(0xFFEF4444);
            else tvDaemonState.setTextColor(0xFF38BDF8);
            int pct = total > 0 ? (int) Math.min(100, done * 100 / total) : ("ready".equals(st) ? 100 : 0);
            progressBar.setProgress(pct);
            tvProgressMsg.setText(total > 0 ? String.format(Locale.US, "%.1f / %.1f MiB (%d%%)",
                    done / 1048576.0, total / 1048576.0, pct) : "");
        }

        JSONObject staged = d.optJSONObject("staged");
        if (staged != null && staged.optBoolean("present", false)) {
            cardStaged.setVisibility(View.VISIBLE);
            tvStagedSummary.setText(String.format(Locale.US,
                    "Build ID：%s\n说明：%s\n有效载荷：%.2f MiB",
                    staged.optString("build_id"),
                    staged.optString("description"),
                    staged.optLong("payload_bytes") / 1048576.0));
            stagedEntriesBox.removeAllViews();
            JSONArray arr = staged.optJSONArray("entries");
            if (arr != null) {
                for (int i = 0; i < arr.length(); i++) {
                    JSONObject e = arr.optJSONObject(i);
                    if (e == null) continue;
                    makeInfoText(stagedEntriesBox, String.format(Locale.US,
                            "• [%s] %s (%.2f MiB, %s)",
                            e.optString("type"), e.optString("name"),
                            e.optLong("raw_size") / 1048576.0, e.optString("comp")), 0xFFCBD5E1);
                }
            }
        } else {
            cardStaged.setVisibility(View.GONE);
        }
    }

    private void checkGithubRelease() {
        String repo = etRepo.getText().toString().trim();
        if (repo.isEmpty()) repo = DEFAULT_REPO;
        String mirror = etMirror.getText().toString().trim();
        if (repo.startsWith("https://github.com/")) {
            repo = repo.substring("https://github.com/".length());
        }
        while (repo.endsWith("/")) repo = repo.substring(0, repo.length() - 1);
        if (!repo.contains("/")) {
            toast("请输入正确的 GitHub 仓库，格式：owner/repo");
            return;
        }
        prefs.edit().putString(KEY_REPO, repo).putString(KEY_MIRROR, mirror).apply();

        final String finalRepo = repo;
        final String finalMirror = mirror;
        final String pref = finalMirror.isEmpty() ? "" : (finalMirror.endsWith("/") ? finalMirror : (finalMirror + "/"));
        btnCheckGithub.setEnabled(false);
        tvReleaseInfo.setText("正在检查新版本...");
        tvReleaseInfo.setTextColor(colPrimary);
        releaseAssetsBox.removeAllViews();

        bg.execute(() -> {
            // Primary path: fetch releases/latest/download/manifest.json (zero GitHub API 403 rate limit!)
            try {
                String manifestUrl = pref + "https://github.com/" + finalRepo + "/releases/latest/download/manifest.json";
                HttpURLConnection c = openDownloadUrl(manifestUrl);
                String body;
                try (InputStream in = c.getInputStream()) {
                    body = readAll(in);
                } finally {
                    c.disconnect();
                }
                JSONObject m = new JSONObject(body);
                String tag = m.optString("build_id", "");
                String desc = m.optString("description", "");
                String builtAt = m.optString("built_at_utc", "");
                JSONArray pkgs = m.optJSONArray("packages");

                ui.post(() -> {
                    btnCheckGithub.setEnabled(true);
                    boolean isSame = !lastInstalledBuild.isEmpty() && (lastInstalledBuild.equals(tag) || lastInstalledBuild.equals(tag + "-delta"));
                    String statusTag = isSame ? "（已是最新）" : "（发现新版本）";
                    tvUpdateSummary.setText("最新：" + tag + " " + statusTag);
                    tvReleaseInfo.setText("最新版本：" + tag + " " + statusTag + "\n构建时间：" + builtAt + (desc.isEmpty() ? "" : ("\n说明：" + desc)));
                    tvReleaseInfo.setTextColor(isSame ? 0xFF94A3B8 : 0xFF86EFAC);

                    releaseAssetsBox.removeAllViews();
                    if (pkgs == null || pkgs.length() == 0) {
                        makeInfoText(releaseAssetsBox, "未在 manifest.json 中找到 .gota 更新包。", 0xFFF59E0B);
                        return;
                    }
                    for (int i = 0; i < pkgs.length(); i++) {
                        JSONObject p = pkgs.optJSONObject(i);
                        if (p == null) continue;
                        String pname = p.optString("name");
                        long psize = p.optLong("size");
                        String dlUrl = pref + "https://github.com/" + finalRepo + "/releases/download/" + tag + "/" + pname;
                        addAssetRow(pname, psize, Collections.singletonList(dlUrl), Collections.singletonList(pname));
                    }
                });
                return;
            } catch (Exception ignored) {
                // Fall back to GitHub REST API only if manifest.json is missing
            }

            try {
                String apiUrl = "https://api.github.com/repos/" + finalRepo + "/releases/latest";
                String resp = httpGetString(apiUrl, 15000);
                JSONObject rel = new JSONObject(resp);
                String tag = rel.optString("tag_name", "");
                String name = rel.optString("name", tag);
                String pub = rel.optString("published_at", "");
                String body = rel.optString("body", "");
                JSONArray assets = rel.optJSONArray("assets");

                List<JSONObject> gotas = new ArrayList<>();
                Map<String, List<JSONObject>> splitGroups = new LinkedHashMap<>();
                if (assets != null) {
                    for (int i = 0; i < assets.length(); i++) {
                        JSONObject a = assets.optJSONObject(i);
                        if (a == null) continue;
                        String an = a.optString("name");
                        if (an.endsWith(".gota")) {
                            gotas.add(a);
                        } else if (an.matches(".*\\.gota\\.[0-9]{3}$")) {
                            String base = an.substring(0, an.length() - 4);
                            splitGroups.computeIfAbsent(base, k -> new ArrayList<>()).add(a);
                        }
                    }
                }

                ui.post(() -> {
                    btnCheckGithub.setEnabled(true);
                    boolean isSame = !lastInstalledBuild.isEmpty() && lastInstalledBuild.equals(tag);
                    String statusTag = isSame ? "（已是最新）" : "（发现新版本）";
                    tvUpdateSummary.setText("最新：" + tag + " " + statusTag);
                    StringBuilder sb = new StringBuilder();
                    sb.append("最新版本：").append(name).append(" [").append(tag).append("] ").append(statusTag).append("\n");
                    sb.append("发布时间：").append(pub);
                    if (!body.isEmpty()) {
                        String trimmed = body.length() > 500 ? body.substring(0, 500) + "..." : body;
                        sb.append("\n更新说明：\n").append(trimmed);
                    }
                    tvReleaseInfo.setText(sb.toString());
                    tvReleaseInfo.setTextColor(isSame ? 0xFF94A3B8 : 0xFF86EFAC);

                    releaseAssetsBox.removeAllViews();
                    if (gotas.isEmpty() && splitGroups.isEmpty()) {
                        makeInfoText(releaseAssetsBox, "该 Release 中未找到 .gota 更新包。", 0xFFF59E0B);
                        return;
                    }
                    for (JSONObject a : gotas) {
                        String aname = a.optString("name");
                        long asize = a.optLong("size");
                        String dlUrl = pref + a.optString("browser_download_url");
                        addAssetRow(aname, asize, Collections.singletonList(dlUrl), Collections.singletonList(aname));
                    }
                    for (Map.Entry<String, List<JSONObject>> entry : splitGroups.entrySet()) {
                        List<JSONObject> parts = entry.getValue();
                        parts.sort((x, y) -> x.optString("name").compareTo(y.optString("name")));
                        long totalSz = 0;
                        List<String> urls = new ArrayList<>();
                        List<String> names = new ArrayList<>();
                        for (JSONObject p : parts) {
                            totalSz += p.optLong("size");
                            urls.add(pref + p.optString("browser_download_url"));
                            names.add(p.optString("name"));
                        }
                        addAssetRow(entry.getKey() + " [大包自动分卷 ×" + parts.size() + "]", totalSz, urls, names);
                    }
                });
            } catch (Exception e) {
                ui.post(() -> {
                    btnCheckGithub.setEnabled(true);
                    tvReleaseInfo.setText("检查新版本失败：" + e.getMessage() + "\n（可尝试填入镜像前缀如 https://ghfast.top/ 或检查网络）");
                    tvReleaseInfo.setTextColor(0xFFEF4444);
                });
            }
        });
    }

    private void addAssetRow(String label, long sizeBytes, List<String> downloadUrls, List<String> fileNames) {
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setBackground(roundBg(colSurfaceVar, 0, 16));
        box.setPadding(dp(14), dp(12), dp(14), dp(12));
        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        blp.topMargin = dp(8);
        box.setLayoutParams(blp);

        makeInfoText(box, String.format(Locale.US, "%s  (%.2f MiB)", label, sizeBytes / 1048576.0), colOnSurface);

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        rlp.topMargin = dp(8);
        row.setLayoutParams(rlp);

        Button btnInstall = makeButton("下载并更新", colPrimary, colOnPrimary);
        btnInstall.setOnClickListener(v -> streamUrlsToDaemon(label, downloadUrls, sizeBytes));
        row.addView(btnInstall);

        Button btnSave = makeButton("仅下载", colTonal, colOnTonal);
        LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        slp.leftMargin = dp(10);
        btnSave.setLayoutParams(slp);
        btnSave.setOnClickListener(v -> {
            for (int i = 0; i < downloadUrls.size(); i++) {
                downloadOnly(fileNames.get(i), downloadUrls.get(i));
            }
        });
        row.addView(btnSave);

        box.addView(row);
        releaseAssetsBox.addView(box);
    }

    private void downloadOnly(String filename, String url) {
        try {
            DownloadManager dm = (DownloadManager) getSystemService(Context.DOWNLOAD_SERVICE);
            DownloadManager.Request req = new DownloadManager.Request(Uri.parse(url));
            req.setTitle("Googlebook OTA: " + filename);
            req.setDescription("下载完成后可在 App 中选择本地 .gota 手动更新");
            req.setNotificationVisibility(DownloadManager.Request.VISIBILITY_VISIBLE_NOTIFY_COMPLETED);
            req.setDestinationInExternalPublicDir(Environment.DIRECTORY_DOWNLOADS, filename);
            dm.enqueue(req);
            toast("已开始后台下载到 Download/" + filename);
        } catch (Exception e) {
            startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url)));
        }
    }

    private HttpURLConnection openDownloadUrl(String urlStr) throws Exception {
        String cur = urlStr;
        for (int hop = 0; hop < 8; hop++) {
            HttpURLConnection c = (HttpURLConnection) new URL(cur).openConnection();
            c.setInstanceFollowRedirects(false);
            c.setConnectTimeout(20000);
            c.setReadTimeout(60000);
            c.setRequestProperty("User-Agent", "RedrixUpdater/1.2");
            int code = c.getResponseCode();
            if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
                String loc = c.getHeaderField("Location");
                c.disconnect();
                if (loc == null || loc.isEmpty()) throw new Exception("重定向缺少 Location");
                cur = loc;
                continue;
            }
            if (code != 200) {
                c.disconnect();
                throw new Exception("下载服务器返回 HTTP " + code);
            }
            return c;
        }
        throw new Exception("重定向次数过多");
    }

    private void streamUrlsToDaemon(String label, List<String> urls, long expectedTotalSize) {
        if (transferring) {
            toast("已有 OTA 任务正在进行中");
            return;
        }
        transferring = true;
        setButtonsEnabled(false);
        updateTransferUi("正在连接下载源：" + label, 0, expectedTotalSize);

        bg.execute(() -> {
            HttpURLConnection dst = null;
            try {
                if (expectedTotalSize <= 4096) throw new Exception("文件大小无效 (" + expectedTotalSize + ")");
                if (!ensureDaemonReadySync()) throw new Exception("无法唤醒本地 redrix_otad 引擎");

                dst = openStageConnection(expectedTotalSize);
                byte[] buf = new byte[256 * 1024];
                long done = 0;
                long lastUi = 0;
                long t0 = System.currentTimeMillis();
                try (OutputStream out = dst.getOutputStream()) {
                    for (int pi = 0; pi < urls.size(); pi++) {
                        HttpURLConnection src = openDownloadUrl(urls.get(pi));
                        String partTag = urls.size() > 1
                                ? String.format(Locale.US, "在线下载分卷 %d/%d 并写入暂存区", pi + 1, urls.size())
                                : ("在线下载并写入暂存区: " + label);
                        try (InputStream in = new BufferedInputStream(src.getInputStream(), 256 * 1024)) {
                            int n;
                            while ((n = in.read(buf)) != -1) {
                                out.write(buf, 0, n);
                                done += n;
                                long now = System.currentTimeMillis();
                                if (now - lastUi >= 200 || done == expectedTotalSize) {
                                    lastUi = now;
                                    double mbps = (done / 1048576.0) / Math.max(0.05, (now - t0) / 1000.0);
                                    updateTransferUi(String.format(Locale.US, "%s (%.1f MiB/s)", partTag, mbps), done, expectedTotalSize);
                                }
                            }
                        } finally {
                            src.disconnect();
                        }
                    }
                    out.flush();
                }
                updateTransferUi("传输完成，正在等待 SSD 回读 SHA-256 校验...", expectedTotalSize, expectedTotalSize);
                finishStageResponse(dst);
            } catch (Exception e) {
                onTransferError("在线更新失败：" + e.getMessage());
            } finally {
                if (dst != null) dst.disconnect();
            }
        });
    }

    private void pickLocalGota() {
        if (transferring) {
            toast("已有 OTA 任务正在进行中");
            return;
        }
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        startActivityForResult(i, REQ_PICK_GOTA);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == REQ_PICK_GOTA && resultCode == RESULT_OK && data != null && data.getData() != null) {
            streamLocalUriToDaemon(data.getData());
        }
    }

    private void streamLocalUriToDaemon(Uri uri) {
        String name = "local.gota";
        long size = -1;
        try (Cursor c = getContentResolver().query(uri, null, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                int ni = c.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                int si = c.getColumnIndex(OpenableColumns.SIZE);
                if (ni >= 0) name = c.getString(ni);
                if (si >= 0 && !c.isNull(si)) size = c.getLong(si);
            }
        } catch (Exception ignored) {}

        final String fname = name;
        final long fsize = size;
        transferring = true;
        setButtonsEnabled(false);
        updateTransferUi("正在读取本地文件：" + fname, 0, Math.max(0, fsize));

        bg.execute(() -> {
            HttpURLConnection dst = null;
            try (InputStream in = getContentResolver().openInputStream(uri)) {
                if (in == null) throw new Exception("无法打开所选文件");
                long total = fsize;
                if (total <= 0) {
                    try (android.content.res.AssetFileDescriptor afd =
                                 getContentResolver().openAssetFileDescriptor(uri, "r")) {
                        if (afd != null) total = afd.getLength();
                    }
                }
                if (total <= 4096) throw new Exception("所选文件不是有效的 .gota 包");
                if (!ensureDaemonReadySync()) throw new Exception("无法唤醒本地 redrix_otad 引擎");
                dst = openStageConnection(total);
                pipeStream(in, dst, total, "写入本地包到暂存区: " + fname);
                finishStageResponse(dst);
            } catch (Exception e) {
                onTransferError("本地更新失败：" + e.getMessage());
            } finally {
                if (dst != null) dst.disconnect();
            }
        });
    }

    private HttpURLConnection openStageConnection(long contentLength) throws Exception {
        HttpURLConnection dst = (HttpURLConnection) new URL(DAEMON_BASE + "/api/stage").openConnection(Proxy.NO_PROXY);
        dst.setRequestMethod("POST");
        dst.setDoOutput(true);
        dst.setConnectTimeout(10000);
        dst.setReadTimeout(600000);
        dst.setRequestProperty("Content-Type", "application/octet-stream");
        dst.setFixedLengthStreamingMode(contentLength);
        return dst;
    }

    private void pipeStream(InputStream rawIn, HttpURLConnection dst, long total, String label) throws Exception {
        byte[] buf = new byte[256 * 1024];
        long done = 0;
        long lastUi = 0;
        long t0 = System.currentTimeMillis();
        try (InputStream in = new BufferedInputStream(rawIn, 256 * 1024);
             OutputStream out = dst.getOutputStream()) {
            int n;
            while ((n = in.read(buf)) != -1) {
                out.write(buf, 0, n);
                done += n;
                long now = System.currentTimeMillis();
                if (now - lastUi >= 200 || done == total) {
                    lastUi = now;
                    double mbps = (done / 1048576.0) / Math.max(0.05, (now - t0) / 1000.0);
                    String msg = String.format(Locale.US, "%s (%.1f MiB/s)", label, mbps);
                    updateTransferUi(msg, done, total);
                }
            }
            out.flush();
        }
        updateTransferUi("传输完成，正在等待 SSD 回读 SHA-256 校验...", total, total);
    }

    private void finishStageResponse(HttpURLConnection dst) throws Exception {
        int code = dst.getResponseCode();
        InputStream es = (code >= 200 && code < 300) ? dst.getInputStream() : dst.getErrorStream();
        String resp = readAll(es);
        JSONObject j = new JSONObject(resp);
        if (code == 200 && j.optBoolean("ok", false)) {
            String bid = j.optString("build_id", "");
            ui.post(() -> {
                transferring = false;
                setButtonsEnabled(true);
                refreshDaemonStatus();
                new AlertDialog.Builder(this)
                        .setTitle("校验通过，准备安装")
                        .setMessage("更新包 [" + bid + "] 已写入暂存区并通过 SSD 回读 SHA-256 校验。\n\n是否立即重启并在启动引导中自动无损安装？（不会清除任何用户数据）")
                        .setPositiveButton("立即重启安装", (d, w) -> doRebootNow())
                        .setNegativeButton("稍后重启", null)
                        .show();
            });
        } else {
            throw new Exception(j.optString("error", "HTTP " + code));
        }
    }

    private void onTransferError(String msg) {
        ui.post(() -> {
            transferring = false;
            setButtonsEnabled(true);
            tvDaemonState.setText("状态：[error] " + msg);
            tvDaemonState.setTextColor(0xFFEF4444);
            toast(msg);
        });
    }

    private void updateTransferUi(String msg, long done, long total) {
        ui.post(() -> {
            tvDaemonState.setText("状态：" + msg);
            tvDaemonState.setTextColor(0xFF38BDF8);
            int pct = total > 0 ? (int) Math.min(100, done * 100 / total) : 0;
            progressBar.setProgress(pct);
            tvProgressMsg.setText(total > 0
                    ? String.format(Locale.US, "%.1f / %.1f MiB (%d%%)", done / 1048576.0, total / 1048576.0, pct)
                    : "");
        });
    }

    private void setButtonsEnabled(boolean en) {
        btnCheckGithub.setEnabled(en);
        btnPickLocal.setEnabled(en);
        btnReboot.setEnabled(en);
        btnClear.setEnabled(en);
    }

    private void confirmAndReboot() {
        new AlertDialog.Builder(this)
                .setTitle("确认重启安装 OTA")
                .setMessage("设备将立即重启并由 Trampoline 自动校验刷入更新，完成后自动进入系统，所有用户数据保持完整。")
                .setPositiveButton("立即重启", (d, w) -> doRebootNow())
                .setNegativeButton("取消", null)
                .show();
    }

    private void doRebootNow() {
        bg.execute(() -> {
            try {
                if (!ensureDaemonReadySync()) throw new Exception("无法唤醒本地 redrix_otad 引擎");
                String resp = httpPostEmpty(DAEMON_BASE + "/api/reboot");
                JSONObject j = new JSONObject(resp);
                ui.post(() -> {
                    if (j.optBoolean("ok", false)) {
                        tvDaemonState.setText("状态：正在重启进入 Trampoline 自动刷入更新...");
                        tvDaemonState.setTextColor(0xFF22C55E);
                        toast("正在重启安装更新...");
                    } else {
                        toast("重启失败：" + j.optString("error"));
                    }
                });
            } catch (Exception e) {
                ui.post(() -> toast("请求重启失败：" + e.getMessage()));
            }
        });
    }

    private void clearStaged() {
        bg.execute(() -> {
            try {
                httpPostEmpty(DAEMON_BASE + "/api/clear");
                ui.post(() -> {
                    toast("已取消暂存的更新包");
                    refreshDaemonStatus();
                });
            } catch (Exception e) {
                ui.post(() -> toast("取消失败：" + e.getMessage()));
            }
        });
    }

    private static String httpGetString(String urlStr, int timeoutMs) throws Exception {
        URL u = new URL(urlStr);
        boolean isLocal = "127.0.0.1".equals(u.getHost()) || "localhost".equals(u.getHost());
        HttpURLConnection c = (HttpURLConnection) (isLocal ? u.openConnection(Proxy.NO_PROXY) : u.openConnection());
        c.setConnectTimeout(timeoutMs);
        c.setReadTimeout(timeoutMs);
        c.setRequestProperty("User-Agent", "RedrixUpdater/1.0");
        c.setRequestProperty("Accept", "application/vnd.github+json, application/json");
        try {
            int code = c.getResponseCode();
            InputStream is = (code >= 200 && code < 300) ? c.getInputStream() : c.getErrorStream();
            String body = readAll(is);
            if (code < 200 || code >= 300) {
                throw new Exception("HTTP " + code + ": " + body.substring(0, Math.min(180, body.length())));
            }
            return body;
        } finally {
            c.disconnect();
        }
    }

    private static String httpPostEmpty(String urlStr) throws Exception {
        URL u = new URL(urlStr);
        boolean isLocal = "127.0.0.1".equals(u.getHost()) || "localhost".equals(u.getHost());
        HttpURLConnection c = (HttpURLConnection) (isLocal ? u.openConnection(Proxy.NO_PROXY) : u.openConnection());
        c.setRequestMethod("POST");
        c.setDoOutput(true);
        c.setConnectTimeout(8000);
        c.setReadTimeout(15000);
        c.setFixedLengthStreamingMode(0);
        try {
            c.getOutputStream().close();
            int code = c.getResponseCode();
            InputStream is = (code >= 200 && code < 300) ? c.getInputStream() : c.getErrorStream();
            return readAll(is);
        } finally {
            c.disconnect();
        }
    }

    private static String readAll(InputStream is) throws Exception {
        if (is == null) return "";
        ByteArrayOutputStream bos = new ByteArrayOutputStream();
        byte[] buf = new byte[8192];
        int n;
        while ((n = is.read(buf)) != -1) bos.write(buf, 0, n);
        return bos.toString(StandardCharsets.UTF_8.name());
    }

    private void toast(String s) {
        Toast.makeText(this, s, Toast.LENGTH_LONG).show();
    }
}
