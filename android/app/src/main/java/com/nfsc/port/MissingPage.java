// nfsc-android: the page shown while the game's code isn't on the phone. GPL-3.0-or-later (see COPYING).
package com.nfsc.port;

import android.app.Activity;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Shader;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/**
 * The first page a player sees: the APK carries nothing of the game, and its code (libspeedbreaker.so, recompiled on a
 * PC from the player's own default.xex) isn't on the phone yet. What to do, step by step, what is there already, and
 * what this phone's GPU offers (the launcher, libnfsc_launcher.so, reports it). Drawn over SDL's surface, in Look's
 * neon; Back or SALIR closes the app.
 */
final class MissingPage extends FrameLayout {

    /** The carbon backdrop: a horizon of turquoise haze, a track's grid, streaks. */
    static final class Backdrop extends View {
        final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        Backdrop(Context c) { super(c); }
        @Override protected void onDraw(Canvas k) {
            float w = getWidth(), h = getHeight();
            p.setShader(new LinearGradient(0, 0, 0, h, Look.CARBON, Look.VOID, Shader.TileMode.CLAMP));
            k.drawRect(0, 0, w, h, p);
            p.setShader(null);
            p.setStrokeWidth(1);
            p.setColor(Look.alpha(0xFFFFFFFF, 0.02f));
            for (float x = -h; x < w; x += Look.pt(getContext(), 7)) k.drawLine(x, h, x + h, 0, p);
            float hy = h * 0.66f, vx = w * 0.5f;
            p.setShader(new LinearGradient(0, hy - h * 0.16f, 0, hy, 0x0024F2DE, Look.alpha(Look.NEON, 0.08f), Shader.TileMode.CLAMP));
            k.drawRect(0, hy - h * 0.16f, w, hy, p);
            p.setShader(null);
            p.setColor(Look.alpha(Look.NEON, 0.05f));
            for (int i = -14; i <= 14; i++) k.drawLine(vx, hy, vx + i * w * 0.14f, h, p);
            for (int i = 0; i < 11; i++) {
                float z = i / 11f, y = hy + (h - hy) * z * z;
                p.setColor(Look.alpha(Look.NEON, 0.015f + 0.075f * z));
                k.drawLine(0, y, w, y, p);
            }
            p.setColor(Look.alpha(Look.NEON, 0.3f));
            k.drawLine(0, hy, w, hy, p);
            for (int i = 0; i < 8; i++) {
                float y = h * (0.09f + 0.065f * i), len = w * (0.10f + 0.045f * ((i * 7) % 5));
                p.setShader(new LinearGradient(w - len, 0, w, 0, 0x0024F2DE, Look.alpha(Look.NEON, 0.07f), Shader.TileMode.CLAMP));
                k.drawRect(w - len, y, w, y + Look.pt(getContext(), 1.5f), p);
            }
            p.setShader(null);
        }
    }

    /** >>> marks before the title. */
    static final class Chevrons extends View {
        final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        Chevrons(Context c) {
            super(c);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(Look.pt(c, 2.6f));
            p.setStrokeJoin(Paint.Join.MITER);
            p.setShadowLayer(Look.pt(c, 6), 0, 0, Look.NEON);
        }
        @Override protected void onDraw(Canvas k) {
            float h = getHeight() * 0.8f, y = getHeight() * 0.1f, step = Look.pt(getContext(), 12);
            for (int i = 0; i < 3; i++) {
                p.setColor(Look.alpha(Look.NEON, 0.35f + 0.65f * (i + 1) / 3f));
                Path q = new Path();
                float x = Look.pt(getContext(), 4) + i * step;
                q.moveTo(x, y); q.lineTo(x + h * 0.32f, y + h * 0.5f); q.lineTo(x, y + h);
                k.drawPath(q, p);
            }
        }
    }

    /** A status light: lit turquoise (fine), warm (missing), dim (unknown). */
    static final class Light extends View {
        final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        int color = Look.TEXT_OFF;
        Light(Context c) { super(c); }
        void set(int c) { color = c; invalidate(); }
        @Override protected void onDraw(Canvas k) {
            float r = Math.min(getWidth(), getHeight()) * 0.28f;
            p.setColor(color);
            p.setShadowLayer(r * 1.6f, 0, 0, color);
            k.drawCircle(getWidth() / 2f, getHeight() / 2f, r, p);
        }
    }

    static LinearLayout.LayoutParams light(Context c) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(Look.pti(c, 22), Look.pti(c, 22));
        lp.setMargins(0, 0, Look.pti(c, 6), 0);
        return lp;
    }

    static LinearLayout row(Context c) {
        LinearLayout l = new LinearLayout(c);
        l.setOrientation(LinearLayout.HORIZONTAL);
        l.setGravity(Gravity.CENTER_VERTICAL);
        return l;
    }

    /** The import's bar: segments lit from the left, the tip glowing (Look's neon). */
    static final class Bar extends View {
        final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        float fraction = -1f;
        Bar(Context c) { super(c); }
        void set(float f) { fraction = f; invalidate(); }
        @Override protected void onDraw(Canvas k) {
            if (fraction < 0)
                return;
            int seg = 30;
            float w = getWidth(), h = getHeight(), gap = Look.pt(getContext(), 3), sw = w / seg;
            for (int i = 0; i < seg; i++) {
                boolean lit = (i + 0.5f) / seg <= fraction;
                p.setColor(lit ? Look.NEON : Look.alpha(Look.NEON, 0.14f));
                p.setShadowLayer(lit ? h * 0.6f : 0, 0, 0, Look.NEON);
                Path q = new Path();
                float x0 = i * sw, x1 = x0 + sw - gap, sl = h * 0.35f;
                q.moveTo(x0 + sl, 0); q.lineTo(x1 + sl, 0); q.lineTo(x1, h); q.lineTo(x0, h); q.close();
                k.drawPath(q, p);
            }
        }
    }

    final TextView gpu, xex, code, line;
    final Light xexLight, codeLight;
    final Button folder, importLib, importIso, play;
    final Bar bar;

    MissingPage(Activity a, Runnable play, Runnable quit, Runnable pickFolder, Runnable pickLib, Runnable pickIso, Runnable shareLog) {
        super(a);
        setClickable(true);  // the surface under it gets no touches
        addView(new Backdrop(a), new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));
        LinearLayout page = new LinearLayout(a);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setPadding(Look.pti(a, 28), Look.pti(a, 16), Look.pti(a, 28), Look.pti(a, 18));
        addView(page, new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));

        // The header: >>> TITLE, the subtitle, the rule.
        LinearLayout head = row(a);
        head.addView(new Chevrons(a), new LinearLayout.LayoutParams(Look.pti(a, 46), Look.pti(a, 34)));
        LinearLayout titles = new LinearLayout(a);
        titles.setOrientation(LinearLayout.VERTICAL);
        titles.addView(Look.hud(a, Look.L("Importá tu juego", "Import your game"), 32, Look.TEXT, true));
        titles.addView(Look.hud(a, Look.L("NFS Carbon · port Android · la app no trae nada del juego", "NFS Carbon · Android port · the app carries nothing of the game"),
                13, Look.TEXT_DIM, false));
        head.addView(titles, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        page.addView(head);
        page.addView(new Look.RuleView(a, 0.45f), new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, Look.pti(a, 16)));

        LinearLayout body = row(a);
        body.setGravity(Gravity.TOP);
        body.setPadding(0, Look.pti(a, 14), 0, 0);
        page.addView(body, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1));

        // Left: the steps, what is there, the import's progress.
        ScrollView scroll = new ScrollView(a);
        scroll.setBackground(new Look.PlateDrawable(a, false));
        scroll.setPadding(Look.pti(a, 22), Look.pti(a, 14), Look.pti(a, 22), Look.pti(a, 14));
        LinearLayout steps = new LinearLayout(a);
        steps.setOrientation(LinearLayout.VERTICAL);
        scroll.addView(steps);
        body.addView(scroll, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.35f));
        String[][] s = {
            {"01", Look.L("Una carpeta", "One folder"), Look.L("Poné en una carpeta del teléfono tu imagen del juego (.iso / .xiso, o el disco extraído) y el "
                + "código del juego (libspeedbreaker.so, armado en la PC desde TU disco: Need for Speed: Carbon Collector's Edition, USA).",
                "Put in a folder on the phone your game image (.iso / .xiso, or the extracted disc) and the game's code "
                + "(libspeedbreaker.so, built on a PC from YOUR disc: Need for Speed: Carbon Collector's Edition, USA).")},
            {"02", Look.L("Importar carpeta", "Import folder"), Look.L("Elegí esa carpeta: la app encuentra lo que hay, copia el código, copia y verifica los "
                + "78 archivos del juego (unos 6 GB, varios minutos: mirá la barra).",
                "Pick that folder: the app finds what is there, copies the code, copies and verifies the game's 78 files "
                + "(about 6 GB, several minutes: watch the bar).")},
            {"03", Look.L("A jugar", "Play"), Look.L("Al terminar, el juego arranca solo. Después podés borrar la carpeta: el juego ya no la usa.",
                "When it's done, the game starts by itself. Then you can delete the folder: the game no longer uses it.")},
        };
        for (String[] st : s) {
            LinearLayout r = row(a);
            r.setGravity(Gravity.TOP);
            r.setPadding(0, 0, 0, Look.pti(a, 10));
            TextView n = Look.hud(a, st[0], 26, Look.NEON, true);
            r.addView(n, new LinearLayout.LayoutParams(Look.pti(a, 44), LinearLayout.LayoutParams.WRAP_CONTENT));
            LinearLayout t = new LinearLayout(a);
            t.setOrientation(LinearLayout.VERTICAL);
            t.addView(Look.hud(a, st[1], 15, Look.NEON, false));
            t.addView(Look.text(a, st[2], 15, Look.TEXT));
            r.addView(t, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
            steps.addView(r);
        }
        steps.addView(Look.hud(a, Look.L("Estado", "Status"), 15, Look.NEON, false));
        LinearLayout l1 = row(a);
        codeLight = new Light(a);
        codeLight.set(Look.WARM);
        l1.addView(codeLight, light(a));
        code = Look.text(a, Look.L("Código del juego (libspeedbreaker.so): no está", "The game's code (libspeedbreaker.so): missing"), 15, Look.WARM_SOFT);
        l1.addView(code, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        steps.addView(l1);
        LinearLayout l2 = row(a);
        xexLight = new Light(a);
        xexLight.set(Look.AMBER);
        l2.addView(xexLight, light(a));
        xex = Look.text(a, Look.L("Archivos del juego: todavía no están", "The game's files: not there yet"), 15, Look.TEXT_DIM);
        l2.addView(xex, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        steps.addView(l2);
        LinearLayout l3 = row(a);
        Light gpuLight = new Light(a);
        gpuLight.set(Look.NEON);
        l3.addView(gpuLight, light(a));
        gpu = Look.text(a, "GPU: …", 15, Look.TEXT_DIM);
        l3.addView(gpu);
        steps.addView(l3);
        line = Look.text(a, "", 15, Look.NEON);
        line.setPadding(0, Look.pti(a, 10), 0, Look.pti(a, 6));
        steps.addView(line);
        bar = new Bar(a);
        steps.addView(bar, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, Look.pti(a, 16)));

        // Right: the buttons.
        LinearLayout side = new LinearLayout(a);
        side.setOrientation(LinearLayout.VERTICAL);
        side.setPadding(Look.pti(a, 18), 0, 0, 0);
        body.addView(side, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f));
        folder = Look.button(a, Look.L("Importar carpeta", "Import folder"), true, false);
        folder.setOnClickListener(v -> pickFolder.run());
        side.addView(folder, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, Look.pti(a, 58)));
        TextView hint = Look.text(a, Look.L("La carpeta con la imagen (.iso) y libspeedbreaker.so. O por separado:",
                "The folder with the image (.iso) and libspeedbreaker.so. Or one at a time:"), 13, Look.TEXT_DIM);
        hint.setPadding(Look.pti(a, 6), Look.pti(a, 8), 0, Look.pti(a, 8));
        side.addView(hint);
        importLib = Look.button(a, Look.L("Solo el código (.so)", "Just the code (.so)"), false, false);
        importLib.setOnClickListener(v -> pickLib.run());
        side.addView(importLib, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, Look.pti(a, 44)));
        View gap = new View(a);
        side.addView(gap, new LinearLayout.LayoutParams(1, Look.pti(a, 8)));
        importIso = Look.button(a, Look.L("Solo la imagen (.iso)", "Just the image (.iso)"), false, false);
        importIso.setOnClickListener(v -> pickIso.run());
        side.addView(importIso, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, Look.pti(a, 44)));
        View fill = new View(a);
        side.addView(fill, new LinearLayout.LayoutParams(1, 0, 1));
        this.play = Look.button(a, Look.L("Jugar", "Play"), true, false);
        this.play.setOnClickListener(v -> play.run());
        this.play.setVisibility(View.GONE);
        side.addView(this.play, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, Look.pti(a, 54)));
        View gap3 = new View(a);
        side.addView(gap3, new LinearLayout.LayoutParams(1, Look.pti(a, 8)));
        Button share = Look.button(a, Look.L("Compartir registro", "Share the log"), false, false);
        share.setOnClickListener(v -> shareLog.run());
        side.addView(share, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, Look.pti(a, 46)));
        View gap2 = new View(a);
        side.addView(gap2, new LinearLayout.LayoutParams(1, Look.pti(a, 8)));
        Button exit = Look.button(a, Look.L("Salir", "Quit"), false, false);
        exit.setOnClickListener(v -> quit.run());
        side.addView(exit, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, Look.pti(a, 46)));
        folder.requestFocus();
    }

    /** The code's light: copying (amber), ready (lit), or an error (warm). */
    void codeStatus(int state, String text) {
        code.setText(text);
        code.setTextColor(state == 1 ? Look.TEXT : state < 0 ? Look.WARM_SOFT : Look.TEXT_DIM);
        codeLight.set(state == 1 ? Look.NEON : state < 0 ? Look.WARM : Look.AMBER);
    }

    /** The game files' light. */
    void filesStatus(int state, String text) {
        xex.setText(text);
        xex.setTextColor(state == 1 ? Look.TEXT : state < 0 ? Look.WARM_SOFT : Look.TEXT_DIM);
        xexLight.set(state == 1 ? Look.NEON : state < 0 ? Look.WARM : Look.AMBER);
    }

    /** The import running (buttons off, the bar shown) or not; `text` the step (warm when `error`). */
    void progress(boolean running, float fraction, String text, boolean error) {
        folder.setEnabled(!running);
        importLib.setEnabled(!running);
        importIso.setEnabled(!running);
        line.setText(text);
        line.setTextColor(error ? Look.WARM_SOFT : Look.NEON);
        bar.set(running ? Math.max(0f, fraction) : -1f);
    }

    /** Both there: PLAY (the game also starts by itself after an import). */
    void ready() {
        play.setVisibility(View.VISIBLE);
        play.requestFocus();
    }

    /** The launcher's report: the GPU line. */
    void report(String gpuLine, boolean haveXex) {
        gpu.setText(gpuLine.replace("BC textures: NO", Look.L("texturas BC: no (se decodifican en la GPU)", "BC textures: no (decoded on the GPU)"))
                .replace("BC textures: yes", Look.L("texturas BC: sí", "BC textures: yes")));
    }
}
