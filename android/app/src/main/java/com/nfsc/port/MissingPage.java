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
 * The first page a player sees: the APK carries nothing of the game. The player imports their own disc image (the
 * game's files, checked against the Collector's Edition's), and the app builds the game's code (libspeedbreaker.so)
 * from it on this phone (BuilderService). What to do, step by step, what is there already, and how the build goes.
 * Drawn over SDL's surface, in Look's neon; Back or SALIR closes the app (a build goes on in the background).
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

    final TextView title, xex, code, line, stages, eta;
    final Light xexLight, codeLight;
    final Button folder, importIso, play, build, cancel, again;
    final Bar bar;

    MissingPage(Activity a, Runnable play, Runnable quit, Runnable pickFolder, Runnable pickIso, Runnable shareLog,
                Runnable startBuild, Runnable cancelBuild, Runnable startOver) {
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
        title = Look.hud(a, Look.L("Importá tu juego", "Import your game"), 32, Look.TEXT, true);
        titles.addView(title);
        titles.addView(Look.hud(a, Look.L("NFS Carbon para Android · se juega con tu propio disco", "NFS Carbon for Android · played from your own disc"),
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
            {"01", Look.L("Copiá tu juego", "Copy your game"), Look.L("El .iso de tu disco de Need for Speed: Carbon Collector's Edition "
                + "(USA), a la memoria del teléfono. Hacen falta unos 15 GB libres: el .iso pesa 7,8 GB, el juego importado "
                + "5,7 GB y armar el código ~1 GB. Al final podés borrar el .iso.",
                "The .iso of your own Need for Speed: Carbon Collector's Edition (USA) disc, onto the phone's storage. About 15 GB "
                + "of free space is needed: the .iso is 7.8 GB, the imported game 5.7 GB and building the code ~1 GB. In the end "
                + "you can delete the .iso.")},
            {"02", Look.L("Importalo", "Import it"), Look.L("Tocá IMPORTAR JUEGO y elegí el .iso. La app copia y revisa cada archivo: "
                + "tarda unos minutos y sigue aunque apagues la pantalla.",
                "Tap IMPORT GAME and pick the .iso. The app copies and checks every file: it takes a few minutes and goes on "
                + "with the screen off.")},
            {"03", Look.L("Armá el código", "Build the code"), Look.L("La app traduce y compila el código del juego en este teléfono, "
                + "desde tu disco. La primera vez baja el compilador (Zig, 78 MB). Tarda de 20 minutos a un par de horas según el "
                + "teléfono; podés dejarlo en segundo plano.",
                "The app translates and compiles the game's code on this phone, from your disc. The first time it downloads the "
                + "compiler (Zig, 78 MB). It takes from 20 minutes to a couple of hours depending on the phone; it can run in the "
                + "background.")},
            {"04", Look.L("A correr", "Race"), Look.L("Al terminar, tocá JUGAR. Ya podés borrar el .iso (libera 7,8 GB).",
                "When it's done, tap PLAY. Now you can delete the .iso (it frees 7.8 GB).")},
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
        code = Look.text(a, Look.L("Código del juego: falta", "The game's code: missing"), 15, Look.WARM_SOFT);
        l1.addView(code, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        steps.addView(l1);
        LinearLayout l2 = row(a);
        xexLight = new Light(a);
        xexLight.set(Look.AMBER);
        l2.addView(xexLight, light(a));
        xex = Look.text(a, Look.L("Archivos del juego: faltan", "The game's files: missing"), 15, Look.TEXT_DIM);
        l2.addView(xex, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        steps.addView(l2);
        line = Look.text(a, "", 15, Look.NEON);
        line.setPadding(0, Look.pti(a, 10), 0, Look.pti(a, 6));
        steps.addView(line);
        bar = new Bar(a);
        steps.addView(bar, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, Look.pti(a, 16)));
        eta = Look.text(a, "", 13, Look.TEXT_DIM);
        eta.setPadding(0, Look.pti(a, 6), 0, 0);
        steps.addView(eta);
        stages = Look.text(a, "", 14, Look.TEXT_DIM);
        stages.setPadding(0, Look.pti(a, 4), 0, 0);
        stages.setVisibility(View.GONE);
        steps.addView(stages);

        // Right: the buttons.
        LinearLayout side = new LinearLayout(a);
        side.setOrientation(LinearLayout.VERTICAL);
        side.setPadding(Look.pti(a, 18), 0, 0, 0);
        body.addView(side, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f));
        importIso = Look.button(a, Look.L("Importar juego (.iso)", "Import game (.iso)"), true, false);
        importIso.setOnClickListener(v -> pickIso.run());
        side.addView(importIso, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, Look.pti(a, 54)));
        build = Look.button(a, Look.L("Armar el código", "Build the code"), true, false);
        build.setOnClickListener(v -> startBuild.run());
        build.setVisibility(View.GONE);
        side.addView(build, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, Look.pti(a, 54)));
        cancel = Look.button(a, Look.L("Cancelar", "Cancel"), false, false);
        cancel.setOnClickListener(v -> cancelBuild.run());
        cancel.setVisibility(View.GONE);
        side.addView(cancel, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, Look.pti(a, 46)));
        again = Look.button(a, Look.L("Empezar de cero", "Start over"), false, false);
        again.setOnClickListener(v -> startOver.run());
        again.setVisibility(View.GONE);
        side.addView(again, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, Look.pti(a, 46)));
        TextView hint = Look.text(a, Look.L("O la carpeta con el disco ya extraído:", "Or the folder with the disc already extracted:"),
                13, Look.TEXT_DIM);
        hint.setPadding(Look.pti(a, 6), Look.pti(a, 8), 0, Look.pti(a, 8));
        side.addView(hint);
        folder = Look.button(a, Look.L("Importar carpeta", "Import folder"), false, false);
        folder.setOnClickListener(v -> pickFolder.run());
        side.addView(folder, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, Look.pti(a, 44)));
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
        importIso.requestFocus();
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
        importIso.setEnabled(!running);
        build.setEnabled(!running);
        line.setText(text);
        line.setTextColor(error ? Look.WARM_SOFT : Look.NEON);
        bar.set(running ? Math.max(0f, fraction) : -1f);
    }

    /** Both there: PLAY (the game also starts by itself after an import). */
    void ready() {
        secondary(importIso);
        title.setText(Look.L("Todo listo", "All set").toUpperCase(java.util.Locale.ROOT));
        build.setVisibility(View.GONE);
        cancel.setVisibility(View.GONE);
        again.setVisibility(View.GONE);
        play.setVisibility(View.VISIBLE);
        play.requestFocus();
    }

    /** IMPORTAR JUEGO once the game's files are in: an ordinary button (the main one is what comes next). */
    void secondary(Button b) {
        Button look = Look.button(getContext(), "", false, false);
        b.setBackground(look.getBackground());
        b.setTextColor(look.getTextColors());
    }

    /** The game's files are there and the code isn't (or is from another version of the app): ARMAR EL CÓDIGO first. */
    void canBuild(boolean update) {
        secondary(importIso);
        build.setText((update ? Look.L("Actualizar el código", "Update the code") : Look.L("Armar el código", "Build the code"))
                .toUpperCase(java.util.Locale.ROOT));
        build.setVisibility(View.VISIBLE);
        build.requestFocus();
    }

    /** The import (BuilderService.imp) on the page: its bar and line while it runs (with CANCELAR), how it ended, or how
     *  an earlier run of the app left it (`stopped`: import.txt's lines): SEGUIR IMPORTANDO goes on from where it was. */
    void importing(BuilderService.Import im, String[] stopped, boolean filesThere) {
        String status = !im.status.equals("idle") ? im.status
                : stopped == null ? "idle" : stopped[0].equals("running") ? "cut" : stopped[0];
        boolean goOn = status.equals("cut") || status.equals("cancelled");
        importIso.setText((goOn ? Look.L("Seguir importando", "Go on importing") : Look.L("Importar juego (.iso)", "Import game (.iso)"))
                .toUpperCase(java.util.Locale.ROOT));
        if (status.equals("idle"))
            return;
        stages.setVisibility(View.GONE);
        cancel.setVisibility(status.equals("running") ? View.VISIBLE : View.GONE);
        if (status.equals("running")) {
            progress(true, im.fraction, im.line, false);
            filesStatus(0, Look.L("Archivos del juego: importando…", "The game's files: importing…"));
            build.setVisibility(View.GONE);
            again.setVisibility(View.GONE);
            eta.setText(Look.L("Podés apagar la pantalla o usar otra app: sigue en segundo plano (mirá la notificación).",
                    "You can turn the screen off or use another app: it goes on in the background (see the notification)."));
            cancel.requestFocus();
        } else if (status.equals("done")) {
            secondary(importIso);  // (what comes next is the main button: the build's, or PLAY)
            filesStatus(1, Look.L("Archivos del juego: listos", "The game's files: ready"));
            progress(false, -1, Look.L("Juego importado. Ahora se arma el código del juego en este teléfono.",
                    "Game imported. Now the game's code is built on this phone."), false);
            eta.setText("");
        } else if (status.equals("failed")) {
            String why = im.status.equals("failed") ? im.error : stopped.length > 5 ? stopped[5] : "";
            progress(false, -1, why.isEmpty() ? Look.L("No se pudo importar el juego. Probá de nuevo.", "The game couldn't be imported. Try again.")
                    : why, true);
            if (!filesThere)
                filesStatus(-1, Look.L("Archivos del juego: no se pudieron importar", "The game's files: couldn't be imported"));
            eta.setText("");
            importIso.requestFocus();
        } else {
            progress(false, -1, status.equals("cut")
                    ? Look.L("La importación quedó a medias (se cerró la app). Tocá SEGUIR IMPORTANDO: sigue desde donde quedó.",
                             "The import stopped halfway (the app was closed). Tap GO ON IMPORTING: it goes on from where it stopped.")
                    : Look.L("Cancelaste la importación. SEGUIR IMPORTANDO sigue desde donde quedó.",
                             "You cancelled the import. GO ON IMPORTING goes on from where it stopped."), false);
            line.setTextColor(Look.AMBER);
            if (!filesThere)
                filesStatus(0, Look.L("Archivos del juego: a medias", "The game's files: halfway"));
            eta.setText("");
            importIso.requestFocus();
        }
    }

    /** The builder's run (BuilderService.job) on the page: the stages, the bar, the time, and its buttons. */
    void builder(BuilderService.Job j, boolean interrupted) {
        boolean active = j.active(), failed = j.status.equals("failed"), done = j.status.equals("done");
        boolean stopped = interrupted || j.status.equals("cancelled");
        if (!active && !failed && !done && !stopped)
            return;
        title.setText((done ? Look.L("Todo listo", "All set") : Look.L("Armando el código", "Building the code"))
                .toUpperCase(java.util.Locale.ROOT));
        StringBuilder st = new StringBuilder();
        int at = java.util.Arrays.asList(BuilderService.STAGES).indexOf(j.stage);
        for (int i = 0; i < BuilderService.STAGES.length; i++) {
            String mark = done || i < at ? "\u2714  " : i == at && active ? "\u25B6  " : i == at && failed ? "\u2716  " : "\u00B7  ";
            st.append(mark).append(BuilderText.stage(BuilderService.STAGES[i])).append('\n');
        }
        stages.setText(st.toString().trim());
        stages.setVisibility(View.VISIBLE);
        importIso.setEnabled(!active);
        folder.setEnabled(!active);
        build.setEnabled(true);
        build.setVisibility(active || done ? View.GONE : View.VISIBLE);
        if (failed || stopped)
            build.setText(Look.L("Seguir armando", "Go on building").toUpperCase(java.util.Locale.ROOT));
        cancel.setVisibility(active ? View.VISIBLE : View.GONE);
        again.setVisibility(failed || stopped ? View.VISIBLE : View.GONE);
        long now = System.currentTimeMillis();
        if (active) {
            int pc = BuilderText.percent(j);
            line.setText(BuilderText.status(j));
            line.setTextColor(j.status.startsWith("paused") ? Look.AMBER : Look.NEON);
            bar.set(pc < 0 ? 0 : pc / 100f);
            String left = "";
            if (j.stage.equals("compile") && j.bytesDone > j.bytesAtStart && j.bytesTotal > 0 && now - j.stageStarted > 60_000) {
                double rate = (double) (j.bytesDone - j.bytesAtStart) / Math.max(1, now - j.stageStarted);
                long rest = (long) ((j.bytesTotal - j.bytesDone) / Math.max(1e-9, rate));
                left = Look.L(" · faltan unos ", " · about ") + BuilderText.minutes(rest) + Look.L("", " left");
            }
            eta.setText(Look.L("Lleva ", "Running for ") + BuilderText.minutes(now - j.started) + " · " + pc + " %" + left
                    + Look.L(". Podés salir: sigue en segundo plano (mirá la notificación).",
                             ". You can leave: it goes on in the background (see the notification)."));
            cancel.requestFocus();
        } else if (done) {
            line.setText(Look.L("¡El código del juego está listo! Tocá JUGAR.", "The game's code is ready! Tap PLAY."));
            line.setTextColor(Look.NEON);
            bar.set(1f);
            eta.setText(Look.L("Tardó ", "It took ") + BuilderText.minutes(j.ended - j.started) + ".");
            codeStatus(1, Look.L("Código del juego: listo", "The game's code: ready"));
        } else if (failed) {
            line.setText(BuilderText.failure(j.errorStage, j.errorText));
            line.setTextColor(Look.WARM_SOFT);
            bar.set(-1f);
            eta.setText(j.errorText.length() > 160 ? j.errorText.substring(0, 160) + "\u2026" : j.errorText);
            build.requestFocus();
        } else {
            line.setText(Look.L("El armado quedó a medias: tocá SEGUIR ARMANDO, sigue desde donde quedó.",
                    "The build stopped halfway: tap GO ON BUILDING, it goes on from where it stopped."));
            line.setTextColor(Look.AMBER);
            bar.set(-1f);
            eta.setText("");
            build.requestFocus();
        }
    }

    /** The launcher's report (the GPU's line): for the log only. */
    void report(String gpuLine, boolean haveXex) {
        NfscActivity.jlog("launcher: " + gpuLine + ", default.xex " + (haveXex ? "there" : "missing"));
    }
}
