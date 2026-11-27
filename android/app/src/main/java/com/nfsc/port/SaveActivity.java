// nfsc-android: Settings > System > Import save / Export save. GPL-3.0-or-later (see COPYING).
package com.nfsc.port;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.widget.Button;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/**
 * Import save and Export save (the MH ports' screens, for Carbon's profiles: SaveStore).
 *
 * Import: a .zip or a folder picked with Android's picker (nothing more to allow: the picker gives the app that one):
 * one exported here, another phone's, Xenia's content folder or any folder in it, or a .zip of any of them. What it
 * holds is shown, and asked about: the profiles it brings take the place of the ones of the same name, the others stay.
 * They are staged in save_import/ and the app restarts (the game may hold the old save and write it at any moment); the
 * runtime puts them in place before the game reads its saves, a copy of what was there kept in save_backups/ first.
 * Export: the profiles, as they were last saved in the game, to a .zip or a new folder in the one picked, in Xenia's
 * layout (SaveStore.exportZip / exportTree).
 */
public class SaveActivity extends Activity {
    static final String EXTRA_EXPORT = "export";
    private static final int PICK_ZIP = 1, PICK_TREE = 2, MAKE_ZIP = 3, EXPORT_TREE = 4;

    private Page page;
    private boolean export, busy;
    private final List<Button> buttons = new ArrayList<>();

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        export = getIntent().getBooleanExtra(EXTRA_EXPORT, false);
        boolean es = SaveStore.es(this);
        page = new Page(this, export ? (es ? "Exportar partida" : "Export save") : (es ? "Importar partida" : "Import save"),
                es ? "NFS Carbon para Android · tu carrera, aparte" : "NFS Carbon for Android · your career, kept apart");
        if (export) {
            page.text(page.L("Copia tu partida a un .zip o a una carpeta que elijas, como la guarda Xenia: la carpeta 454107EC va tal "
                    + "cual dentro de la carpeta content de Xenia (en la de tu perfil, si tu Xenia tiene perfiles). Sirve también "
                    + "para traerla de vuelta acá o a otro teléfono, con Importar partida. Se copia lo último que guardaste en el juego.",
                    "Copies your save to a .zip or a folder you choose, as Xenia keeps it: the 454107EC folder goes as it is into "
                    + "Xenia's content folder (your profile's, if your Xenia has profiles). It also brings it back here or to another "
                    + "phone, with Import save. It copies what you last saved in the game."));
        } else {
            page.text(page.L("Elegí de dónde traer tu partida: un .zip, o una carpeta: una exportada acá, la de otro teléfono o la "
                    + "de Xenia (su carpeta content, o la 454107EC que está en ella). Los perfiles que traiga reemplazan a los del "
                    + "mismo nombre; los demás quedan como están. La que tenías queda guardada en una copia (save_backups), y el "
                    + "juego se reinicia para cargarla.",
                    "Choose where to bring your save from: a .zip, or a folder: one exported here, another phone's or Xenia's (its "
                    + "content folder, or the 454107EC one in it). The profiles it brings replace the ones of the same name; the "
                    + "others stay as they are. The one you had is kept in a copy (save_backups), and the game restarts to load it."));
        }
        page.text(page.L("En un teléfono con poca memoria, Android puede cerrar el juego mientras elegís el archivo: guardá antes tu "
                + "carrera en el juego.", "On a phone short of memory, Android may close the game while you pick the file: save your career "
                + "in the game first."));
        List<SaveStore.Profile> mine = SaveStore.profiles(SaveStore.active(this));
        page.heading(page.L("Tu partida ahora", "Your save now"));
        page.text(mine.isEmpty() ? page.L("Todavía no hay ninguna.", "There is none yet.") : SaveStore.lines(mine));
        File chosen = SaveStore.chosen(this);
        if (chosen != null)
            page.text(page.L("En tu carpeta de partidas: ", "In your save folder: ") + SaveStore.shown(chosen));
        if (export) {
            buttons.add(page.button(page.L("Guardar como .zip", "Save as a .zip"), true, () -> pick(MAKE_ZIP)));
            buttons.add(page.button(page.L("En una carpeta", "In a folder"), false, () -> pick(EXPORT_TREE)));
            if (mine.isEmpty()) {
                for (Button b : buttons) b.setEnabled(false);
                page.say(page.L("Todavía no hay una partida para exportar: guardá en el juego primero.",
                        "There is no save to export yet: save in the game first."), true);
            }
        } else {
            buttons.add(page.button(page.L("Desde un .zip", "From a .zip"), true, () -> pick(PICK_ZIP)));
            buttons.add(page.button(page.L("Desde una carpeta", "From a folder"), false, () -> pick(PICK_TREE)));
        }
        page.button(page.L("Volver", "Back"), false, this::finish);
        if (!buttons.isEmpty()) buttons.get(0).requestFocus();  // (a controller: A presses it)
    }

    private void pick(int what) {
        if (busy) return;
        Intent i;
        if (what == PICK_ZIP)
            i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
                    .putExtra(Intent.EXTRA_MIME_TYPES, new String[] {"application/zip", "application/x-zip-compressed", "application/octet-stream"});
        else if (what == MAKE_ZIP)
            i = new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("application/zip")
                    .putExtra(Intent.EXTRA_TITLE, "NFS Carbon save " + SaveStore.stamp() + ".zip");
        else
            i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        try {
            startActivityForResult(i, what);
        } catch (ActivityNotFoundException e) {
            page.say(page.L("Este teléfono no tiene un selector de archivos.", "This phone has no file picker."), true);
        }
    }

    private void setBusy(boolean on) {
        busy = on;
        for (Button b : buttons) b.setEnabled(!on);
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        Uri uri = data != null ? data.getData() : null;
        if (result != RESULT_OK || uri == null) return;
        NfscActivity.jlog("saves: picked (" + request + ") " + uri);
        if (request == PICK_ZIP || request == PICK_TREE) scan(request == PICK_ZIP, uri);
        else exportTo(request == MAKE_ZIP, uri);
    }

    // ---- import
    private void scan(boolean zip, Uri uri) {
        setBusy(true);
        page.say(page.L("Buscando partidas…", "Looking for saves…"), false);
        new Thread(() -> {
            SaveStore.Scan s = null;
            List<SaveStore.Profile> found = new ArrayList<>();
            String error = null;
            String name = displayName(uri, zip);
            try {
                s = zip ? SaveStore.scanZip(getContentResolver(), uri) : SaveStore.scanTree(getContentResolver(), uri, name);
                found = SaveStore.profilesIn(s, getContentResolver());
            } catch (IOException | RuntimeException e) {
                NfscActivity.jlog("saves: scan " + uri + ": " + e);
                error = String.valueOf(e.getMessage());
            }
            final SaveStore.Scan scan = s;
            final List<SaveStore.Profile> list = found;
            final String why = error;
            NfscActivity.jlog("saves: in " + name + ": " + (scan != null ? scan.files.size() + " files (" + scan.skipped + " too big), " : "")
                    + "profiles " + SaveStore.names(list) + (scan != null && scan.otherTitle != null ? ", another game's " + scan.otherTitle : "")
                    + (scan != null && scan.consolePackage ? ", a console package" : ""));
            runOnUiThread(() -> {
                setBusy(false);
                if (why != null) {
                    refuse(zip ? page.L("No se pudo leer ese .zip (" + why + "). ¿Está completo? Probá con otro.",
                            "That .zip couldn't be read (" + why + "). Is it whole? Try another one.")
                               : page.L("No se pudo leer esa carpeta. Probá de nuevo.", "That folder couldn't be read. Try again."));
                    return;
                }
                if (list.isEmpty()) {
                    refuse(nothing(scan, zip));
                    return;
                }
                confirm(list, name);
            });
        }, "nfsc-save-scan").start();
    }

    private String nothing(SaveStore.Scan s, boolean zip) {
        if (s != null && s.otherTitle != null)
            return page.L("Ahí hay partidas de otro juego (el " + s.otherTitle + "), no de NFS Carbon (454107EC). No se cambió nada.",
                    "That holds another game's saves (" + s.otherTitle + "), not NFS Carbon's (454107EC). Nothing was changed.");
        if (s != null && s.consolePackage)
            return page.L("Ahí hay un paquete de la consola (CON): el juego no puede leerlo así. Extraé su contenido con Horizon o "
                    + "Velocity, o instalalo en Xenia, e importá esa carpeta. No se cambió nada.",
                    "That holds a console package (CON): the game can't read it like that. Extract what is in it with Horizon or "
                    + "Velocity, or install it in Xenia, and import that folder. Nothing was changed.");
        return zip ? page.L("En ese .zip no hay partidas de NFS Carbon. Usá uno exportado acá, o uno de la carpeta 454107EC de Xenia. "
                + "No se cambió nada.", "That .zip holds no NFS Carbon save. Use one exported here, or one of Xenia's 454107EC folder. "
                + "Nothing was changed.")
                   : page.L("En esa carpeta no hay partidas de NFS Carbon. Elegí la carpeta content de Xenia (o la 454107EC que está "
                + "en ella), una exportada acá, o la carpeta ALIAS_ de tu perfil. No se cambió nada.",
                "That folder holds no NFS Carbon save. Choose Xenia's content folder (or the 454107EC one in it), one exported here, "
                + "or your profile's ALIAS_ folder. Nothing was changed.");
    }

    private void confirm(List<SaveStore.Profile> list, String from) {
        List<SaveStore.Profile> mine = SaveStore.profiles(SaveStore.active(this));
        StringBuilder replaced = new StringBuilder(), stays = new StringBuilder();
        for (SaveStore.Profile m : mine) {
            boolean same = false;
            for (SaveStore.Profile p : list) same |= p.name.equalsIgnoreCase(m.name);
            StringBuilder b = same ? replaced : stays;
            b.append(b.length() > 0 ? ", " : "").append(m.shown()).append(same ? " (" + SaveStore.when(m.time) + ")" : "");
        }
        String body = page.L("Trae, de " + from + ":", "It brings, from " + from + ":") + "\n" + SaveStore.lines(list) + "\n\n"
                + (replaced.length() > 0 ? page.L("Reemplaza a: ", "It replaces: ") + replaced + ".\n" : "")
                + (stays.length() > 0 ? page.L("Quedan como están: ", "These stay as they are: ") + stays + ".\n" : "")
                + (mine.isEmpty() ? "" : page.L("La partida que tenías queda guardada en una copia (save_backups).\n",
                        "The save you had is kept in a copy (save_backups).\n"))
                + "\n" + page.L("El juego se reinicia para cargarla: guardá antes tu carrera si tenés algo sin guardar.",
                        "The game restarts to load it: save your career first if anything isn't saved.");
        Look.notice(this, page.L("¿Importar esta partida?", "Import this save?"), body, false,
                new Look.Choice(page.L("Importar y reiniciar", "Import and restart"), true, () -> stage(list)),
                new Look.Choice(page.L("Cancelar", "Cancel"), false, null));
    }

    private void stage(List<SaveStore.Profile> list) {
        setBusy(true);
        page.say(page.L("Copiando…", "Copying…"), false);
        new Thread(() -> {
            String error = null;
            try {
                SaveStore.stage(this, list);
            } catch (IOException | RuntimeException e) {
                NfscActivity.jlog("saves: staging: " + e);
                error = String.valueOf(e.getMessage());
            }
            final String why = error;
            runOnUiThread(() -> {
                if (why != null) {
                    setBusy(false);
                    SaveStore.deleteTree(SaveStore.importDir(this));
                    refuse(page.L("No se pudo copiar esa partida (" + why + "). No se cambió nada.",
                            "That save couldn't be copied (" + why + "). Nothing was changed."));
                    return;
                }
                page.say(page.L("Listo. El juego se reinicia y carga la partida.", "Done. The game restarts and loads the save."), false);
                PhoenixActivity.restart(this);
            });
        }, "nfsc-save-stage").start();
    }

    // ---- export
    private void exportTo(boolean zip, Uri uri) {
        List<SaveStore.Profile> mine = SaveStore.profiles(SaveStore.active(this));
        if (mine.isEmpty()) return;
        setBusy(true);
        page.say(page.L("Copiando…", "Copying…"), false);
        new Thread(() -> {
            String done = null, error = null;
            try {
                if (zip) {
                    SaveStore.exportZip(getContentResolver(), uri, mine);
                    done = displayName(uri, true);
                } else {
                    done = SaveStore.exportTree(getContentResolver(), uri, mine);
                }
                NfscActivity.jlog("saves: exported " + SaveStore.names(mine) + " to " + uri + " (" + done + ")");
            } catch (IOException | RuntimeException e) {
                NfscActivity.jlog("saves: export " + uri + ": " + e);
                error = String.valueOf(e.getMessage());
            }
            final String name = done, why = error;
            runOnUiThread(() -> {
                setBusy(false);
                if (why != null)
                    page.say(page.L("No se pudo copiar: " + why + ".", "It couldn't be copied: " + why + "."), true);
                else
                    page.say(page.L("Listo: " + name + " (" + mine.size() + (mine.size() == 1 ? " perfil" : " perfiles") + "). Para "
                            + "Xenia, copiá su carpeta 454107EC dentro de la carpeta content de Xenia.",
                            "Done: " + name + " (" + mine.size() + (mine.size() == 1 ? " profile" : " profiles") + "). For Xenia, "
                            + "copy its 454107EC folder into Xenia's content folder."), false);
            });
        }, "nfsc-save-export").start();
    }

    private String displayName(Uri uri, boolean document) {
        try {
            Uri q = document ? uri : android.provider.DocumentsContract.buildDocumentUriUsingTree(uri,
                    android.provider.DocumentsContract.getTreeDocumentId(uri));
            try (Cursor c = getContentResolver().query(q, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
                if (c != null && c.moveToFirst() && c.getString(0) != null) return c.getString(0);
            }
        } catch (RuntimeException ignored) {
        }
        String last = uri.getLastPathSegment();
        return last != null ? last.substring(last.lastIndexOf(':') + 1).replaceAll(".*/", "") : "?";
    }

    private void refuse(String why) {
        page.say(why, true);
        if (!isFinishing())
            Look.notice(this, page.L("No se puede importar", "It can't be imported"), why, true,
                    new Look.Choice(page.L("Entendido", "OK"), true, null));
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) page.fullscreen();
    }
}
