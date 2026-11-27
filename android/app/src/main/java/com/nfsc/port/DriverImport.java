// nfsc-android: Settings > Graphics > Import a driver. GPL-3.0-or-later (see COPYING).
package com.nfsc.port;

import android.app.Dialog;
import android.graphics.Color;
import android.graphics.drawable.ColorDrawable;
import android.net.Uri;
import android.util.DisplayMetrics;
import android.view.Window;
import android.widget.LinearLayout;
import android.widget.TextView;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FileWriter;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * A Vulkan driver of the player's own for the phone's GPU (any), at their own risk, as the MH ports take it
 * (runtime/video/gpu_driver.h chooses and loads it). The .zip the player picked in the phone's file picker
 * (NfscActivity.pickFile(PICK_DRIVER)): meta.json and the library, the format of the emulators' driver packages (such
 * as Turnip's). Its 64-bit ARM libraries are unpacked into files/gpu_drivers/&lt;folder&gt;/ with driver.txt (its name and
 * version, its library, what meta.json says of it). Choosing it, and the rest, is our menu's. A plate in our look over
 * the game while it unpacks.
 *
 * The outcome goes back through nativePicked(PICK_DRIVER): the folder and the name to show, or an error
 * "no_library | not_arm64 | too_large | unreadable:&lt;the system's words&gt;".
 */
final class DriverImport {
    private static final long MAX_BYTES = 256L * 1024 * 1024;  // (a driver's libraries: some tens of MB)

    /** A reason the menu puts in words (port_driver.cpp ImportError). */
    private static final class Refused extends IOException {
        final String code;
        Refused(String code, String detail) {
            super(detail);
            this.code = code;
        }
    }

    interface Done {
        void done(String folder, String shown, String error);
    }

    private DriverImport() {}

    static File root(NfscActivity a) { return new File(a.getFilesDir(), "gpu_drivers"); }

    /** On a thread of its own, the plate up meanwhile; `done` on that thread. */
    static void install(NfscActivity a, Uri zip, Done done) {
        Dialog plate = showPlate(a);
        new Thread(() -> {
            String folder = "", shown = "", error = "";
            try {
                String[] r = unpack(a, zip);
                folder = r[0];
                shown = r[1];
            } catch (Refused e) {
                error = e.code + ":" + oneLine(e.getMessage());
            } catch (Throwable e) {
                NfscActivity.jlog("driver import: " + e);
                error = "unreadable:" + oneLine(e.getMessage() != null ? e.getMessage() : e.toString());
            }
            a.runOnUiThread(() -> {
                try {
                    plate.dismiss();
                } catch (Exception ignored) {
                }
            });
            done.done(folder, shown, error);
        }, "driver-import").start();
    }

    // ---- the plate while it unpacks
    private static Dialog showPlate(NfscActivity a) {
        Dialog d = new Dialog(a);
        d.requestWindowFeature(Window.FEATURE_NO_TITLE);
        d.setCancelable(false);
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setBackground(new Look.PlateDrawable(a, true));
        box.setPadding(Look.pti(a, 24), Look.pti(a, 16), Look.pti(a, 24), Look.pti(a, 18));
        box.addView(Look.hud(a, Look.L("Driver de la GPU", "GPU driver"), 19, Look.TEXT, true));
        box.addView(new Look.RuleView(a, 0.35f), new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, Look.pti(a, 14)));
        TextView t = Look.text(a, Look.L("Instalando el driver…", "Installing the driver…"), 15, Look.TEXT);
        t.setPadding(0, Look.pti(a, 10), 0, 0);
        box.addView(t);
        d.setContentView(box);
        Window w = d.getWindow();
        if (w != null) {
            w.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
            w.setDimAmount(0.7f);
            DisplayMetrics m = a.getResources().getDisplayMetrics();
            w.setLayout(Math.min(Look.pti(a, 460), (int) (m.widthPixels * .9f)), android.view.WindowManager.LayoutParams.WRAP_CONTENT);
        }
        d.show();
        return d;
    }

    private static String oneLine(String s) {
        return s == null ? "" : s.replace('\n', ' ').replace('\r', ' ').trim();
    }

    // ---- unpacking
    private static void delete(File f) {
        File[] kids = f.listFiles();
        if (kids != null) for (File k : kids) delete(k);
        f.delete();
    }

    /**
     * A library named as the system's own driver (vulkan.adreno.so) is never loaded: Android's interface has that one
     * open already, and the system's runs in its place (gpu_driver.cpp notices it). Such a library gets a name of its own.
     */
    private static String ownName(File dir, String library) {
        boolean system = library.equals("vulkan.adreno.so") || library.equals("libvulkan.so")
                || new File("/vendor/lib64/hw/" + library).exists() || new File("/system/lib64/hw/" + library).exists();
        if (!system) return library;
        String renamed = "vulkan.player.so";
        File to = new File(dir, renamed);
        to.delete();
        return new File(dir, library).renameTo(to) ? renamed : library;
    }

    private static boolean arm64(File so) throws IOException {
        byte[] h = new byte[20];
        try (FileInputStream in = new FileInputStream(so)) {
            if (in.read(h) != h.length) return false;
        }
        return h[0] == 0x7f && h[1] == 'E' && h[2] == 'L' && h[3] == 'F' && h[4] == 2 && h[18] == (byte) 0xb7 && h[19] == 0;
    }

    /** The zip's meta.json and its libraries into a folder of their own: { the folder, the name to show }. */
    private static String[] unpack(NfscActivity a, Uri zip) throws Exception {
        File root = root(a), tmp = new File(root, ".new");
        delete(tmp);
        if (!tmp.mkdirs()) throw new IOException("no folder");
        JSONObject meta = null;
        List<String> libs = new ArrayList<>();
        long total = 0;
        try (InputStream in = a.getContentResolver().openInputStream(zip); ZipInputStream z = new ZipInputStream(in)) {
            byte[] buf = new byte[65536];
            for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                if (e.isDirectory()) continue;
                String base = new File(e.getName()).getName();  // (nothing outside the folder, whatever the zip says)
                if (base.equalsIgnoreCase("meta.json")) {
                    ByteArrayOutputStream json = new ByteArrayOutputStream();
                    for (int n; (n = z.read(buf)) > 0; ) if (json.size() < 65536) json.write(buf, 0, n);
                    try {
                        meta = new JSONObject(json.toString("UTF-8"));
                    } catch (JSONException bad) {  // (the libraries are still worth taking: named by their file)
                        NfscActivity.jlog("driver import: meta.json: " + bad);
                    }
                } else if (base.endsWith(".so") && !base.startsWith(".")) {
                    try (OutputStream out = new FileOutputStream(new File(tmp, base))) {
                        for (int n; (n = z.read(buf)) > 0; ) {
                            total += n;
                            if (total > MAX_BYTES) throw new Refused("too_large", total + " bytes");
                            out.write(buf, 0, n);
                        }
                    }
                    if (!libs.contains(base)) libs.add(base);
                }
            }
        } catch (Exception e) {
            delete(tmp);
            throw e;
        }
        if (libs.isEmpty()) {
            delete(tmp);
            throw new Refused("no_library", "");
        }
        String library = meta != null ? meta.optString("libraryName", "") : "";
        if (library.isEmpty() || !libs.contains(library)) library = libs.get(0);
        if (!arm64(new File(tmp, library))) {
            delete(tmp);
            throw new Refused("not_arm64", library);
        }
        library = ownName(tmp, library);
        String shown = meta != null ? meta.optString("name", "").trim() : "";
        String version = meta != null ? meta.optString("driverVersion", "").trim() : "";
        if (shown.isEmpty()) shown = library;
        if (!version.isEmpty() && !shown.contains(version)) shown += " " + version;
        String about = "";
        if (meta != null) {
            String description = meta.optString("description", "").trim(), author = meta.optString("author", "").trim();
            about = description + (author.isEmpty() ? "" : (description.isEmpty() ? "" : " - ") + author);
        }
        String folder = shown.replaceAll("[^A-Za-z0-9._-]+", "_");
        if (folder.isEmpty() || folder.startsWith(".")) folder = "driver" + folder;
        try (FileWriter w = new FileWriter(new File(tmp, "driver.txt"))) {
            w.write(oneLine(shown) + "\n" + library + "\n" + oneLine(about) + "\n");
        }
        File to = new File(root, folder);
        delete(to);
        if (!tmp.renameTo(to)) throw new IOException("no folder");
        NfscActivity.jlog("driver import: " + shown + " in " + folder + " (" + library + ", " + libs.size() + " libraries)");
        return new String[] {folder, oneLine(shown)};
    }
}
