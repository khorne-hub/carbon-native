// nfsc-android: the app's restart. GPL-3.0-or-later (see COPYING).
package com.nfsc.port;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.os.SystemClock;

import java.io.File;

/**
 * The restart of Settings > System > Restart, an imported save and a new save folder (as the MH ports'): an activity
 * without a screen in its own process (":phoenix", AndroidManifest.xml). It waits for the game's process to end (it is
 * killed: the game is paused behind our screens), kills it if it takes too long, opens the app again and goes.
 */
public class PhoenixActivity extends Activity {
    static final String EXTRA_PID = "com.nfsc.native.PID";
    private static final long MIN_WAIT_MS = 300, MAX_WAIT_MS = 3000, POLL_MS = 50;

    private final Handler handler = new Handler(Looper.getMainLooper());
    private int pid;
    private long start;

    /** From the game's process: this one ends, the app opens again. Not a start that went wrong: no safe mode next. */
    static void restart(Activity a) {
        File ext = a.getExternalFilesDir(null);
        if (ext != null) new File(ext, "data/speedbreaker-carbon/launch_pending").delete();
        NfscActivity.jlog("restart (the app opens again)");
        Intent intent = new Intent(a, PhoenixActivity.class);
        intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        intent.putExtra(EXTRA_PID, Process.myPid());
        a.startActivity(intent);
        new Handler(Looper.getMainLooper()).postDelayed(() -> Process.killProcess(Process.myPid()), 200);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        pid = getIntent().getIntExtra(EXTRA_PID, -1);
        start = SystemClock.uptimeMillis();
        handler.postDelayed(this::relaunch, MIN_WAIT_MS);
    }

    @Override
    @SuppressWarnings("deprecation")
    public void onBackPressed() {}  // (the wait isn't cut: the game is closing)

    private void relaunch() {
        boolean alive = pid > 0 && new File("/proc/" + pid).exists();  // (the same uid: seen despite hidepid)
        if (alive && SystemClock.uptimeMillis() - start < MAX_WAIT_MS) {
            handler.postDelayed(this::relaunch, POLL_MS);
            return;
        }
        if (pid > 0 && pid != Process.myPid() && alive) Process.killProcess(pid);
        Intent launch = getPackageManager().getLaunchIntentForPackage(getPackageName());
        if (launch != null) {
            launch.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
            startActivity(launch);
        }
        finish();
        Runtime.getRuntime().exit(0);
    }
}
