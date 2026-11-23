// nfsc-android: SpeedBreaker: Carbon on Android. GPL-3.0-or-later (see COPYING).
package com.nfsc.port;

import android.os.Bundle;
import android.system.Os;
import android.util.Log;

import org.libsdl.app.SDLActivity;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;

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
