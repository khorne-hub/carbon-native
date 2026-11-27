// nfsc-android: Settings > System > Home screen shortcut. GPL-3.0-or-later (see COPYING).
package com.nfsc.port;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.ShortcutInfo;
import android.content.pm.ShortcutManager;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.drawable.Icon;
import android.net.Uri;
import android.os.Bundle;
import android.text.InputFilter;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.EditText;
import android.widget.ImageView;
import android.widget.LinearLayout;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.Collections;

/**
 * A shortcut to the game on the home screen, with a picture the player picks and the name they want (the MH ports'
 * screen). Android lets an app change its own icon only to pictures it ships, so a player's own picture goes on a
 * pinned shortcut (ShortcutManager.requestPinShortcut; the home screen app asks where to place it). It opens the app as
 * its icon does (a game already running comes back as it was). The picture is an adaptive icon: a square of 108 dp of
 * which the home screen shows about the middle 72 under its shape, so the picture fills that middle part, its own
 * scaled-up copy behind it to the edges; the preview shows that middle part. The picture stays in the app's private
 * files (shortcut.png) to show it again here. One shortcut of the app's own: doing it again updates the one placed.
 */
public class ShortcutActivity extends Activity {
    private static final String SHORTCUT_ID = "own-image";
    private static final int PICK = 1;
    private static final int ICON = 432, SHOWN = 304;  // (108 dp at 4x; the middle 72 dp and a little more)

    private Page page;
    private ImageView preview;
    private EditText name;
    private Button add;
    private Bitmap icon;  // (null: no picture chosen yet)

    private File kept() { return new File(getFilesDir(), "shortcut.png"); }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        // (the keyboard only when the name is touched: not when the screen comes back from the picker or the home screen)
        getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE | WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_HIDDEN);
        boolean es = SaveStore.es(this);
        page = new Page(this, es ? "Acceso directo" : "Home screen shortcut",
                es ? "NFS Carbon para Android · con tu imagen y tu nombre" : "NFS Carbon for Android · with your picture and your name");
        page.text(page.L("Un acceso directo al juego en tu pantalla de inicio, con la imagen y el nombre que quieras.",
                "A shortcut to the game on your home screen, with the picture and the name you want."));
        LinearLayout middle = MissingPage.row(this);
        middle.setGravity(Gravity.TOP);
        preview = new ImageView(this);
        preview.setBackground(new Look.PlateDrawable(this, true));
        int pad = Look.pti(this, 8);
        preview.setPadding(pad, pad, pad, pad);
        int side = Look.pti(this, 128);
        LinearLayout.LayoutParams pv = new LinearLayout.LayoutParams(side, side);
        pv.setMargins(0, 0, Look.pti(this, 18), 0);
        middle.addView(preview, pv);
        LinearLayout right = new LinearLayout(this);
        right.setOrientation(LinearLayout.VERTICAL);
        right.addView(Look.hud(this, page.L("Nombre", "Name"), 15, Look.NEON, false));
        name = new EditText(this);
        name.setSingleLine(true);
        name.setFilters(new InputFilter[] {new InputFilter.LengthFilter(24)});
        name.setText(getApplicationInfo().loadLabel(getPackageManager()).toString());
        name.setTextColor(Look.TEXT);
        name.setTextSize(TypedValue.COMPLEX_UNIT_PX, Look.pt(this, 17));
        name.setBackground(new Look.PlateDrawable(this, false));
        name.setPadding(Look.pti(this, 14), Look.pti(this, 8), Look.pti(this, 14), Look.pti(this, 8));
        right.addView(name, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        right.addView(Look.text(this, page.L("• Tu pantalla de inicio te pide confirmar dónde ponerlo.\n"
                + "• El ícono propio de la app no cambia. Hacerlo otra vez cambia la imagen del acceso directo.\n"
                + "• La imagen queda en tu teléfono. Usá una que tengas derecho a usar.",
                "• Your home screen asks you to confirm where it goes.\n"
                + "• The app's own icon doesn't change. Doing it again changes the shortcut's picture.\n"
                + "• The picture stays on your phone. Use one you have the right to use."), 14, Look.TEXT_DIM));
        middle.addView(right, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        page.body.addView(middle);

        Button pick = page.button(page.L("Elegir imagen", "Choose a picture"), true, this::openPicker);
        add = page.button(page.L("Poner en el inicio", "Add to home screen"), true, this::place);
        page.button(page.L("Volver", "Back"), false, this::finish);

        Bitmap before = kept().isFile() ? BitmapFactory.decodeFile(kept().getAbsolutePath()) : null;
        if (before != null && before.getWidth() == ICON && before.getHeight() == ICON) {
            icon = before;
            preview.setImageBitmap(shown(icon));
        }
        add.setEnabled(icon != null);
        pick.requestFocus();
        ShortcutManager sm = getSystemService(ShortcutManager.class);
        if (sm == null || !sm.isRequestPinShortcutSupported())
            page.say(page.L("Tu pantalla de inicio no acepta accesos directos de apps.", "Your home screen doesn't accept shortcuts from apps."), true);
    }

    private void openPicker() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("image/*");
        try {
            startActivityForResult(intent, PICK);
        } catch (ActivityNotFoundException e) {
            page.say(page.L("Este teléfono no tiene un selector de archivos.", "This phone has no file picker."), true);
        }
    }

    @Override
    protected void onActivityResult(int code, int result, Intent data) {
        super.onActivityResult(code, result, data);
        if (code != PICK || result != RESULT_OK || data == null || data.getData() == null) return;
        Bitmap b = load(data.getData());
        if (b == null) {
            page.say(page.L("No se pudo abrir esa imagen. Probá con otra (PNG o JPG).", "That picture couldn't be opened. Try another one (PNG or JPG)."), true);
            return;
        }
        icon = b;
        preview.setImageBitmap(shown(icon));
        add.setEnabled(true);
        add.requestFocus();
        page.say(page.L("Así se va a ver. Elegí el nombre y tocá Poner en el inicio.", "This is how it will look. Pick the name and tap Add to home screen."), false);
    }

    /** The picture chosen as the icon's square: read at about the size needed, its middle square, ICON pixels a side. */
    private Bitmap load(Uri uri) {
        try {
            BitmapFactory.Options o = new BitmapFactory.Options();
            o.inJustDecodeBounds = true;
            try (InputStream in = getContentResolver().openInputStream(uri)) { BitmapFactory.decodeStream(in, null, o); }
            if (o.outWidth <= 0 || o.outHeight <= 0) return null;
            int sample = 1;
            while (Math.min(o.outWidth, o.outHeight) / (sample * 2) >= ICON) sample *= 2;
            BitmapFactory.Options read = new BitmapFactory.Options();
            read.inSampleSize = sample;
            Bitmap src;
            try (InputStream in = getContentResolver().openInputStream(uri)) { src = BitmapFactory.decodeStream(in, null, read); }
            if (src == null) return null;
            int s = Math.min(src.getWidth(), src.getHeight());
            Rect square = new Rect((src.getWidth() - s) / 2, (src.getHeight() - s) / 2, (src.getWidth() + s) / 2, (src.getHeight() + s) / 2);
            Bitmap out = Bitmap.createBitmap(ICON, ICON, Bitmap.Config.ARGB_8888);
            Canvas c = new Canvas(out);
            Paint p = new Paint(Paint.FILTER_BITMAP_FLAG | Paint.ANTI_ALIAS_FLAG);
            c.drawBitmap(src, square, new Rect(0, 0, ICON, ICON), p);  // (behind: to the edges, under the home screen's shape)
            int m = (ICON - SHOWN) / 2;
            c.drawBitmap(src, square, new Rect(m, m, ICON - m, ICON - m), p);  // (the part the home screen shows)
            src.recycle();
            return out;
        } catch (IOException | SecurityException | OutOfMemoryError e) {
            NfscActivity.jlog("shortcut: " + e);
            return null;
        }
    }

    /** The preview: the middle of the icon that the home screen shows, in a rounded square. */
    private Bitmap shown(Bitmap full) {
        int m = (ICON - 288) / 2, s = 288;
        Bitmap out = Bitmap.createBitmap(s, s, Bitmap.Config.ARGB_8888);
        Canvas c = new Canvas(out);
        Path round = new Path();
        round.addRoundRect(new RectF(0, 0, s, s), s * .22f, s * .22f, Path.Direction.CW);
        c.clipPath(round);
        c.drawBitmap(full, new Rect(m, m, m + s, m + s), new Rect(0, 0, s, s), new Paint(Paint.FILTER_BITMAP_FLAG));
        return out;
    }

    private void place() {
        if (icon == null) return;
        ShortcutManager sm = getSystemService(ShortcutManager.class);
        if (sm == null || !sm.isRequestPinShortcutSupported()) {
            page.say(page.L("Tu pantalla de inicio no acepta accesos directos de apps.", "Your home screen doesn't accept shortcuts from apps."), true);
            return;
        }
        String label = name.getText().toString().trim();
        if (label.isEmpty()) label = getApplicationInfo().loadLabel(getPackageManager()).toString();
        Intent launch = getPackageManager().getLaunchIntentForPackage(getPackageName());
        ComponentName entry = launch != null ? launch.getComponent() : null;
        if (entry == null) {
            page.say(page.L("No se encontró la pantalla de inicio de la app.", "The app's start screen wasn't found."), true);
            return;
        }
        // (as the app's icon opens it: a game already running comes back as it was)
        Intent open = new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER).setComponent(entry)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_RESET_TASK_IF_NEEDED);
        ShortcutInfo info = new ShortcutInfo.Builder(this, SHORTCUT_ID)
                .setShortLabel(label)
                .setLongLabel(label)
                .setIcon(Icon.createWithAdaptiveBitmap(icon))
                .setIntent(open)
                .build();
        try (FileOutputStream out = new FileOutputStream(kept())) {
            icon.compress(Bitmap.CompressFormat.PNG, 100, out);
        } catch (IOException e) {
            NfscActivity.jlog("shortcut: the picture wasn't kept: " + e);
        }
        try {
            boolean placed = false;
            for (ShortcutInfo s : sm.getPinnedShortcuts()) placed |= SHORTCUT_ID.equals(s.getId());
            if (placed) {
                sm.updateShortcuts(Collections.singletonList(info));
                page.say(page.L("Listo: el acceso directo de tu pantalla de inicio ya tiene esta imagen y este nombre.",
                        "Done: the shortcut on your home screen now has this picture and name."), false);
            } else if (sm.requestPinShortcut(info, null)) {
                page.say(page.L("Tu pantalla de inicio te pide confirmar dónde ponerlo.", "Your home screen asks you to confirm where it goes."), false);
            } else {
                page.say(page.L("Tu pantalla de inicio no lo aceptó.", "Your home screen didn't accept it."), true);
            }
            NfscActivity.jlog("shortcut: " + (placed ? "updated" : "asked to place") + " \"" + label + "\"");
            add.requestFocus();
        } catch (IllegalArgumentException | IllegalStateException e) {  // (the app in the background, a rate limit)
            NfscActivity.jlog("shortcut: " + e);
            page.say(page.L("No se pudo ahora. Volvé a intentarlo en un momento.", "It couldn't be done now. Try again in a moment."), true);
        }
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) page.fullscreen();
    }
}
