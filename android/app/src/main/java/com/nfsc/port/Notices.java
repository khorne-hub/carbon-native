// nfsc-android: SpeedBreaker: Carbon on Android. GPL-3.0-or-later (see COPYING).
package com.nfsc.port;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.Signature;
import android.net.Uri;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Two notices at the start, as in the MH ports (their Notices.java):
 *  - Unofficial build: the APK's signing certificate is not the release key's (its SHA-256 is in the README's
 *    Official downloads). Once per version; Continue goes on: it never stops the game.
 *  - Update: at most once a day, in the background, one plain GET of GitHub's latest release of this repository (no
 *    other data is sent); a newer tag than this version is shown at the next start, at most once a day: View opens
 *    the release page, Later goes on. Settings > System > Check for updates (nfsc-port.ini check_updates=0) turns it
 *    off. Offline, or any error: nothing is said.
 */
final class Notices {
    /** The public repository: its releases are the official downloads. */
    static final String REPO = "khorne-hub/carbon-native";
    // The release key's certificate (nfsc.keystore, CN=NFSC), as the README's Official downloads lists it.
    private static final String OFFICIAL = "EC779A037250345E03A36F33EAEAFCD070AEA4B7D94BBFE9F2B1E0611E0D89A5";
    private static final long DAY_MS = 24L * 60 * 60 * 1000;
    private static final Pattern TAG_NAME = Pattern.compile("\"tag_name\"\\s*:\\s*\"([^\"]+)\"");

    private Notices() {}

    private static SharedPreferences prefs(Context c) { return c.getSharedPreferences("notices", Context.MODE_PRIVATE); }

    static String version(Context c) {
        try {
            return c.getPackageManager().getPackageInfo(c.getPackageName(), 0).versionName;
        } catch (PackageManager.NameNotFoundException e) {
            return "";
        }
    }

    /** The APK's versionCode (the game's code carries it as NFSC_PORT_BUILD). */
    static String build(Context c) {
        try {
            return Long.toString(c.getPackageManager().getPackageInfo(c.getPackageName(), 0).getLongVersionCode());
        } catch (PackageManager.NameNotFoundException e) {
            return "";
        }
    }

    /** The APK is signed with the release key (any of its signers, as Android lists them). */
    static boolean official(Context c) {
        try {
            PackageInfo info = c.getPackageManager().getPackageInfo(c.getPackageName(), PackageManager.GET_SIGNING_CERTIFICATES);
            Signature[] signers = info.signingInfo == null ? null
                    : info.signingInfo.hasMultipleSigners() ? info.signingInfo.getApkContentsSigners()
                    : info.signingInfo.getSigningCertificateHistory();
            if (signers == null) return true;  // (nothing to compare: say nothing)
            MessageDigest sha = MessageDigest.getInstance("SHA-256");
            for (Signature s : signers) {
                StringBuilder hex = new StringBuilder();
                for (byte b : sha.digest(s.toByteArray())) hex.append(String.format(Locale.ROOT, "%02X", b));
                if (hex.toString().equals(OFFICIAL)) return true;
            }
            return false;
        } catch (Exception e) {
            NfscActivity.jlog("notices: the signature: " + e);
            return true;
        }
    }

    /** Settings > System > Check for updates: check_updates in nfsc-port.ini (0: off; missing or anything else: on). */
    static boolean updatesOn(Context c) {
        File ext = c.getExternalFilesDir(null);
        if (ext == null) return true;
        File ini = new File(ext, "data/speedbreaker-carbon/nfsc-port.ini");
        try (BufferedReader r = new BufferedReader(new FileReader(ini))) {
            for (String line; (line = r.readLine()) != null; ) {
                String t = line.trim();
                if (t.startsWith("check_updates="))
                    return !t.substring(14).trim().equals("0");
            }
        } catch (IOException ignored) {
        }
        return true;
    }

    /** "v1.0.1" / "1.0.1" against "1.0.0": the first is newer. Anything that isn't numbers and dots: not newer. */
    static boolean newer(String tag, String mine) {
        int[] a = parts(tag), b = parts(mine);
        if (a == null || b == null) return false;
        for (int i = 0; i < Math.max(a.length, b.length); i++) {
            int x = i < a.length ? a[i] : 0, y = i < b.length ? b[i] : 0;
            if (x != y) return x > y;
        }
        return false;
    }

    private static int[] parts(String v) {
        if (v == null) return null;
        v = v.trim();
        if (v.startsWith("v") || v.startsWith("V")) v = v.substring(1);
        int cut = 0;
        while (cut < v.length() && (Character.isDigit(v.charAt(cut)) || v.charAt(cut) == '.')) cut++;
        v = v.substring(0, cut);
        if (v.isEmpty()) return null;
        String[] s = v.split("\\.");
        int[] out = new int[s.length];
        try {
            for (int i = 0; i < s.length; i++) out[i] = Integer.parseInt(s[i]);
        } catch (NumberFormatException e) {
            return null;
        }
        return out;
    }

    /** At most once a day, on a thread of its own: asks GitHub for the latest release's tag, and keeps it. */
    static void checkInBackground(Context context) {
        Context c = context.getApplicationContext();
        if (!updatesOn(c)) return;
        SharedPreferences p = prefs(c);
        long now = System.currentTimeMillis(), last = p.getLong("checked_at", 0);
        if (now - last < DAY_MS && now >= last) return;
        p.edit().putLong("checked_at", now).apply();
        new Thread(() -> {
            HttpURLConnection http = null;
            try {
                http = (HttpURLConnection) new URL("https://api.github.com/repos/" + REPO + "/releases/latest").openConnection();
                http.setConnectTimeout(8000);
                http.setReadTimeout(8000);
                http.setRequestProperty("Accept", "application/vnd.github+json");
                // (GitHub wants a User-Agent, and Android's own names the phone's model, Android version and build: the
                // repository's name instead, the same for every phone, so the request says nothing about the device)
                http.setRequestProperty("User-Agent", "carbon-native");
                if (http.getResponseCode() != 200) {
                    NfscActivity.jlog("updates: GitHub answered " + http.getResponseCode());
                    return;
                }
                StringBuilder body = new StringBuilder();
                try (InputStream in = http.getInputStream()) {
                    byte[] buf = new byte[8192];
                    for (int n; (n = in.read(buf)) > 0 && body.length() < (256 << 10); )
                        body.append(new String(buf, 0, n, StandardCharsets.UTF_8));
                }
                Matcher m = TAG_NAME.matcher(body);
                if (m.find()) {
                    p.edit().putString("latest", m.group(1)).apply();
                    NfscActivity.jlog("updates: the latest release is " + m.group(1));
                }
            } catch (Exception e) {  // (offline, a time-out, anything: nothing to say)
                NfscActivity.jlog("updates: " + e.getClass().getSimpleName());
            } finally {
                if (http != null) http.disconnect();
            }
        }, "update-check").start();
    }

    /** At the start: the notices that are due, one after the other. The game goes on behind them. */
    static void atStart(Activity a) {
        String mine = version(a);
        SharedPreferences p = prefs(a);
        if (!official(a) && !mine.equals(p.getString("unofficial_seen", null))) {
            p.edit().putString("unofficial_seen", mine).apply();
            NfscActivity.jlog("notices: this APK isn't signed with the release key");
            Look.notice(a, Look.L("ESTA NO ES LA VERSIÓN OFICIAL", "THIS IS NOT THE OFFICIAL VERSION"),
                    Look.L("Esta copia no está firmada con la clave de khorne-hub, así que no es la versión oficial: alguien la "
                           + "cambió o la volvió a firmar. Las versiones oficiales están solo en github.com/" + REPO + ".",
                           "This copy isn't signed with khorne-hub's key, so it isn't the official version: someone changed it or "
                           + "signed it again. The official versions are only at github.com/" + REPO + "."),
                    true, new Look.Choice(Look.L("Continuar", "Continue"), true, () -> update(a)));
            return;
        }
        update(a);
    }

    private static void update(Activity a) {
        SharedPreferences p = prefs(a);
        String latest = p.getString("latest", null), mine = version(a);
        long now = System.currentTimeMillis(), shown = p.getLong("shown_at", 0);
        if (latest == null || !updatesOn(a) || !newer(latest, mine) || (now - shown < DAY_MS && now >= shown))
            return;
        p.edit().putLong("shown_at", now).apply();
        String v = latest.startsWith("v") || latest.startsWith("V") ? latest.substring(1) : latest;
        boolean over = official(a);
        NfscActivity.jlog("notices: version " + v + " is out (this is " + mine + ")");
        Look.notice(a, Look.L("HAY UNA VERSIÓN NUEVA", "A NEW VERSION IS OUT"),
                Look.L("La versión " + v + " ya está disponible (tenés la " + mine + "). "
                       + (over ? "Se instala encima de esta: tus partidas y tus ajustes quedan como están."
                               : "Esta copia no es la oficial, así que la oficial no se instala encima: mirá \"Pasar a la app "
                                 + "oficial\" en la página de descargas."),
                       "Version " + v + " is out (you have " + mine + "). "
                       + (over ? "It installs over this one: your saves and your settings stay as they are."
                               : "This copy isn't the official one, so the official one won't install over it: see \"Switch to "
                                 + "the official app\" on the download page.")),
                false,
                new Look.Choice(Look.L("Ver", "View"), true, () -> {
                    try {
                        a.startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse("https://github.com/" + REPO + "/releases/latest")));
                    } catch (ActivityNotFoundException e) {
                        NfscActivity.jlog("notices: no browser: " + e);
                    }
                }),
                new Look.Choice(Look.L("Más tarde", "Later"), false, null));
    }
}
