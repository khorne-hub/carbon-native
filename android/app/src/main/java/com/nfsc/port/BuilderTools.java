// nfsc-android: the on-phone builder's tools and kit. GPL-3.0-or-later (see COPYING).
package com.nfsc.port;

import android.content.Context;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.List;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.util.zip.ZipInputStream;

/**
 * What the builder (BuilderService) works with, in the app's files under builder/; none of it is game data:
 *  - zig/: Zig 0.13.0 for 64-bit ARM Linux (MIT; its clang and lld are LLVM's, Apache 2.0 with the LLVM exception), from
 *    PyPI's ziglang package, the same one the MH ports' builders download: only its program, its licence and the
 *    compiler's own headers (lib/include). libzigcc.so (android/builder/toolrun.c) runs it.
 *  - kit/: the APK's assets/builder/kit.zip (scripts/android_builder/make_kit.py): the runtime already compiled (ours),
 *    the NDK's link pieces and headers, XenonRecomp's config, the PGO profile and build.json, the compile and link
 *    commands. Unpacked again when the APK brings another one (its ID).
 * The download is checked against its SHA-256 before it is unpacked, goes on from where it stopped (a .part file and an
 * HTTP range), and is unpacked into a folder beside its place that is renamed when whole: a cut never leaves half a tool.
 * As the MH ports' BuilderTools.
 */
final class BuilderTools {
    static final String ZIG_VERSION = "0.13.0";
    static final String ZIG_URL = "https://files.pythonhosted.org/packages/b8/d9/d5e808cbfa20d6b566c27f3445fea30b5ec86d7b45dad237fdc7a8754f53/"
            + "ziglang-0.13.0-py3-none-manylinux_2_17_aarch64.manylinux2014_aarch64.musllinux_1_1_aarch64.whl";
    static final String ZIG_SHA256 = "5714a4d46f9246ba6180a0930e23df2bc8bc26e62b5fe0dc798b4afca1903308";
    static final long ZIG_SIZE = 77819666L;
    /** What Zig takes unpacked (its program is 141 MB, the headers 20). */
    static final long ZIG_INSTALLED = 170L << 20;

    interface Progress {
        void step(String what, long done, long total);
        boolean cancelled();
        default void log(String line) {}
    }

    static final class Cancelled extends IOException {
        Cancelled() { super("cancelled"); }
    }

    private BuilderTools() {}

    static File root(Context c) { return new File(c.getFilesDir(), "builder"); }
    static File zigDir(Context c) { return new File(root(c), "zig"); }
    static File zig(Context c) { return new File(zigDir(c), "zig"); }
    static File zigLib(Context c) { return new File(zigDir(c), "lib"); }
    static File kit(Context c) { return new File(root(c), "kit"); }
    private static File part(Context c) { return new File(new File(root(c), "downloads"), "zig.part"); }
    private static File mark(File dir) { return new File(dir, ".installed"); }

    static boolean zigInstalled(Context c) {
        return ("zig " + ZIG_VERSION + " " + ZIG_SHA256).equals(readText(mark(zigDir(c))));
    }

    /** The bytes of Zig still to download (0 when it is in place). */
    static long toDownload(Context c) {
        return zigInstalled(c) ? 0 : ZIG_SIZE - Math.max(0, Math.min(ZIG_SIZE, part(c).length()));
    }

    /** The kit's id in the APK (assets/builder/kit.id), "" when this APK has no builder kit. */
    static String apkKitId(Context c) {
        try (InputStream in = c.getAssets().open("builder/kit.id")) {
            byte[] b = new byte[64];
            int n = in.read(b);
            return n > 0 ? new String(b, 0, n, StandardCharsets.US_ASCII).trim() : "";
        } catch (IOException e) {
            return "";
        }
    }

    /** Zig downloaded and unpacked, the kit unpacked, where missing. */
    static void ensure(Context c, Progress p) throws IOException {
        root(c).mkdirs();
        unpackKit(c, p);
        if (zigInstalled(c))
            return;
        long t0 = System.currentTimeMillis(), had = part(c).length();
        File archive = download(c, p);
        long t1 = System.currentTimeMillis();
        p.log("zig " + ZIG_VERSION + ": " + ((ZIG_SIZE - had) >> 20) + " MB downloaded in " + (t1 - t0) / 1000 + " s"
                + (had > 0 ? " (" + (had >> 20) + " MB were already here)" : "") + ", SHA-256 checked");
        File dest = zigDir(c), tmp = new File(root(c), "zig.new");
        deleteTree(tmp);
        tmp.mkdirs();
        p.step("unpack:zig", 0, 1);
        unpackZig(archive, tmp, p);
        writeText(mark(tmp), "zig " + ZIG_VERSION + " " + ZIG_SHA256);
        deleteTree(dest);
        if (!tmp.renameTo(dest))
            throw new IOException("can't move " + tmp + " to " + dest);
        archive.delete();
        p.step("unpack:zig", 1, 1);
        p.log("zig: unpacked in " + (System.currentTimeMillis() - t1) / 1000 + " s, " + (sizeOf(dest) >> 20) + " MB");
    }

    /** The APK's kit (assets/builder/kit.zip) into kit/, when the one there is another (or none). */
    static void unpackKit(Context c, Progress p) throws IOException {
        String want = apkKitId(c);
        if (want.isEmpty())
            throw new IOException("kit: this APK has no builder kit (assets/builder/kit.zip)");
        File dest = kit(c);
        if (want.equals(readText(mark(dest))))
            return;
        long t0 = System.currentTimeMillis();
        File tmp = new File(root(c), "kit.new");
        deleteTree(tmp);
        tmp.mkdirs();
        int count = 0;
        try (ZipInputStream zip = new ZipInputStream(new BufferedInputStream(c.getAssets().open("builder/kit.zip"), 1 << 16))) {
            ZipEntry e;
            byte[] buf = new byte[1 << 16];
            while ((e = zip.getNextEntry()) != null) {
                if (p.cancelled())
                    throw new Cancelled();
                File out = safe(tmp, e.getName());
                if (e.isDirectory()) {
                    out.mkdirs();
                    continue;
                }
                out.getParentFile().mkdirs();
                try (OutputStream o = new FileOutputStream(out)) {
                    for (int n; (n = zip.read(buf)) > 0; )
                        o.write(buf, 0, n);
                }
                if (++count % 100 == 0)
                    p.step("unpack:kit", count, 0);
            }
        }
        String got = readText(new File(tmp, "ID"));
        if (!want.equals(got))
            throw new IOException("kit: the APK's kit.zip is " + got + ", kit.id says " + want);
        writeText(mark(tmp), want);
        deleteTree(dest);
        if (!tmp.renameTo(dest))
            throw new IOException("can't move " + tmp + " to " + dest);
        p.log("kit " + want + ": " + count + " files unpacked in " + (System.currentTimeMillis() - t0) / 1000 + " s, "
                + (sizeOf(dest) >> 20) + " MB");
    }

    /** kit/build.json. */
    static JSONObject spec(Context c) throws IOException {
        try {
            return new JSONObject(readText(new File(kit(c), "build.json")));
        } catch (org.json.JSONException e) {
            throw new IOException("kit: build.json: " + e.getMessage());
        }
    }

    static List<String> list(JSONObject spec, String key) throws IOException {
        try {
            JSONArray a = spec.getJSONArray(key);
            List<String> out = new ArrayList<>(a.length());
            for (int i = 0; i < a.length(); i++)
                out.add(a.getString(i));
            return out;
        } catch (org.json.JSONException e) {
            throw new IOException("kit: build.json: " + key + ": " + e.getMessage());
        }
    }

    /** Zig's wheel, whole and checked: from where an earlier try stopped (an HTTP range). */
    private static File download(Context c, Progress p) throws IOException {
        File part = part(c);
        part.getParentFile().mkdirs();
        if (part.length() > ZIG_SIZE)
            part.delete();
        for (int attempt = 0; ; attempt++) {
            long have = part.length();
            if (have < ZIG_SIZE) {
                HttpURLConnection http = (HttpURLConnection) new URL(ZIG_URL).openConnection();
                http.setConnectTimeout(20000);
                http.setReadTimeout(30000);
                http.setRequestProperty("User-Agent", "nfsc-android-builder");
                if (have > 0)
                    http.setRequestProperty("Range", "bytes=" + have + "-");
                int code = http.getResponseCode();
                boolean append = code == HttpURLConnection.HTTP_PARTIAL;
                if (code != HttpURLConnection.HTTP_OK && !append) {
                    http.disconnect();
                    throw new IOException(ZIG_URL + ": HTTP " + code);
                }
                if (!append)
                    have = 0;
                try (InputStream in = http.getInputStream(); OutputStream out = new FileOutputStream(part, append)) {
                    byte[] buf = new byte[1 << 16];
                    long last = 0;
                    for (int n; (n = in.read(buf)) > 0; ) {
                        if (p.cancelled())
                            throw new Cancelled();
                        out.write(buf, 0, n);
                        have += n;
                        if (have - last > (256 << 10)) {
                            p.step("download:zig", have, ZIG_SIZE);
                            last = have;
                        }
                        if (have > ZIG_SIZE)
                            break;
                    }
                } finally {
                    http.disconnect();
                }
            }
            p.step("download:zig", Math.min(have, ZIG_SIZE), ZIG_SIZE);
            if (part.length() == ZIG_SIZE && ZIG_SHA256.equals(sha256(part)))
                return part;
            part.delete();  // (another file, or a damaged one: once more from the start, then it's an error)
            if (attempt >= 1)
                throw new IOException("zig: the download doesn't match its SHA-256 (" + ZIG_URL + ")");
        }
    }

    /** From the ziglang wheel: ziglang/zig, its licence and the compiler's own headers (ziglang/lib/include). */
    private static void unpackZig(File archive, File dest, Progress p) throws IOException {
        try (ZipFile zip = new ZipFile(archive)) {
            byte[] buf = new byte[1 << 16];
            int count = 0;
            for (Enumeration<? extends ZipEntry> en = zip.entries(); en.hasMoreElements(); ) {
                ZipEntry e = en.nextElement();
                String name = e.getName();
                boolean wanted = name.equals("ziglang/zig") || name.equals("ziglang/LICENSE") || name.startsWith("ziglang/lib/include/");
                if (!wanted || e.isDirectory())
                    continue;
                if (p.cancelled())
                    throw new Cancelled();
                File out = safe(dest, name.substring("ziglang/".length()));
                out.getParentFile().mkdirs();
                try (InputStream in = zip.getInputStream(e); OutputStream o = new FileOutputStream(out)) {
                    for (int n; (n = in.read(buf)) > 0; )
                        o.write(buf, 0, n);
                }
                if (++count % 100 == 0)
                    p.step("unpack:zig", count, zip.size());
            }
        }
        if (!new File(dest, "zig").isFile() || !new File(dest, "lib/include/stddef.h").isFile())
            throw new IOException("zig: the archive has no ziglang/zig or its headers");
    }

    /** dest/name, refusing a name that would leave dest. */
    static File safe(File dest, String name) throws IOException {
        File out = new File(dest, name);
        if (!out.getCanonicalPath().startsWith(dest.getCanonicalPath() + File.separator))
            throw new IOException("a path outside the folder: " + name);
        return out;
    }

    static String sha256(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            byte[] buf = new byte[1 << 16];
            for (int n; (n = in.read(buf)) > 0; )
                md.update(buf, 0, n);
            return hex(md.digest());
        } catch (java.security.NoSuchAlgorithmException e) {
            throw new IOException(e);
        }
    }

    static String sha256(String s) {
        try {
            return hex(MessageDigest.getInstance("SHA-256").digest(s.getBytes(StandardCharsets.UTF_8)));
        } catch (java.security.NoSuchAlgorithmException e) {
            return "";
        }
    }

    static String hex(byte[] d) {
        StringBuilder s = new StringBuilder();
        for (byte b : d)
            s.append(String.format(Locale.ROOT, "%02x", b));
        return s.toString();
    }

    static String readText(File f) {
        try {
            return new String(java.nio.file.Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8).trim();
        } catch (Exception e) {
            return "";
        }
    }

    static void writeText(File f, String s) throws IOException {
        f.getParentFile().mkdirs();
        File tmp = new File(f.getPath() + ".part");
        try (OutputStream o = new FileOutputStream(tmp)) {
            o.write(s.getBytes(StandardCharsets.UTF_8));
        }
        if (!tmp.renameTo(f))
            throw new IOException("can't write " + f);
    }

    static long sizeOf(File f) {
        File[] list = f.listFiles();
        if (list == null)
            return f.length();
        long n = 0;
        for (File k : list)
            n += sizeOf(k);
        return n;
    }

    static void deleteTree(File f) {
        File[] list = f.listFiles();
        if (list != null)
            for (File k : list)
                if (!java.nio.file.Files.isSymbolicLink(k.toPath()))
                    deleteTree(k);
                else
                    k.delete();
        f.delete();
    }
}
