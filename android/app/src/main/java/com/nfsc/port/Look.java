// nfsc-android: the app's screens in our neon look. GPL-3.0-or-later (see COPYING).
package com.nfsc.port;

import android.app.Activity;
import android.app.Dialog;
import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.ColorFilter;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.StateListDrawable;
import android.util.DisplayMetrics;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.Window;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.util.Locale;

/**
 * Every colour of the app's Java screens, and the pieces they are made of, in the native side's neon look
 * (runtime/port/port_palette.h has the same values): carbon black, neon-turquoise lines with a glow and a hot core,
 * dim teal for what is idle, one warm accent for danger. Titles and buttons in the system's condensed sans
 * (Roboto Condensed), tracked; nothing of the game's.
 */
final class Look {
    // ---- carbon
    static final int VOID = Color.rgb(4, 8, 10);
    static final int CARBON = Color.rgb(9, 15, 18);
    static final int PANEL = Color.argb(236, 10, 18, 22);
    static final int PANEL_HI = Color.rgb(16, 36, 42);
    static final int WELL = Color.argb(200, 3, 7, 9);
    static final int LINE = Color.rgb(40, 78, 80);
    static final int LINE_HI = Color.rgb(70, 132, 132);
    // ---- the neon
    static final int NEON = Color.rgb(36, 242, 222);
    static final int NEON_CORE = Color.rgb(214, 255, 251);
    static final int NEON_DEEP = Color.rgb(0, 150, 140);
    static final int NEON_DARK = Color.rgb(0, 64, 62);
    // ---- letters
    static final int TEXT = Color.rgb(226, 248, 245);
    static final int TEXT_DIM = Color.rgb(140, 178, 174);
    static final int TEXT_OFF = Color.rgb(92, 118, 116);
    static final int INK = Color.rgb(3, 22, 22);
    // ---- what says something
    static final int WARM = Color.rgb(255, 112, 64);
    static final int WARM_SOFT = Color.rgb(255, 150, 112);
    static final int AMBER = Color.rgb(255, 196, 72);

    private Look() {}

    static boolean es() { return "es".equals(Locale.getDefault().getLanguage()); }
    static String L(String es, String en) { return es() ? es : en; }

    /**
     * Points of a 720-high screen in this one's pixels, as the native screens' S() (port_theme.cpp): the Java pages and
     * the ImGui ones keep the same proportions on every phone, whatever its density or font scale.
     */
    static float pt(Context c, float v) {
        DisplayMetrics m = c.getResources().getDisplayMetrics();
        float h = Math.min(m.heightPixels, m.widthPixels), w = Math.max(m.heightPixels, m.widthPixels);
        return v * Math.max(Math.min(h, w * 0.75f) / 720f, 0.5f);
    }
    static int pti(Context c, float v) { return Math.round(pt(c, v)); }

    static int alpha(int color, float a) {
        return Color.argb(Math.round(Color.alpha(color) * Math.max(0f, Math.min(1f, a))), Color.red(color), Color.green(color), Color.blue(color));
    }

    static Typeface condensed(boolean bold) { return Typeface.create("sans-serif-condensed", bold ? Typeface.BOLD : Typeface.NORMAL); }

    /** Body text. */
    static TextView text(Context c, CharSequence s, float sp, int color) {
        TextView t = new TextView(c);
        t.setText(s);
        t.setTextSize(TypedValue.COMPLEX_UNIT_PX, pt(c, sp));
        t.setTextColor(color);
        t.setLineSpacing(pt(c, 2), 1f);
        return t;
    }

    /** HUD lettering: condensed, tracked, upper case; `glow` lights it. */
    static TextView hud(Context c, CharSequence s, float sp, int color, boolean glow) {
        TextView t = text(c, s.toString().toUpperCase(Locale.ROOT), sp, color);
        t.setTypeface(condensed(true));
        t.setLetterSpacing(0.09f);
        if (glow) t.setShadowLayer(pt(c, 6), 0, 0, alpha(NEON, 0.85f));
        return t;
    }

    /** A chamfered plate (top-left and bottom-right corners cut), lit chamfers, brackets on the square corners. */
    static final class PlateDrawable extends Drawable {
        final float cut, line;
        final boolean lit;
        final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), edge = new Paint(Paint.ANTI_ALIAS_FLAG), neon = new Paint(Paint.ANTI_ALIAS_FLAG);
        PlateDrawable(Context c, boolean lit) {
            this.cut = pt(c, 14);
            this.line = pt(c, 1);
            this.lit = lit;
            fill.setColor(PANEL);
            edge.setStyle(Paint.Style.STROKE);
            edge.setStrokeWidth(line * (lit ? 1.4f : 1f));
            edge.setColor(lit ? alpha(NEON, 0.75f) : LINE);
            neon.setStyle(Paint.Style.STROKE);
            neon.setStrokeWidth(pt(c, 2));
            neon.setStrokeCap(Paint.Cap.SQUARE);
            neon.setColor(NEON);
            neon.setShadowLayer(pt(c, 5), 0, 0, alpha(NEON, 0.8f));
        }
        @Override public void draw(Canvas k) {
            Rect b = getBounds();
            float l = b.left + line, t = b.top + line, r = b.right - line, bo = b.bottom - line;
            Path p = new Path();
            p.moveTo(l + cut, t); p.lineTo(r, t); p.lineTo(r, bo - cut); p.lineTo(r - cut, bo); p.lineTo(l, bo); p.lineTo(l, t + cut); p.close();
            k.drawPath(p, fill);
            Paint sheen = new Paint();
            sheen.setShader(new LinearGradient(0, t, 0, t + Math.min(dp70(), (bo - t) * 0.35f), alpha(NEON, 0.06f), Color.TRANSPARENT, Shader.TileMode.CLAMP));
            k.save();
            k.clipPath(p);
            k.drawRect(l, t, r, t + (bo - t) * 0.35f, sheen);
            k.restore();
            k.drawPath(p, edge);
            k.drawLine(l, t + cut, l + cut, t, neon);
            k.drawLine(r, bo - cut, r - cut, bo, neon);
            float len = Math.min(cut * 1.6f, (r - l) * 0.2f);
            Path br = new Path();
            br.moveTo(r - len, t); br.lineTo(r, t); br.lineTo(r, t + len);
            br.moveTo(l, bo - len); br.lineTo(l, bo); br.lineTo(l + len, bo);
            k.drawPath(br, neon);
        }
        float dp70() { return cut * 5f; }
        @Override public void setAlpha(int a) {}
        @Override public void setColorFilter(ColorFilter f) {}
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }

    /** A slanted button's face in one state. */
    static final class ButtonDrawable extends Drawable {
        static final int IDLE = 0, FOCUSED = 1, PRESSED = 2, OFF = 3;
        final int state;
        final boolean main, danger;
        final float slant, w1, w2;
        final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), edge = new Paint(Paint.ANTI_ALIAS_FLAG), accent = new Paint(Paint.ANTI_ALIAS_FLAG);
        ButtonDrawable(Context c, int state, boolean main, boolean danger) {
            this.state = state;
            this.main = main;
            this.danger = danger;
            slant = pt(c, 12);
            w1 = pt(c, 1.2f);
            w2 = pt(c, 2f);
            int lit = danger ? WARM : NEON;
            edge.setStyle(Paint.Style.STROKE);
            accent.setStyle(Paint.Style.STROKE);
            accent.setStrokeWidth(w2);
            accent.setColor(lit);
            if (state == OFF) {
                fill.setColor(alpha(PANEL, 0.5f));
                edge.setColor(LINE);
                edge.setStrokeWidth(w1);
                edge.setPathEffect(new android.graphics.DashPathEffect(new float[] {pt(c, 5), pt(c, 4)}, 0));
            } else if (main) {
                fill.setColor(state == PRESSED ? NEON_CORE : state == FOCUSED ? NEON : Color.rgb(18, 200, 184));
                edge.setColor(state == IDLE ? alpha(NEON, 0.6f) : NEON_CORE);
                edge.setStrokeWidth(state == IDLE ? w1 : w2);
                if (state != IDLE) edge.setShadowLayer(pt(c, 8), 0, 0, NEON);
            } else {
                fill.setColor(state == PRESSED ? alpha(lit, 0.32f) : state == FOCUSED ? Color.rgb(14, 44, 46) : alpha(PANEL, 0.9f));
                edge.setColor(state == IDLE ? (danger ? alpha(WARM, 0.7f) : LINE_HI) : lit);
                edge.setStrokeWidth(state == IDLE ? w1 : w2);
                if (state != IDLE) edge.setShadowLayer(pt(c, 8), 0, 0, lit);
            }
        }
        @Override public void draw(Canvas k) {
            Rect b = getBounds();
            float in = state == PRESSED ? w2 * 1.5f : w2 * 2.5f;
            float l = b.left + in, t = b.top + in, r = b.right - in, bo = b.bottom - in;
            float s = Math.min(slant, (bo - t) * 0.3f);
            Path p = new Path();
            p.moveTo(l + s, t); p.lineTo(r, t); p.lineTo(r - s, bo); p.lineTo(l, bo); p.close();
            k.drawPath(p, fill);
            k.drawPath(p, edge);
            if (!main && state == IDLE) k.drawLine(l + s, t, l + s + (r - l) * 0.28f, t, accent);
        }
        @Override public void setAlpha(int a) {}
        @Override public void setColorFilter(ColorFilter f) {}
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }

    /** A button in every state: idle, focused by a pad or the keys (lit edge, glow), pressed (lit through), off (dashed). */
    static Button button(Context c, String label, boolean main, boolean danger) {
        Button b = new Button(c);
        b.setText(label.toUpperCase(Locale.ROOT));
        b.setAllCaps(false);
        b.setTypeface(condensed(true));
        b.setLetterSpacing(0.1f);
        b.setTextSize(TypedValue.COMPLEX_UNIT_PX, pt(c, 17));
        StateListDrawable s = new StateListDrawable();
        s.addState(new int[] {-android.R.attr.state_enabled}, new ButtonDrawable(c, ButtonDrawable.OFF, main, danger));
        s.addState(new int[] {android.R.attr.state_pressed}, new ButtonDrawable(c, ButtonDrawable.PRESSED, main, danger));
        s.addState(new int[] {android.R.attr.state_focused}, new ButtonDrawable(c, ButtonDrawable.FOCUSED, main, danger));
        s.addState(new int[] {}, new ButtonDrawable(c, ButtonDrawable.IDLE, main, danger));
        b.setBackground(s);
        b.setStateListAnimator(null);
        b.setDefaultFocusHighlightEnabled(false);
        int idle = main ? INK : danger ? WARM_SOFT : TEXT;
        b.setTextColor(new ColorStateList(new int[][] {{-android.R.attr.state_enabled}, {android.R.attr.state_pressed},
                {android.R.attr.state_focused}, {}}, new int[] {TEXT_OFF, main ? INK : NEON_CORE, main ? INK : TEXT, idle}));
        b.setPadding(pti(c, 22), 0, pti(c, 22), 0);
        b.setMinHeight(pti(c, 46));
        return b;
    }

    /** A HUD rule: dim across, lit at the start, a diamond, ticks. */
    static final class RuleView extends View {
        final Paint dim = new Paint(Paint.ANTI_ALIAS_FLAG), lit = new Paint(Paint.ANTI_ALIAS_FLAG), tick = new Paint(Paint.ANTI_ALIAS_FLAG);
        final float litPart;
        RuleView(Context c, float litPart) { this(c, litPart, NEON); }
        RuleView(Context c, float litPart, int color) {
            super(c);
            this.litPart = litPart;
            dim.setColor(LINE);
            dim.setStrokeWidth(pt(c, 1));
            lit.setColor(color);
            lit.setStrokeWidth(pt(c, 2));
            lit.setShadowLayer(pt(c, 5), 0, 0, color);
            tick.setColor(alpha(NEON, 0.4f));
            tick.setStrokeWidth(pt(c, 1));
        }
        @Override protected void onDraw(Canvas k) {
            float w = getWidth(), y = getHeight() - pt(getContext(), 4), e = w * litPart;
            k.drawLine(0, y, w, y, dim);
            k.drawLine(0, y, e, y, lit);
            float d = pt(getContext(), 5);
            Path p = new Path();
            p.moveTo(e + 2 * d - d, y); p.lineTo(e + 2 * d, y - d); p.lineTo(e + 3 * d, y); p.lineTo(e + 2 * d, y + d); p.close();
            Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
            f.setColor(lit.getColor());
            k.drawPath(p, f);
            int i = 0;
            for (float x = e + 6 * d; x < w; x += pt(getContext(), 9), i++)
                k.drawLine(x, y - (i % 5 == 0 ? 7 : 4) * d / 5, x, y, tick);
        }
    }

    /** One button of a notice: its label, whether it is the main one, and what it does (the notice closes first). */
    static final class Choice {
        final String label;
        final boolean main;
        final Runnable action;
        Choice(String label, boolean main, Runnable action) { this.label = label; this.main = main; this.action = action; }
    }

    /**
     * A notice over `a`: a lit title, a HUD rule, the text (it scrolls on a short screen), then the choices (stacked
     * when more than two). Back (or a pad's B) presses the last one; a touch outside does nothing.
     */
    static Dialog notice(Activity a, String title, CharSequence body, boolean warning, Choice... choices) {
        Dialog d = new Dialog(a);
        d.requestWindowFeature(Window.FEATURE_NO_TITLE);
        d.setCancelable(false);
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setBackground(new PlateDrawable(a, true));
        box.setPadding(pti(a, 24), pti(a, 16), pti(a, 24), pti(a, 18));
        TextView head = hud(a, title, 19, warning ? WARM_SOFT : TEXT, !warning);
        box.addView(head);
        box.addView(new RuleView(a, 0.35f, warning ? WARM : NEON), new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, pti(a, 14)));
        TextView t = text(a, body, 15, TEXT);
        t.setPadding(0, pti(a, 10), 0, 0);
        ScrollView scroll = new ScrollView(a);
        scroll.addView(t);
        box.addView(scroll, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1));
        LinearLayout row = new LinearLayout(a);
        boolean stacked = choices.length > 2;
        row.setOrientation(stacked ? LinearLayout.VERTICAL : LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.END);
        row.setPadding(0, pti(a, 14), 0, 0);
        Button first = null;
        for (Choice ch : choices) {
            Button b = button(a, "OK".equals(ch.label) ? L("Aceptar", "OK") : ch.label, ch.main, false);
            b.setOnClickListener(v -> {
                d.dismiss();
                if (ch.action != null) ch.action.run();
            });
            LinearLayout.LayoutParams lp = stacked
                    ? new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, pti(a, 48))
                    : new LinearLayout.LayoutParams(0, pti(a, 50), 1);
            lp.setMargins(stacked ? 0 : pti(a, 5), pti(a, stacked ? 3 : 0), stacked ? 0 : pti(a, 5), pti(a, stacked ? 3 : 0));
            row.addView(b, lp);
            if (first == null || ch.main) first = b;
        }
        box.addView(row);
        final Choice last = choices.length > 0 ? choices[choices.length - 1] : null;
        d.setOnKeyListener((dlg, key, event) -> {
            if (key != KeyEvent.KEYCODE_BACK && key != KeyEvent.KEYCODE_BUTTON_B && key != KeyEvent.KEYCODE_ESCAPE) return false;
            if (event.getAction() == KeyEvent.ACTION_UP && last != null) {
                d.dismiss();
                if (last.action != null) last.action.run();
            }
            return true;
        });
        d.setContentView(box);
        Window w = d.getWindow();
        if (w != null) {
            w.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
            w.setDimAmount(0.7f);
            DisplayMetrics m = a.getResources().getDisplayMetrics();
            w.setLayout(Math.min(pti(a, 620), (int) (m.widthPixels * .92f)), android.view.WindowManager.LayoutParams.WRAP_CONTENT);
        }
        d.show();
        if (first != null) first.requestFocus();
        return d;
    }
}
