package org.churro.redrix.updater;

import android.app.PendingIntent;
import android.appwidget.AppWidgetManager;
import android.appwidget.AppWidgetProvider;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.content.res.Configuration;
import android.os.BatteryManager;
import android.widget.RemoteViews;

import java.util.Locale;

public class RedrixWidgetProvider extends AppWidgetProvider {
    public static final String ACTION_CYCLE_POWER = "org.churro.redrix.updater.ACTION_CYCLE_POWER";
    private static final String PREFS = "redrix_ota_prefs";
    private static final String KEY_POWER_MODE = "power_mode";

    private static String getSystemProp(String key, String defVal) {
        try {
            Class<?> sp = Class.forName("android.os.SystemProperties");
            String v = (String) sp.getMethod("get", String.class, String.class).invoke(null, key, defVal);
            if (v != null && !v.isEmpty()) return v;
        } catch (Throwable ignored) {}
        return defVal;
    }

    private static void setSystemProp(String key, String val) {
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

    @Override
    public void onUpdate(Context context, AppWidgetManager appWidgetManager, int[] appWidgetIds) {
        for (int id : appWidgetIds) {
            updateWidget(context, appWidgetManager, id);
        }
    }

    @Override
    public void onReceive(Context context, Intent intent) {
        super.onReceive(context, intent);
        if (ACTION_CYCLE_POWER.equals(intent.getAction())) {
            SharedPreferences prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
            String cur = getSystemProp("persist.redrix.power.mode", prefs.getString(KEY_POWER_MODE, "balanced"));
            String next;
            if ("powersave".equals(cur)) next = "balanced";
            else if ("balanced".equals(cur)) next = "performance";
            else next = "powersave";
            prefs.edit().putString(KEY_POWER_MODE, next).apply();
            setSystemProp("persist.redrix.power.mode", next);
            refreshAllWidgets(context);
        }
    }

    public static void refreshAllWidgets(Context context) {
        AppWidgetManager mgr = AppWidgetManager.getInstance(context);
        ComponentName cn = new ComponentName(context, RedrixWidgetProvider.class);
        int[] ids = mgr.getAppWidgetIds(cn);
        if (ids != null) {
            for (int id : ids) {
                updateWidget(context, mgr, id);
            }
        }
    }

    private static void updateWidget(Context context, AppWidgetManager mgr, int widgetId) {
        RemoteViews rv = new RemoteViews(context.getPackageName(), R.layout.widget_redrix);
        boolean dark = (context.getResources().getConfiguration().uiMode & Configuration.UI_MODE_NIGHT_MASK)
                == Configuration.UI_MODE_NIGHT_YES;
        int colPrimary = context.getColor(dark ? android.R.color.system_accent1_200 : android.R.color.system_accent1_600);
        int colOnPrimary = context.getColor(dark ? android.R.color.system_accent1_900 : android.R.color.system_neutral1_0);
        int colSub = context.getColor(dark ? android.R.color.system_neutral1_300 : android.R.color.system_neutral1_600);

        Intent bat = context.getApplicationContext().registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
        BatteryManager bm = (BatteryManager) context.getSystemService(Context.BATTERY_SERVICE);
        int level = -1, scale = 100, voltageMv = 0, status = BatteryManager.BATTERY_STATUS_UNKNOWN;
        if (bat != null) {
            level = bat.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
            scale = bat.getIntExtra(BatteryManager.EXTRA_SCALE, 100);
            voltageMv = bat.getIntExtra(BatteryManager.EXTRA_VOLTAGE, 0);
            status = bat.getIntExtra(BatteryManager.EXTRA_STATUS, BatteryManager.BATTERY_STATUS_UNKNOWN);
        }
        int pct = (level >= 0 && scale > 0) ? (level * 100 / scale) : -1;
        String wattsStr = "- W";
        String etaStr = "Redrix 控制中心";
        if (bm != null) {
            int curRaw = bm.getIntProperty(BatteryManager.BATTERY_PROPERTY_CURRENT_NOW);
            int counterUah = bm.getIntProperty(BatteryManager.BATTERY_PROPERTY_CHARGE_COUNTER);
            if (curRaw != Integer.MIN_VALUE && curRaw != 0 && voltageMv > 0) {
                double amps = Math.abs(curRaw) > 20000
                        ? (Math.abs((double) curRaw) / 1_000_000.0)
                        : (Math.abs((double) curRaw) / 1_000.0);
                double watts = amps * (voltageMv / 1000.0);
                wattsStr = String.format(Locale.US, "%.1f W", watts);
                if (status == BatteryManager.BATTERY_STATUS_CHARGING) {
                    etaStr = "充电中";
                } else if (status == BatteryManager.BATTERY_STATUS_NOT_CHARGING) {
                    etaStr = "80% 护电池";
                } else if (status == BatteryManager.BATTERY_STATUS_FULL) {
                    etaStr = "已充满";
                } else if (counterUah > 0 && amps > 0.05) {
                    double hrs = (counterUah / 1_000_000.0) / amps;
                    if (hrs >= 1.0) {
                        etaStr = String.format(Locale.US, "约 %.1f 小时", hrs);
                    } else {
                        etaStr = String.format(Locale.US, "约 %d 分钟", Math.max(1, (int) Math.round(hrs * 60.0)));
                    }
                }
            }
        }

        SharedPreferences prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        String mode = getSystemProp("persist.redrix.power.mode", prefs.getString(KEY_POWER_MODE, "balanced"));
        String modeLbl = "powersave".equals(mode) ? "省电" : ("performance".equals(mode) ? "性能" : "平衡");

        rv.setTextViewText(R.id.widget_power_line, wattsStr + " · " + (pct >= 0 ? (pct + "%") : "-%"));
        rv.setTextColor(R.id.widget_power_line, colPrimary);
        rv.setTextViewText(R.id.widget_sub_line, etaStr);
        rv.setTextColor(R.id.widget_sub_line, colSub);
        rv.setTextViewText(R.id.widget_btn_mode, modeLbl);
        rv.setTextColor(R.id.widget_btn_mode, colOnPrimary);

        Intent openIntent = new Intent(context, MainActivity.class);
        openIntent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TOP);
        PendingIntent openPi = PendingIntent.getActivity(
                context, 0, openIntent, PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        rv.setOnClickPendingIntent(R.id.widget_info_area, openPi);

        Intent cycleIntent = new Intent(context, RedrixWidgetProvider.class);
        cycleIntent.setAction(ACTION_CYCLE_POWER);
        PendingIntent cyclePi = PendingIntent.getBroadcast(
                context, 1, cycleIntent, PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        rv.setOnClickPendingIntent(R.id.widget_btn_mode, cyclePi);

        mgr.updateAppWidget(widgetId, rv);
    }
}
