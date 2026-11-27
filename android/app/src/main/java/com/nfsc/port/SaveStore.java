// nfsc-android: the game's saves, as the app sees them (import, export, the save folder). GPL-3.0-or-later (see COPYING).
package com.nfsc.port;

import android.content.ContentResolver;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;
import android.provider.DocumentsContract;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Date;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

/**
 * The game's saves. Carbon keeps one save per profile: a content package the runtime makes as a folder ALIAS_<name>/
 * (the game's file in it, ALIAS_<name>) with its XCONTENT_DATA beside it as ALIAS_<name>.xcontent (runtime/kernel/xam.cpp
 * ContentRoot: 0x134 bytes, the console's layout, big-endian: device, content type 1, the display name in UTF-16, the
 * file name at 0x108). They live in data/speedbreaker-carbon/save/ (the app's folder, which Android deletes with the
 * app), or in the save folder the player chose (save_folder.txt; NfscActivity gives the runtime NFSC_SAVE_DIR).
 *
 * Xenia keeps the same packages as content/[<XUID>/]454107EC/00000001/ALIAS_<name>/ (the game's files as the game wrote
 * them) and their headers as .../454107EC/Headers/00000001/ALIAS_<name>.header (an XCONTENT_DATA, then Xenia's own
 * fields: the title and the profile, which it fills in itself from the folders). Export writes that layout, so the
 * 454107EC folder goes as it is into Xenia's content folder (its profile's, in a Xenia with profiles), and Import reads
 * it back (from Xenia's whole content folder, any folder in it, or a .zip of any of them) as well as the app's own.
 *
 * An import is staged in data/speedbreaker-carbon/save_import/ (the app's layout, the files' times kept: the game
 * lists the newest profile first) and the app restarts: the runtime's ImportSaves puts it in place before the game
 * reads its saves, a copy of what was there kept in save_backups/ first (kernel/xam.cpp).
 */
final class SaveStore {
    static final String TITLE = "454107EC";        // Need for Speed: Carbon (default.xex)
    static final String CONTENT_TYPE = "00000001";  // saved games
    static final int XCONTENT = 0x134, XENIA_HEADER = 0x148;
    static final String SUB = "NFS Carbon save";    // the folder made in the save folder the player picks
    static final String MARKER = ".nfsc-in-use";
    static final long FRESH_S = 15 * 60;            // (the in-use mark is renewed every 5 minutes)

    private SaveStore() {}

    // ---- where
    static File data(Context c) { return new File(c.getExternalFilesDir(null), "data/speedbreaker-carbon"); }
    static File own(Context c) { return new File(data(c), "save"); }
    static File importDir(Context c) { return new File(data(c), "save_import"); }
    static File backups(Context c) { return new File(data(c), "save_backups"); }
    static File file(Context c, String name) { return new File(data(c), name); }

    static File chosen(Context c) {
        String p = read(file(c, "save_folder.txt")).trim();
        return p.isEmpty() ? null : new File(p);
    }
    static File active(Context c) {
        File f = chosen(c);
        return f != null ? f : own(c);
    }

    // ---- the menu's language (nfsc-port.ini lang=, else the phone's)
    static boolean es(Context c) {
        for (String l : read(file(c, "nfsc-port.ini")).split("\n"))
            if (l.startsWith("lang="))
                return !l.substring(5).trim().equals("en");
        return Look.es();
    }

    // ---- a profile
    static final class Item {
        String rel;     // under the profile's folder ("ALIAS_GG")
        long size, time;
        File file;      // one of these three
        Uri doc;
        byte[] bytes;
    }

    static final class Profile {
        String name;        // ALIAS_GG: its folder, its .xcontent
        byte[] xcontent;    // 0x134 bytes (null: none came with it)
        long time, bytes;
        final List<Item> items = new ArrayList<>();
        String where = "";  // where it was found, as the player knows it

        /** "GG", the profile's own name (the display name; else the folder's without ALIAS_). */
        String shown() {
            if (xcontent != null && xcontent.length >= XCONTENT) {
                StringBuilder b = new StringBuilder();
                for (int i = 8; i + 1 < 8 + 256; i += 2) {
                    char ch = (char) (((xcontent[i] & 0xff) << 8) | (xcontent[i + 1] & 0xff));
                    if (ch == 0) break;
                    b.append(ch);
                }
                String s = b.toString().trim();
                if (!s.isEmpty()) return s;
            }
            return name.regionMatches(true, 0, "ALIAS_", 0, 6) ? name.substring(6) : name;
        }
    }

    static String when(long t) { return new SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.ROOT).format(new Date(t)); }
    static String stamp() { return new SimpleDateFormat("yyyy-MM-dd_HH-mm-ss", Locale.ROOT).format(new Date()); }

    static String size(long b) {
        return b >= (1 << 20) ? String.format(Locale.ROOT, "%.1f MB", b / 1048576.0) : Math.max(1, (b + 1023) / 1024) + " KB";
    }

    /** "GG · 2026-11-24 23:58 · 280 KB" for each. */
    static String lines(List<Profile> list) {
        StringBuilder b = new StringBuilder();
        for (Profile p : list)
            b.append(b.length() > 0 ? "\n" : "").append("• ").append(p.shown()).append(" · ").append(when(p.time)).append(" · ").append(size(p.bytes));
        return b.toString();
    }

    /** The profiles in a saves folder of the app's layout (ALIAS_GG.xcontent and ALIAS_GG/), newest first. */
    static List<Profile> profiles(File dir) {
        List<Profile> out = new ArrayList<>();
        File[] metas = dir.listFiles((d, n) -> n.endsWith(".xcontent"));
        if (metas == null) return out;
        for (File m : metas) {
            String name = m.getName().substring(0, m.getName().length() - ".xcontent".length());
            File folder = new File(dir, name);
            if (!folder.isDirectory() || name.isEmpty()) continue;
            Profile p = new Profile();
            p.name = name;
            p.xcontent = readBytes(m, XCONTENT);
            p.time = m.lastModified();
            walk(folder, "", p);
            if (p.bytes > 0) out.add(p);
        }
        out.sort((a, b) -> Long.compare(b.time, a.time));
        return out;
    }

    private static void walk(File dir, String rel, Profile p) {
        File[] kids = dir.listFiles();
        if (kids == null) return;
        for (File k : kids) {
            String r = rel.isEmpty() ? k.getName() : rel + "/" + k.getName();
            if (k.isDirectory()) { walk(k, r, p); continue; }
            Item it = new Item();
            it.rel = r;
            it.file = k;
            it.size = k.length();
            it.time = k.lastModified();
            p.items.add(it);
            p.bytes += it.size;
            p.time = Math.max(p.time, it.time);
        }
    }

    // ---- what a picked .zip or folder holds
    /** A file found in what the player picked: its path from there ('/'-separated), and where its bytes are. */
    static final class Found {
        String path;
        long size, time;
        Uri doc;
        byte[] bytes;
    }

    static final class Scan {
        final List<Found> files = new ArrayList<>();
        int skipped;              // (too big to be a save: an image, a game, a title update)
        boolean consolePackage;   // a CON/LIVE/PIRS package (a console's own, not unpacked)
        String otherTitle;        // a saves folder of another game's (its title ID)
    }

    static final long KEEP_MAX = 16L << 20, KEEP_TOTAL = 256L << 20;

    /** The files of a .zip, read into memory (each up to 16 MB: a save is well under 1 MB). */
    static Scan scanZip(ContentResolver cr, Uri zip) throws IOException {
        Scan s = new Scan();
        long total = 0;
        try (InputStream in = cr.openInputStream(zip); ZipInputStream z = new ZipInputStream(new java.io.BufferedInputStream(in, 1 << 16))) {
            byte[] buf = new byte[1 << 16];
            for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                if (e.isDirectory()) continue;
                String path = e.getName().replace('\\', '/');
                while (path.startsWith("/")) path = path.substring(1);
                if (path.contains("../") || path.startsWith("__MACOSX/")) continue;
                if (e.getSize() > KEEP_MAX || total > KEEP_TOTAL) { s.skipped++; continue; }
                ByteArrayOutputStream b = new ByteArrayOutputStream();
                boolean big = false;
                for (int n; (n = z.read(buf)) > 0; ) {
                    if (b.size() + n > KEEP_MAX) { big = true; break; }
                    b.write(buf, 0, n);
                }
                if (big) { s.skipped++; continue; }
                Found f = new Found();
                f.path = path;
                f.bytes = b.toByteArray();
                f.size = f.bytes.length;
                f.time = e.getTime() > 0 ? e.getTime() : System.currentTimeMillis();
                total += f.size;
                s.files.add(f);
            }
        }
        return s;
    }

    /** The files of a folder picked with Android's picker (its name first in each path), read when staged. */
    static Scan scanTree(ContentResolver cr, Uri tree, String rootName) {
        Scan s = new Scan();
        listTree(cr, tree, DocumentsContract.getTreeDocumentId(tree), rootName == null || rootName.isEmpty() ? "picked" : rootName, s, 0);
        return s;
    }

    private static void listTree(ContentResolver cr, Uri tree, String parent, String rel, Scan s, int depth) {
        if (depth > 12 || s.files.size() > 20000) return;
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parent);
        try (Cursor c = cr.query(children, new String[] {DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE,
                DocumentsContract.Document.COLUMN_SIZE, DocumentsContract.Document.COLUMN_LAST_MODIFIED}, null, null, null)) {
            while (c != null && c.moveToNext()) {
                String id = c.getString(0), name = c.getString(1), mime = c.getString(2);
                String path = rel + "/" + name;
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(mime)) {
                    listTree(cr, tree, id, path, s, depth + 1);
                    continue;
                }
                long size = c.isNull(3) ? 0 : c.getLong(3);
                if (size > KEEP_MAX) { s.skipped++; continue; }
                Found f = new Found();
                f.path = path;
                f.size = size;
                f.time = c.isNull(4) ? 0 : c.getLong(4);
                f.doc = DocumentsContract.buildDocumentUriUsingTree(tree, id);
                s.files.add(f);
            }
        } catch (RuntimeException e) {
            NfscActivity.jlog("saves: listing " + rel + ": " + e);
        }
    }

    static boolean hex8(String s) { return s.length() == 8 && s.matches("[0-9A-Fa-f]{8}"); }

    /**
     * The profiles in what was scanned: the app's layout (ALIAS_GG.xcontent beside ALIAS_GG/), Xenia's
     * (.../454107EC/00000001/ALIAS_GG/ with its header in .../454107EC/Headers/00000001/), or a profile's folder alone
     * (ALIAS_GG/, picked itself or found anywhere). One per name, the newest.
     */
    static List<Profile> profilesIn(Scan s, ContentResolver cr) {
        Map<String, Found> byPath = new LinkedHashMap<>();
        for (Found f : s.files) byPath.put(f.path.toLowerCase(Locale.ROOT), f);
        Map<String, Profile> found = new LinkedHashMap<>();
        for (Found f : s.files) {
            String[] seg = f.path.split("/");
            // where the profile's folder is in this path: the folder right under 00000001, or beside its .xcontent,
            // or a folder named ALIAS_*
            int at = -1;
            for (int i = 0; i < seg.length - 1 && at < 0; i++) {
                String parentPath = join(seg, 0, i);
                boolean underType = i > 0 && seg[i - 1].equals(CONTENT_TYPE) && !(i > 1 && seg[i - 2].equalsIgnoreCase("Headers"));
                boolean besideMeta = byPath.containsKey((parentPath.isEmpty() ? "" : parentPath + "/").toLowerCase(Locale.ROOT)
                        + seg[i].toLowerCase(Locale.ROOT) + ".xcontent");
                boolean alias = seg[i].regionMatches(true, 0, "ALIAS_", 0, 6) && seg[i].length() > 6;
                if (underType || besideMeta || alias) at = i;
            }
            if (at < 0) {
                // (a console's package: no extension, at least its header's 40 KB)
                String base = seg[seg.length - 1];
                if (base.indexOf('.') >= 0 || f.size < 0xA000) continue;
                byte[] head = head(f, cr, 4);
                if (head != null && head.length == 4) {
                    String magic = new String(head, StandardCharsets.ISO_8859_1);
                    if (magic.equals("CON ") || magic.equals("LIVE") || magic.equals("PIRS")) s.consolePackage = true;
                }
                continue;
            }
            // the game: Xenia's title folder above 00000001, when there is one
            if (at >= 2 && seg[at - 1].equals(CONTENT_TYPE) && hex8(seg[at - 2]) && !seg[at - 2].equalsIgnoreCase(TITLE)) {
                s.otherTitle = seg[at - 2].toUpperCase(Locale.ROOT);
                continue;
            }
            String name = seg[at];
            String key = join(seg, 0, at + 1).toLowerCase(Locale.ROOT);
            Profile p = found.get(key);
            if (p == null) {
                p = new Profile();
                p.name = name;
                p.where = join(seg, 0, at);
                found.put(key, p);
                // its XCONTENT_DATA: the app's .xcontent beside it, or Xenia's header
                String parent = join(seg, 0, at);
                Found meta = byPath.get(((parent.isEmpty() ? "" : parent + "/") + name + ".xcontent").toLowerCase(Locale.ROOT));
                if (meta == null && at >= 2 && seg[at - 1].equals(CONTENT_TYPE)) {
                    String title = join(seg, 0, at - 1);
                    meta = byPath.get((title + "/Headers/" + CONTENT_TYPE + "/" + name + ".header").toLowerCase(Locale.ROOT));
                }
                if (meta != null) {
                    byte[] x = head(meta, cr, XCONTENT);
                    if (x != null && x.length == XCONTENT && x[4] == 0 && x[5] == 0 && x[6] == 0 && x[7] == 1) p.xcontent = x;
                }
            }
            Item it = new Item();
            it.rel = join(seg, at + 1, seg.length - 1 - at);
            it.size = f.size;
            it.time = f.time;
            it.doc = f.doc;
            it.bytes = f.bytes;
            p.items.add(it);
            p.bytes += f.size;
            p.time = Math.max(p.time, f.time);
        }
        // one per name: the newest (a .zip with the same profile twice)
        Map<String, Profile> byName = new LinkedHashMap<>();
        for (Profile p : found.values()) {
            if (p.bytes <= 0 || p.items.isEmpty()) continue;
            Profile was = byName.get(p.name.toUpperCase(Locale.ROOT));
            if (was == null || p.time > was.time) byName.put(p.name.toUpperCase(Locale.ROOT), p);
        }
        List<Profile> out = new ArrayList<>(byName.values());
        out.sort((a, b) -> Long.compare(b.time, a.time));
        return out;
    }

    private static String join(String[] seg, int from, int count) {
        StringBuilder b = new StringBuilder();
        for (int i = from; i < from + count && i < seg.length; i++) b.append(b.length() > 0 ? "/" : "").append(seg[i]);
        return b.toString();
    }

    /** The first n bytes of a found file. */
    private static byte[] head(Found f, ContentResolver cr, int n) {
        if (f.bytes != null) return Arrays.copyOf(f.bytes, Math.min(n, f.bytes.length));
        if (f.doc == null) return null;
        try (InputStream in = cr.openInputStream(f.doc)) {
            byte[] b = new byte[n];
            int got = 0;
            for (int k; got < n && (k = in.read(b, got, n - got)) > 0; ) got += k;
            return Arrays.copyOf(b, got);
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }

    /** A profile's XCONTENT_DATA as the runtime keeps it: the one it came with, else made (device 1, type 1, its name). */
    static byte[] xcontentFor(Profile p) {
        byte[] x = p.xcontent != null ? Arrays.copyOf(p.xcontent, XCONTENT) : null;
        if (x != null) {
            // (the one it came with, byte for byte, when its file name is the folder's: what the game wrote stays)
            int end = 0x108;
            while (end < 0x108 + 42 && x[end] != 0) end++;
            if (new String(x, 0x108, end - 0x108, StandardCharsets.ISO_8859_1).equals(p.name) && x[7] == 1) return x;
        }
        if (x == null) {
            x = new byte[XCONTENT];
            String shown = p.shown();
            for (int i = 0; i < shown.length() && i < 127; i++) {
                x[8 + 2 * i] = (byte) (shown.charAt(i) >> 8);
                x[9 + 2 * i] = (byte) shown.charAt(i);
            }
        }
        x[0] = 0; x[1] = 0; x[2] = 0; x[3] = 1;  // the hard drive
        x[4] = 0; x[5] = 0; x[6] = 0; x[7] = 1;  // a saved game
        // the file name: the folder's (the runtime finds the folder by it)
        byte[] n = p.name.getBytes(StandardCharsets.US_ASCII);
        for (int i = 0; i < 42; i++) x[0x108 + i] = i < n.length && i < 41 ? n[i] : 0;
        return x;
    }

    // ---- staging an import (the runtime puts it in place at the next start)
    static void stage(Context c, List<Profile> list) throws IOException {
        File dir = importDir(c);
        deleteTree(dir);
        File work = new File(data(c), "save_import.part");
        deleteTree(work);
        if (!work.mkdirs()) throw new IOException("couldn't make " + work);
        ContentResolver cr = c.getContentResolver();
        for (Profile p : list) {
            File folder = new File(work, p.name);
            for (Item it : p.items) {
                File out = new File(folder, it.rel);
                File parent = out.getParentFile();
                if (parent != null && !parent.isDirectory() && !parent.mkdirs()) throw new IOException("couldn't make " + parent);
                long n = 0;
                try (OutputStream o = new FileOutputStream(out)) {
                    if (it.bytes != null) {
                        o.write(it.bytes);
                        n = it.bytes.length;
                    } else {
                        try (InputStream in = it.file != null ? new FileInputStream(it.file) : cr.openInputStream(it.doc)) {
                            if (in == null) throw new IOException("can't read " + it.rel);
                            byte[] buf = new byte[1 << 16];
                            for (int k; (k = in.read(buf)) > 0; n += k) o.write(buf, 0, k);
                        }
                    }
                }
                if (it.size > 0 && n != it.size) throw new IOException(it.rel + ": " + n + " of " + it.size + " bytes");
                if (it.time > 0) out.setLastModified(it.time);
            }
            File meta = new File(work, p.name + ".xcontent");
            try (OutputStream o = new FileOutputStream(meta)) {
                o.write(xcontentFor(p));
            }
            meta.setLastModified(p.time);
            folder.setLastModified(p.time);
        }
        // (whole, then in place: the runtime never sees half of it; its time is the import's stamp, a new one)
        if (!work.renameTo(dir)) throw new IOException("couldn't put " + dir + " in place");
        NfscActivity.jlog("saves: staged for the next start: " + names(list));
    }

    static String names(List<Profile> list) {
        StringBuilder b = new StringBuilder();
        for (Profile p : list) b.append(b.length() > 0 ? ", " : "").append(p.name);
        return b.toString();
    }

    // ---- export, in Xenia's layout
    /** The Xenia header of a profile: its XCONTENT_DATA, then Xenia's own fields left empty (Xenia fills them in). */
    static byte[] xeniaHeader(Profile p) { return Arrays.copyOf(xcontentFor(p), XENIA_HEADER); }

    static void exportZip(ContentResolver cr, Uri to, List<Profile> list) throws IOException {
        try (OutputStream raw = cr.openOutputStream(to, "wt")) {
            if (raw == null) throw new IOException("can't write there");
            ZipOutputStream z = new ZipOutputStream(new java.io.BufferedOutputStream(raw, 1 << 16));
            for (Profile p : list) {
                for (Item it : p.items) {
                    ZipEntry e = new ZipEntry(TITLE + "/" + CONTENT_TYPE + "/" + p.name + "/" + it.rel);
                    e.setTime(it.time);
                    z.putNextEntry(e);
                    copy(it.file, z);
                    z.closeEntry();
                }
                ZipEntry h = new ZipEntry(TITLE + "/Headers/" + CONTENT_TYPE + "/" + p.name + ".header");
                h.setTime(p.time);
                z.putNextEntry(h);
                z.write(xeniaHeader(p));
                z.closeEntry();
            }
            z.finish();
            z.flush();
        }
    }

    /** A new folder in the picked one, the profiles in Xenia's layout in it. Its name. */
    static String exportTree(ContentResolver cr, Uri tree, List<Profile> list) throws IOException {
        Uri parent = DocumentsContract.buildDocumentUriUsingTree(tree, DocumentsContract.getTreeDocumentId(tree));
        String name = "NFS Carbon save " + stamp();
        Uri top = DocumentsContract.createDocument(cr, parent, DocumentsContract.Document.MIME_TYPE_DIR, name);
        if (top == null) throw new IOException("that folder takes no new files");
        Uri title = child(cr, top, TITLE, true);
        Uri type = child(cr, title, CONTENT_TYPE, true);
        Uri headers = child(cr, child(cr, title, "Headers", true), CONTENT_TYPE, true);
        for (Profile p : list) {
            Uri folder = child(cr, type, p.name, true);
            for (Item it : p.items) {
                Uri at = folder;
                String[] seg = it.rel.split("/");
                for (int i = 0; i < seg.length - 1; i++) at = child(cr, at, seg[i], true);
                Uri out = child(cr, at, seg[seg.length - 1], false);
                long n;
                try (OutputStream o = cr.openOutputStream(out, "wt")) {
                    if (o == null) throw new IOException(it.rel);
                    n = copy(it.file, o);
                }
                if (n != it.file.length()) throw new IOException(it.rel);
            }
            Uri h = child(cr, headers, p.name + ".header", false);
            try (OutputStream o = cr.openOutputStream(h, "wt")) {
                if (o == null) throw new IOException(p.name + ".header");
                o.write(xeniaHeader(p));
            }
        }
        return name;
    }

    /** The child `name` of a document folder, made if it isn't there. */
    private static Uri child(ContentResolver cr, Uri dir, String name, boolean folder) throws IOException {
        Uri kids = DocumentsContract.buildChildDocumentsUriUsingTree(dir, DocumentsContract.getDocumentId(dir));
        try (Cursor c = cr.query(kids, new String[] {DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME}, null, null, null)) {
            while (c != null && c.moveToNext())
                if (name.equals(c.getString(1))) return DocumentsContract.buildDocumentUriUsingTree(dir, c.getString(0));
        }
        Uri made = DocumentsContract.createDocument(cr, dir, folder ? DocumentsContract.Document.MIME_TYPE_DIR : "application/octet-stream", name);
        if (made == null) throw new IOException(name);
        return made;
    }

    // ---- the save folder (as the MH ports' SaveFolder: save_folder.txt, _pending.txt, _state.txt, device.txt)
    /** A folder with profiles in it as it is (an exported one, another phone's); else its "NFS Carbon save". */
    static File resolve(File picked) {
        if (!profiles(picked).isEmpty() || picked.getName().equals(SUB)) return picked;
        return new File(picked, SUB);
    }

    static boolean hasAccess(Context c) {
        if (Build.VERSION.SDK_INT >= 30) return android.os.Environment.isExternalStorageManager();
        return c.checkSelfPermission(android.Manifest.permission.WRITE_EXTERNAL_STORAGE) == android.content.pm.PackageManager.PERMISSION_GRANTED;
    }

    static int probe(File dir) {
        File p = new File(dir, ".nfsc-probe-" + android.os.Process.myPid());
        try {
            FileDescriptor fd = Os.open(p.getAbsolutePath(), OsConstants.O_CREAT | OsConstants.O_EXCL | OsConstants.O_WRONLY, 0600);
            Os.close(fd);
            Os.remove(p.getAbsolutePath());
            return 0;
        } catch (ErrnoException e) {
            p.delete();
            return e.errno;
        }
    }

    static File pathOf(Uri tree) {
        try {
            String id = DocumentsContract.getTreeDocumentId(tree);
            String authority = tree.getAuthority();
            if ("com.android.providers.downloads.documents".equals(authority) && id.startsWith("raw:")) return new File(id.substring(4));
            if (!"com.android.externalstorage.documents".equals(authority)) return null;
            int colon = id.indexOf(':');
            if (colon < 0) return null;
            String volume = id.substring(0, colon), rest = id.substring(colon + 1);
            File base = "primary".equalsIgnoreCase(volume) ? android.os.Environment.getExternalStorageDirectory() : new File("/storage", volume);
            return rest.isEmpty() ? base : new File(base, rest);
        } catch (RuntimeException e) {
            return null;
        }
    }

    /** A folder as the player knows it: from the storage's root. */
    static String shown(File f) {
        String p = f.getAbsolutePath(), root = android.os.Environment.getExternalStorageDirectory().getAbsolutePath();
        return p.startsWith(root + "/") ? p.substring(root.length() + 1) : p;
    }

    static String refusal(Context c, File picked, boolean es) {
        String p = picked.getAbsolutePath();
        if (p.contains("/Android/data") || p.contains("/Android/obb"))
            return es ? "Esa carpeta es de una app y Android la mantiene cerrada. Elegí otra."
                      : "That folder belongs to an app, and Android keeps it closed. Choose another one.";
        if (!picked.isDirectory() || probe(picked) != 0)
            return es ? "El juego no puede escribir en esa carpeta. Elegí una en la memoria del teléfono."
                      : "The game can't write in that folder. Choose one in the phone's storage.";
        return null;
    }

    static boolean setPending(Context c, File folder, boolean keepFolder) {
        return writeText(file(c, "save_folder_pending.txt"), "folder=" + (folder == null ? "" : folder.getAbsolutePath())
                + "\nkeep=" + (keepFolder ? "folder" : "device") + "\n");
    }

    static Map<String, String> keys(File f) {
        Map<String, String> m = new LinkedHashMap<>();
        for (String l : read(f).split("\n")) {
            int eq = l.indexOf('=');
            if (eq > 0) m.put(l.substring(0, eq).trim(), l.substring(eq + 1).trim());
        }
        return m;
    }

    /** The change chosen last time, before the game runs. null: done or nothing to do; else why not. */
    static synchronized String applyPending(Context c) {
        File pend = file(c, "save_folder_pending.txt");
        if (!pend.isFile()) return null;
        boolean es = es(c);
        Map<String, String> k = keys(pend);
        String path = k.containsKey("folder") ? k.get("folder") : "";
        boolean keepFolder = "folder".equals(k.get("keep"));
        File now = chosen(c), from = active(c);
        String error = null;
        try {
            if (!path.isEmpty()) {
                File to = new File(path);
                if (!to.isDirectory() && !to.mkdirs()) throw new IOException(es ? "no se pudo crear " + shown(to) : "couldn't make " + shown(to));
                if (probe(to) != 0) throw new IOException(es ? "no se puede escribir en " + shown(to) : "can't write in " + shown(to));
                boolean there = !profiles(to).isEmpty(), here = !profiles(from).isEmpty();
                if (!to.equals(from)) {
                    if (!keepFolder || !there) {
                        if (there) backup(c, to, "folder");
                        if (here) copySave(from, to);
                    } else if (here) {
                        backup(c, from, "device");
                    }
                }
                writeText(file(c, "save_folder.txt"), to.getAbsolutePath());
                if (now != null && !now.equals(to)) unmark(c, now);
                NfscActivity.jlog("save folder: " + to + (keepFolder ? " (its save kept)" : " (this phone's save copied there)"));
            } else if (now != null) {
                File mine = own(c);
                boolean there = now.isDirectory() && !profiles(now).isEmpty(), here = !profiles(mine).isEmpty();
                if (keepFolder && there) {
                    if (here) backup(c, mine, "device");
                    copySave(now, mine);
                }
                if (!file(c, "save_folder.txt").delete() && file(c, "save_folder.txt").exists()) throw new IOException("save_folder.txt");
                unmark(c, now);
                NfscActivity.jlog("save folder: back to the game's own" + (keepFolder ? " (the folder's save copied)" : ""));
            }
            file(c, "save_folder_state.txt").delete();
        } catch (IOException e) {
            NfscActivity.jlog("save folder: " + e.getMessage());
            error = e.getMessage();
        }
        pend.delete();
        return error;
    }

    /**
     * The save of one folder in another: every profile copied first to <to>/.nfsc-incoming (each file checked), then
     * the destination's profiles moved aside and the new ones renamed into place, so it never holds a mix; the
     * destination's profiles that the source doesn't have go too (the caller kept a copy of them).
     */
    static void copySave(File from, File to) throws IOException {
        File incoming = new File(to, ".nfsc-incoming"), old = new File(to, ".nfsc-old");
        deleteTree(incoming);
        deleteTree(old);
        List<Profile> list = profiles(from);
        for (Profile p : list) {
            copyTree(new File(from, p.name), new File(incoming, p.name));
            copyChecked(new File(from, p.name + ".xcontent"), new File(incoming, p.name + ".xcontent"));
        }
        if (!old.mkdirs()) throw new IOException("couldn't make " + old);
        for (Profile p : profiles(to)) {
            for (String n : new String[] {p.name, p.name + ".xcontent"}) {
                File f = new File(to, n);
                if (f.exists() && !f.renameTo(new File(old, n))) throw new IOException("couldn't move " + f + " aside");
            }
        }
        for (Profile p : list)
            for (String n : new String[] {p.name, p.name + ".xcontent"})
                if (!new File(incoming, n).renameTo(new File(to, n))) throw new IOException("couldn't put " + n + " in place");
        deleteTree(incoming);
        deleteTree(old);
    }

    /** A copy of the profiles of a folder in the app's own save_backups/<date>-<what>/. */
    static File backup(Context c, File root, String what) throws IOException {
        File keep = new File(backups(c), stamp() + "-" + what);
        for (int n = 2; keep.exists(); n++) keep = new File(backups(c), stamp() + "-" + what + "-" + n);
        for (Profile p : profiles(root)) {
            copyTree(new File(root, p.name), new File(keep, p.name));
            copyChecked(new File(root, p.name + ".xcontent"), new File(keep, p.name + ".xcontent"));
        }
        NfscActivity.jlog("saves: those of " + root + " kept in " + keep);
        return keep;
    }

    // the start gate (as the MH ports')
    static final int NOT_FOUND = 1, NO_PERMISSION = 2, EMPTY = 3, CONFLICT = 4, IN_USE = 6;

    static final class Problem {
        int kind;
        File folder;
        String device;
        long since;
    }

    static Problem check(Context c, boolean ignoreInUse) {
        File f = chosen(c);
        if (f == null) return null;
        Problem p = new Problem();
        p.folder = f;
        if (!hasAccess(c)) {
            p.kind = NO_PERMISSION;
            return p;
        }
        if (!f.isDirectory() || probe(f) != 0) {
            p.kind = NOT_FOUND;
            return p;
        }
        if (!conflicts(f).isEmpty()) {
            p.kind = CONFLICT;
            return p;
        }
        if (profiles(f).isEmpty()) {
            if (!read(file(c, "save_folder_state.txt")).isEmpty()) {
                p.kind = EMPTY;
                return p;
            }
            return null;
        }
        if (!ignoreInUse) {
            Map<String, String> m = keys(new File(f, MARKER));
            long time = parse(m.get("time")), now = System.currentTimeMillis() / 1000;
            if (time > 0 && now - time < FRESH_S && now >= time - 60 && m.containsKey("id") && !m.get("id").equals(deviceId(c))) {
                p.kind = IN_USE;
                p.device = m.containsKey("name") ? m.get("name") : "?";
                p.since = time * 1000;
                return p;
            }
        }
        return null;
    }

    static long parse(String s) {
        try {
            return s == null ? 0 : Long.parseLong(s.trim());
        } catch (NumberFormatException e) {
            return 0;
        }
    }

    /** The other versions a sync app left of a profile's files ("ALIAS_GG.sync-conflict-...", "ALIAS_GG (1)"). */
    static List<File> conflicts(File root) {
        List<File> out = new ArrayList<>();
        for (Profile p : profiles(root)) {
            File[] kids = new File(root, p.name).listFiles(File::isFile);
            if (kids == null) continue;
            for (File k : kids) if (base(p.name, k.getName())) out.add(k);
        }
        return out;
    }

    static boolean base(String profile, String file) {
        return file.length() > profile.length() && file.startsWith(profile) && !file.endsWith(".importing");
    }

    /** The newest time of the profiles' own files and of the other versions. */
    static long[] conflictTimes(File root) {
        long mine = 0, other = 0;
        for (Profile p : profiles(root)) {
            File[] kids = new File(root, p.name).listFiles(File::isFile);
            if (kids == null) continue;
            for (File k : kids) {
                if (base(p.name, k.getName())) other = Math.max(other, k.lastModified());
                else if (k.getName().equals(p.name)) mine = Math.max(mine, k.lastModified());
            }
        }
        return new long[] {mine, other};
    }

    /** CONFLICT. other: each profile's file takes its newest other version; everything kept in a copy first. */
    static void settleConflict(Context c, File root, boolean other) throws IOException {
        File keep = new File(backups(c), stamp() + "-conflict");
        for (Profile p : profiles(root)) {
            File d = new File(root, p.name);
            File[] kids = d.listFiles(File::isFile);
            if (kids == null) continue;
            File newest = null;
            for (File k : kids) {
                if (!base(p.name, k.getName())) continue;
                copyChecked(k, new File(keep, p.name + "/" + k.getName()));
                if (newest == null || k.lastModified() > newest.lastModified()) newest = k;
            }
            File place = new File(d, p.name);
            if (other && newest != null) {
                if (place.isFile()) copyChecked(place, new File(keep, p.name + "/" + p.name));
                copyChecked(newest, place);
            }
            for (File k : kids) if (base(p.name, k.getName())) k.delete();
        }
        NfscActivity.jlog("save folder: " + (other ? "the other versions taken" : "the save kept as it was") + ", the rest in " + keep);
    }

    static void unmark(Context c, File folder) {
        File m = new File(folder, MARKER);
        if (deviceId(c).equals(keys(m).get("id"))) m.delete();
    }

    /** The game starts with the save folder: what it holds noted, this phone's mark in it. */
    static void started(Context c) {
        File f = chosen(c);
        if (f == null) return;
        if (!profiles(f).isEmpty()) writeText(file(c, "save_folder_state.txt"), "had=1\n");
        mark(c);
    }

    static void mark(Context c) {
        File f = chosen(c);
        if (f == null || !f.isDirectory()) return;
        writeText(new File(f, MARKER), "id=" + deviceId(c) + "\nname=" + deviceName(c) + "\ntime=" + System.currentTimeMillis() / 1000 + "\n");
    }

    static void forget(Context c) {
        file(c, "save_folder.txt").delete();
        file(c, "save_folder_state.txt").delete();
    }

    private static Map<String, String> device(Context c) {
        File f = file(c, "device.txt");
        Map<String, String> m = keys(f);
        if (!m.containsKey("id") || m.get("id").isEmpty()) {
            byte[] b = new byte[8];
            new SecureRandom().nextBytes(b);
            StringBuilder hex = new StringBuilder();
            for (byte x : b) hex.append(String.format(Locale.ROOT, "%02x", x));
            m.put("id", hex.toString());
            m.put("name", Build.MODEL == null || Build.MODEL.isEmpty() ? "Android" : Build.MODEL);
            writeText(f, "id=" + m.get("id") + "\nname=" + m.get("name") + "\n");
        }
        return m;
    }
    static String deviceId(Context c) { return device(c).get("id"); }
    static String deviceName(Context c) {
        String n = device(c).get("name");
        return n == null || n.isEmpty() ? Build.MODEL : n;
    }

    // ---- files
    static String read(File f) {
        if (!f.isFile()) return "";
        try (InputStream in = new FileInputStream(f)) {
            ByteArrayOutputStream b = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            for (int n; (n = in.read(buf)) > 0 && b.size() < (1 << 20); ) b.write(buf, 0, n);
            return b.toString("UTF-8").replace("\r", "");
        } catch (IOException e) {
            return "";
        }
    }

    static byte[] readBytes(File f, int max) {
        try (InputStream in = new FileInputStream(f)) {
            byte[] b = new byte[max];
            int got = 0;
            for (int k; got < max && (k = in.read(b, got, max - got)) > 0; ) got += k;
            return got == max ? b : null;
        } catch (IOException e) {
            return null;
        }
    }

    static boolean writeText(File f, String s) {
        File parent = f.getParentFile();
        if (parent != null) parent.mkdirs();
        File tmp = new File(f.getParentFile(), f.getName() + ".tmp");
        try (OutputStream o = new FileOutputStream(tmp)) {
            o.write(s.getBytes(StandardCharsets.UTF_8));
        } catch (IOException e) {
            tmp.delete();
            return false;
        }
        return tmp.renameTo(f) || (f.delete() && tmp.renameTo(f));
    }

    static long copy(File from, OutputStream out) throws IOException {
        long n = 0;
        try (InputStream in = new FileInputStream(from)) {
            byte[] buf = new byte[1 << 16];
            for (int k; (k = in.read(buf)) > 0; n += k) out.write(buf, 0, k);
        }
        return n;
    }

    static void copyTree(File from, File to) throws IOException {
        if (from.isDirectory()) {
            if (!to.isDirectory() && !to.mkdirs()) throw new IOException("couldn't make " + to);
            File[] list = from.listFiles();
            if (list == null) throw new IOException("can't read " + from);
            for (File f : list) copyTree(f, new File(to, f.getName()));
            to.setLastModified(from.lastModified());
            return;
        }
        copyChecked(from, to);
    }

    static void copyChecked(File src, File dst) throws IOException {
        File parent = dst.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) throw new IOException("couldn't make " + parent);
        File tmp = new File(dst.getParentFile(), dst.getName() + ".nfsc-copy");
        tmp.delete();
        long n;
        try (OutputStream o = new FileOutputStream(tmp)) {
            n = copy(src, o);
        }
        if (n != src.length() || (!tmp.renameTo(dst) && !(dst.delete() && tmp.renameTo(dst)))) {
            tmp.delete();
            throw new IOException("couldn't copy " + src.getName());
        }
        dst.setLastModified(src.lastModified());
    }

    static void deleteTree(File f) {
        File[] list = f.listFiles();
        if (list != null) for (File k : list) deleteTree(k);
        f.delete();
    }
}
