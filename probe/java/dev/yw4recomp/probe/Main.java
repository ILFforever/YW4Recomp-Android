package dev.yw4recomp.probe;

import android.app.Activity;
import android.app.ActivityManager;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Intent;
import android.graphics.Typeface;
import android.os.Build;
import android.os.Bundle;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/* Shows the probe's result on screen, with Copy and Share buttons. The probe runs on its own thread (v4 takes
 * seconds: uncached memory speed tests), so the screen stays responsive. */
public class Main extends Activity {
    static { System.loadLibrary("yw4probe"); }
    static native String run();
    static native String setDir(String dir, boolean forget);  /* crash journal (probe.c); returns last crash, or "" */

    private String text = "";

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setOnApplyWindowInsetsListener((v, in) -> {  /* edge to edge (target 35): keep clear of the system bars */
            v.setPadding(24 + in.getSystemWindowInsetLeft(), 24 + in.getSystemWindowInsetTop(),
                         24 + in.getSystemWindowInsetRight(), 24 + in.getSystemWindowInsetBottom());
            return in;
        });
        LinearLayout row = new LinearLayout(this);
        Button copy = new Button(this); copy.setText("Copy");
        Button share = new Button(this); share.setText("Share");
        Button forget = new Button(this); forget.setText("Forget crashes");
        row.addView(copy); row.addView(share); row.addView(forget);
        col.addView(row);
        TextView tv = new TextView(this);
        tv.setTypeface(Typeface.MONOSPACE);
        tv.setTextSize(11);
        tv.setTextIsSelectable(true);
        tv.setText("Running the test, this takes up to half a minute...\n\n"
                + "If the app closes, open it again: it skips the step that crashed.");
        ScrollView sv = new ScrollView(this);
        sv.addView(tv);
        col.addView(sv);
        setContentView(col);

        copy.setOnClickListener(v -> ((ClipboardManager) getSystemService(CLIPBOARD_SERVICE))
                .setPrimaryClip(ClipData.newPlainText("yw4probe", text)));
        share.setOnClickListener(v -> {
            Intent i = new Intent(Intent.ACTION_SEND);
            i.setType("text/plain");
            i.putExtra(Intent.EXTRA_TEXT, text);
            startActivity(Intent.createChooser(i, "Share probe result"));
        });
        /* clears the skip list, then starts over in a fresh process (the native report lives for the process) */
        forget.setOnClickListener(v -> {
            setDir(getFilesDir().getAbsolutePath(), true);
            Intent i = new Intent(this, Main.class);
            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
            startActivity(i);
            android.os.Process.killProcess(android.os.Process.myPid());
        });

        new Thread(() -> {
            String crash = setDir(getFilesDir().getAbsolutePath(), false);
            String body = run();
            int at = body.indexOf("VERDICT");
            String verdict = at >= 0 ? body.substring(at).trim() : "(no verdict: the test stopped early)";
            ActivityManager am = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
            ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
            am.getMemoryInfo(mi);
            String ram = String.format("RAM: %.1f GB total, %.1f GB free now, low-memory line %.1f GB",
                    mi.totalMem / 1e9, mi.availMem / 1e9, mi.threshold / 1e9);
            String t = "YW4 Android probe v5.1\n" + (crash.isEmpty() ? "" : crash + "\n") + verdict + "\n" + ram
                    + "\n" + Build.MANUFACTURER + " " + Build.MODEL + " ("
                    + (Build.VERSION.SDK_INT >= 31 ? Build.SOC_MODEL : Build.HARDWARE) + "), Android "
                    + Build.VERSION.RELEASE + ", ABI " + Build.SUPPORTED_ABIS[0] + "\n\n" + body;
            runOnUiThread(() -> { text = t; tv.setText(t); });
        }).start();
    }
}
