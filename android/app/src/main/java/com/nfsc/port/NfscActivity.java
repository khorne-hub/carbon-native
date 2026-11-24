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
 * default.xex (libspeedbreaker.so) is built on a PC and copied to the phone, into
 * Android/data/com.nfsc.native/files/ (adb push); it is moved to the app's private folder (where code may be loaded)
 * and SDL runs its SDL_main. Without it, the launcher (libnfsc_launcher.so) says the game is missing.
 *
 * Folders (environment variables the runtime reads, user/paths.h):
 *   NFSMW_GAME_DIR  Android/data/com.nfsc.native/files/game/files   the extracted disc (78 files)
 *   XDG_DATA_HOME   Android/data/com.nfsc.native/files/data         settings, saves, logs (speedbreaker-carbon/)
 *   XDG_CACHE_HOME  the app's cache folder                          shader and pipeline caches
 */
public class NfscActivity extends SDLActivity {
    static final String TAG = "NFSC";
    static final String GAME_LIB = "libspeedbreaker.so";

    File gameLib() {
        return new File(getFilesDir(), GAME_LIB);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        File ext = getExternalFilesDir(null);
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
                            Log.i(TAG, "env: " + line);
                        }
                    }
                }
            }
        } catch (Exception e) {
            Log.e(TAG, "setenv: " + e);
        }
        if (ext != null)
            importGameLib(new File(ext, GAME_LIB));
        super.onCreate(savedInstanceState);
        // The game's library is loaded by the JVM too (SDL then dlopens the same one), so its JNI methods
        // (nativePicked, nativeCopyProgress) resolve.
        File lib = gameLib();
        if (lib.isFile()) {
            try {
                System.load(lib.getAbsolutePath());
                hasGame = true;
            } catch (Throwable t) {
                Log.e(TAG, "System.load " + lib + ": " + t);
            }
        }
        fullscreen();
        if (!hasGame)
            showMissingPage();
    }

    boolean hasGame;
    MissingPage missingPage;

    /** No game code on the phone: our page over SDL's surface (the launcher only reports and waits). */
    void showMissingPage() {
        missingPage = new MissingPage(this, () -> {
            // Look again: the app starts over in a new process, which takes a copied libspeedbreaker.so.
            Intent i = getPackageManager().getLaunchIntentForPackage(getPackageName());
            if (i != null) {
                i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
                startActivity(i);
            }
            Runtime.getRuntime().exit(0);
        }, this::finish, this::pickGameLib);
        addContentView(missingPage, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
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

    static final int PICK_ISO = 1, PICK_FOLDER = 2, PICK_LAYOUT = 3;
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
        try (InputStream in = new FileInputStream(path); OutputStream out = new FileOutputStream(dst)) {
            byte[] buf = new byte[1 << 16];
            for (int n; (n = in.read(buf)) > 0; )
                out.write(buf, 0, n);
        } catch (Exception e) {
            Log.e(TAG, "share " + path + ": " + e);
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
            if (kind == PICK_FOLDER)
                i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
            else {
                i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
                    .setType(kind == PICK_LAYOUT ? "text/*" : "*/*");
            }
            try {
                startActivityForResult(i, 0x4E00 + kind);
            } catch (Exception e) {
                nativePicked(kind, -1, "", "", "", "No file picker: " + e);
            }
        });
    }

    public void cancelCopy() { cancelCopy = true; }

    static final int REQ_GAME_LIB = 0x4E80;

    /** The missing page's IMPORTAR CÓDIGO DEL JUEGO: libspeedbreaker.so picked with SAF (any type: Downloads, Drive...),
     *  for phones where Android/data can't be reached. */
    void pickGameLib() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*");
        try {
            startActivityForResult(i, REQ_GAME_LIB);
        } catch (Exception e) {
            if (missingPage != null)
                missingPage.codeStatus(-1, Look.L("No hay selector de archivos: ", "No file picker: ") + e.getMessage());
        }
    }

    /** The picked file, on a thread: copied to the private folder as libspeedbreaker.so if it is an ELF for arm64
     *  (64-bit, little-endian, e_machine 183); its size and date on the page. */
    void importPickedLib(Uri uri) {
        String name = displayName(uri);
        long size = -1, modified = 0;
        try (Cursor c = getContentResolver().query(uri, new String[] {OpenableColumns.SIZE, DocumentsContract.Document.COLUMN_LAST_MODIFIED},
                null, null, null)) {
            if (c != null && c.moveToFirst()) {
                if (!c.isNull(0)) size = c.getLong(0);
                if (c.getColumnCount() > 1 && !c.isNull(1)) modified = c.getLong(1);
            }
        } catch (Exception ignored) {
        }
        final long knownSize = size, date = modified;
        missingPage.codeStatus(0, Look.L("Copiando ", "Copying ") + name + "…");
        new Thread(() -> {
            File dst = gameLib(), tmp = new File(getFilesDir(), GAME_LIB + ".new");
            String error = null;
            long copied = 0;
            try (InputStream in = getContentResolver().openInputStream(uri); OutputStream out = new FileOutputStream(tmp)) {
                byte[] buf = new byte[1 << 20];
                byte[] head = new byte[20];
                int got = 0;
                for (int n; (n = in.read(buf)) > 0; ) {
                    if (got < 20) {
                        int k = Math.min(20 - got, n);
                        System.arraycopy(buf, 0, head, got, k);
                        got += k;
                    }
                    out.write(buf, 0, n);
                    copied += n;
                }
                boolean elf = got >= 20 && head[0] == 0x7F && head[1] == 'E' && head[2] == 'L' && head[3] == 'F';
                int machine = (head[18] & 0xFF) | ((head[19] & 0xFF) << 8);
                if (!elf)
                    error = Look.L("no es una biblioteca de Android (ELF)", "not an Android library (ELF)");
                else if (head[4] != 2 || head[5] != 1 || machine != 183)
                    error = Look.L("es un ELF, pero no para arm64 (aarch64)", "an ELF, but not for arm64 (aarch64)");
                else if (copied < (1 << 20))
                    error = Look.L("demasiado chico para ser el código del juego", "too small to be the game's code");
            } catch (Exception e) {
                error = e.toString();
            }
            if (error == null && !tmp.renameTo(dst))
                error = Look.L("no se pudo guardar en la carpeta de la app", "couldn't save it in the app's folder");
            if (error != null)
                tmp.delete();
            final String err = error;
            final long bytes = copied;
            runOnUiThread(() -> {
                if (missingPage == null)
                    return;
                if (err != null) {
                    missingPage.codeStatus(-1, name + ": " + err);
                    return;
                }
                String when = date > 0 ? " · " + new java.text.SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.US).format(new java.util.Date(date)) : "";
                missingPage.codeStatus(1, Look.L("Código del juego: listo (", "The game's code: ready (") + name + ", "
                    + String.format(Locale.US, "%.1f MB", bytes / 1048576.0) + when + ")");
                Log.i(TAG, "imported " + dst + " from " + uri + " (" + bytes + " bytes" + (knownSize >= 0 ? ", " + knownSize + " announced" : "") + ")");
            });
        }, "nfsc-import-lib").start();
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == REQ_GAME_LIB) {
            Uri uri = data != null ? data.getData() : null;
            if (result == RESULT_OK && uri != null && missingPage != null)
                importPickedLib(uri);
            return;
        }
        int kind = request - 0x4E00;
        if (kind < PICK_ISO || kind > PICK_LAYOUT)
            return;
        Uri uri = data != null ? data.getData() : null;
        if (result != RESULT_OK || uri == null) {
            nativePicked(kind, -1, "", "", "", "");
            return;
        }
        String name = displayName(uri);
        try {
            if (kind == PICK_ISO) {
                ParcelFileDescriptor pfd = getContentResolver().openFileDescriptor(uri, "r");
                nativePicked(kind, pfd.detachFd(), name, "", "", "");
            } else if (kind == PICK_LAYOUT) {
                try (InputStream in = getContentResolver().openInputStream(uri)) {
                    ByteArrayOutputStream b = new ByteArrayOutputStream();
                    byte[] buf = new byte[8192];
                    for (int n; (n = in.read(buf)) > 0 && b.size() < (1 << 20); )
                        b.write(buf, 0, n);
                    nativePicked(kind, -1, name, "", b.toString("UTF-8"), "");
                }
            } else
                copyTree(uri);
        } catch (Exception e) {
            nativePicked(kind, -1, name, "", "", e.toString());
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
                            nativeCopyProgress(true, done, total, f[1]);
                            if (cancelCopy)
                                throw new Exception("Cancelled");
                        }
                    }
                }
            } catch (Exception e) {
                error = e.getMessage() != null ? e.getMessage() : e.toString();
            }
            nativeCopyProgress(false, 0, 0, "");
            nativePicked(PICK_FOLDER, -1, "", dst.getAbsolutePath(), "", error);
        }, "nfsc-copy").start();
    }

    void list(Uri tree, String parent, String rel, List<String[]> out, int depth) {
        if (depth > 8)
            return;
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parent);
        try (Cursor c = getContentResolver().query(children, new String[] {DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE,
                DocumentsContract.Document.COLUMN_SIZE}, null, null, null)) {
            while (c != null && c.moveToNext()) {
                String id = c.getString(0), name = c.getString(1), mime = c.getString(2);
                String path = rel.isEmpty() ? name : rel + "/" + name;
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(mime))
                    list(tree, id, path, out, depth + 1);
                else
                    out.add(new String[] {id, path, Long.toString(c.getLong(3))});
            }
        }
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
            Log.i(TAG, "refresh rate asked: " + hz + " Hz (mode " + best + ")");
        });
    }

    // The display's rate now (the mode our setRefreshRate asked for, once the system switched to it).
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
        try (InputStream in = new FileInputStream(pushed); OutputStream out = new FileOutputStream(tmp)) {
            byte[] buf = new byte[1 << 20];
            for (int n; (n = in.read(buf)) > 0; )
                out.write(buf, 0, n);
        } catch (Exception e) {
            Log.e(TAG, "import " + pushed + ": " + e);
            tmp.delete();
            return;
        }
        if (tmp.renameTo(dst)) {
            pushed.delete();
            Log.i(TAG, "imported " + dst + " (" + dst.length() + " bytes)");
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
        if (lib.isFile()) {
            Log.i(TAG, "game: " + lib);
            return lib.getAbsolutePath();
        }
        Log.i(TAG, "no " + GAME_LIB + ": the launcher");
        return getApplicationInfo().nativeLibraryDir + "/libnfsc_launcher.so";
    }
}
