// nfsc-android: Settings > System > Save folder, and the start's check of it. GPL-3.0-or-later (see COPYING).
package com.nfsc.port;

import android.Manifest;
import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.Settings;
import android.widget.Button;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/**
 * Save folder (the MH ports' screen and rules): where the saves are kept. By default the app's own folder, which
 * Android deletes with the app; or a folder the player chooses, for example one a sync app shares with their other
 * phones. The game reaches it by its path (the runtime opens the saves there: NFSC_SAVE_DIR), so the app needs Android's
 * access to all files, asked for only here. The change is not made here: the game holds its save in memory and could
 * write it at any moment, so the choice waits in save_folder_pending.txt and the app restarts; SaveStore.applyPending
 * copies the saves before the game runs again (the one not chosen kept in save_backups/).
 *
 * gate() is what NfscActivity runs at the start when the folder has a problem (the game doesn't start under it): the
 * folder gone, the permission lost, an empty folder that had a save, two versions left by a sync app, the save open on
 * another phone.
 */
public class SaveFolderActivity extends Activity {
    static final String EXTRA_GATE = "gate";  // (from the start's check: the game isn't running; leaving starts it again)
    private static final int PICK = 1, ACCESS = 2;

    private Page page;
    private boolean waitingAccess, committed, gate;
    private TextView now;
    private Button choose, own;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        gate = getIntent().getBooleanExtra(EXTRA_GATE, false);
        boolean es = SaveStore.es(this);
        page = new Page(this, es ? "Carpeta de partidas" : "Save folder",
                es ? "NFS Carbon para Android · tu carrera en la carpeta que elijas" : "NFS Carbon for Android · your career in the folder you choose");
        page.text(page.L("Guardá tu partida en la carpeta que elijas: en este teléfono, en su tarjeta SD o en una que una app de "
                + "sincronización comparta con tus otros teléfonos. Así no se pierde si desinstalás la app.",
                "Keep your save in a folder of your choice: on this phone, on its SD card, or in one a sync app shares with your "
                + "other phones. That way it isn't lost if you uninstall the app."));
        now = page.text("");
        now.setTextColor(Look.NEON);
        page.heading(page.L("Cómo funciona", "How it works"));
        page.text(page.L("• Tu partida se copia a la carpeta antes de cambiar nada.\n"
                + "• Si la carpeta ya tiene una partida, elegís cuál se queda; la otra queda guardada en una copia (save_backups).\n"
                + "• Android pide permiso para que el juego use esa carpeta: el juego solo escribe en ella.\n"
                + "• El juego se reinicia para usarla: guardá antes tu carrera.",
                "• Your save is copied to the folder before anything changes.\n"
                + "• If the folder already has a save, you choose which one stays; the other is kept in a copy (save_backups).\n"
                + "• Android asks for permission for the game to use that folder: the game writes only in it.\n"
                + "• The game restarts to use it: save your career first."));
        page.heading(page.L("En dos teléfonos", "On two phones"));
        page.text(page.L("• Jugá en uno a la vez.\n• Dejá que la app de sincronización termine antes de abrir el juego en el otro.\n"
                + "• Los dos comparten los mismos perfiles.",
                "• Play on one at a time.\n• Let the sync app finish before opening the game on the other.\n• Both share the same profiles."));
        choose = page.button("", true, this::choose);
        own = page.button(page.L("Usar la carpeta propia del juego", "Use the game's own folder"), false, this::backToOwn);
        page.button(page.L(gate ? "Cancelar" : "Volver", gate ? "Cancel" : "Back"), false, () -> { if (gate) backToGame(); else finish(); });
        refresh();
        choose.requestFocus();
    }

    private void refresh() {
        File f = SaveStore.chosen(this);
        now.setText(f == null ? page.L("Ahora: la carpeta propia del juego (dentro de la app)", "Now: the game's own folder (inside the app)")
                              : page.L("Ahora: ", "Now: ") + SaveStore.shown(f));
        own.setVisibility(f == null ? android.view.View.GONE : android.view.View.VISIBLE);
        choose.setText((SaveStore.hasAccess(this) ? page.L("Elegir carpeta", "Choose folder")
                                                  : page.L("Dar permiso y elegir carpeta", "Give permission and choose folder")).toUpperCase(java.util.Locale.ROOT));
    }

    // ---- the folder
    private void choose() {
        if (SaveStore.hasAccess(this)) { browse(); return; }
        if (Build.VERSION.SDK_INT < 30) {
            requestPermissions(new String[] {Manifest.permission.READ_EXTERNAL_STORAGE, Manifest.permission.WRITE_EXTERNAL_STORAGE}, ACCESS);
            return;
        }
        waitingAccess = true;
        page.say(page.L("Activá el acceso a todos los archivos y volvé. El juego solo escribe en la carpeta de partidas que elijas.",
                "Turn on access to all files and come back. The game only writes in the save folder you choose."), false);
        try {
            startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + getPackageName())));
        } catch (ActivityNotFoundException e) {
            try {
                startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
            } catch (ActivityNotFoundException e2) {
                page.say(page.L("Este teléfono no tiene la pantalla de ese permiso.", "This phone has no screen for that permission."), true);
            }
        }
    }

    private void backToGame() {
        PhoenixActivity.restart(this);
    }

    @Override
    @SuppressWarnings("deprecation")
    public void onBackPressed() {
        if (gate) backToGame();
        else super.onBackPressed();
    }

    @Override
    protected void onResume() {
        super.onResume();
        refresh();
        File f = SaveStore.chosen(this);
        // (the start's "Give permission": once it is given and the folder is there, back to the game)
        if (gate && !committed && f != null && SaveStore.hasAccess(this) && f.isDirectory() && SaveStore.probe(f) == 0) {
            backToGame();
            return;
        }
        if (waitingAccess && SaveStore.hasAccess(this)) {
            waitingAccess = false;
            page.say("", false);
            browse();
        }
    }

    @Override
    public void onRequestPermissionsResult(int code, String[] permissions, int[] results) {
        refresh();
        if (code == ACCESS && SaveStore.hasAccess(this)) browse();
    }

    private void browse() {
        try {
            startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), PICK);
        } catch (ActivityNotFoundException e) {
            page.say(page.L("Este teléfono no tiene un selector de carpetas.", "This phone has no folder picker."), true);
        }
    }

    @Override
    protected void onActivityResult(int code, int result, Intent data) {
        super.onActivityResult(code, result, data);
        if (code != PICK || result != RESULT_OK || data == null || data.getData() == null) return;
        File dir = SaveStore.pathOf(data.getData());
        NfscActivity.jlog("save folder: picked " + data.getData() + " -> " + dir);
        if (dir == null) {
            page.say(page.L("Ese lugar no tiene una carpeta de verdad detrás. Usá una carpeta que tu app de sincronización tenga en el teléfono.",
                    "That place has no real folder behind it. Use a folder your sync app keeps on the phone."), true);
            return;
        }
        picked(dir);
    }

    private void picked(File dir) {
        String no = SaveStore.refusal(this, dir, page.es);
        if (no != null) { page.say(no, true); return; }
        File to = SaveStore.resolve(dir), from = SaveStore.active(this);
        String ownPath = SaveStore.own(this).getAbsolutePath();
        if (to.getAbsolutePath().equals(ownPath) || to.getAbsolutePath().startsWith(SaveStore.data(this).getAbsolutePath() + "/")) {
            page.say(page.L("Esa es la carpeta propia del juego. Elegí otra.", "That is the game's own folder. Choose another one."), true);
            return;
        }
        if (to.equals(SaveStore.chosen(this))) {
            page.say(page.L("Esa ya es tu carpeta de partidas.", "That is your save folder already."), false);
            return;
        }
        List<SaveStore.Profile> there = SaveStore.profiles(to), here = SaveStore.profiles(from);
        String where = SaveStore.shown(to);
        String restart = page.L("El juego se reinicia: guardá antes lo que no quieras perder.", "The game restarts: save first if you have progress to keep.");
        if (!there.isEmpty() && !here.isEmpty()) {
            Look.notice(this, page.L("Esta carpeta ya tiene una partida", "This folder already has a save"),
                    page.L("En la carpeta:\n", "In the folder:\n") + SaveStore.lines(there) + "\n\n"
                    + page.L("En este teléfono:\n", "On this phone:\n") + SaveStore.lines(here) + "\n\n"
                    + page.L("La que no elijas queda guardada en una copia. ", "The one you don't choose is kept in a copy. ") + restart, false,
                    new Look.Choice(page.L("Usar la de la carpeta", "Use the folder's"), true, () -> commit(to, true)),
                    new Look.Choice(page.L("Usar la de este teléfono", "Use this phone's"), false, () -> commit(to, false)),
                    new Look.Choice(page.L("Cancelar", "Cancel"), false, null));
            return;
        }
        String body = !there.isEmpty()
                ? page.L("Se usa la partida de " + where + ":\n", "The save in " + where + " is used:\n") + SaveStore.lines(there)
                : !here.isEmpty()
                ? page.L("Tu partida se copia a " + where + ", y el juego la usa desde ahí:\n", "Your save is copied to " + where
                        + ", and the game uses it from there:\n") + SaveStore.lines(here)
                : page.L("El juego guardará tu partida en " + where + ".", "The game will keep your save in " + where + ".");
        Look.notice(this, page.L("Carpeta de partidas", "Save folder"), body + "\n\n" + restart, false,
                new Look.Choice(page.L("Usar y reiniciar", "Use it and restart"), true, () -> commit(to, !there.isEmpty())),
                new Look.Choice(page.L("Cancelar", "Cancel"), false, null));
    }

    private void backToOwn() {
        File f = SaveStore.chosen(this);
        if (f == null) return;
        List<SaveStore.Profile> there = f.isDirectory() ? SaveStore.profiles(f) : new ArrayList<>();
        List<SaveStore.Profile> here = SaveStore.profiles(SaveStore.own(this));
        String title = page.L("Usar la carpeta propia del juego", "Use the game's own folder");
        String note = page.L("Los archivos de la carpeta de partidas quedan como están.", "The files in the save folder stay as they are.");
        String restart = page.L("El juego se reinicia: guardá antes lo que no quieras perder.", "The game restarts: save first if you have progress to keep.");
        if (!there.isEmpty() && !here.isEmpty()) {
            Look.notice(this, title, page.L("En la carpeta:\n", "In the folder:\n") + SaveStore.lines(there) + "\n\n"
                    + page.L("En este teléfono:\n", "On this phone:\n") + SaveStore.lines(here) + "\n\n"
                    + page.L("La que no elijas queda guardada en una copia. ", "The one you don't choose is kept in a copy. ") + note + " " + restart, false,
                    new Look.Choice(page.L("Usar la de la carpeta", "Use the folder's"), true, () -> commit(null, true)),
                    new Look.Choice(page.L("Usar la de este teléfono", "Use this phone's"), false, () -> commit(null, false)),
                    new Look.Choice(page.L("Cancelar", "Cancel"), false, null));
            return;
        }
        String body = !there.isEmpty()
                ? page.L("La partida de la carpeta se copia a la carpeta propia del juego:\n", "The folder's save is copied to the game's own folder:\n")
                        + SaveStore.lines(there)
                : page.L("El juego vuelve a guardar en su propia carpeta.", "The game keeps its save in its own folder again.");
        Look.notice(this, title, body + "\n\n" + note + " " + restart, false,
                new Look.Choice(page.L("Usar y reiniciar", "Use it and restart"), true, () -> commit(null, !there.isEmpty())),
                new Look.Choice(page.L("Cancelar", "Cancel"), false, null));
    }

    /** The choice waits for the next start; the app restarts (the game must not save over what comes next). */
    private void commit(File folder, boolean keepFolder) {
        if (!SaveStore.setPending(this, folder, keepFolder)) {
            page.say(page.L("No se pudo preparar el cambio. No se cambió nada.", "The change couldn't be prepared. Nothing was changed."), true);
            return;
        }
        NfscActivity.jlog("save folder: " + (folder == null ? "the game's own" : folder.toString()) + " at the next start (keep "
                + (keepFolder ? "the folder's" : "this phone's") + ")");
        committed = true;
        choose.setEnabled(false);
        own.setEnabled(false);
        page.say(page.L("Reiniciando…", "Restarting…"), false);
        PhoenixActivity.restart(this);
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) page.fullscreen();
    }

    // ================================================================== the start's check
    /**
     * NfscActivity.onCreate, before the game: the change chosen last time applied, then the folder looked at. Null: the
     * game may start (NFSC_SAVE_DIR set when a folder is chosen). Else the notice is up and the game waits: each way
     * out restarts the app (the check runs again) or closes it.
     */
    static boolean before(NfscActivity a) {
        String failed = SaveStore.applyPending(a);
        SaveStore.Problem p = failed == null ? SaveStore.check(a, false) : null;
        if (failed == null && p == null) {
            File f = SaveStore.chosen(a);
            if (f != null) {
                try {
                    android.system.Os.setenv("NFSC_SAVE_DIR", f.getAbsolutePath(), true);
                } catch (Exception e) {
                    NfscActivity.jlog("setenv NFSC_SAVE_DIR: " + e);
                }
                SaveStore.started(a);
                NfscActivity.jlog("save folder: " + f);
            }
            return true;
        }
        a.gateFailed = failed;
        a.gateProblem = p;
        NfscActivity.jlog("save folder: the game waits (" + (failed != null ? "the change failed: " + failed : "problem " + p.kind + " with " + p.folder) + ")");
        return false;
    }

    static void gate(NfscActivity a) {
        boolean es = SaveStore.es(a);
        Runnable again = () -> PhoenixActivity.restart(a);
        if (a.gateFailed != null) {
            Look.notice(a, es ? "No se cambió la carpeta de partidas" : "The save folder wasn't changed",
                    (es ? "No se pudo cambiar: " : "It couldn't be changed: ") + a.gateFailed + "\n\n"
                    + (es ? "No se cambió nada: tu partida sigue donde estaba." : "Nothing was changed: your save is where it was."), true,
                    new Look.Choice(es ? "Continuar" : "Continue", true, again));
            return;
        }
        SaveStore.Problem p = a.gateProblem;
        String path = SaveStore.shown(p.folder);
        List<SaveStore.Profile> mine = SaveStore.profiles(SaveStore.own(a));
        long mineTime = mine.isEmpty() ? 0 : mine.get(0).time;
        Look.Choice useMine = new Look.Choice(!mine.isEmpty()
                ? (es ? "Usar la partida de este teléfono (" + SaveStore.when(mineTime) + ")" : "Use this phone's save (" + SaveStore.when(mineTime) + ")")
                : (es ? "Usar la carpeta propia del juego" : "Use the game's own folder"), false, () -> { SaveStore.forget(a); again.run(); });
        Look.Choice exit = new Look.Choice(es ? "Salir" : "Exit", false, a::finish);
        Runnable chooseAgain = () -> a.startActivity(new Intent(a, SaveFolderActivity.class).putExtra(EXTRA_GATE, true));
        switch (p.kind) {
        case SaveStore.NOT_FOUND:
            Look.notice(a, es ? "No se encuentra la carpeta de partidas" : "Save folder not found",
                    es ? "El juego no llega a " + path + ": una tarjeta SD quitada, o una carpeta movida o renombrada. No se cambió nada."
                       : "The game can't reach " + path + ": an SD card taken out, or a folder moved or renamed. Nothing was changed.", true,
                    new Look.Choice(es ? "Reintentar" : "Try again", true, again),
                    new Look.Choice(es ? "Elegir carpeta" : "Choose folder", false, chooseAgain),
                    useMine, exit);
            break;
        case SaveStore.NO_PERMISSION:
            Look.notice(a, es ? "El juego perdió el permiso" : "The game lost its permission",
                    es ? "Para usar tu carpeta de partidas (" + path + ") necesita de nuevo el acceso a todos los archivos."
                       : "To use your save folder (" + path + ") it needs access to all files again.", true,
                    new Look.Choice(es ? "Dar permiso" : "Give permission", true, chooseAgain),
                    useMine, exit);
            break;
        case SaveStore.EMPTY: {
            List<Look.Choice> c = new ArrayList<>();
            c.add(new Look.Choice(es ? "Reintentar" : "Try again", true, again));
            if (!mine.isEmpty())
                c.add(new Look.Choice(es ? "Poner ahí la partida de este teléfono (" + SaveStore.when(mineTime) + ")"
                                         : "Put this phone's save there (" + SaveStore.when(mineTime) + ")", false, () -> {
                    try {
                        SaveStore.copySave(SaveStore.own(a), p.folder);
                    } catch (IOException e) {
                        NfscActivity.jlog("save folder: " + e.getMessage());
                    }
                    again.run();
                }));
            c.add(exit);
            Look.notice(a, es ? "La carpeta de partidas está vacía" : "The save folder is empty",
                    es ? "No hay ninguna partida en " + path + ", pero había una. Puede que tu app de sincronización todavía la esté "
                         + "trayendo: esperá y volvé a intentar."
                       : "There is no save in " + path + ", but there was one. Your sync app may still be bringing it: wait and try again.",
                    true, c.toArray(new Look.Choice[0]));
            break;
        }
        case SaveStore.CONFLICT: {
            long[] t = SaveStore.conflictTimes(p.folder);
            Look.notice(a, es ? "Dos partidas en la carpeta" : "Two saves in the folder",
                    es ? "Tu app de sincronización guardó dos versiones de la partida. Elegí con cuál correr; la otra queda guardada en una copia."
                       : "Your sync app kept two versions of the save. Choose the one to race with; the other is kept in a copy.", true,
                    new Look.Choice((es ? "La partida como está (" : "The save as it is (") + SaveStore.when(t[0]) + ")", true,
                            () -> settle(a, p.folder, false, again)),
                    new Look.Choice((es ? "La otra versión (" : "The other version (") + SaveStore.when(t[1]) + ")", false,
                            () -> settle(a, p.folder, true, again)),
                    exit);
            break;
        }
        case SaveStore.IN_USE:
            Look.notice(a, es ? "La partida está abierta en otro teléfono" : "The save is open on another phone",
                    es ? p.device + " la abrió a las " + SaveStore.when(p.since).substring(11) + " y no la cerró. Cerrá el juego ahí y "
                         + "dejá que termine la sincronización, o se va a perder una de las dos partidas."
                       : p.device + " opened it at " + SaveStore.when(p.since).substring(11) + " and hasn't closed it. Close the game "
                         + "there and let the sync finish, or one of the two saves will be lost.", true,
                    new Look.Choice(es ? "Jugar igual" : "Play anyway", false, () -> { SaveStore.mark(a); again.run(); }),
                    exit);
            break;
        default:
            again.run();
        }
    }

    private static void settle(Activity a, File folder, boolean other, Runnable again) {
        try {
            SaveStore.settleConflict(a, folder, other);
        } catch (IOException e) {
            NfscActivity.jlog("save folder: " + e.getMessage());
        }
        again.run();
    }
}
