// nfsc-android: SpeedBreaker: Carbon on Android. GPL-3.0-or-later (see COPYING).
package com.nfsc.port;

import android.app.Dialog;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.content.pm.ActivityInfo;
import android.os.Build;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.system.Os;
import android.util.Log;
import android.view.Display;
import android.view.Surface;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

import org.libsdl.app.SDLActivity;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * The game's activity. The APK carries no game code: the runtime with the code recompiled from the player's own
 * default.xex (libspeedbreaker.so) is built on the phone by the app (BuilderService, from the imported game's files),
 * into the app's private folder (where code may be loaded), and SDL runs its SDL_main. A library built elsewhere may
 * still be copied into Android/data/com.nfsc.native/files/ (adb push) or imported from a folder. Without it, the
 * launcher (libnfsc_launcher.so) waits behind our page (MissingPage), which says what is missing.
 *
 * Folders (environment variables the runtime reads, user/paths.h):
 *   NFSMW_GAME_DIR  Android/data/com.nfsc.native/files/game/files   the extracted disc (78 files)
 *   XDG_DATA_HOME   Android/data/com.nfsc.native/files/data         settings, saves, logs (speedbreaker-carbon/)
 *   XDG_CACHE_HOME  the app's cache folder                          shader and pipeline caches
 */
public class NfscActivity extends SDLActivity {
    static final String TAG = "NFSC";
    static final String GAME_LIB = "libspeedbreaker.so";

    /**
     * Samsung's Game Booster (its panel and profiles) ignores the manifest's category: it takes the one the installer
     * set. Installed as its own installer (adb install -i com.nfsc.native), the app may set it itself; else this is
     * refused and nothing changes. As the MH ports.
     */
    private void declareGame() {
        try {
            getPackageManager().setApplicationCategoryHint(getPackageName(), android.content.pm.ApplicationInfo.CATEGORY_GAME);
            jlog("category hint: game");
        } catch (RuntimeException e) {
            jlog("category hint: " + e.getMessage());
        }
    }

    File gameLib() {
        return new File(getFilesDir(), GAME_LIB);
    }

    /** The phase-1 test runtime (no game in it) is ~8 MB; the real code is ~53 MB. A library this small is not the game. */
    static final long MIN_GAME_LIB = 20L << 20;

    /** The app's own log (data/speedbreaker-carbon/logs/java.txt), from the first line of onCreate: what the Java side
     *  did (folders, the game's code, picked files, errors), even when the native side never starts. Shared with
     *  the native log (shareFile) and from the missing-code page. */
    static File jlogFile;

    static void jlog(String s) {
        Log.i(TAG, s);
        File f = jlogFile;
        if (f == null)
            return;
        synchronized (NfscActivity.class) {
            try (java.io.FileWriter w = new java.io.FileWriter(f, true)) {
                w.write(new java.text.SimpleDateFormat("yyyy-MM-dd HH:mm:ss.SSS", Locale.US).format(new java.util.Date()) + " " + s + "\n");
            } catch (Exception ignored) {
            }
        }
    }

    void startJavaLog(File ext) {
        try {
            File logs = new File(ext, "data/speedbreaker-carbon/logs");
            logs.mkdirs();
            File f = new File(logs, "java.txt");
            if (f.length() > (512 << 10)) {
                File old = new File(logs, "java-old.txt");
                old.delete();
                f.renameTo(old);
            }
            jlogFile = f;
            String version = "?";
            try {
                version = getPackageManager().getPackageInfo(getPackageName(), 0).versionName;
            } catch (Exception ignored) {
            }
            android.os.StatFs st = new android.os.StatFs(ext.getAbsolutePath());
            jlog("---- start: app " + version + ", " + Build.MANUFACTURER + " " + Build.MODEL + ", Android " + Build.VERSION.RELEASE
                + " (API " + Build.VERSION.SDK_INT + "), " + ext + ", " + (st.getAvailableBytes() >> 20) + " MB free");
        } catch (Exception e) {
            Log.e(TAG, "java log: " + e);
        }
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        File ext = getExternalFilesDir(null);
        if (ext != null)
            startJavaLog(ext);
        declareGame();
        try {
            if (ext != null) {
                File game = new File(ext, "game/files");
                File data = new File(ext, "data");
                game.mkdirs();
                data.mkdirs();
                Os.setenv("NFSMW_GAME_DIR", game.getAbsolutePath(), true);
                Os.setenv("XDG_DATA_HOME", data.getAbsolutePath(), true);
            }
            Os.setenv("HOME", getFilesDir().getAbsolutePath(), true);
            // The app's version (android/version.properties): the runtime logs it beside its own and says when they differ.
            Os.setenv("NFSC_APP_VERSION", Notices.version(this), true);
            Os.setenv("XDG_CACHE_HOME", getCacheDir().getAbsolutePath(), true);
            if (ext != null) {
                // Development: files/env.txt (KEY=VALUE lines) for the runtime's NFSMW_* switches, and
                // files/gpu_selftest for the renderer's check on this GPU (NFSMW_GPU_SELFTEST).
                // The log's cap and how many sessions' logs stay (Settings > System, nfsc-port.ini): read
                // before the runtime starts its log.
                File ini = new File(ext, "data/speedbreaker-carbon/nfsc-port.ini");
                int capMb = 8, kept = 10;
                if (ini.isFile()) {
                    try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(ini))) {
                        for (String line; (line = r.readLine()) != null; ) {
                            if (line.startsWith("log_cap_mb="))
                                capMb = Integer.parseInt(line.substring(11).trim());
                            else if (line.startsWith("logs_kept="))
                                kept = Integer.parseInt(line.substring(10).trim());
                        }
                    } catch (Exception e) {
                        Log.w(TAG, "nfsc-port.ini: " + e);
                    }
                }
                Os.setenv("NFSMW_LOG_MAX_KB", Integer.toString(Math.max(1, capMb) * 1024), true);
                Os.setenv("NFSMW_LOG_KEEP", Integer.toString(Math.max(1, kept)), true);
                if (new File(ext, "gpu_selftest").isFile())
                    Os.setenv("NFSMW_GPU_SELFTEST", "1", true);
                File env = new File(ext, "env.txt");
                if (env.isFile()) {
                    try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(env))) {
                        for (String line; (line = r.readLine()) != null; ) {
                            line = line.trim();
                            int eq = line.indexOf('=');
                            if (line.isEmpty() || line.startsWith("#") || eq <= 0)
                                continue;
                            Os.setenv(line.substring(0, eq).trim(), line.substring(eq + 1).trim(), true);
                            jlog("env: " + line);
                        }
                    }
                }
            }
        } catch (Exception e) {
            jlog("setenv: " + e);
        }
        if (ext != null)
            importGameLib(new File(ext, GAME_LIB));
        // The save folder (Settings > System > Save folder): a change chosen last time applied, then the folder looked
        // at; with a problem the game waits under its notice (SaveFolderActivity.gate).
        gateBlocked = ext != null && !SaveFolderActivity.before(this);
        super.onCreate(savedInstanceState);
        // The game's library is loaded by the JVM too (SDL then dlopens the same one), so its JNI methods
        // (nativePicked, nativeCopyProgress) resolve.
        File lib = gameLib();
        jlog("game's code: " + (lib.isFile() ? lib.length() + " bytes, " + new java.util.Date(lib.lastModified()) : "none"));
        if (lib.isFile() && lib.length() < MIN_GAME_LIB) {
            // The test runtime (no game): the missing-code page, to import the real one.
            jlog("game's code: " + lib.length() + " bytes is the test runtime, not the game: the missing-code page");
            testRuntime = lib.length();
        } else if (lib.isFile() && !gameFilesInstalled()) {
            jlog("the game's files aren't in the game folder yet: the import page");
        } else if (lib.isFile() && importAsked(ext)) {
            jlog("the import page, asked from Settings > System (to update the game's code or files)");
        } else if (lib.isFile() && !codeReady()) {
            if (BuilderService.libBuiltHere(this))
                jlog("game's code: built on this phone with another version of the app (" + BuilderTools.readText(BuilderService.libId(this))
                    + ", this app's kit " + BuilderTools.apkKitId(this) + "): the page, to update it");
            else
                jlog("game's code: not built here and from another version of the app (" + BuilderService.foreignCurrent(this)
                    + "): the page, to build it");
        } else if (lib.isFile() && gateBlocked) {
            jlog("the save folder has a problem: the game waits for the player's answer");
        } else if (lib.isFile()) {
            try {
                startMarker(ext);
                System.load(lib.getAbsolutePath());
                libLoaded = true;
                hasGame = true;
            } catch (Throwable t) {
                jlog("System.load " + lib + ": " + t);
            }
        }
        fullscreen();
        if (gateBlocked && lib.isFile() && gameFilesInstalled() && codeReady())
            SaveFolderActivity.gate(this);
        else if (!hasGame)
            showMissingPage();
        if (hasGame && SaveStore.chosen(this) != null)
            ticker.postDelayed(inUse, 5 * 60 * 1000);
        // A copy signed by someone else, a new version out (asked of GitHub at most once a day): said over the start.
        Notices.atStart(this);
        Notices.checkInBackground(this);
    }

    /** From the native menu (Settings > Credits): a page in the browser (the releases, the Discord). */
    public void openUrl(String url) {
        runOnUiThread(() -> {
            try {
                startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url)));
            } catch (Exception e) {
                jlog("open " + url + ": " + e);
                android.widget.Toast.makeText(this, url, android.widget.Toast.LENGTH_LONG).show();
            }
        });
    }

    boolean hasGame;
    boolean safeMode;
    boolean gateBlocked;              // the save folder's check found a problem: the game waits (SaveFolderActivity.gate)
    String gateFailed;
    SaveStore.Problem gateProblem;

    /** The save folder's in-use mark, renewed while the game runs (another phone sees it fresh: SaveStore.check). */
    final Runnable inUse = new Runnable() {
        @Override public void run() {
            SaveStore.mark(NfscActivity.this);
            ticker.postDelayed(this, 5 * 60 * 1000);
        }
    };

    // ---- Settings > System, from the native menu (port_jni.cpp): our screens over the game (it pauses under them)
    /** 0 Import save, 1 Export save, 2 Save folder. */
    public void showSaves(int which) {
        runOnUiThread(() -> {
            try {
                if (which == 2)
                    startActivity(new Intent(this, SaveFolderActivity.class));
                else
                    startActivity(new Intent(this, SaveActivity.class).putExtra(SaveActivity.EXTRA_EXPORT, which == 1));
            } catch (Exception e) {
                jlog("saves screen: " + e);
            }
        });
    }

    /** The save folder for the menu's row: its name, or "" (the game's own). */
    public String saveFolderShown() {
        File f = SaveStore.chosen(this);
        return f == null ? "" : f.getName().equals(SaveStore.SUB) && f.getParentFile() != null ? f.getParentFile().getName() : f.getName();
    }

    public void showShortcut() {
        runOnUiThread(() -> startActivity(new Intent(this, ShortcutActivity.class)));
    }

    /** System > Exit game: the app closes; the save folder's mark goes (the save isn't open here any more). */
    public void exitGame() {
        runOnUiThread(() -> {
            File ext = getExternalFilesDir(null);
            if (ext != null)
                new File(ext, "data/speedbreaker-carbon/launch_pending").delete();
            File f = SaveStore.chosen(this);
            if (f != null)
                SaveStore.unmark(this, f);
            jlog("exit (System > Exit game)");
            finishAndRemoveTask();
            ticker.postDelayed(() -> Runtime.getRuntime().exit(0), 400);
        });
    }

    /** Settings > System > Update the game's code (openImportPage) left this flag: the import page once, with PLAY. */
    boolean importAsked(File ext) {
        File flag = ext != null ? new File(ext, "data/speedbreaker-carbon/show_import") : null;
        return flag != null && flag.isFile() && flag.delete();
    }

    /** From the native menu (Settings > System > Update the game's code): the app again, on the import page. */
    public void openImportPage() {
        File ext = getExternalFilesDir(null);
        try (FileOutputStream o = new FileOutputStream(new File(ext, "data/speedbreaker-carbon/show_import"))) {
            o.write('1');
        } catch (Exception e) {
            jlog("show_import: " + e);
        }
        jlog("the import page asked from the settings: restarting");
        runOnUiThread(this::restartApp);
    }
    String crashedLog;  // the native log of the start that ended early

    /** The game is about to start: a marker the native side removes a minute in, or when the app goes to the
     *  background (port.cpp). Still there now: the last start ended before that (a crash, the system closing it), so
     *  this one is in safe mode (NFSC_SAFE_MODE: 60 FPS at most, the low-end mode, no Smooth Motion, the renderer's
     *  compatible path), quietly: the log says so, and Settings > System > Share the log carries it. */
    void startMarker(File ext) {
        if (ext == null)
            return;
        File marker = new File(ext, "data/speedbreaker-carbon/launch_pending");
        if (marker.isFile()) {
            safeMode = true;
            crashedLog = newestNativeLog();
            try {
                Os.setenv("NFSC_SAFE_MODE", "1", true);
            } catch (Exception e) {
                jlog("setenv: " + e);
            }
            jlog("the last start ended early (" + crashedLog + "): safe mode");
        }
        if (safeMode) {
            // The renderer's compatible path (the one Mali runs anyway): ordinary descriptor sets instead of push
            // descriptors, DXT textures decoded to RGBA8 instead of sampled as BC.
            try {
                Os.setenv("NFSMW_PUSH_FALLBACK", "1", true);
                Os.setenv("NFSMW_DECODE_BC", "1", true);
                jlog("compatible renderer (safe mode): no push descriptors, BC decoded");
            } catch (Exception e) {
                jlog("setenv: " + e);
            }
        }
        try (FileOutputStream o = new FileOutputStream(marker)) {
            o.write(Long.toString(System.currentTimeMillis()).getBytes("UTF-8"));
        } catch (Exception e) {
            jlog("marker: " + e);
        }
    }

    long testRuntime;  // the size of a test runtime found instead of the game's code, else 0
    MissingPage missingPage;

    /** No game code on the phone: our page over SDL's surface (the launcher only reports and waits). */
    void showMissingPage() {
        current = this;
        missingPage = new MissingPage(this, this::restartApp, this::finish, this::pickImportFolder, this::importButton,
            () -> shareFile(newestNativeLog(), "text/plain"), this::startBuild, () -> BuilderService.stop(this), this::startOverBuild);
        addContentView(missingPage, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        // (built here with another kit, or put there by hand for another version of the app)
        boolean outdated = gameLib().isFile() && gameLib().length() >= MIN_GAME_LIB && !codeReady();
        if (codeReady())
            missingPage.codeStatus(1, Look.L("Código del juego: listo", "The game's code: ready"));
        else if (outdated)
            missingPage.codeStatus(-1, Look.L("Código del juego: de otra versión de la app (hay que actualizarlo)",
                "The game's code: from another version of the app (it has to be updated)"));
        if (gameFilesInstalled())
            missingPage.filesStatus(1, Look.L("Archivos del juego: listos", "The game's files: ready"));
        if (codeReady() && gameFilesInstalled())
            missingPage.ready();
        else if (gameFilesInstalled())
            missingPage.canBuild(outdated);
        BuilderService.lastFailure(this);
        BuilderService.listen(builderRefresh);
        builderRefresh.run();
        ticker.postDelayed(tick, 1000);
        // An update of the app: the library built here goes with its old kit; built again with this one (a link, as a
        // rule: the objects stay), by itself.
        if (outdated && gameFilesInstalled() && !BuilderService.busy() && BuilderTools.zigInstalled(this)) {
            jlog("game's code: updating it for this version of the app");
            startBuild();
        }
        if (testRuntime > 0)
            missingPage.codeStatus(-1, Look.L("El código del juego que hay no sirve: importá el libspeedbreaker.so que vino con la app",
                "The game's code that is there is no good: import the libspeedbreaker.so that came with the app"));
        jlog("missing-code page shown" + (testRuntime > 0 ? " (a test runtime is there)" : ""));
    }

    boolean restarting;  // (an import that ended with the code there: the game starts once)
    /** The builder's state on the page (BuilderService's listeners, and every second while it runs: its time). */
    final Runnable builderRefresh = () -> {
        if (missingPage == null)
            return;
        BuilderService.Job j = BuilderService.job;
        BuilderService.Import im = BuilderService.imp;
        // (the screen stays on while a build runs with the page in front, as the MH ports' builder: a phone that turns
        // it off a few minutes in, unplugged, came back to a black page at the end, the Galaxy S25; the import goes on
        // with it off, in the service, but its page is better seen)
        if (j.active() || im.status.equals("running"))
            getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else
            getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        String[] stopped = BuilderService.importStopped(this);
        missingPage.importing(im, stopped, gameFilesInstalled());
        if (im.status.equals("running") || (stopped != null || !im.status.equals("idle") && !im.status.equals("done")) && !gameFilesInstalled())
            return;  // (the import first: the build waits for the game's files)
        missingPage.builder(j, BuilderService.interrupted(this));
        if (j.status.equals("done") && codeReady() && gameFilesInstalled())
            missingPage.ready();
        // an import that ended with the code already there: the game starts (a new process loads it), as before
        if (im.status.equals("done") && j.status.equals("idle") && codeReady() && gameFilesInstalled() && !restarting) {
            restarting = true;
            jlog("import: the game is ready; starting it");
            missingPage.ready();
            missingPage.progress(false, -1, Look.L("¡Listo! Arrancando el juego…", "Done! Starting the game…"), false);
            new android.os.Handler(android.os.Looper.getMainLooper()).postDelayed(this::restartApp, 1500);
        }
    };

    /** IMPORTAR JUEGO (.iso): an import cut short (the app closed, cancelled) goes on with what it was importing, while
     *  the app may still read it; else the picker. */
    void importButton() {
        String[] r = BuilderService.importStopped(this);
        if (r != null && !r[0].equals("failed")) {
            Uri uri = Uri.parse(r[2]);
            boolean readable = false;
            for (android.content.UriPermission u : getContentResolver().getPersistedUriPermissions())
                readable |= u.getUri().equals(uri) && u.isReadPermission();
            if (readable) {
                jlog("import: going on with " + r[4] + " (" + r[0] + " before)");
                startImport(r[1].equals("image") ? uri : null, r[1].equals("tree") ? uri : null, r[3], r[4]);
                return;
            }
            jlog("import: " + r[4] + " can't be read again (no lasting permission): the picker");
            if (r[1].equals("tree")) {
                pickImportFolder();
                return;
            }
        }
        pickImage();
    }

    /** The import, in BuilderService (a foreground service: it goes on with the screen off or in another app). */
    void startImport(Uri image, Uri tree, String discRoot, String name) {
        runOnUiThread(() -> {
            if (Build.VERSION.SDK_INT >= 33 && checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS)
                    != android.content.pm.PackageManager.PERMISSION_GRANTED)
                requestPermissions(new String[] {android.Manifest.permission.POST_NOTIFICATIONS}, 0x4E90);
        });
        restarting = false;
        BuilderService.importGame(this, image, tree, discRoot, name != null && !name.isEmpty() ? name : "?");
        ui(() -> missingPage.progress(true, 0, Look.L("Abriendo el juego…", "Opening the game…"), false));
    }
    final android.os.Handler ticker = new android.os.Handler(android.os.Looper.getMainLooper());
    final Runnable tick = new Runnable() {
        @Override public void run() {
            if (BuilderService.job.active())
                builderRefresh.run();
            ticker.postDelayed(this, 1000);
        }
    };

    /** ARMAR EL CÓDIGO (or after an import, or an update of the app): the builder, in its foreground service. */
    void startBuild() {
        if (BuilderService.busy())
            return;
        if (!gameFilesInstalled()) {
            missingPage.progress(false, -1, Look.L("Primero importá tu juego (.iso).", "Import your game (.iso) first."), true);
            return;
        }
        long free = new android.os.StatFs(getFilesDir().getAbsolutePath()).getAvailableBytes();
        long need = BuilderService.buildNeed(this);
        if (free < need) {
            jlog("builder: " + (free >> 20) + " MB free, " + (need >> 20) + " needed");
            missingPage.progress(false, -1, Look.L("No hay lugar suficiente: hacen falta unos " + (need >> 20) + " MB libres (hay "
                + (free >> 20) + "). Liberá espacio y volvé a intentar.", "There isn't enough space: about " + (need >> 20)
                + " MB of free space is needed (there is " + (free >> 20) + "). Free some and try again."), true);
            return;
        }
        if (Build.VERSION.SDK_INT >= 33 && checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS)
                != android.content.pm.PackageManager.PERMISSION_GRANTED)
            requestPermissions(new String[] {android.Manifest.permission.POST_NOTIFICATIONS}, 0x4E90);
        jlog("builder: started (" + (free >> 20) + " MB free)");
        BuilderService.start(this);
        missingPage.progress(true, 0, Look.L("Arrancando…", "Starting…"), false);
        builderRefresh.run();
    }

    /** EMPEZAR DE CERO: what a stopped build left is deleted (the compiler downloaded stays), then it starts again. */
    void startOverBuild() {
        if (BuilderService.busy())
            return;
        Look.notice(this, Look.L("Empezar de cero", "Start over"), Look.L("Se borra lo que el armado ya hizo (el compilador "
            + "descargado queda) y vuelve a empezar desde el principio.", "What the build has done so far is deleted (the "
            + "downloaded compiler stays) and it starts again from the beginning."), false,
            new Look.Choice(Look.L("Empezar de cero", "Start over"), true, () -> new Thread(() -> {
                BuilderService.startOver(this);
                runOnUiThread(this::startBuild);
            }, "builder-clear").start()),
            new Look.Choice(Look.L("Volver", "Back"), false, () -> { }));
    }

    @Override
    protected void onDestroy() {
        BuilderService.unlisten(builderRefresh);
        ticker.removeCallbacks(tick);
        ticker.removeCallbacks(inUse);
        super.onDestroy();
    }

    /** The newest native session log (data/speedbreaker-carbon/logs/*.log), or null. */
    String newestNativeLog() {
        File ext = getExternalFilesDir(null);
        File[] logs = ext != null ? new File(ext, "data/speedbreaker-carbon/logs").listFiles((d, n) -> n.endsWith(".log")) : null;
        File best = null;
        if (logs != null)
            for (File f : logs)
                if (best == null || f.lastModified() > best.lastModified())
                    best = f;
        return best != null ? best.getAbsolutePath() : null;
    }

    /** The launcher (libnfsc_launcher.so, its thread): the GPU's line and whether default.xex is there; true: our page shows them. */
    public boolean launcherInfo(String gpu, boolean haveXex) {
        runOnUiThread(() -> {
            if (missingPage != null)
                missingPage.report(gpu, haveXex);
        });
        return !hasGame;
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if (missingPage != null) {
            // Our page's buttons take the pad and the keys (SDL would take them first); Back closes the app.
            int key = event.getKeyCode();
            if (key == KeyEvent.KEYCODE_BACK || key == KeyEvent.KEYCODE_BUTTON_B || key == KeyEvent.KEYCODE_ESCAPE) {
                if (event.getAction() == KeyEvent.ACTION_UP)
                    finish();
                return true;
            }
            if (key == KeyEvent.KEYCODE_BUTTON_A && event.getAction() == KeyEvent.ACTION_UP) {
                View f = getCurrentFocus();
                if (f != null)
                    f.performClick();
                return true;
            }
            if (getWindow().superDispatchKeyEvent(event))
                return true;
        }
        return super.dispatchKeyEvent(event);
    }

    /** SDL's message boxes (the runtime's errors and notices) as our neon notice. */
    @Override
    protected void messageboxCreateAndShow(Bundle args) {
        int flags = args.getInt("flags");
        int[] buttonFlags = args.getIntArray("buttonFlags");
        int[] buttonIds = args.getIntArray("buttonIds");
        String[] texts = args.getStringArray("buttonTexts");
        if (buttonFlags == null || buttonIds == null || texts == null || texts.length == 0) {
            texts = new String[] {"OK"};
            buttonIds = new int[] {0};
            buttonFlags = new int[] {1};
        }
        Look.Choice[] choices = new Look.Choice[texts.length];
        for (int i = 0; i < texts.length; i++) {
            final int id = buttonIds[i];
            boolean main = (buttonFlags[i] & 0x1) != 0 || texts.length == 1;  // SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT
            choices[i] = new Look.Choice(texts[i], main, () -> {
                synchronized (messageboxSelection) {
                    messageboxSelection[0] = id;
                    messageboxSelection.notify();
                }
            });
        }
        boolean warning = (flags & 0x30) != 0;  // SDL_MESSAGEBOX_ERROR, _WARNING
        if (warning) {
            // An error: its log to share, then as the main button (the runtime waits for an answer).
            int mainId = buttonIds[0];
            for (int i = 0; i < texts.length; i++)
                if ((buttonFlags[i] & 0x1) != 0)
                    mainId = buttonIds[i];
            final int answer = mainId;
            Look.Choice[] more = new Look.Choice[choices.length + 1];
            more[0] = new Look.Choice(Look.L("Compartir registro", "Share the log"), false, () -> {
                shareFile(newestNativeLog(), "text/plain");
                synchronized (messageboxSelection) {
                    messageboxSelection[0] = answer;
                    messageboxSelection.notify();
                }
            });
            System.arraycopy(choices, 0, more, 1, choices.length);
            choices = more;
        }
        String title = args.getString("title");
        Look.notice(this, title != null ? title : "NFS Carbon", args.getString("message"), warning, choices);
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus)
            fullscreen();
    }

    /** Edge to edge, without the status and navigation bars (a swipe shows them for a moment). */
    void fullscreen() {
        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(false);
            WindowInsetsController c = getWindow().getInsetsController();
            if (c != null) {
                c.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
        }
        if (Build.VERSION.SDK_INT >= 28) {
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(lp);
        }
    }

    // ---- Called from the native side (port/port_jni.cpp), on SDL's thread --------------------------------------

    static native void nativePicked(int kind, int fd, String name, String path, String text, String error);
    static native void nativeCopyProgress(boolean running, long done, long total, String file);

    /** The game's native side, guarded: a game's code from another version may lack a method (UnsatisfiedLinkError);
     *  that is logged and shown instead of closing the app. */
    void picked(int kind, int fd, String name, String path, String text, String error) {
        try {
            nativePicked(kind, fd, name, path, text, error);
        } catch (Throwable t) {
            nativeMissing(t);
        }
    }

    void copyProgress(boolean running, long done, long total, String file) {
        try {
            nativeCopyProgress(running, done, total, file);
        } catch (Throwable t) {
            nativeMissing(t);
        }
    }

    void nativeMissing(Throwable t) {
        jlog("native call: " + t);
        runOnUiThread(() -> android.widget.Toast.makeText(this, Look.L("Este código del juego es de otra versión: importá el libspeedbreaker.so "
            + "que vino con esta app.", "This game's code is from another version: import the libspeedbreaker.so that came with this "
            + "app."), android.widget.Toast.LENGTH_LONG).show());
    }

    static final int PICK_ISO = 1, PICK_FOLDER = 2, PICK_LAYOUT = 3, PICK_DRIVER = 4;
    // Settings > Mods and cheats (port_jni.h Pick): a mod's folder, a mod's .zip, a Xenia patch file, a texture pack's folder.
    static final int PICK_MOD = 5, PICK_MOD_ZIP = 6, PICK_PATCHES = 7, PICK_TEXTURES = 8;
    volatile boolean cancelCopy;

    public void vibrate(int ms) {
        Vibrator v = (Vibrator) getSystemService(VIBRATOR_SERVICE);
        if (v == null || !v.hasVibrator())
            return;
        if (Build.VERSION.SDK_INT >= 26)
            v.vibrate(VibrationEffect.createOneShot(Math.max(1, ms), VibrationEffect.DEFAULT_AMPLITUDE));
        else
            v.vibrate(ms);
    }

    public void shareText(String subject, String text) {
        runOnUiThread(() -> {
            Intent i = new Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_SUBJECT, subject)
                .putExtra(Intent.EXTRA_TEXT, text);
            startActivity(Intent.createChooser(i, subject));
        });
    }

    /** A copy of the file (the log) in the cache, handed out by LogProvider. */
    public void shareFile(String path, String mime) {
        File dst = LogProvider.report(this);
        try (OutputStream out = new FileOutputStream(dst)) {
            byte[] buf = new byte[1 << 16];
            if (path != null && new File(path).isFile())
                try (InputStream in = new FileInputStream(path)) {
                    for (int n; (n = in.read(buf)) > 0; )
                        out.write(buf, 0, n);
                }
            File builderLog = BuilderService.logFile(this);
            if (builderLog.isFile()) {
                out.write(("\n==== builder.txt (the game's code built on the phone) ====\n").getBytes("UTF-8"));
                try (java.io.RandomAccessFile in = new java.io.RandomAccessFile(builderLog, "r")) {
                    in.seek(Math.max(0, in.length() - (1L << 20)));
                    for (int k; (k = in.read(buf)) > 0; )
                        out.write(buf, 0, k);
                }
            }
            if (jlogFile != null && jlogFile.isFile()) {
                out.write(("\n==== java.txt (the app's side) ====\n").getBytes("UTF-8"));
                try (InputStream in = new FileInputStream(jlogFile)) {
                    for (int n; (n = in.read(buf)) > 0; )
                        out.write(buf, 0, n);
                }
            }
            // The reports of the last crashes and hangs, and the session before this one (a start that ended early).
            File[] logs = jlogFile != null ? jlogFile.getParentFile().listFiles() : null;
            if (logs != null) {
                java.util.Arrays.sort(logs, (a, b) -> Long.compare(b.lastModified(), a.lastModified()));
                int reports = 0, sessions = 0;
                for (File f : logs) {
                    String n = f.getName();
                    boolean report = (n.startsWith("crash-") || n.startsWith("hang-")) && n.endsWith(".txt") && reports < 4;
                    boolean session = n.endsWith(".log") && path != null && !f.getAbsolutePath().equals(new File(path).getAbsolutePath()) && sessions < 1;
                    if (!report && !session)
                        continue;
                    if (report) reports++; else sessions++;
                    out.write(("\n==== " + n + " ====\n").getBytes("UTF-8"));
                    try (java.io.RandomAccessFile in = new java.io.RandomAccessFile(f, "r")) {
                        long from = Math.max(0, in.length() - (2L << 20));  // the last 2 MB
                        in.seek(from);
                        for (int k; (k = in.read(buf)) > 0; )
                            out.write(buf, 0, k);
                    }
                }
            }
        } catch (Exception e) {
            jlog("share " + path + ": " + e);
            return;
        }
        runOnUiThread(() -> {
            Intent i = new Intent(Intent.ACTION_SEND).setType(mime).putExtra(Intent.EXTRA_STREAM, LogProvider.uri(this))
                .putExtra(Intent.EXTRA_SUBJECT, "NFS Carbon (Android) log").addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
            startActivity(Intent.createChooser(i, "Log"));
        });
    }

    public void pickFile(int kind) {
        runOnUiThread(() -> {
            Intent i;
            if (kind == PICK_FOLDER || kind == PICK_MOD || kind == PICK_TEXTURES)
                i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
            else {
                i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
                    .setType(kind == PICK_LAYOUT ? "text/*" : "*/*");
            }
            try {
                startActivityForResult(i, 0x4E00 + kind);
            } catch (Exception e) {
                picked(kind, -1, "", "", "", "No file picker: " + e);
            }
        });
    }

    public void cancelCopy() { cancelCopy = true; }

    static final int REQ_GAME_LIB = 0x4E80, REQ_FOLDER = 0x4E81, REQ_IMAGE = 0x4E82;
    static final long XEX_SIZE = 4866048L;  // the Collector's Edition's default.xex (the runtime's own check)

    /** The game's 78 files are in the game folder (its default.xex at the size the runtime checks). */
    boolean gameFilesInstalled() {
        File ext = getExternalFilesDir(null);
        return ext != null && new File(ext, "game/files/default.xex").length() == XEX_SIZE;
    }

    /** The game's code in the private folder (the real one, not the test runtime); one built on this phone only with
     *  this version of the app's kit (BuilderService.libCurrent: else it is built again, see showMissingPage). */
    boolean codeReady() {
        return BuilderService.codeReady(this);
    }

    /** A library's version markers against this app's: null when it carries NFSC_PORT_ABI=<PORT_ABI>,
     *  NFSC_PORT_VERSION=<version> and NFSC_PORT_BUILD=<build> (the versionCode: the 1.0.0 alpha's code has none), else
     *  why not (BuilderService.foreignCurrent). */
    static String libVersionCheck(File f, String version, String build) {
        String abi = null, ver = null, code = null, tail = "";
        byte[] buf = new byte[1 << 20];
        try (InputStream in = new FileInputStream(f)) {
            for (int k; (abi == null || ver == null || code == null) && (k = in.read(buf)) > 0; ) {
                String s = tail + new String(buf, 0, k, java.nio.charset.StandardCharsets.ISO_8859_1);
                if (abi == null)
                    abi = markValue(s, "NFSC_PORT_ABI=");
                if (ver == null)
                    ver = markValue(s, "NFSC_PORT_VERSION=");
                if (code == null)
                    code = markValue(s, "NFSC_PORT_BUILD=");
                tail = s.substring(Math.max(0, s.length() - 64));
            }
        } catch (Exception e) {
            return String.valueOf(e);
        }
        if (!Integer.toString(PORT_ABI).equals(abi))
            return "version marker " + abi + ", this app's " + PORT_ABI;
        if (ver == null || !ver.equals(version))
            return "made for the app " + (ver != null ? ver : "before 1.0.0") + ", this one is " + version;
        if (code == null || !code.equals(build))
            return "made for the app " + ver + " (" + (code != null ? code : "an earlier build") + "), this one is " + version
                + " (" + build + ")";
        return null;
    }

    /** The digits and dots right after `mark` in `s`, or null (not there, or cut at the end: the next read has it). */
    static String markValue(String s, String mark) {
        int i = s.indexOf(mark);
        if (i < 0)
            return null;
        int b = i + mark.length(), e = b;
        while (e < s.length() && (Character.isDigit(s.charAt(e)) || s.charAt(e) == '.'))
            e++;
        return e < s.length() ? s.substring(b, e) : null;
    }

    /** A library this app can load: an ELF for arm64 of the game's size carrying this APK's version marker
     *  (NFSC_PORT_ABI=<n>). Null when it is, else why not (for the builder's check of what it linked). */
    static String checkGameLib(File f) {
        try (InputStream in = new FileInputStream(f)) {
            byte[] buf = new byte[1 << 20], head = new byte[20];
            int got = 0, match = 0, abi = -1;
            long n = 0;
            for (int k; (k = in.read(buf)) > 0; ) {
                if (got < 20) {
                    int c = Math.min(20 - got, k);
                    System.arraycopy(buf, 0, head, got, c);
                    got += c;
                }
                for (int i = 0; i < k && abi < 0; i++) {
                    if (match == ABI_MARK.length) {
                        if (buf[i] >= '0' && buf[i] <= '9')
                            abi = buf[i] - '0';
                        match = 0;
                    } else if (buf[i] == ABI_MARK[match])
                        match++;
                    else
                        match = buf[i] == ABI_MARK[0] ? 1 : 0;
                }
                n += k;
            }
            boolean elf = got >= 20 && head[0] == 0x7F && head[1] == 'E' && head[2] == 'L' && head[3] == 'F';
            int machine = (head[18] & 0xFF) | ((head[19] & 0xFF) << 8);
            if (!elf || head[4] != 2 || head[5] != 1 || machine != 183 || n < MIN_GAME_LIB)
                return "not an arm64 library of the game's size (" + n + " bytes)";
            if (abi != PORT_ABI)
                return "version marker " + abi + ", this app's " + PORT_ABI;
            return null;
        } catch (Exception e) {
            return String.valueOf(e);
        }
    }

    void pickWith(Intent i, int request) {
        try {
            startActivityForResult(i, request);
            jlog("picker opened (" + Integer.toHexString(request) + ")");
        } catch (Exception e) {
            jlog("picker: " + e);
            if (missingPage != null)
                missingPage.progress(false, -1, Look.L("Este teléfono no tiene un selector de archivos para elegir la carpeta.",
                    "This phone has no file picker to choose the folder with."), true);
        }
    }

    /** IMPORTAR CARPETA: the one flow (a folder with the image and the code, or the extracted disc). */
    void pickImportFolder() { pickWith(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), REQ_FOLDER); }
    /** The single-file alternatives. */
    void pickGameLib() { pickWith(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), REQ_GAME_LIB); }
    void pickImage() { pickWith(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), REQ_IMAGE); }

    static NfscActivity current;
    static int loggedTenth = -1;

    /** The native installer's progress (nativeInstall's thread): the page's bar and line, the log at each tenth. */
    static void installProgress(float fraction, String line) {
        int tenth = (int) (fraction * 10);
        if (tenth != loggedTenth || fraction <= 0) {
            loggedTenth = tenth;
            jlog("import: " + line);
        }
        NfscActivity a = current;
        if (a != null)
            a.runOnUiThread(() -> {
                if (a.missingPage != null)
                    a.missingPage.progress(true, fraction, line, false);
            });
    }

    void ui(Runnable r) { runOnUiThread(() -> { if (missingPage != null) r.run(); }); }

    /** The code picked or found: copied to the private folder as libspeedbreaker.so if it is an ELF for arm64
     *  (64-bit, little-endian, e_machine 183). Null when it worked, else the error. */
    String copyGameLib(Uri uri, String name) {
        File dst = gameLib(), tmp = new File(getFilesDir(), GAME_LIB + ".new");
        String error = null;
        long copied = 0;
        ui(() -> missingPage.codeStatus(0, Look.L("Copiando el código del juego…", "Copying the game's code…")));
        try (InputStream in = getContentResolver().openInputStream(uri); OutputStream out = new FileOutputStream(tmp)) {
            byte[] buf = new byte[1 << 20];
            byte[] head = new byte[20];
            int got = 0, match = 0, abi = -1;
            for (int n; (n = in.read(buf)) > 0; ) {
                if (got < 20) {
                    int k = Math.min(20 - got, n);
                    System.arraycopy(buf, 0, head, got, k);
                    got += k;
                }
                // The version marker (its digits right after it).
                for (int i = 0; i < n && abi < 0; i++) {
                    if (match == ABI_MARK.length) {
                        if (buf[i] >= '0' && buf[i] <= '9')
                            abi = buf[i] - '0';
                        match = 0;
                    } else if (buf[i] == ABI_MARK[match])
                        match++;
                    else
                        match = buf[i] == ABI_MARK[0] ? 1 : 0;
                }
                out.write(buf, 0, n);
                copied += n;
            }
            boolean elf = got >= 20 && head[0] == 0x7F && head[1] == 'E' && head[2] == 'L' && head[3] == 'F';
            int machine = (head[18] & 0xFF) | ((head[19] & 0xFF) << 8);
            if (!elf || head[4] != 2 || head[5] != 1 || machine != 183 || copied < MIN_GAME_LIB)
                error = Look.L("Ese libspeedbreaker.so no es el código del juego para este teléfono.",
                    "That libspeedbreaker.so isn't the game's code for this phone.");
            else if (abi != PORT_ABI)
                error = Look.L("Ese libspeedbreaker.so es de otra versión: usá el que vino con esta app.",
                    "That libspeedbreaker.so is from another version: use the one that came with this app.");
            if (error != null)
                jlog("game's code: elf " + elf + ", class " + head[4] + ", data " + head[5] + ", machine " + machine + ", " + copied
                    + " bytes, version " + abi + " (this app: " + PORT_ABI + ")");
        } catch (Exception e) {
            jlog("game's code: " + e);
            error = Look.L("No se pudo leer libspeedbreaker.so. Probá de nuevo.", "libspeedbreaker.so couldn't be read. Try again.");
        }
        if (error == null && !tmp.renameTo(dst))
            error = Look.L("No se pudo guardar el código del juego en el teléfono (¿hay lugar?).",
                "The game's code couldn't be saved on the phone (is there room?).");
        if (error == null)
            BuilderService.libId(this).delete();
        if (error != null)
            tmp.delete();
        final long bytes = copied;
        jlog("game's code from " + uri + ": " + (error != null ? error : bytes + " bytes"));
        if (error != null) {
            ui(() -> missingPage.codeStatus(-1, Look.L("Código del juego: no sirve", "The game's code: no good")));
            return error;
        }
        ui(() -> missingPage.codeStatus(1, Look.L("Código del juego: listo", "The game's code: ready")));
        return null;
    }

    static boolean libLoaded;
    /** The game's code this APK goes with: libspeedbreaker.so carries "NFSC_PORT_ABI=<n>" (runtime/port/port.cpp). */
    static final int PORT_ABI = 3;
    static final byte[] ABI_MARK = "NFSC_PORT_ABI=".getBytes(java.nio.charset.StandardCharsets.US_ASCII);

    /** The one flow, on its own thread: what the folder (or the single pick) holds, then the code, then the game's
     *  files (an image through the runtime's installer, or an extracted disc copied and verified), then the game. */
    void runImport(Uri tree, Uri libUri, Uri imageUri) {
        current = this;
        ui(() -> missingPage.progress(true, 0, Look.L("Buscando en la carpeta…", "Looking in the folder…"), false));
        new Thread(() -> {
            Uri lib = libUri, image = imageUri;
            String libName = lib != null ? displayName(lib) : null, imageName = image != null ? displayName(image) : null;
            String discRoot = null;
            List<String[]> discFiles = new ArrayList<>();
            try {
                if (tree != null) {
                    List<String[]> files = new ArrayList<>();  // {document id, relative path, size}
                    list(tree, DocumentsContract.getTreeDocumentId(tree), "", files, 0);
                    long bestSo = -1, bestIso = -1;
                    for (String[] f : files) {
                        String path = f[1], low = path.toLowerCase(Locale.US);
                        long size = Long.parseLong(f[2]);
                        String base = low.substring(low.lastIndexOf('/') + 1);
                        if (low.endsWith(".so") && size > bestSo) {
                            bestSo = size;
                            lib = DocumentsContract.buildDocumentUriUsingTree(tree, f[0]);
                            libName = path;
                        } else if ((low.endsWith(".iso") || low.endsWith(".xiso")) && size > bestIso) {
                            bestIso = size;
                            image = DocumentsContract.buildDocumentUriUsingTree(tree, f[0]);
                            imageName = path;
                        } else if (base.equals("default.xex") && size == XEX_SIZE && discRoot == null)
                            discRoot = path.contains("/") ? path.substring(0, path.lastIndexOf('/') + 1) : "";
                    }
                    if (discRoot != null)
                        for (String[] f : files)
                            if (f[1].startsWith(discRoot) && !f[1].toLowerCase(Locale.US).endsWith(".so")
                                    && !f[1].toLowerCase(Locale.US).endsWith(".iso") && !f[1].toLowerCase(Locale.US).endsWith(".xiso"))
                                discFiles.add(f);
                    jlog("folder: " + files.size() + " files; code " + libName + ", image " + imageName + ", extracted disc "
                        + (discRoot != null ? "'" + discRoot + "' (" + discFiles.size() + " files)" : "no"));
                    if (lib == null && image == null && discRoot == null) {
                        fail(Look.L("En esa carpeta no está el juego (.iso) ni libspeedbreaker.so. Elegí la carpeta donde los copiaste.",
                            "That folder holds neither the game (.iso) nor libspeedbreaker.so. Pick the folder you copied them to."));
                        return;
                    }
                }
                if (lib != null) {
                    String err = copyGameLib(lib, libName);
                    if (err != null) {
                        fail(err);
                        return;
                    }
                }
                if (image == null && discRoot == null) {
                    if (gameFilesInstalled()) {
                        done();
                        return;
                    }
                    if (!codeReady()) {
                        fail(Look.L("En esa carpeta no está tu juego (.iso). Elegí la carpeta donde lo copiaste.",
                            "Your game (.iso) isn't in that folder. Pick the folder you copied it to."));
                        return;
                    }
                    ui(() -> missingPage.progress(false, -1, Look.L("Código listo. Falta el juego (.iso): importá la carpeta donde está.",
                        "The code is ready. The game (.iso) is missing: import the folder it is in."), true));
                    return;
                }
                // Room for it all before it starts: the game's files and, without the code, its build.
                GameInstaller installer = new GameInstaller(this);
                File gameDir = new File(getExternalFilesDir(null), "game/files");
                long need = installer.need(gameDir) + (codeReady() ? 0 : BuilderService.buildNeed(this));
                long free = new android.os.StatFs(getExternalFilesDir(null).getAbsolutePath()).getAvailableBytes();
                jlog("import: " + (free >> 20) + " MB free, " + (need >> 20) + " MB needed (the game's files"
                    + (codeReady() ? "" : " and the build") + ")");
                if (free < need) {
                    java.util.Locale at = Look.es() ? new java.util.Locale("es") : Locale.US;
                    fail(String.format(at, Look.L("No hay lugar en el teléfono: para importar el juego y armar su código hacen falta "
                        + "%.1f GB libres y hay %.1f GB. Borrá lo que no uses (fotos, videos, apps) y volvé a intentar.",
                        "Not enough space on the phone: importing the game and building its code needs %.1f GB free and there are "
                        + "%.1f GB. Delete what you don't use (photos, videos, apps) and try again."), need / 1e9, free / 1e9));
                    return;
                }
                if (image != null)
                    startImport(image, null, "", imageName);
                else
                    startImport(null, tree, discRoot, displayName(tree));
            } catch (Throwable t) {
                jlog("import: " + android.util.Log.getStackTraceString(t));
                fail(Look.L("No se pudo leer la carpeta. Probá de nuevo; si vuelve a pasar, compartí el registro.",
                    "The folder couldn't be read. Try again; if it happens again, share the log."));
            }
        }, "nfsc-import").start();
    }

    void fail(String message) {
        jlog("import failed: " + message);
        ui(() -> missingPage.progress(false, -1, message, true));
    }

    /** Both there: the page says so and the game starts (a new process loads the code as the game). The game's files
     *  without the code: the builder makes it now, from them. */
    void done() {
        if (!codeReady()) {
            jlog("import: the game's files are in; the code isn't: the builder");
            ui(() -> {
                missingPage.filesStatus(1, Look.L("Archivos del juego: listos", "The game's files: ready"));
                missingPage.progress(false, -1, Look.L("Juego importado. Ahora se arma el código del juego en este teléfono.",
                    "Game imported. Now the game's code is built on this phone."), false);
                missingPage.canBuild(false);
                startBuild();
            });
            return;
        }
        jlog("import: the game is ready; starting it");
        ui(() -> {
            missingPage.filesStatus(1, Look.L("Archivos del juego: listos", "The game's files: ready"));
            missingPage.progress(false, -1, Look.L("¡Listo! Arrancando el juego…", "Done! Starting the game…"), false);
            missingPage.ready();
        });
        new android.os.Handler(android.os.Looper.getMainLooper()).postDelayed(this::restartApp, 1500);
    }

    void restartApp() {
        // (Not a start that went wrong: the next one isn't in safe mode.)
        File ext = getExternalFilesDir(null);
        if (ext != null)
            new File(ext, "data/speedbreaker-carbon/launch_pending").delete();
        Intent i = getPackageManager().getLaunchIntentForPackage(getPackageName());
        if (i != null) {
            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
            startActivity(i);
        }
        Runtime.getRuntime().exit(0);
    }

    /** From the native menu (Settings > Graphics > GPU driver: the driver chosen opens at a start; Settings > Mods and
     *  cheats > Restart the game: the mods saved load) and from a player's driver that failed at the start
     *  (runtime/video/gpu_driver.cpp): the app again. */
    public void restartGame() {
        jlog("restart asked by the game (GPU driver, mods)");
        runOnUiThread(this::restartApp);
    }

    /** An extracted disc in the picked folder: its files copied into the game folder, the bar on the page. */
    String copyDisc(Uri tree, String root, List<String[]> files) {
        File dst = new File(getExternalFilesDir(null), "game/files");
        long total = 0, done = 0;
        for (String[] f : files)
            total += Long.parseLong(f[2]);
        byte[] buf = new byte[1 << 20];
        long lastUi = 0;
        try {
            for (String[] f : files) {
                String rel = f[1].substring(root.length());
                File out = new File(dst, rel);
                out.getParentFile().mkdirs();
                Uri doc = DocumentsContract.buildDocumentUriUsingTree(tree, f[0]);
                try (InputStream in = getContentResolver().openInputStream(doc); OutputStream o = new FileOutputStream(out)) {
                    for (int n; (n = in.read(buf)) > 0; ) {
                        o.write(buf, 0, n);
                        done += n;
                        long now = System.currentTimeMillis();
                        if (now - lastUi > 200) {
                            lastUi = now;
                            final float fr = total > 0 ? (float) ((double) done / total) : 0;
                            final String line = String.format(Locale.US, "%s %s · %d / %d MB", Look.L("Copiando", "Copying"), rel, done >> 20, total >> 20);
                            installProgress(fr, line);
                        }
                    }
                }
            }
        } catch (Exception e) {
            return e.toString();
        }
        return null;
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == REQ_GAME_LIB || request == REQ_FOLDER || request == REQ_IMAGE) {
            Uri uri = data != null ? data.getData() : null;
            jlog("picked (" + Integer.toHexString(request) + "): " + (result == RESULT_OK && uri != null ? uri.toString() : "cancelled"));
            if (result == RESULT_OK && uri != null && request != REQ_GAME_LIB) {
                // (an import cut short goes on later, after the app was closed: the permission to read it, kept)
                try {
                    getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
                } catch (Exception e) {
                    jlog("picked: no lasting permission (" + e + ")");
                }
            }
            if (result == RESULT_OK && uri != null && missingPage != null)
                runImport(request == REQ_FOLDER ? uri : null, request == REQ_GAME_LIB ? uri : null, request == REQ_IMAGE ? uri : null);
            return;
        }
        int kind = request - 0x4E00;
        if (kind >= PICK_MOD && kind <= PICK_TEXTURES) {
            modPicked(kind, result == RESULT_OK && data != null ? data.getData() : null);
            return;
        }
        if (kind < PICK_ISO || kind > PICK_DRIVER)
            return;
        Uri uri = data != null ? data.getData() : null;
        if (result != RESULT_OK || uri == null) {
            picked(kind, -1, "", "", "", "");
            return;
        }
        String name = displayName(uri);
        jlog("picked (kind " + kind + "): " + name + " " + uri);
        if (kind == PICK_DRIVER) {  // (Settings > Graphics > Import a driver: unpacked into files/gpu_drivers)
            DriverImport.install(this, uri, (folder, shown, error) -> picked(PICK_DRIVER, -1, shown, folder, "", error));
            return;
        }
        try {
            if (kind == PICK_ISO) {
                ParcelFileDescriptor pfd = getContentResolver().openFileDescriptor(uri, "r");
                picked(kind, pfd.detachFd(), name, "", "", "");
            } else if (kind == PICK_LAYOUT) {
                try (InputStream in = getContentResolver().openInputStream(uri)) {
                    ByteArrayOutputStream b = new ByteArrayOutputStream();
                    byte[] buf = new byte[8192];
                    for (int n; (n = in.read(buf)) > 0 && b.size() < (1 << 20); )
                        b.write(buf, 0, n);
                    picked(kind, -1, name, "", b.toString("UTF-8"), "");
                }
            } else
                copyTree(uri);
        } catch (Throwable e) {
            jlog("picked " + name + ": " + e);
            picked(kind, -1, name, "", "", e.toString());
        }
    }

    String displayName(Uri uri) {
        try (Cursor c = getContentResolver().query(uri, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst())
                return c.getString(0);
        } catch (Exception ignored) {
        }
        return uri.getLastPathSegment();
    }

    /** A folder picked with SAF, copied into the game folder (NFSMW_GAME_DIR) on a thread; the native side then
     *  verifies it with the runtime's installer. The folder may hold the disc itself or one folder with it. */
    void copyTree(Uri tree) {
        File dst = new File(getExternalFilesDir(null), "game/files");
        cancelCopy = false;
        new Thread(() -> {
            String error = "";
            try {
                List<String[]> files = new ArrayList<>();  // {document id, relative path, size}
                String root = DocumentsContract.getTreeDocumentId(tree);
                list(tree, root, "", files, 0);
                long total = 0, done = 0;
                for (String[] f : files)
                    total += Long.parseLong(f[2]);
                byte[] buf = new byte[1 << 20];
                for (String[] f : files) {
                    if (cancelCopy)
                        throw new Exception("Cancelled");
                    File out = new File(dst, f[1]);
                    out.getParentFile().mkdirs();
                    Uri doc = DocumentsContract.buildDocumentUriUsingTree(tree, f[0]);
                    try (InputStream in = getContentResolver().openInputStream(doc); OutputStream o = new FileOutputStream(out)) {
                        for (int n; (n = in.read(buf)) > 0; ) {
                            o.write(buf, 0, n);
                            done += n;
                            copyProgress(true, done, total, f[1]);
                            if (cancelCopy)
                                throw new Exception("Cancelled");
                        }
                    }
                }
            } catch (Exception e) {
                error = e.getMessage() != null ? e.getMessage() : e.toString();
            }
            copyProgress(false, 0, 0, "");
            picked(PICK_FOLDER, -1, "", dst.getAbsolutePath(), "", error);
        }, "nfsc-copy").start();
    }

    void list(Uri tree, String parent, String rel, List<String[]> out, int depth) {
        GameInstaller.listTree(getContentResolver(), tree, parent, rel, out, depth);
    }

    // ---- Settings > Mods and cheats (port/port_mods.cpp): what the player picked, copied into the app's files folder
    // (files/mods/<name>/, files/patches/<file>, files/textures/<name>/) on a thread, the outcome back as picked(kind,
    // -1, name, where it went, "", error). Nothing of it leaves the phone.

    /** A name safe as one folder or file name (no separators, not "." or ".."). */
    static String safeName(String name, String fallback) {
        String s = name == null ? "" : name.replaceAll("[\\\\/:*?\"<>|\\x00-\\x1F]", "_").trim();
        return s.isEmpty() || s.equals(".") || s.equals("..") ? fallback : s;
    }

    void modPicked(int kind, Uri uri) {
        if (uri == null) {
            picked(kind, -1, "", "", "", "");  // (cancelled)
            return;
        }
        String name = kind == PICK_MOD || kind == PICK_TEXTURES ? treeName(uri) : displayName(uri);
        jlog("picked (kind " + kind + "): " + name + " " + uri);
        File ext = getExternalFilesDir(null);
        cancelCopy = false;
        new Thread(() -> {
            String error = "", where = "";
            try {
                if (kind == PICK_MOD || kind == PICK_TEXTURES) {
                    File dst = new File(ext, (kind == PICK_MOD ? "mods/" : "textures/") + safeName(name, "mod"));
                    where = dst.getAbsolutePath();
                    copyTreeTo(uri, dst);
                } else if (kind == PICK_MOD_ZIP) {
                    String stem = safeName(name, "mod.zip");
                    if (!stem.toLowerCase(Locale.ROOT).endsWith(".zip"))
                        throw new Exception(Look.L("no es un .zip", "it isn't a .zip"));
                    File dst = new File(ext, "mods/" + stem.substring(0, stem.length() - 4));
                    where = dst.getAbsolutePath();
                    unzipTo(uri, dst);
                } else {
                    String file = safeName(name, "cheats.patch.toml");
                    if (!file.toLowerCase(Locale.ROOT).endsWith(".toml"))
                        throw new Exception(Look.L("no es un .patch.toml de Xenia", "it isn't a Xenia .patch.toml"));
                    File dst = new File(ext, "patches/" + file);
                    dst.getParentFile().mkdirs();
                    where = dst.getAbsolutePath();
                    try (InputStream in = getContentResolver().openInputStream(uri); OutputStream o = new FileOutputStream(dst)) {
                        byte[] buf = new byte[8192];
                        long n = 0;
                        for (int k; (k = in.read(buf)) > 0; ) {
                            if ((n += k) > (4 << 20))
                                throw new Exception(Look.L("el archivo es demasiado grande para ser de trucos", "the file is too large for a cheats file"));
                            o.write(buf, 0, k);
                        }
                    }
                }
            } catch (Exception e) {
                error = e.getMessage() != null ? e.getMessage() : e.toString();
                jlog("mods import: " + error);
            }
            copyProgress(false, 0, 0, "");
            picked(kind, -1, name, where, "", error);
        }, "nfsc-mods").start();
    }

    /** A picked folder's own name (the tree's root document). */
    String treeName(Uri tree) {
        try {
            Uri doc = DocumentsContract.buildDocumentUriUsingTree(tree, DocumentsContract.getTreeDocumentId(tree));
            try (Cursor c = getContentResolver().query(doc, new String[] {DocumentsContract.Document.COLUMN_DISPLAY_NAME}, null, null, null)) {
                if (c != null && c.moveToFirst())
                    return c.getString(0);
            }
        } catch (Exception ignored) {
        }
        String id = DocumentsContract.getTreeDocumentId(tree);
        return id.substring(id.lastIndexOf('/') + 1).replace(':', '_');
    }

    void copyTreeTo(Uri tree, File dst) throws Exception {
        List<String[]> files = new ArrayList<>();  // {document id, relative path, size}
        list(tree, DocumentsContract.getTreeDocumentId(tree), "", files, 0);
        if (files.isEmpty())
            throw new Exception(Look.L("la carpeta está vacía", "the folder is empty"));
        long total = 0, done = 0;
        for (String[] f : files)
            total += Long.parseLong(f[2]);
        byte[] buf = new byte[1 << 20];
        for (String[] f : files) {
            File out = new File(dst, f[1]);
            if (!out.getCanonicalPath().startsWith(dst.getCanonicalPath() + File.separator))
                continue;
            out.getParentFile().mkdirs();
            Uri doc = DocumentsContract.buildDocumentUriUsingTree(tree, f[0]);
            try (InputStream in = getContentResolver().openInputStream(doc); OutputStream o = new FileOutputStream(out)) {
                for (int n; (n = in.read(buf)) > 0; ) {
                    o.write(buf, 0, n);
                    done += n;
                    copyProgress(true, done, total, f[1]);
                    if (cancelCopy)
                        throw new Exception("Cancelled");
                }
            }
        }
    }

    void unzipTo(Uri zip, File dst) throws Exception {
        int count = 0;
        long done = 0;
        byte[] buf = new byte[1 << 20];
        try (InputStream raw = getContentResolver().openInputStream(zip);
             java.util.zip.ZipInputStream in = new java.util.zip.ZipInputStream(new java.io.BufferedInputStream(raw))) {
            for (java.util.zip.ZipEntry e; (e = in.getNextEntry()) != null; ) {
                File out = new File(dst, e.getName());
                // (a name that leaves the folder, "../x", is skipped)
                if (!out.getCanonicalPath().startsWith(dst.getCanonicalPath() + File.separator))
                    continue;
                if (e.isDirectory()) {
                    out.mkdirs();
                    continue;
                }
                out.getParentFile().mkdirs();
                try (OutputStream o = new FileOutputStream(out)) {
                    for (int n; (n = in.read(buf)) > 0; ) {
                        o.write(buf, 0, n);
                        done += n;
                        copyProgress(true, done, 0, e.getName());
                        if (cancelCopy)
                            throw new Exception("Cancelled");
                    }
                }
                count++;
            }
        } catch (java.util.zip.ZipException e) {
            throw new Exception(Look.L("el .zip está dañado o no es un .zip", "the .zip is damaged or isn't a .zip"));
        }
        if (count == 0)
            throw new Exception(Look.L("el .zip no trae archivos", "the .zip has no files"));
    }

    /** The display's refresh rate for this window: the mode closest to `hz` at the current size (0: the system's). */
    public void setRefreshRate(float hz) {
        runOnUiThread(() -> {
            Display d = getWindowManager().getDefaultDisplay();
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            int best = 0;
            if (hz > 0 && Build.VERSION.SDK_INT >= 23) {
                Display.Mode cur = d.getMode();
                float bestDiff = Float.MAX_VALUE;
                for (Display.Mode m : d.getSupportedModes()) {
                    if (m.getPhysicalWidth() != cur.getPhysicalWidth() || m.getPhysicalHeight() != cur.getPhysicalHeight())
                        continue;
                    float diff = Math.abs(Math.min(m.getRefreshRate(), hz) - hz) + (m.getRefreshRate() > hz + 1 ? 0.5f : 0);
                    if (diff < bestDiff) {
                        bestDiff = diff;
                        best = m.getModeId();
                    }
                }
                lp.preferredDisplayModeId = best;
            }
            lp.preferredRefreshRate = hz > 0 ? Math.min(hz, 1000f) : 0;
            getWindow().setAttributes(lp);
            // The game's surface too (Android 11+): the compositor keeps the display at this rate while it shows
            // the game, and a phone with a variable refresh (LTPO) doesn't drop it under a steady picture.
            boolean surfaceAsked = false;
            if (Build.VERSION.SDK_INT >= 30 && mSurface != null) {
                try {
                    Surface s = mSurface.getHolder().getSurface();
                    if (s != null && s.isValid()) {
                        float rate = hz > 0 && hz < 1000f ? hz : 0f;
                        if (Build.VERSION.SDK_INT >= 31)
                            s.setFrameRate(rate, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE, Surface.CHANGE_FRAME_RATE_ONLY_IF_SEAMLESS);
                        else
                            s.setFrameRate(rate, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE);
                        surfaceAsked = true;
                    }
                } catch (Exception e) {
                    jlog("surface frame rate: " + e);
                }
            }
            jlog("refresh rate asked: " + hz + " Hz (mode " + best + (surfaceAsked ? ", the surface too" : "") + ")");
        });
    }

    // The display's rate now (the mode our setRefreshRate asked for, once the system switched to it).
    /** The battery's temperature (degrees C, the sticky battery broadcast), for the FPS counter; -1 unknown. */
    public float batteryTemperature() {
        try {
            Intent b = registerReceiver(null, new android.content.IntentFilter(Intent.ACTION_BATTERY_CHANGED));
            int t = b != null ? b.getIntExtra(android.os.BatteryManager.EXTRA_TEMPERATURE, Integer.MIN_VALUE) : Integer.MIN_VALUE;
            return t == Integer.MIN_VALUE ? -1f : t / 10f;
        } catch (Exception e) {
            return -1f;
        }
    }

    public float currentRefreshRate() {
        Display d = getWindowManager().getDefaultDisplay();
        return d != null ? d.getRefreshRate() : 0f;
    }

    // The game is landscape only. SDL asks for FULL_USER for a resizable
    // window, which follows the phone's rotation lock: on a phone locked to
    // portrait (the S25 Ultra, 2026-11-23) the app came out upright, 720x1560.
    @Override
    public void setOrientationBis(int w, int h, boolean resizable, String hint) {
        setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE);
    }

    public long presentationDeadline() {
        Display d = getWindowManager().getDefaultDisplay();
        return d != null ? d.getPresentationDeadlineNanos() : 0L;
    }

    public String refreshRates() {
        StringBuilder b = new StringBuilder();
        if (Build.VERSION.SDK_INT >= 23) {
            List<Integer> seen = new ArrayList<>();
            for (Display.Mode m : getWindowManager().getDefaultDisplay().getSupportedModes()) {
                int r = Math.round(m.getRefreshRate());
                if (!seen.contains(r)) {
                    seen.add(r);
                    b.append(b.length() > 0 ? ", " : "").append(r);
                }
            }
        }
        return b.toString();
    }

    public void setSustained(boolean on) {
        runOnUiThread(() -> {
            if (Build.VERSION.SDK_INT >= 24)
                getWindow().setSustainedPerformanceMode(on);
        });
    }

    public void keepScreenOn(boolean on) {
        runOnUiThread(() -> {
            if (on)
                getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            else
                getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        });
    }

    /** A libspeedbreaker.so pushed from the PC: moved into the private folder (code can't run from shared storage). */
    void importGameLib(File pushed) {
        if (!pushed.isFile())
            return;
        File dst = gameLib(), tmp = new File(getFilesDir(), GAME_LIB + ".new");
        // One already in the private folder that is newer (an IMPORTAR CODIGO import), or a full one when this is
        // the test runtime, stays: the pushed file is old, and goes.
        if (dst.isFile() && (dst.lastModified() > pushed.lastModified() || (pushed.length() < MIN_GAME_LIB && dst.length() >= MIN_GAME_LIB))) {
            jlog("pushed " + pushed + " (" + pushed.length() + " bytes, " + new java.util.Date(pushed.lastModified())
                + ") left out: the app's own is newer or the real one (" + dst.length() + " bytes)");
            pushed.delete();
            return;
        }
        try (InputStream in = new FileInputStream(pushed); OutputStream out = new FileOutputStream(tmp)) {
            byte[] buf = new byte[1 << 20];
            for (int n; (n = in.read(buf)) > 0; )
                out.write(buf, 0, n);
        } catch (Exception e) {
            jlog("import " + pushed + ": " + e);
            tmp.delete();
            return;
        }
        if (tmp.renameTo(dst)) {
            pushed.delete();
            BuilderService.libId(this).delete();
            jlog("imported " + dst + " (" + dst.length() + " bytes)");
        } else
            tmp.delete();
    }

    @Override
    protected String[] getLibraries() {
        return new String[] { "c++_shared", "SDL3", "nfsc_launcher" };
    }

    @Override
    protected String getMainSharedObject() {
        File lib = gameLib();
        // (Not while our import page shows: then the launcher waits behind it, the game doesn't start under it.)
        if (lib.isFile() && lib.length() >= MIN_GAME_LIB && gameFilesInstalled() && missingPage == null && !gateBlocked) {
            jlog("game: " + lib);
            return lib.getAbsolutePath();
        }
        jlog("no " + GAME_LIB + ": the launcher");
        return getApplicationInfo().nativeLibraryDir + "/libnfsc_launcher.so";
    }
}
