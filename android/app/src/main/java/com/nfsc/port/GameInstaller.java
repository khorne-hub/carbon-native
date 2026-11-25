// nfsc-android: the game's files from the player's disc, in Java (no game code needed). GPL-3.0-or-later (see COPYING).
package com.nfsc.port;

import android.content.ContentResolver;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.os.StatFs;
import android.provider.DocumentsContract;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * Copies the game's 78 files (assets/carbon_manifest.txt: names, sizes, SHA-256) into the game folder from an
 * Xbox 360 disc image (XDVDFS, read through the picker's own descriptor with positional reads: no /proc/self/fd,
 * offsets past 4 GB) or from an extracted disc picked as a folder, hashing each file as it is copied (one pass:
 * copy and verify). Lives in the APK, so it works whatever libspeedbreaker.so is there (or none).
 * Run by BuilderService (a foreground service: the screen may go off). Resumable: each file verified and in place is
 * written down in `record` (its size and time); a run cut short goes on with the files not written down.
 */
final class GameInstaller {
    interface Progress {
        void step(float fraction, String line);
        /** Cancel asked: the copy stops at its next block (copyAll returns CANCELLED). */
        default boolean cancelled() { return false; }
    }

    /** copyAll's answer when it was cancelled (not an error to show). */
    static final String CANCELLED = "\u0000cancelled";

    static final class Entry {
        final String path, sha;
        final long size;
        Entry(String path, long size, String sha) { this.path = path; this.size = size; this.sha = sha; }
    }

    static final int SECTOR = 2048;
    static final long[] PARTITIONS = { 0x0L, 0xFB20L, 0x20600L, 0x2080000L, 0xFD90000L };
    static final byte[] MAGIC = "MICROSOFT*XBOX*MEDIA".getBytes(StandardCharsets.US_ASCII);

    final List<Entry> manifest = new ArrayList<>();
    long totalBytes;
    /** The files of a run cut short already verified and in place ("path<TAB>size<TAB>mtime" lines), or null. */
    File record;

    GameInstaller(Context c) throws Exception {
        try (BufferedReader r = new BufferedReader(new InputStreamReader(c.getAssets().open("carbon_manifest.txt"), StandardCharsets.UTF_8))) {
            for (String line; (line = r.readLine()) != null; ) {
                if (line.startsWith("#") || line.isEmpty())
                    continue;
                String[] f = line.split("\t");
                Entry e = new Entry(f[0], Long.parseLong(f[1]), f[2]);
                manifest.add(e);
                totalBytes += e.size;
            }
        }
    }

    /** The room the copy needs in `dst`: the files not there yet at their size, and a margin. */
    long need(File dst) {
        long need = totalBytes;
        for (Entry e : manifest)
            if (new File(dst, e.path).length() == e.size)
                need -= e.size;  // (overwritten anyway: just the room)
        return need + (64L << 20);
    }

    /** A picked folder's files, recursively: {document id, path under the folder, size}. */
    static void listTree(ContentResolver cr, Uri tree, String parent, String rel, List<String[]> out, int depth) {
        if (depth > 8)
            return;
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parent);
        try (Cursor c = cr.query(children, new String[] {DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE,
                DocumentsContract.Document.COLUMN_SIZE}, null, null, null)) {
            while (c != null && c.moveToNext()) {
                String id = c.getString(0), name = c.getString(1), mime = c.getString(2);
                String path = rel.isEmpty() ? name : rel + "/" + name;
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(mime))
                    listTree(cr, tree, id, path, out, depth + 1);
                else
                    out.add(new String[] {id, path, Long.toString(c.getLong(3))});
            }
        }
    }

    // ---- the image ---------------------------------------------------------------------------------------------
    static final class Located { final long start, size; Located(long s, long z) { start = s; size = z; } }

    /** The image's files: path (as on the disc) -> where its data is. Null with `why[0]` when it isn't a disc. */
    static Map<String, Located> listImage(FileChannel ch, String[] why) throws Exception {
        long length = ch.size();
        for (long base : PARTITIONS) {
            long volume = base + 32L * SECTOR;
            if (volume + 28 > length)
                continue;
            ByteBuffer v = read(ch, volume, 28);
            boolean ok = true;
            for (int i = 0; i < MAGIC.length; i++)
                ok &= v.get(i) == MAGIC[i];
            if (!ok)
                continue;
            long rootSector = v.getInt(20) & 0xFFFFFFFFL, rootSize = v.getInt(24) & 0xFFFFFFFFL;
            Map<String, Located> out = new HashMap<>();
            walk(ch, base, rootSector, rootSize, "", out, 0);
            if (out.containsKey("default.xex"))
                return out;
        }
        why[0] = Look.L("Ese archivo no es una imagen de un disco de Xbox 360.", "That file isn't an Xbox 360 disc image.");
        return null;
    }

    static ByteBuffer read(FileChannel ch, long at, int n) throws Exception {
        ByteBuffer b = ByteBuffer.allocate(n).order(ByteOrder.LITTLE_ENDIAN);
        while (b.hasRemaining()) {
            int got = ch.read(b, at + b.position());
            if (got < 0)
                throw new Exception(CUT);
        }
        b.flip();
        return b;
    }

    static void walk(FileChannel ch, long base, long sector, long size, String prefix, Map<String, Located> out, int depth) throws Exception {
        if (depth > 32 || size == 0 || size > (1 << 20))
            return;
        ByteBuffer t = read(ch, base + sector * SECTOR, (int) size);
        java.util.HashSet<Integer> seen = new java.util.HashSet<>();
        java.util.ArrayDeque<Integer> todo = new java.util.ArrayDeque<>();
        todo.push(0);
        while (!todo.isEmpty()) {
            int off = todo.pop();
            if (!seen.add(off) || off + 14 > t.limit())
                continue;
            int left = t.getShort(off) & 0xFFFF, right = t.getShort(off + 2) & 0xFFFF;
            if (left == 0xFFFF && right == 0xFFFF)
                continue;
            long start = t.getInt(off + 4) & 0xFFFFFFFFL, length = t.getInt(off + 8) & 0xFFFFFFFFL;
            int attr = t.get(off + 12) & 0xFF, nlen = t.get(off + 13) & 0xFF;
            if (off + 14 + nlen > t.limit())
                continue;
            byte[] nb = new byte[nlen];
            for (int i = 0; i < nlen; i++)
                nb[i] = t.get(off + 14 + i);
            String path = prefix + new String(nb, StandardCharsets.ISO_8859_1);
            if ((attr & 0x10) != 0)
                walk(ch, base, start, length, path + "/", out, depth + 1);
            else
                out.put(path, new Located(base + start * SECTOR, length));
            if (left != 0 && left != 0xFFFF)
                todo.push(left * 4);
            if (right != 0 && right != 0xFFFF)
                todo.push(right * 4);
        }
    }

    /** From an image through its descriptor. Null when it worked, else the error. */
    String installImage(ParcelFileDescriptor pfd, String name, File dst, Progress p) {
        try (FileInputStream fin = new FileInputStream(pfd.getFileDescriptor()); FileChannel ch = fin.getChannel()) {
            p.step(0, Look.L("Abriendo el juego…", "Opening the game…"));
            String[] why = new String[1];
            Map<String, Located> files = listImage(ch, why);
            if (files == null) {
                NfscActivity.jlog("image " + name + ": " + why[0]);
                return why[0];
            }
            Map<String, Located> byLower = new HashMap<>();
            for (Map.Entry<String, Located> e : files.entrySet())
                byLower.put(e.getKey().toLowerCase(Locale.US), e.getValue());
            return copyAll(dst, p, e -> {
                Located l = byLower.get(e.path.toLowerCase(Locale.US));
                if (l == null)
                    return null;
                long end = l.start + l.size;
                if (end > ch.size()) {
                    NfscActivity.jlog("image: " + e.path + " ends past the image (" + end + " / " + ch.size() + ")");
                    throw new Exception(CUT);
                }
                return new Source() {
                    long at = l.start;
                    public long size() { return l.size; }
                    public int read(byte[] buf) throws Exception {
                        int n = (int) Math.min(buf.length, end - at);
                        if (n <= 0)
                            return -1;
                        ByteBuffer b = ByteBuffer.wrap(buf, 0, n);
                        while (b.hasRemaining()) {
                            int got = ch.read(b, at + b.position());
                            if (got < 0)
                                throw new Exception(CUT);
                        }
                        at += n;
                        return n;
                    }
                    public void close() {}
                };
            });
        } catch (Exception e) {
            return failure(e);
        }
    }

    static final String CUT = Look.L("La imagen del juego está incompleta (se cortó al copiarla al teléfono). Copiala de nuevo.",
        "The game image is incomplete (it was cut short copying it to the phone). Copy it again.");
    static final String EDITION = Look.L("Este no es el disco que hace falta: tiene que ser Need for Speed: Carbon Collector's Edition (USA).",
        "This isn't the disc needed: it has to be Need for Speed: Carbon Collector's Edition (USA).");

    /** An exception's message for the page: ours as they are, anything else plain (the details go to the log). */
    static String failure(Exception e) {
        String m = e.getMessage();
        if (m != null && (m.equals(CUT) || m.equals(EDITION) || m.equals(CANCELLED)))
            return m;
        NfscActivity.jlog("import: " + e);
        return Look.L("No se pudo leer el juego. Probá de nuevo; si vuelve a pasar, compartí el registro.",
            "The game couldn't be read. Try again; if it happens again, share the log.");
    }

    /** From an extracted disc picked as a folder: `files` maps each path under the disc's root to its document. */
    String installFolder(ContentResolver cr, Map<String, Uri> files, Map<String, Long> sizes, File dst, Progress p) {
        Map<String, String> byLower = new HashMap<>();
        for (String k : files.keySet())
            byLower.put(k.toLowerCase(Locale.US), k);
        return copyAll(dst, p, e -> {
            String key = byLower.get(e.path.toLowerCase(Locale.US));
            if (key == null)
                return null;
            InputStream in = cr.openInputStream(files.get(key));
            long size = sizes.get(key);
            return new Source() {
                public long size() { return size; }
                public int read(byte[] buf) throws Exception { return in.read(buf); }
                public void close() throws Exception { in.close(); }
            };
        });
    }

    // ---- copy and verify ---------------------------------------------------------------------------------------
    interface Source {
        long size();
        int read(byte[] buf) throws Exception;
        void close() throws Exception;
    }

    interface Opener { Source open(Entry e) throws Exception; }

    String copyAll(File dst, Progress p, Opener opener) {
        try {
            // Everything there first (the edition, missing files, sizes), then the room for it, then the copy.
            for (Entry e : manifest) {
                Source s = opener.open(e);
                if (s == null) {
                    NfscActivity.jlog("import: " + e.path + " isn't there");
                    return EDITION;
                }
                long size = s.size();
                s.close();
                if (size != e.size) {
                    NfscActivity.jlog("import: " + e.path + " is " + size + " bytes, the known disc's " + e.size);
                    return EDITION;
                }
            }
            dst.mkdirs();
            // what a run cut short left: its half-written files go (they take room), its verified ones stay
            Map<String, String> verified = new HashMap<>();
            if (record != null)
                for (String line : BuilderTools.readText(record).split("\n")) {
                    int tab = line.indexOf('\t');
                    if (tab > 0)
                        verified.put(line.substring(0, tab), line.substring(tab + 1));
                }
            for (Entry e : manifest)
                new File(dst, e.path + ".part").delete();
            long need = need(dst);
            long free = new StatFs(dst.getAbsolutePath()).getAvailableBytes();
            if (free < need)
                return String.format(Look.es() ? new Locale("es") : Locale.US, Look.L(
                    "No hay lugar en el teléfono: para copiar el juego hacen falta %.1f GB libres y hay %.1f GB. Borrá lo que no uses y volvé a intentar.",
                    "Not enough space on the phone: copying the game needs %.1f GB free and there are %.1f GB. Delete what you don't use and try again."),
                    need / 1e9, free / 1e9);
            byte[] buf = new byte[1 << 20];
            long done = 0, skipped = 0, t0 = System.currentTimeMillis(), lastUi = 0;
            int index = 0, kept = 0;
            for (Entry e : manifest) {
                index++;
                File out = new File(dst, e.path), part = new File(dst, e.path + ".part");
                String was = verified.get(e.path);
                if (was != null && out.length() == e.size && was.equals(e.size + "\t" + out.lastModified())) {
                    done += e.size;  // (copied and verified by the run that was cut)
                    skipped += e.size;
                    kept++;
                    continue;
                }
                if (p.cancelled())
                    return CANCELLED;
                out.getParentFile().mkdirs();
                MessageDigest sha = MessageDigest.getInstance("SHA-256");
                Source s = opener.open(e);
                try (FileOutputStream o = new FileOutputStream(part)) {
                    for (int n; (n = s.read(buf)) > 0; ) {
                        if (p.cancelled()) {
                            o.close();
                            part.delete();
                            return CANCELLED;
                        }
                        sha.update(buf, 0, n);
                        o.write(buf, 0, n);
                        done += n;
                        long now = System.currentTimeMillis();
                        if (now - lastUi > 250) {
                            lastUi = now;
                            double secs = (now - t0) / 1000.0, rate = secs > 1 ? (done - skipped) / secs : 0;
                            String eta = rate > 0 && totalBytes > done ? String.format(Locale.US, " · %s %s", Look.L("faltan", "left"),
                                fmtTime((totalBytes - done) / rate)) : "";
                            p.step((float) ((double) done / totalBytes), String.format(Locale.US, "%s · %.1f / %.1f GB%s",
                                Look.L("Copiando el juego", "Copying the game"), done / 1e9, totalBytes / 1e9, eta));
                        }
                    }
                } finally {
                    s.close();
                }
                String got = hex(sha.digest());
                if (!got.equals(e.sha)) {
                    part.delete();
                    NfscActivity.jlog("import: " + e.path + " SHA-256 " + got + ", the known disc's " + e.sha);
                    return Look.L("La copia del juego está dañada o es de otra edición. Probá con otra copia de tu disco.",
                        "The copy of the game is damaged or another edition. Try another copy of your disc.");
                }
                out.delete();
                if (!part.renameTo(out)) {
                    NfscActivity.jlog("import: couldn't rename " + part);
                    return Look.L("No se pudo guardar el juego en el teléfono (¿hay lugar?).", "The game couldn't be saved on the phone (is there room?).");
                }
                if (record != null) {
                    try (FileOutputStream r = new FileOutputStream(record, true)) {
                        r.write((e.path + "\t" + e.size + "\t" + out.lastModified() + "\n").getBytes(StandardCharsets.UTF_8));
                    }
                }
            }
            NfscActivity.jlog(String.format(Locale.US, "import: %d files copied and verified (%.2f GB)%s", manifest.size(), totalBytes / 1e9,
                kept > 0 ? ", " + kept + " of them by the run that was cut short" : ""));
            p.step(1, Look.L("Listo: el juego está copiado y revisado", "Done: the game is copied and checked"));
            return null;
        } catch (Exception ex) {
            return failure(ex);
        }
    }

    static String fmtTime(double secs) {
        return secs < 60 ? String.format(Locale.US, "%.0f s", secs) : String.format(Locale.US, "%.0f min", Math.ceil(secs / 60));
    }

    static String hex(byte[] d) {
        StringBuilder b = new StringBuilder(d.length * 2);
        for (byte x : d)
            b.append(String.format(Locale.US, "%02x", x & 0xFF));
        return b.toString();
    }
}
