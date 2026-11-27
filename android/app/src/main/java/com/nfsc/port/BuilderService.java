// nfsc-android: builds the game's code on the phone. GPL-3.0-or-later (see COPYING).
package com.nfsc.port;

import android.app.ActivityManager;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ServiceInfo;
import android.net.Uri;
import android.os.BatteryManager;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.os.PowerManager;
import android.os.StatFs;
import android.provider.DocumentsContract;
import android.util.Log;

import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Builds the game's code (libspeedbreaker.so) on the phone from the player's own default.xex, the one the game's files
 * hold once imported (GameInstaller checked it against the Collector's Edition's manifest), with no PC: the steps of
 * scripts/android_builder/build_game_code.py, which makes the same library on a PC.
 *   tools      Zig 0.13.0 downloaded from PyPI (once; BuilderTools), the APK's kit unpacked, default.xex checked
 *   translate  libxenonrecomp.so (XenonRecomp with SpeedBreaker's patches, in the APK) writes the game's code as C++
 *   compile    each file with Zig's clang (libzigcc.so runs it), the release's flags and PGO profile (kit/build.json),
 *              several at a time, as many as the cores and the free memory allow
 *   link       the objects in one archive, linked with the runtime the kit carries (already compiled: ours), installed
 *              as files/libspeedbreaker.so with files/libspeedbreaker.id (the kit's id and the disc's)
 * A foreground service with a notification and a partial wake lock: it goes on with the screen off or another app in
 * front. Heat and battery as the MH ports' builder: warm, two compilers; too hot or the battery low, it waits (SIGSTOP).
 * A compiler Android closes for memory is started again later, with one compiler fewer at a time.
 *
 * The import of the player's game (ACTION_IMPORT: the .iso, or an extracted disc's folder) runs here too, in the same
 * foreground service with its notification and wake lock (GameInstaller copies and checks the files): the screen may
 * go off or another app come to the front. When it ends without the game's code there, the build follows in the same
 * run (one service: Android lets a service in the background go on, not start another in the foreground). Cut short,
 * it goes on later from the files it already verified (import.txt says what it was importing; imported.txt, which).
 *
 * Resuming: work/ stays. The C++ is written again only when its inputs change (the disc, XenonRecomp, its config:
 * translate.txt), an object only when it is missing (each one is written beside its place and renamed when whole);
 * compile.txt says what the objects were made with (the C++ and the kit's compile id): a new APK whose runtime changed
 * but not the compile only links again (a minute), one with another profile or compiler flags compiles again. Once
 * linked, the C++ is deleted (it is made again in a minute if ever needed) and the objects stay for the next update.
 */
public class BuilderService extends Service {
    static final String TAG = "NFSC";
    static final String ACTION_CANCEL = "cancel";
    static final String ACTION_IMPORT = "import";
    private static final String CHANNEL = "builder";
    private static final int NOTE = 47;

    static final String[] STAGES = {"tools", "translate", "compile", "link"};

    /** What a run is doing, for the page and the notification. */
    static final class Job {
        volatile String status = "idle";  // idle, running, warm, paused-hot, paused-battery, done, failed, cancelled
        volatile String stage = "tools", detail = "";
        volatile long done, total, bytesDone, bytesTotal, bytesAtStart, started, stageStarted, ended;
        volatile int jobs;
        volatile String errorStage = "", errorText = "";
        volatile float batteryC = Float.NaN;
        volatile long lastLine;
        final ArrayDeque<String> tail = new ArrayDeque<>();
        boolean active() { return status.equals("running") || status.equals("warm") || status.startsWith("paused"); }
    }

    static final Job job = new Job();

    /** The import of the game, for the page and the notification. */
    static final class Import {
        volatile String status = "idle";  // idle, running, done, failed, cancelled
        volatile float fraction = -1;
        volatile String line = "", error = "";
    }

    static final Import imp = new Import();
    private static final List<Runnable> listeners = new ArrayList<>();
    private static final Handler main = new Handler(Looper.getMainLooper());

    static void listen(Runnable r) { synchronized (listeners) { listeners.add(r); } }
    static void unlisten(Runnable r) { synchronized (listeners) { listeners.remove(r); } }
    private static void changed() {
        main.post(() -> {
            List<Runnable> copy;
            synchronized (listeners) { copy = new ArrayList<>(listeners); }
            for (Runnable r : copy) r.run();
        });
    }

    private volatile boolean cancel;
    private PowerManager.WakeLock wake;
    private static volatile Thread worker;
    /** The processes at work (the translator, the compilers, the linker), for the heat checks and Cancel. */
    private final List<Process> running = new ArrayList<>();
    private OutputStream log;
    private long lastNote;

    static File work(Context c) { return new File(BuilderTools.root(c), "work"); }
    static File stateFile(Context c) { return new File(BuilderTools.root(c), "state.txt"); }
    static File logFile(Context c) {
        File ext = c.getExternalFilesDir(null);
        File dir = ext != null ? new File(ext, "data/speedbreaker-carbon/logs") : c.getFilesDir();
        dir.mkdirs();
        return new File(dir, "builder.txt");
    }
    static File libId(Context c) { return new File(c.getFilesDir(), "libspeedbreaker.id"); }
    /** What is being imported: "status\nimage|tree\nuri\ndisc root\nname[\nerror]" (status running, cancelled, failed). */
    static File importFile(Context c) { return new File(BuilderTools.root(c), "import.txt"); }
    /** The game's files an import cut short already copied and verified (GameInstaller.record). */
    static File importRecord(Context c) { return new File(BuilderTools.root(c), "imported.txt"); }

    static boolean busy() {
        Thread w = worker;
        return job.active() || imp.status.equals("running") || (w != null && w.isAlive());
    }

    /** The game's code there is the real one: if built here, with this APK's kit; if not (put there with adb, or a
     *  libspeedbreaker.so imported), made for this version of the app (foreignCurrent). NfscActivity.codeReady. */
    static boolean codeReady(Context c) {
        File lib = new File(c.getFilesDir(), NfscActivity.GAME_LIB);
        return lib.isFile() && lib.length() >= NfscActivity.MIN_GAME_LIB && (libBuiltHere(c) ? libCurrent(c) : foreignCurrent(c) == null);
    }

    /** A library that wasn't built here: null when its markers are this app's (NFSC_PORT_ABI, NFSC_PORT_VERSION,
     *  NFSC_PORT_BUILD), else why not. An update of the app keeps a library put there by hand, which was loaded as it was
     *  whatever its version (an older runtime forever, or one the new app can't talk to); now the page updates it (builds
     *  the code) as it does one built here with another kit. Read once for each library and version of the app, its
     *  versionCode too (files/libspeedbreaker.checked). */
    static String foreignCurrent(Context c) {
        File lib = new File(c.getFilesDir(), NfscActivity.GAME_LIB), stamp = new File(c.getFilesDir(), "libspeedbreaker.checked");
        String version = Notices.version(c), build = Notices.build(c);
        String key = lib.length() + " " + lib.lastModified() + " " + NfscActivity.PORT_ABI + " " + version + " " + build;
        String[] s = BuilderTools.readText(stamp).split("\n", 2);
        if (s.length == 2 && s[0].equals(key))
            return s[1].equals("ok") ? null : s[1];
        String why = NfscActivity.libVersionCheck(lib, version, build);
        NfscActivity.jlog("game's code (not built here, " + lib.length() + " bytes): " + (why != null ? why : "made for this version of the app"));
        try {
            BuilderTools.writeText(stamp, key + "\n" + (why != null ? why : "ok"));
        } catch (IOException e) {
            NfscActivity.jlog("libspeedbreaker.checked: " + e);
        }
        return why;
    }

    /** The room a build needs: the work folder's peak (the link: the kit, the objects, their archive and the library;
     *  the C++ goes as it is compiled) and Zig, downloaded and unpacked, the first time. */
    static long buildNeed(Context c) {
        return (600L << 20) + (BuilderTools.zigInstalled(c) ? 0 : BuilderTools.ZIG_INSTALLED + BuilderTools.toDownload(c));
    }

    /** An import that stopped halfway with none running now (the app closed or was closed, cancelled, or failed): its
     *  import.txt lines (status, kind, uri, disc root, name, error), else null. */
    static String[] importStopped(Context c) {
        if (busy())
            return null;
        String[] s = BuilderTools.readText(importFile(c)).split("\n", 6);
        return s.length >= 5 && (s[0].equals("running") || s[0].equals("cancelled") || s[0].equals("failed")) ? s : null;
    }

    /** The game's files from the .iso (`image`) or an extracted disc (`tree` with the disc's root folder in it), in this
     *  service. */
    static void importGame(Context c, Uri image, Uri tree, String discRoot, String name) {
        Intent i = new Intent(c, BuilderService.class).setAction(ACTION_IMPORT)
                .putExtra("image", image != null ? image.toString() : null).putExtra("tree", tree != null ? tree.toString() : null)
                .putExtra("root", discRoot != null ? discRoot : "").putExtra("name", name != null ? name : "");
        if (Build.VERSION.SDK_INT >= 26)
            c.startForegroundService(i);
        else
            c.startService(i);
    }

    /** A run that stopped halfway, with no run now: state.txt says running (the app was closed or Android closed it),
     *  cancelled or failed (and the app was opened again since: the page offers to go on or start over all the same). */
    static boolean interrupted(Context c) {
        if (busy())
            return false;
        String s = BuilderTools.readText(stateFile(c));
        return s.startsWith("running") || s.startsWith("cancelled") || s.startsWith("failed");
    }

    /** A failure of an earlier run of the app (state.txt: "failed", its stage, its text) on a page opened since: the
     *  page says why it stopped, as it did when it failed. */
    static void lastFailure(Context c) {
        if (busy() || !job.status.equals("idle"))
            return;
        String[] s = BuilderTools.readText(stateFile(c)).split("\n", 4);
        if (s.length >= 3 && (s[0].equals("running") || s[0].equals("cancelled")) && Arrays.asList(STAGES).contains(s[2]))
            job.stage = s[2];  // (where it stopped, for the page's stages)
        else if (s.length >= 2 && s[0].equals("cancelled") && Arrays.asList(STAGES).contains(s[1]))
            job.stage = s[1];
        if (s.length < 3 || !s[0].equals("failed"))
            return;
        job.status = "failed";
        job.stage = Arrays.asList(STAGES).contains(s[1]) ? s[1] : job.stage;
        job.errorStage = s[2];
        job.errorText = s.length > 3 ? s[3] : "";
    }

    /** The library there was built here, with this APK's kit (its id file says so). */
    static boolean libCurrent(Context c) {
        String id = BuilderTools.readText(libId(c)), kit = BuilderTools.apkKitId(c);
        return !kit.isEmpty() && id.startsWith(kit + " ");
    }

    /** The library there was built by the builder (it has an id file), whatever kit. */
    static boolean libBuiltHere(Context c) { return libId(c).isFile(); }

    /** Start over: the work folder and the record of the last run deleted (Zig and the kit stay). */
    static void startOver(Context c) {
        File w = work(c), aside = new File(BuilderTools.root(c), "trash-" + System.nanoTime());
        BuilderTools.deleteTree(w.renameTo(aside) ? aside : w);
        stateFile(c).delete();
        new File(BuilderTools.root(c), "last_failure.txt").delete();
        job.status = "idle";
        job.stage = "tools";
        job.detail = job.errorStage = job.errorText = "";
        job.done = job.total = job.bytesDone = job.bytesTotal = 0;
        changed();
    }

    static void start(Context c) {
        Intent i = new Intent(c, BuilderService.class);
        if (Build.VERSION.SDK_INT >= 26)
            c.startForegroundService(i);
        else
            c.startService(i);
    }

    static void stop(Context c) {
        Intent i = new Intent(c, BuilderService.class).setAction(ACTION_CANCEL);
        if (Build.VERSION.SDK_INT >= 26)
            c.startForegroundService(i);
        else
            c.startService(i);
    }

    @Override
    public IBinder onBind(Intent intent) { return null; }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        boolean importing = intent != null && ACTION_IMPORT.equals(intent.getAction()) && !busy();
        if (importing) {
            imp.status = "running";
            imp.fraction = 0;
            imp.line = Look.L("Abriendo el juego…", "Opening the game…");
            imp.error = "";
        }
        startForegroundNote();
        if (intent != null && ACTION_CANCEL.equals(intent.getAction())) {
            cancel();
            if (!busy())
                stopSelf();
            return START_NOT_STICKY;
        }
        if (importing) {
            String image = intent.getStringExtra("image"), tree = intent.getStringExtra("tree");
            String root = intent.getStringExtra("root"), name = intent.getStringExtra("name");
            job.status = "idle";  // (the page shows the import, not an earlier build)
            cancel = false;
            changed();
            wakeUp();
            worker = new Thread(() -> importRun(image, tree, root, name), "import");
            worker.start();
            return START_NOT_STICKY;
        }
        if (busy())
            return START_NOT_STICKY;
        beginBuild();
        imp.status = "idle";  // (an import of before isn't this run's)
        cancel = false;
        changed();
        wakeUp();
        worker = new Thread(this::run, "builder");
        worker.start();
        return START_NOT_STICKY;
    }

    private void wakeUp() {
        PowerManager pm = (PowerManager) getSystemService(POWER_SERVICE);
        wake = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "nfsc:builder");
        wake.acquire(8 * 3600 * 1000L);
    }

    /** A new build's state (from the start, or after an import). */
    private static void beginBuild() {
        synchronized (job.tail) { job.tail.clear(); }
        job.status = "running";
        job.stage = "tools";
        job.detail = "";
        job.done = job.total = job.bytesDone = job.bytesTotal = 0;
        job.jobs = 0;
        job.errorStage = job.errorText = "";
        job.started = job.stageStarted = System.currentTimeMillis();
    }

    // ---- the import

    private void importRun(String image, String tree, String root, String name) {
        String error;
        Uri uri = Uri.parse(image != null ? image : tree);
        long t0 = System.currentTimeMillis();
        try {
            BuilderTools.writeText(importFile(this), "running\n" + (image != null ? "image" : "tree") + "\n" + uri + "\n" + root
                    + "\n" + name);
            NfscActivity.jlog("import: " + (image != null ? "image " : "extracted disc in ") + name + " (" + uri + "), in the service"
                    + (importRecord(this).isFile() ? ", going on from the files a cut run verified" : ""));
            error = importFiles(image != null ? uri : null, image != null ? null : uri, root, name);
        } catch (Throwable t) {
            NfscActivity.jlog("import: " + Log.getStackTraceString(t));
            error = t instanceof SecurityException
                    ? Look.L("La app ya no puede leer tu juego: elegilo de nuevo (sigue desde donde quedó).",
                             "The app can't read your game any more: pick it again (it goes on from where it stopped).")
                    : Look.L("No se pudo leer el juego. Probá de nuevo; si vuelve a pasar, compartí el registro.",
                             "The game couldn't be read. Try again; if it happens again, share the log.");
        }
        boolean cancelled = cancel || GameInstaller.CANCELLED.equals(error);
        NfscActivity.jlog("import result: " + (cancelled ? "cancelled" : error == null ? "ok" : error) + ", "
                + BuilderText.minutes(System.currentTimeMillis() - t0));
        if (error == null && !cancelled) {
            importFile(this).delete();
            importRecord(this).delete();
            try {
                getContentResolver().releasePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (Exception ignored) {
            }
            imp.status = "done";
            imp.fraction = 1;
            imp.line = Look.L("Listo: el juego está copiado y revisado", "Done: the game is copied and checked");
            changed();
            if (!codeReady(this)) {
                // the code next, in this same run: the screen may be off, the page closed
                NfscActivity.jlog("import: the game's files are in; the code isn't: the builder, in the same service");
                beginBuild();
                changed();
                long free = new StatFs(getFilesDir().getAbsolutePath()).getAvailableBytes(), need = buildNeed(this);
                if (free < need) {
                    finish("failed", "space", (free >> 20) + " MB free, " + (need >> 20) + " MB needed");
                    return;
                }
                run();
                return;
            }
            importEnded();
            return;
        }
        imp.status = cancelled ? "cancelled" : "failed";
        imp.error = cancelled ? "" : error;
        imp.fraction = -1;
        try {
            BuilderTools.writeText(importFile(this), imp.status + "\n" + (image != null ? "image" : "tree") + "\n" + uri + "\n"
                    + root + "\n" + name + (cancelled ? "" : "\n" + error));
        } catch (IOException ignored) {
        }
        importEnded();
    }

    /** The copy (GameInstaller), its progress on the page, in the notification and (each tenth) in the log; null when it
     *  worked, else what to tell the player (GameInstaller.CANCELLED when cancelled). */
    private String importFiles(Uri image, Uri tree, String root, String name) throws Exception {
        GameInstaller installer = new GameInstaller(this);
        installer.record = importRecord(this);
        File gameDir = new File(getExternalFilesDir(null), "game/files");
        int[] tenth = {-1};
        GameInstaller.Progress progress = new GameInstaller.Progress() {
            @Override public void step(float fraction, String line) {
                imp.fraction = fraction;
                imp.line = line;
                if ((int) (fraction * 10) != tenth[0]) {
                    tenth[0] = (int) (fraction * 10);
                    NfscActivity.jlog("import: " + line);
                }
                note();
                changed();
            }
            @Override public boolean cancelled() { return cancel; }
        };
        if (image != null) {
            try (ParcelFileDescriptor pfd = getContentResolver().openFileDescriptor(image, "r")) {
                NfscActivity.jlog("image " + name + ": " + pfd.getStatSize() + " bytes");
                return installer.installImage(pfd, name, gameDir, progress);
            }
        }
        List<String[]> files = new ArrayList<>();
        GameInstaller.listTree(getContentResolver(), tree, DocumentsContract.getTreeDocumentId(tree), "", files, 0);
        Map<String, Uri> docs = new HashMap<>();
        Map<String, Long> sizes = new HashMap<>();
        String low = root.toLowerCase(Locale.US);
        for (String[] f : files) {
            String l = f[1].toLowerCase(Locale.US);
            if (!f[1].startsWith(root) || l.endsWith(".so") || l.endsWith(".iso") || l.endsWith(".xiso"))
                continue;
            String rel = f[1].substring(root.length());
            docs.put(rel, DocumentsContract.buildDocumentUriUsingTree(tree, f[0]));
            sizes.put(rel, Long.parseLong(f[2]));
        }
        NfscActivity.jlog("extracted disc '" + low + "': " + docs.size() + " files");
        return installer.installFolder(getContentResolver(), docs, sizes, gameDir, progress);
    }

    /** The import over (and no build after it): the notification says how it went, the service ends. */
    private void importEnded() {
        if (wake != null && wake.isHeld()) wake.release();
        changed();
        main.post(() -> {
            NotificationManager nm = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
            stopForeground(STOP_FOREGROUND_REMOVE);
            if (nm != null && !imp.status.equals("cancelled")) nm.notify(NOTE + 1, notification(true));
            stopSelf();
        });
    }

    @Override
    public void onTimeout(int startId, int fgsType) {  // (Android 15: a data-sync service's daily time is over; resumable)
        Log.w(TAG, "builder: the system's time limit for this service: stopping (the next run goes on from here)");
        cancel();
    }

    private void cancel() {
        cancel = true;
        synchronized (running) {
            for (Process p : running) signalTree(p, 9);
        }
    }

    // ---- the run

    private void run() {
        try (OutputStream out = new FileOutputStream(logFile(this), false)) {
            log = out;
            say("NFS Carbon builder, " + new java.util.Date() + ", " + Build.MANUFACTURER + " " + Build.MODEL + ", Android "
                    + Build.VERSION.RELEASE + ", " + Runtime.getRuntime().availableProcessors() + " cores, " + (totalMemory() >> 20) + " MB, "
                    + (new android.os.StatFs(getFilesDir().getAbsolutePath()).getAvailableBytes() >> 20) + " MB free");
            say("heat at the start: " + heatReading());
            // A run that died with the app while compiling (state.txt still says running): Android's low memory killer
            // closes the app itself when the compilers take the memory (they are the app's children, which it doesn't
            // know: their oom_score_adj doesn't count), so this one starts half as many at a time.
            String[] was = BuilderTools.readText(stateFile(this)).split("\n");
            if (was.length >= 4 && was[0].equals("running") && was[2].equals("compile")) {
                int jobs = 0;
                try { jobs = Integer.parseInt(was[3].trim()); } catch (NumberFormatException ignored) { }
                if (jobs > 1 && !closedForMemory(was[1])) {
                    say("the run before stopped while compiling with " + jobs + " compilers, not for memory (the app was closed"
                            + " or updated): as many at a time as before");
                    jobs = 0;
                }
                if (jobs > 1) {
                    say("the run before died while compiling with " + jobs + " compilers (the app closed by Android, most likely "
                            + "for memory): " + Math.max(1, jobs / 2) + " at a time at most");
                    BuilderTools.writeText(new File(BuilderTools.root(this), "last_failure.txt"), "memory " + Math.max(1, jobs / 2));
                }
            }
            BuilderTools.writeText(stateFile(this), "running\n" + System.currentTimeMillis() + "\ntools\n0");
            sweep();
            stage("tools");
            BuilderTools.ensure(this, new BuilderTools.Progress() {
                @Override public void step(String what, long done, long total) {
                    job.detail = what;
                    job.done = done;
                    job.total = total;
                    note();
                    changed();
                }
                @Override public boolean cancelled() { return cancel; }
                @Override public void log(String line) { say(line); }
            });
            build();
            if (cancel)
                finish("cancelled", "", "");
            else
                finish("done", "", "");
        } catch (Failure f) {
            finish(cancel ? "cancelled" : "failed", f.stage, f.getMessage());
        } catch (BuilderTools.Cancelled e) {
            finish("cancelled", "", "");
        } catch (IOException e) {
            Log.e(TAG, "builder", e);
            String text = String.valueOf(e.getMessage());
            boolean space = text.contains("ENOSPC") || text.contains("No space");
            finish(cancel ? "cancelled" : "failed", space ? "space" : text.startsWith("kit") ? "kit"
                    : job.stage.equals("tools") ? "download" : job.stage, text);
        } catch (Exception e) {
            Log.e(TAG, "builder", e);
            finish("failed", job.stage, String.valueOf(e));
        }
    }

    /** A stage that failed, and why. */
    static final class Failure extends IOException {
        final String stage;
        Failure(String stage, String why) { super(why); this.stage = stage; }
    }

    private void build() throws Exception {
        File kit = BuilderTools.kit(this), work = work(this);
        JSONObject spec = BuilderTools.spec(this);
        String kitId = BuilderTools.readText(new File(kit, "ID")), compileId = BuilderTools.readText(new File(kit, "COMPILE_ID"));
        String libs = getApplicationInfo().nativeLibraryDir;
        File zigcc = new File(libs, "libzigcc.so"), recomp = new File(libs, "libxenonrecomp.so");
        if (!zigcc.isFile() || !recomp.isFile())
            throw new Failure("kit", "the APK has no libzigcc.so or libxenonrecomp.so");

        // the disc's executable: the Collector's Edition's only
        job.detail = "xex";
        changed();
        File ext = getExternalFilesDir(null);
        File xex = new File(ext, "game/files/default.xex");
        JSONObject want = spec.getJSONObject("xex");
        String xexSha = xex.isFile() ? BuilderTools.sha256(xex) : "";
        if (xex.length() != want.getLong("size") || !xexSha.equals(want.getString("sha256")))
            throw new Failure("xex", xex + ": " + xex.length() + " bytes, SHA-256 " + xexSha);
        say("default.xex: the USA Collector's Edition's (" + xexSha.substring(0, 16) + ")");

        // what the C++ and the objects are made from
        String translateKey = BuilderTools.sha256(xexSha + " " + BuilderTools.sha256(recomp) + " "
                + BuilderTools.sha256(new File(kit, "config/carbon.toml")) + " " + BuilderTools.sha256(new File(kit, "config/switch_tables.toml"))
                + " " + BuilderTools.sha256(new File(kit, "config/ppc_context.h")));
        String compileKey = BuilderTools.sha256(translateKey + " " + compileId + " zig " + BuilderTools.ZIG_VERSION);
        File ppc = new File(work, "ppc"), obj = new File(work, "obj");
        File translated = new File(work, "translate.txt"), compiled = new File(work, "compile.txt");
        File archive = new File(work, "libNfsmwRecompLib.a"), archived = new File(work, "archive.txt");
        work.mkdirs();
        // the game's code already compiled, in its archive, with these inputs (a new APK whose runtime changed but not
        // the compile): only the link
        if (archive.isFile() && compileKey.equals(BuilderTools.readText(archived))) {
            say("the game's code compiled by an earlier run is there (" + (archive.length() >> 20) + " MB): only the link");
            List<String> sources = sourcesList(work);
            link(work, sources, zigcc, spec, kitId, xexSha, archive, false);
            return;
        }
        archived.delete();
        if (!compileKey.equals(BuilderTools.readText(compiled))) {
            if (obj.isDirectory())
                say("the objects were made from other code or with other flags: compiled again");
            BuilderTools.deleteTree(obj);
            compiled.delete();
        }
        obj.mkdirs();
        List<String> sources = sourcesList(work);
        boolean needSources = sources.isEmpty();
        for (String s : sources)
            if (!new File(obj, s + ".o").isFile() && !new File(ppc, s).isFile())
                needSources = true;
        if (!translateKey.equals(BuilderTools.readText(translated)) || needSources) {
            translate(work, xex, recomp, kit);
            if (cancel) return;
            BuilderTools.writeText(translated, translateKey);
            sources = sourcesList(work);
        } else {
            say("translate: the C++ of an earlier run is there (" + sources.size() + " files)");
        }
        if (cancel) return;
        BuilderTools.writeText(compiled, compileKey);
        compile(work, sources, zigcc, spec);
        if (cancel) return;
        link(work, sources, zigcc, spec, kitId, xexSha, archive, true);
        if (cancel) return;
        // the objects are in the archive (kept, with its stamp, for the next link) and the C++ isn't needed any more:
        // only the archive stays (~100 MB), the C++ is made again in a minute if ever needed
        BuilderTools.writeText(archived, compileKey);
        BuilderTools.deleteTree(obj);
        BuilderTools.deleteTree(ppc);
    }

    /** The sources XenonRecomp writes, as CMake's GLOB sorts them (the archive's order): from sources.txt, the list the
     *  translation left (it stays when the C++ is deleted). */
    private static List<String> sourcesList(File work) {
        String text = BuilderTools.readText(new File(work, "sources.txt"));
        List<String> out = new ArrayList<>();
        if (!text.isEmpty())
            out.addAll(Arrays.asList(text.split("\n")));
        return out;
    }

    private void translate(File work, File xex, File recomp, File kit) throws Exception {
        stage("translate");
        File ppc = new File(work, "ppc");
        BuilderTools.deleteTree(ppc);
        ppc.mkdirs();
        new File(work, "sources.txt").delete();
        // XenonRecomp's config with this run's paths (the kit's is relative to the repository)
        StringBuilder toml = new StringBuilder();
        for (String line : BuilderTools.readText(new File(kit, "config/carbon.toml")).split("\n")) {
            if (line.startsWith("file_path ="))
                line = "file_path = \"" + xex.getAbsolutePath() + "\"";
            else if (line.startsWith("out_directory_path ="))
                line = "out_directory_path = \"ppc\"";
            else if (line.startsWith("switch_table_file_path ="))
                line = "switch_table_file_path = \"" + new File(kit, "config/switch_tables.toml").getAbsolutePath() + "\"";
            toml.append(line).append('\n');
        }
        BuilderTools.writeText(new File(work, "carbon.toml"), toml.toString());
        long t0 = System.currentTimeMillis();
        List<String> cmd = Arrays.asList(recomp.getAbsolutePath(), "carbon.toml", new File(kit, "config/ppc_context.h").getAbsolutePath());
        Pattern pct = Pattern.compile("(\\d+(?:\\.\\d+)?)%");
        int code = runLogged(cmd, work, line -> {
            Matcher m = pct.matcher(line);
            if (line.startsWith("Recompiling functions") && m.find()) {
                job.done = (long) Double.parseDouble(m.group(1));
                job.total = 100;
                note();
                changed();
                return false;  // (not every percent in the log)
            }
            return true;
        });
        if (cancel) return;
        String[] names = ppc.list((d, n) -> n.endsWith(".cpp"));
        if (code != 0 || names == null || !new File(ppc, "ppc_func_mapping.cpp").isFile())
            throw new Failure("translate", "XenonRecomp: exit " + code);
        Arrays.sort(names);
        BuilderTools.writeText(new File(work, "sources.txt"), String.join("\n", names));
        long bytes = BuilderTools.sizeOf(ppc);
        say("translate: " + names.length + " files, " + (bytes >> 20) + " MB of C++ in " + (System.currentTimeMillis() - t0) / 1000
                + " s; SHA-256 of them all " + hashList(ppc, Arrays.asList(names), "", new File(work, "translated.sha256")));
    }

    // ---- the compile

    /** A compiler at work. */
    private static final class Compile {
        final String src;
        final long bytes;
        final Process p;
        final long started;
        Compile(String src, long bytes, Process p) { this.src = src; this.bytes = bytes; this.p = p; started = System.currentTimeMillis(); }
    }

    /** Memory a compiler takes for a file of this size, with some margin: measured (Zig's clang, -O3 with the profile,
     *  peak resident) 241 MB for a 640 KB file, 499 MB for the largest, 8.4 MB. */
    static long compilerMemory(long sourceBytes) {
        return (220L << 20) + sourceBytes * 40;
    }

    private void compile(File work, List<String> sources, File zigcc, JSONObject spec) throws Exception {
        stage("compile");
        File ppc = new File(work, "ppc"), obj = new File(work, "obj");
        List<String> args = BuilderTools.list(spec, "compile");
        String kit = "../kit", zigLib = BuilderTools.zigLib(this).getAbsolutePath();
        // the files left, the largest first (they take longest: started early, they don't finish last alone)
        List<String> todo = new ArrayList<>();
        Map<String, Long> size = new HashMap<>();
        long total = 0, done = 0;
        int have = 0;
        for (String s : sources) {
            long n = new File(ppc, s).length();
            File o = new File(obj, s + ".o");
            if (o.isFile()) {
                have++;
                n = Math.max(n, o.length());
                done += n;
            } else {
                todo.add(s);
            }
            size.put(s, n);
            total += n;
        }
        todo.sort((a, b) -> Long.compare(size.get(b), size.get(a)));
        job.total = sources.size();
        job.done = have;
        job.bytesTotal = total;
        job.bytesDone = done;
        job.bytesAtStart = done;
        say("compile: " + todo.size() + " of " + sources.size() + " files to compile" + (have > 0 ? " (" + have + " from an earlier run)" : ""));
        int cores = Runtime.getRuntime().availableProcessors();
        int maxJobs = Math.max(1, cores);
        // left free for the app, the system and what else runs: 10 % of the memory, 256 MB at least
        long reserve = Math.max(256L << 20, totalMemory() / 10);
        String last = BuilderTools.readText(new File(BuilderTools.root(this), "last_failure.txt"));
        if (last.startsWith("memory ")) {
            try { maxJobs = Math.max(1, Math.min(maxJobs, Integer.parseInt(last.substring(7).trim()))); } catch (NumberFormatException ignored) { }
        }
        Map<String, Integer> killed = new HashMap<>();
        List<Compile> now = new ArrayList<>();
        long t0 = System.currentTimeMillis();
        Thread heat = new Thread(this::watchHeat, "builder-heat");
        heat.start();
        try {
            while (!todo.isEmpty() || !now.isEmpty()) {
                if (cancel) return;
                // start what the heat, the cores and the free memory allow
                int allowed = job.status.startsWith("paused") ? 0 : job.status.equals("warm") ? Math.min(2, maxJobs) : maxJobs;
                while (!todo.isEmpty() && now.size() < allowed) {
                    String s = todo.get(0);
                    // what this one takes, and what the ones at work will still take (a compiler grows for a minute to
                    // its peak: MemAvailable read when they have just started counts them as nothing, and 8 started at
                    // once on a 4 GB phone took it all: Android closed the app with them)
                    long need = compilerMemory(size.get(s)), free = availableMemory(), coming = 0;
                    for (Compile c : now)
                        coming += Math.max(0, compilerMemory(c.bytes) - residentBytes(c.p));
                    if (!now.isEmpty() && free - coming - need < reserve)
                        break;  // (one at least, whatever the memory)
                    todo.remove(0);
                    List<String> cmd = new ArrayList<>();
                    cmd.add(zigcc.getAbsolutePath());
                    cmd.add("clang");
                    for (String a : args)
                        cmd.add(a.replace("@KIT@", kit).replace("@ZIGLIB@", zigLib).replace("@SRC@", "ppc/" + s)
                                 .replace("@OBJ@", "obj/" + s + ".o.part"));
                    ProcessBuilder pb = new ProcessBuilder(cmd).directory(work).redirectErrorStream(true)
                            .redirectOutput(new File(obj, s + ".log"));
                    env(pb);
                    Process p = pb.start();
                    synchronized (running) { running.add(p); }
                    now.add(new Compile(s, size.get(s), p));
                }
                if (job.jobs != now.size()) {
                    job.jobs = now.size();
                    runningState();
                }
                // wait for one to end
                Thread.sleep(250);
                for (int i = now.size() - 1; i >= 0; i--) {
                    Compile c = now.get(i);
                    if (c.p.isAlive()) continue;
                    now.remove(i);
                    synchronized (running) { running.remove(c.p); }
                    int code = c.p.exitValue();
                    File part = new File(obj, c.src + ".o.part"), out = new File(obj, c.src + ".o"), clog = new File(obj, c.src + ".log");
                    if (code == 0 && part.isFile() && part.renameTo(out)) {
                        new File(ppc, c.src).delete();
                        String warnings = BuilderTools.readText(clog);
                        if (!warnings.isEmpty())
                            say(c.src + ": " + warnings.substring(0, Math.min(400, warnings.length())));
                        clog.delete();
                        job.done++;
                        job.bytesDone += c.bytes;
                        long secs = (System.currentTimeMillis() - c.started) / 1000;
                        if (secs >= 60 || job.done % 20 == 0)
                            say("compiled " + c.src + " (" + (c.bytes >> 10) + " KB) in " + secs + " s; " + job.done + "/" + job.total
                                    + ", " + (System.currentTimeMillis() - t0) / 1000 + " s, " + memLine(BuilderTools.readText(new File("/proc/meminfo"))));
                        note();
                        changed();
                        continue;
                    }
                    part.delete();
                    if (cancel) return;
                    if (code == 137 || code == 9) {  // (closed by Android: most likely for memory)
                        int k = killed.merge(c.src, 1, Integer::sum);
                        maxJobs = Math.max(1, Math.min(maxJobs, now.size()));
                        say(c.src + ": the compiler was closed (exit " + code + ", " + memLine(BuilderTools.readText(new File("/proc/meminfo")))
                                + "): again later, " + maxJobs + " at a time at most");
                        if (k > 3) {
                            BuilderTools.writeText(new File(BuilderTools.root(this), "last_failure.txt"), "memory " + Math.max(1, maxJobs / 2));
                            throw new Failure("memory", c.src + ": closed " + k + " times");
                        }
                        todo.add(c.src);
                        continue;
                    }
                    String text = BuilderTools.readText(clog);
                    say(c.src + ": exit " + code + "\n" + text);
                    throw new Failure("compile", c.src + ": exit " + code + ": " + text.substring(Math.max(0, text.length() - 300)));
                }
            }
        } finally {
            heat.interrupt();
            for (Compile c : now) {
                signalTree(c.p, 9);
                new File(obj, c.src + ".o.part").delete();
            }
            synchronized (running) { running.clear(); }
            job.jobs = 0;
        }
        say("compile: done in " + (System.currentTimeMillis() - t0) / 1000 + " s (" + (BuilderTools.sizeOf(obj) >> 20) + " MB of objects); "
                + "SHA-256 of them all " + hashList(obj, sources, ".o", new File(work, "objects.sha256")));
    }

    // ---- the link and the install

    private void link(File work, List<String> sources, File zigcc, JSONObject spec, String kitId, String xexSha, File archive,
                      boolean makeArchive) throws Exception {
        stage("link");
        long t0 = System.currentTimeMillis();
        List<String> cmd = new ArrayList<>();
        int code;
        if (makeArchive) {
            archive.delete();
            cmd.add(zigcc.getAbsolutePath());
            cmd.add("ar");
            for (String a : BuilderTools.list(spec, "archive"))
                cmd.add(a.replace("@GAME@", archive.getName()));
            for (String s : sources)
                cmd.add("obj/" + s + ".o");
            code = runLogged(cmd, work, null);
            if (cancel) return;
            if (code != 0 || !archive.isFile())
                throw new Failure("link", "ar: exit " + code);
        }
        String libs = getApplicationInfo().nativeLibraryDir;
        File out = new File(work, "libspeedbreaker.so.part");
        out.delete();
        cmd.clear();
        cmd.add(zigcc.getAbsolutePath());
        cmd.add("ld.lld");
        for (String a : BuilderTools.list(spec, "link"))
            cmd.add(a.replace("@KIT@", "../kit").replace("@APPLIB@", libs).replace("@GAME@", archive.getName()).replace("@OUT@", out.getName()));
        code = runLogged(cmd, work, null);
        if (cancel) return;
        if (code != 0 || !out.isFile())
            throw new Failure("link", "ld.lld: exit " + code);
        say("linked in " + (System.currentTimeMillis() - t0) / 1000 + " s: " + out.length() + " bytes, SHA-256 " + BuilderTools.sha256(out));
        // the install: an ELF for arm64 with this APK's version marker, renamed into place with its id
        String why = NfscActivity.checkGameLib(out);
        if (why != null)
            throw new Failure("install", why);
        File lib = new File(getFilesDir(), NfscActivity.GAME_LIB);
        libId(this).delete();
        if (!out.renameTo(lib))
            throw new Failure("install", "can't move " + out + " to " + lib);
        BuilderTools.writeText(libId(this), kitId + " " + xexSha);
        say("installed " + lib + " (kit " + kitId + ")");
    }

    /** Each file's SHA-256 (sha256sum's lines, into `out`) and one of those lines: the same code gives the same hash on
     *  a PC (build_game_code.py writes the same lists), to compare a phone's build with ours. */
    private static String hashList(File dir, List<String> names, String suffix, File out) throws IOException {
        StringBuilder lines = new StringBuilder();
        for (String n : names)
            lines.append(BuilderTools.sha256(new File(dir, n + suffix))).append("  ").append(n).append(suffix).append('\n');
        BuilderTools.writeText(out, lines.toString());
        return BuilderTools.sha256(lines.toString()).substring(0, 16);
    }

    // ---- processes

    interface LineFilter { boolean keep(String line); }

    /** A tool run to its end, its output in the log (a filter may leave lines out and read them); its exit code. */
    private int runLogged(List<String> cmd, File dir, LineFilter filter) throws IOException, InterruptedException {
        say("run: " + String.join(" ", cmd.size() > 12 ? cmd.subList(0, 12) : cmd) + (cmd.size() > 12 ? " ... (" + cmd.size() + " arguments)" : ""));
        ProcessBuilder pb = new ProcessBuilder(cmd).directory(dir).redirectErrorStream(true);
        env(pb);
        Process p = pb.start();
        synchronized (running) { running.add(p); }
        try (BufferedReader in = new BufferedReader(new InputStreamReader(p.getInputStream(), StandardCharsets.UTF_8))) {
            StringBuilder line = new StringBuilder();
            int ch;
            while ((ch = in.read()) >= 0) {  // (XenonRecomp's progress ends its lines with \r)
                if (ch == '\n' || ch == '\r') {
                    if (line.length() > 0) {
                        String s = line.toString();
                        job.lastLine = System.currentTimeMillis();
                        if (filter == null || filter.keep(s))
                            say(s);
                    }
                    line.setLength(0);
                } else {
                    line.append((char) ch);
                }
            }
        }
        int code = p.waitFor();
        synchronized (running) { running.remove(p); }
        return code;
    }

    private void env(ProcessBuilder pb) {
        Map<String, String> env = pb.environment();
        File tmp = new File(BuilderTools.root(this), "tmp");
        tmp.mkdirs();
        env.put("HOME", BuilderTools.root(this).getAbsolutePath());
        env.put("TMPDIR", tmp.getAbsolutePath());
        env.put("BUILDER_ZIG", BuilderTools.zig(this).getAbsolutePath());
        // (Zig's commands as they are: clang, ld.lld, ar; not toolrun's `zig cc` front)
        env.put("BUILDER_ZIG_INNER", "1");
        env.put("ZIG_GLOBAL_CACHE_DIR", new File(tmp, "zig-cache").getAbsolutePath());
        env.put("ZIG_LOCAL_CACHE_DIR", new File(tmp, "zig-cache").getAbsolutePath());
    }

    /** What an earlier run left half done: the .part files of objects, trash of a Start over. */
    private void sweep() {
        File[] kids = BuilderTools.root(this).listFiles();
        if (kids != null)
            for (File k : kids)
                if (k.getName().startsWith("trash-"))
                    BuilderTools.deleteTree(k);
        File[] parts = new File(work(this), "obj").listFiles((d, n) -> n.endsWith(".part"));
        if (parts != null)
            for (File f : parts)
                f.delete();
    }

    /** Whether the app's process that ran the build started at `startedText` (ms) was closed by Android for memory, as
     *  Android 11 and later say (ApplicationExitInfo); before Android 11 there's no telling: yes. A player who closes
     *  the app (force stop, an update) doesn't get a slower build for it. */
    private boolean closedForMemory(String startedText) {
        if (Build.VERSION.SDK_INT < 30)
            return true;
        long started;
        try { started = Long.parseLong(startedText.trim()); } catch (NumberFormatException e) { return true; }
        try {
            ActivityManager am = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
            for (android.app.ApplicationExitInfo e : am.getHistoricalProcessExitReasons(null, 0, 10)) {
                if (e.getTimestamp() < started)
                    continue;
                say("how the run before ended: reason " + e.getReason() + " (" + e.getDescription() + ", importance "
                        + e.getImportance() + ")");
                if (e.getReason() == android.app.ApplicationExitInfo.REASON_LOW_MEMORY)
                    return true;
            }
            return false;
        } catch (RuntimeException e) {
            return true;
        }
    }

    /** state.txt while running: its stage and the compilers at work (see run()). */
    private void runningState() {
        try {
            BuilderTools.writeText(stateFile(this), "running\n" + job.started + "\n" + job.stage + "\n" + job.jobs);
        } catch (IOException ignored) {
        }
    }

    private void stage(String s) {
        job.stage = s;
        if (log != null) {
            job.jobs = 0;
            runningState();
        }
        job.detail = "";
        job.stageStarted = System.currentTimeMillis();
        job.done = job.total = 0;
        say("== " + s + " (heat: " + heatReading() + ")");
        note();
        changed();
    }

    private void say(String line) {
        OutputStream l = log;
        if (l != null) {
            try {
                synchronized (job) {
                    l.write((new java.text.SimpleDateFormat("HH:mm:ss", Locale.ROOT).format(new java.util.Date()) + " " + line + "\n")
                            .getBytes(StandardCharsets.UTF_8));
                    l.flush();
                }
            } catch (IOException ignored) {
            }
        }
        synchronized (job.tail) {
            job.tail.addLast(line);
            while (job.tail.size() > 40) job.tail.removeFirst();
        }
    }

    private void finish(String status, String errorStage, String errorText) {
        job.ended = System.currentTimeMillis();
        job.status = status;
        if (!errorStage.isEmpty()) {
            job.errorStage = errorStage;
            job.errorText = errorText;
        }
        say("finished: " + status + (errorStage.isEmpty() ? "" : " in " + errorStage + ": " + errorText)
                + ", " + BuilderText.minutes(System.currentTimeMillis() - job.started) + " in all");
        NfscActivity.jlog("builder: " + status + (errorStage.isEmpty() ? "" : " in " + errorStage + ": " + errorText));
        try {
            if (status.equals("done")) {
                stateFile(this).delete();
                new File(BuilderTools.root(this), "last_failure.txt").delete();
            } else {
                BuilderTools.writeText(stateFile(this), status.equals("failed")
                        ? status + "\n" + job.stage + "\n" + job.errorStage + "\n" + job.errorText : status + "\n" + job.stage);
            }
        } catch (IOException ignored) {
        }
        if (wake != null && wake.isHeld()) wake.release();
        log = null;
        main.post(() -> {
            NotificationManager nm = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
            stopForeground(STOP_FOREGROUND_REMOVE);
            if (nm != null && !status.equals("cancelled")) nm.notify(NOTE + 1, notification(true));
            stopSelf();
        });
        changed();
    }

    long totalMemory() {
        ActivityManager am = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
        ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
        if (am != null) am.getMemoryInfo(mi);
        return mi.totalMem;
    }

    /** A process's resident memory (VmRSS), in bytes; 0 when it can't be read. */
    static long residentBytes(Process p) {
        int pid = pidOf(p);
        return pid <= 0 ? 0 : kb(BuilderTools.readText(new File("/proc/" + pid + "/status")), "VmRSS:") << 10;
    }

    /** MemAvailable, in bytes. */
    static long availableMemory() {
        return kb(BuilderTools.readText(new File("/proc/meminfo")), "MemAvailable:") << 10;
    }

    // ---- heat and battery (the MH ports' rule)
    static final float BATTERY_HOT = 47f, BATTERY_COOLED = 42f, BATTERY_COOL = 40f, HEADROOM_HOT = 0.85f;
    static final long QUIET_MS = 60_000;

    static boolean wrongReading(int status, float headroom, float batteryC) {
        boolean cool = batteryC < BATTERY_COOL && !(headroom >= HEADROOM_HOT);
        return status >= PowerManager.THERMAL_STATUS_SEVERE && cool;
    }

    /** As the MH ports': light or cooler running; moderate warm (two compilers); severe or worse, or the battery at 47
     *  degrees, paused until light (and below 42); 15 % of battery or less, not charging, paused until it charges. */
    static String heatState(String was, int status, float headroom, float batteryC, int level, boolean charging) {
        boolean cool = batteryC < BATTERY_COOL && !(headroom >= HEADROOM_HOT);
        int thermal = wrongReading(status, headroom, batteryC) ? PowerManager.THERMAL_STATUS_MODERATE : status;
        if (batteryC >= BATTERY_HOT) thermal = Math.max(thermal, PowerManager.THERMAL_STATUS_SEVERE);
        if (was.equals("paused-hot"))
            return thermal < PowerManager.THERMAL_STATUS_SEVERE && (thermal <= PowerManager.THERMAL_STATUS_LIGHT || cool)
                    && !(batteryC >= BATTERY_COOLED) ? "running" : was;
        if (was.equals("paused-battery")) return charging || level > 20 ? "running" : was;
        if (thermal >= PowerManager.THERMAL_STATUS_SEVERE) return "paused-hot";
        if (!charging && level <= 15) return "paused-battery";
        if (thermal == PowerManager.THERMAL_STATUS_MODERATE) return "warm";
        if (was.equals("warm") && thermal == PowerManager.THERMAL_STATUS_LIGHT) return "warm";
        return "running";
    }

    static float batteryCelsius(int tenths) {
        return tenths <= -400 || tenths >= 1500 || tenths == 0 ? Float.NaN : tenths / 10f;
    }

    String heatReading() {
        PowerManager pm = (PowerManager) getSystemService(POWER_SERVICE);
        int status = Build.VERSION.SDK_INT >= 29 && pm != null ? pm.getCurrentThermalStatus() : -1;
        float headroom = Float.NaN;
        if (Build.VERSION.SDK_INT >= 30 && pm != null) {
            try { headroom = pm.getThermalHeadroom(0); } catch (RuntimeException ignored) { }
        }
        Intent battery = registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
        int level = battery == null ? -1 : battery.getIntExtra(BatteryManager.EXTRA_LEVEL, -1) * 100
                / Math.max(1, battery.getIntExtra(BatteryManager.EXTRA_SCALE, 100));
        boolean charging = battery != null && battery.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) != 0;
        float batteryC = batteryCelsius(battery == null ? 0 : battery.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 0));
        return (status < 0 ? "thermal status unknown" : "thermal status " + status)
                + (Float.isNaN(headroom) ? "" : String.format(Locale.ROOT, ", headroom %.2f", headroom))
                + (Float.isNaN(batteryC) ? ", battery temperature unknown" : String.format(Locale.ROOT, ", battery %.1f C", batteryC))
                + (level < 0 ? "" : ", battery " + level + "%") + (charging ? ", charging" : "") + "; " + job.status;
    }

    /** Every 5 s while compiling: the heat rule, and the compilers stopped or let go on by it (warm: two run). */
    private void watchHeat() {
        PowerManager pm = (PowerManager) getSystemService(POWER_SERVICE);
        long saidQuiet = 0;
        try {
            while (!Thread.currentThread().isInterrupted()) {
                Thread.sleep(5000);
                try {
                    int status = Build.VERSION.SDK_INT >= 29 ? pm.getCurrentThermalStatus() : 0;
                    float headroom = Float.NaN;
                    if (Build.VERSION.SDK_INT >= 30) {
                        try { headroom = pm.getThermalHeadroom(0); } catch (RuntimeException ignored) { }
                    }
                    Intent battery = registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
                    int level = battery == null ? 100 : battery.getIntExtra(BatteryManager.EXTRA_LEVEL, 100) * 100
                            / Math.max(1, battery.getIntExtra(BatteryManager.EXTRA_SCALE, 100));
                    boolean charging = battery != null && battery.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) != 0;
                    float batteryC = batteryCelsius(battery == null ? 0 : battery.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 0));
                    job.batteryC = batteryC;
                    String reading = "thermal status " + status
                            + (Float.isNaN(headroom) ? "" : String.format(Locale.ROOT, ", headroom %.2f", headroom))
                            + (Float.isNaN(batteryC) ? "" : String.format(Locale.ROOT, ", battery %.1f C", batteryC))
                            + ", battery " + level + "%" + (charging ? ", charging" : "");
                    String was = job.status, want = heatState(was, status, headroom, batteryC, level, charging);
                    if (!want.equals(was)) {
                        say("heat: " + want + " (" + reading + ")");
                        job.status = want;
                        note();
                        changed();
                    }
                    List<Process> ps;
                    synchronized (running) { ps = new ArrayList<>(running); }
                    int allowed = want.startsWith("paused") ? 0 : want.equals("warm") ? 2 : Integer.MAX_VALUE;
                    for (int i = 0; i < ps.size(); i++)  // (the extra ones stopped, the rest go on)
                        signalTree(ps.get(i), i < allowed ? 18 : 19);
                    long now = System.currentTimeMillis();
                    if (now - job.lastLine >= QUIET_MS && now - saidQuiet >= QUIET_MS * 5) {
                        saidQuiet = now;
                        say("heat: " + reading + "; " + memLine(BuilderTools.readText(new File("/proc/meminfo"))));
                    }
                } catch (RuntimeException e) {
                    say("heat check failed (" + e + "): the build goes on");
                    List<Process> ps;
                    synchronized (running) { ps = new ArrayList<>(running); }
                    for (Process p : ps) signalTree(p, 18);
                }
            }
        } catch (InterruptedException ignored) {
        }
    }

    static String memLine(String meminfo) {
        return "memory available " + kb(meminfo, "MemAvailable:") / 1024 + " MB, swap free " + kb(meminfo, "SwapFree:") / 1024 + " MB";
    }

    static long kb(String text, String name) {
        for (String line : text.split("\n")) {
            if (!line.startsWith(name)) continue;
            String[] w = line.substring(name.length()).trim().split("\\s+");
            try {
                return Long.parseLong(w[0]);
            } catch (RuntimeException e) {
                return 0;
            }
        }
        return 0;
    }

    /** A signal to a process and everything it started. */
    private static void signalTree(Process p, int signal) {
        int root = pidOf(p);
        if (root <= 0) {
            if (signal == 9) p.destroyForcibly();
            return;
        }
        List<Integer> all = new ArrayList<>();
        Map<Integer, List<Integer>> children = new HashMap<>();
        File[] procs = new File("/proc").listFiles();
        if (procs != null)
            for (File d : procs) {
                int pid;
                try { pid = Integer.parseInt(d.getName()); } catch (NumberFormatException e) { continue; }
                String stat = BuilderTools.readText(new File(d, "stat"));
                int close = stat.lastIndexOf(')');
                if (close < 0 || close + 2 > stat.length()) continue;
                String[] f = stat.substring(close + 2).split(" ");
                try { children.computeIfAbsent(Integer.parseInt(f[1]), k -> new ArrayList<>()).add(pid); } catch (RuntimeException ignored) { }
            }
        ArrayDeque<Integer> todo = new ArrayDeque<>();
        todo.add(root);
        while (!todo.isEmpty()) {
            int pid = todo.poll();
            all.add(pid);
            List<Integer> k = children.get(pid);
            if (k != null) todo.addAll(k);
        }
        if (signal == 18) java.util.Collections.reverse(all);
        for (int pid : all) android.os.Process.sendSignal(pid, signal);
    }

    private static int pidOf(Process p) {
        Matcher m = Pattern.compile("pid=(\\d+)").matcher(String.valueOf(p));
        if (m.find()) return Integer.parseInt(m.group(1));
        try {
            java.lang.reflect.Field f = p.getClass().getDeclaredField("pid");
            f.setAccessible(true);
            return f.getInt(p);
        } catch (Exception e) {
            return -1;
        }
    }

    // ---- the notification
    private void startForegroundNote() {
        NotificationManager nm = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
        if (nm != null && Build.VERSION.SDK_INT >= 26 && nm.getNotificationChannel(CHANNEL) == null)
            nm.createNotificationChannel(new NotificationChannel(CHANNEL, Look.L("Armar el código del juego", "Build the game's code"),
                    NotificationManager.IMPORTANCE_LOW));
        if (Build.VERSION.SDK_INT >= 29)
            startForeground(NOTE, notification(false), Build.VERSION.SDK_INT >= 34 ? ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC : 0);
        else
            startForeground(NOTE, notification(false));
    }

    private void note() {
        long now = System.currentTimeMillis();
        if (now - lastNote < 1000) return;
        lastNote = now;
        NotificationManager nm = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
        if (nm != null && (job.active() || imp.status.equals("running"))) nm.notify(NOTE, notification(false));
    }

    private Notification notification(boolean ended) {
        Intent open = new Intent(this, NfscActivity.class).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP);
        PendingIntent pi = PendingIntent.getActivity(this, 0, open, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
        Notification.Builder b = Build.VERSION.SDK_INT >= 26 ? new Notification.Builder(this, CHANNEL) : new Notification.Builder(this);
        b.setSmallIcon(R.drawable.ic_note).setContentIntent(pi).setOnlyAlertOnce(true);
        boolean importing = imp.status.equals("running");
        if (ended && (imp.status.equals("failed") || imp.status.equals("done") && job.status.equals("idle"))) {
            boolean ok = imp.status.equals("done");
            b.setContentTitle(ok ? Look.L("Tu juego está listo", "Your game is ready")
                                 : Look.L("No se pudo importar el juego", "The game couldn't be imported"))
             .setContentText(ok ? Look.L("Tocá para jugar.", "Tap to play.") : Look.L("Tocá para ver por qué.", "Tap to see why."))
             .setAutoCancel(true);
            return b.build();
        }
        if (ended) {
            boolean ok = job.status.equals("done");
            b.setContentTitle(ok ? Look.L("El código del juego está listo", "The game's code is ready")
                                 : Look.L("No se pudo armar el código del juego", "The game's code couldn't be built"))
             .setContentText(ok ? Look.L("Tocá para jugar.", "Tap to play.") : Look.L("Tocá para ver por qué.", "Tap to see why."))
             .setAutoCancel(true);
            return b.build();
        }
        int percent = importing ? (int) (Math.max(0, imp.fraction) * 100) : BuilderText.percent(job);
        b.setContentTitle(importing ? Look.L("Importando tu juego", "Importing your game") : Look.L("Armando el código del juego", "Building the game's code"))
         .setContentText(importing ? imp.line : BuilderText.status(job))
         .setOngoing(true)
         .setProgress(100, Math.max(0, percent), percent < 0);
        Intent stop = new Intent(this, BuilderService.class).setAction(ACTION_CANCEL);
        b.addAction(new Notification.Action.Builder(null, Look.L("Cancelar", "Cancel"), Build.VERSION.SDK_INT >= 26
                ? PendingIntent.getForegroundService(this, 1, stop, PendingIntent.FLAG_IMMUTABLE)
                : PendingIntent.getService(this, 1, stop, PendingIntent.FLAG_IMMUTABLE)).build());
        return b.build();
    }
}
