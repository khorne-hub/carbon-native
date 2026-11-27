// nfsc-android: a page of the app's own over the game (the saves, the save folder, the shortcut). GPL-3.0-or-later (see COPYING).
package com.nfsc.port;

import android.app.Activity;
import android.os.Build;
import android.view.Gravity;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/**
 * The look of the import page (MissingPage) for the menu's own screens: the carbon backdrop, >>> TITLE with its
 * subtitle and the HUD rule, the text on a plate at the left (it scrolls), the buttons down the right, a status line
 * under the text. The game pauses under it (its activity goes to the background). The words follow the menu's
 * language (SaveStore.es).
 */
final class Page {
    final Activity a;
    final boolean es;
    final LinearLayout body, side;
    final TextView status;
    final ScrollView scroll;

    Page(Activity a, String title, String subtitle) {
        this.a = a;
        es = SaveStore.es(a);
        // (Android may have closed the game while a picker was in front, on a phone short of memory: this screen comes
        // back in a new process, without the game's activity, so its log is opened here)
        if (NfscActivity.jlogFile == null) {
            java.io.File logs = new java.io.File(SaveStore.data(a), "logs");
            if (logs.isDirectory()) NfscActivity.jlogFile = new java.io.File(logs, "java.txt");
        }
        a.getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        FrameLayout root = new FrameLayout(a);
        root.addView(new MissingPage.Backdrop(a), new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        LinearLayout page = new LinearLayout(a);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setPadding(Look.pti(a, 28), Look.pti(a, 16), Look.pti(a, 28), Look.pti(a, 18));
        root.addView(page, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));

        LinearLayout head = MissingPage.row(a);
        head.addView(new MissingPage.Chevrons(a), new LinearLayout.LayoutParams(Look.pti(a, 46), Look.pti(a, 34)));
        LinearLayout titles = new LinearLayout(a);
        titles.setOrientation(LinearLayout.VERTICAL);
        titles.addView(Look.hud(a, title, 30, Look.TEXT, true));
        if (subtitle != null) titles.addView(Look.hud(a, subtitle, 13, Look.TEXT_DIM, false));
        head.addView(titles, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        page.addView(head);
        page.addView(new Look.RuleView(a, 0.45f), new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, Look.pti(a, 16)));

        LinearLayout row = MissingPage.row(a);
        row.setGravity(Gravity.TOP);
        row.setPadding(0, Look.pti(a, 14), 0, 0);
        page.addView(row, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1));
        scroll = new ScrollView(a);
        scroll.setBackground(new Look.PlateDrawable(a, false));
        scroll.setPadding(Look.pti(a, 22), Look.pti(a, 14), Look.pti(a, 22), Look.pti(a, 14));
        LinearLayout left = new LinearLayout(a);
        left.setOrientation(LinearLayout.VERTICAL);
        body = new LinearLayout(a);
        body.setOrientation(LinearLayout.VERTICAL);
        left.addView(body);
        status = Look.text(a, "", 15, Look.NEON);
        status.setPadding(0, Look.pti(a, 10), 0, 0);
        status.setVisibility(View.GONE);
        left.addView(status);
        scroll.addView(left);
        row.addView(scroll, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.35f));
        side = new LinearLayout(a);
        side.setOrientation(LinearLayout.VERTICAL);
        side.setPadding(Look.pti(a, 18), 0, 0, 0);
        row.addView(side, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f));

        // (the page clear of a camera's cut-out and the system's bars; the backdrop to the screen's edges)
        final int padL = page.getPaddingLeft(), padT = page.getPaddingTop(), padR = page.getPaddingRight(), padB = page.getPaddingBottom();
        root.setOnApplyWindowInsetsListener((v, insets) -> {
            android.graphics.Insets i = Build.VERSION.SDK_INT >= 30
                    ? insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout()) : null;
            if (i != null) page.setPadding(padL + i.left, padT + i.top, padR + i.right, padB + i.bottom);
            return insets;
        });
        a.setContentView(root);
        fullscreen();
    }

    String L(String spanish, String english) { return es ? spanish : english; }

    /** Edge to edge without the bars, as the game's window. */
    void fullscreen() {
        if (Build.VERSION.SDK_INT >= 30) {
            a.getWindow().setDecorFitsSystemWindows(false);
            WindowInsetsController c = a.getWindow().getInsetsController();
            if (c != null) {
                c.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            a.getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
        }
    }

    TextView text(String s) {
        TextView t = Look.text(a, s, 15, Look.TEXT);
        t.setPadding(0, 0, 0, Look.pti(a, 8));
        body.addView(t);
        return t;
    }

    TextView heading(String s) {
        TextView t = Look.hud(a, s, 15, Look.NEON, false);
        t.setPadding(0, Look.pti(a, 4), 0, Look.pti(a, 2));
        body.addView(t);
        return t;
    }

    Button button(String label, boolean main, Runnable action) {
        Button b = Look.button(a, label, main, false);
        b.setOnClickListener(v -> action.run());
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, Look.pti(a, main ? 54 : 48));
        lp.setMargins(0, 0, 0, Look.pti(a, 6));
        side.addView(b, lp);
        return b;
    }

    void say(String s, boolean bad) {
        status.setTextColor(bad ? Look.WARM_SOFT : Look.NEON);
        status.setText(s);
        status.setVisibility(s == null || s.isEmpty() ? View.GONE : View.VISIBLE);
        scroll.post(() -> scroll.fullScroll(View.FOCUS_DOWN));
    }
}
