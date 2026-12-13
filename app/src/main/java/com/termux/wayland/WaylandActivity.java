package com.termux.wayland;

import android.app.Activity;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ActivityInfo;
import android.preference.PreferenceManager;
import android.os.Build;
import android.os.Bundle;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

import androidx.core.app.NotificationCompat;

import com.termux.app.TermuxActivity;
import com.termux.shared.termux.TermuxConstants;
import com.termux.x11.LorieApp;
import com.termux.x11.LoriePreferences;

/**
 * Tela do modo Wayland: uma SurfaceView em tela cheia onde o Presenter (nativo) mostra os
 * quadros do compositor. Escolhida pela HomeActivity quando ~/.tx-home/session contem "wayland".
 * O modo X11 (com.termux.x11.MainActivity) continua intacto como alternativa.
 */
public class WaylandActivity extends Activity implements SurfaceHolder.Callback {

    static final String SOCKET_NAME = "txwl.sock";

    private static final String CHANNEL = "txwl";

    private SurfaceView view;
    private int bufW, bufH;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        view = new SurfaceView(this);
        view.getHolder().addCallback(this);
        view.setOnTouchListener((v, e) -> {
            sendTouch(e);
            return true;
        });
        view.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> v.post(this::applyResolution));
        setContentView(view);
    }

    /** As preferencias sao as mesmas da tela de configuracoes do X11 (LoriePreferences). */
    private SharedPreferences prefs() {
        return PreferenceManager.getDefaultSharedPreferences(this);
    }

    @Override
    protected void onResume() {
        super.onResume();
        applyWindowSettings();
        view.post(this::applyResolution);
        showNotification();
    }

    @Override
    protected void onPause() {
        getSystemService(NotificationManager.class).cancel(LorieApp.NOTIFICATION_ID);
        super.onPause();
    }

    private void applyWindowSettings() {
        SharedPreferences p = prefs();
        Window w = getWindow();
        boolean fullscreen = p.getBoolean("fullscreen", false);
        if (Build.VERSION.SDK_INT >= 28) {
            WindowManager.LayoutParams a = w.getAttributes();
            a.layoutInDisplayCutoutMode = p.getBoolean("hideCutout", false)
                    ? WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
                    : WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_DEFAULT;
            w.setAttributes(a);
        }
        if (Build.VERSION.SDK_INT >= 30) w.setDecorFitsSystemWindows(!fullscreen);
        if (fullscreen) hideBars();
        else showBars();

        int o;
        switch (p.getString("forceOrientation", "auto")) {
            case "portrait": o = ActivityInfo.SCREEN_ORIENTATION_PORTRAIT; break;
            case "landscape": o = ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE; break;
            case "reverse portrait": o = ActivityInfo.SCREEN_ORIENTATION_REVERSE_PORTRAIT; break;
            case "reverse landscape": o = ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE; break;
            default: o = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED;
        }
        setRequestedOrientation(o);
    }

    /** Mesma conta do LorieView: native, scaled, exact ou custom. */
    private void applyResolution() {
        int vw = view.getWidth(), vh = view.getHeight();
        if (vw <= 0 || vh <= 0) return;
        SharedPreferences p = prefs();
        String mode = p.getString("displayResolutionMode", "native");
        int w = vw, h = vh;
        if ("scaled".equals(mode)) {
            int scale = Math.max(30, p.getInt("displayScale", 100));
            w = vw * 100 / scale;
            h = vh * 100 / scale;
        } else if ("exact".equals(mode) || "custom".equals(mode)) {
            String key = "exact".equals(mode) ? "displayResolutionExact" : "displayResolutionCustom";
            try {
                String[] r = p.getString(key, "1280x1024").split("x");
                w = Integer.parseInt(r[0]);
                h = Integer.parseInt(r[1]);
            } catch (RuntimeException e) {
                w = 1280;
                h = 1024;
            }
            if (w <= 0 || h <= 0) {
                w = 1280;
                h = 1024;
            }
            if (p.getBoolean("adjustResolution", false) && ((vw < vh && w > h) || (vw > vh && w < h))) {
                int t = w;
                w = h;
                h = t;
            }
        } else {
            view.getHolder().setSizeFromLayout();
            return;
        }
        view.getHolder().setFixedSize(w, h);
    }

    /** Tocar na notificacao abre as configuracoes; o botao abre o terminal. */
    private void showNotification() {
        NotificationManager nm = getSystemService(NotificationManager.class);
        if (Build.VERSION.SDK_INT >= 26)
            nm.createNotificationChannel(new NotificationChannel(CHANNEL, "Termux:Wayland", NotificationManager.IMPORTANCE_LOW));
        PendingIntent settings = PendingIntent.getActivity(this, 10,
                new Intent(this, LoriePreferences.class).setAction(Intent.ACTION_MAIN), PendingIntent.FLAG_IMMUTABLE);
        PendingIntent terminal = PendingIntent.getActivity(this, 11,
                new Intent(this, TermuxActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK), PendingIntent.FLAG_IMMUTABLE);
        nm.notify(LorieApp.NOTIFICATION_ID, new NotificationCompat.Builder(this, CHANNEL)
                .setContentTitle("Termux:Wayland")
                .setContentText("Toque para abrir as configurações")
                .setSmallIcon(com.termux.x11.R.drawable.ic_x11_icon)
                .setContentIntent(settings)
                .addAction(0, "Terminal", terminal)
                .setOngoing(true)
                .setShowWhen(false)
                .build());
    }

    @Override
    public boolean dispatchKeyEvent(android.view.KeyEvent e) {
        int c = e.getKeyCode();
        if (c == android.view.KeyEvent.KEYCODE_BACK || c == android.view.KeyEvent.KEYCODE_VOLUME_UP
                || c == android.view.KeyEvent.KEYCODE_VOLUME_DOWN || c == android.view.KeyEvent.KEYCODE_POWER)
            return super.dispatchKeyEvent(e);
        if (e.getAction() == android.view.KeyEvent.ACTION_MULTIPLE) return true;
        Presenter.key(e.getAction() == android.view.KeyEvent.ACTION_DOWN ? 1 : 0, c, e.getMetaState());
        return true;
    }

    private void sendTouch(MotionEvent e) {
        int action = e.getActionMasked();
        boolean down = action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN;
        boolean up = action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP;
        boolean all = action == MotionEvent.ACTION_MOVE || action == MotionEvent.ACTION_CANCEL;
        if (!down && !up && !all) return;
        int code = down ? 0 : action == MotionEvent.ACTION_MOVE ? 2 : 1;
        for (int i = 0; i < e.getPointerCount(); i++) {
            if (!all && i != e.getActionIndex()) continue;
            /* da tela para o buffer (diferem quando a resolucao nao e nativa) */
            float sx = bufW > 0 ? (float) bufW / view.getWidth() : 1, sy = bufH > 0 ? (float) bufH / view.getHeight() : 1;
            Presenter.touch(code, e.getPointerId(i), Math.max(0, (int) (e.getX(i) * sx)), Math.max(0, (int) (e.getY(i) * sy)));
        }
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus && prefs().getBoolean("fullscreen", false)) hideBars();
    }

    private void hideBars() {
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController c = getWindow().getInsetsController();
            if (c != null) {
                c.hide(WindowInsets.Type.systemBars());
                c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                    | View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
        }
    }

    private void showBars() {
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController c = getWindow().getInsetsController();
            if (c != null) c.show(WindowInsets.Type.systemBars());
        } else {
            getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_VISIBLE);
        }
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) { }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        bufW = width;
        bufH = height;
        Presenter.start(holder.getSurface(), TermuxConstants.TERMUX_TMP_PREFIX_DIR_PATH + "/" + SOCKET_NAME,
                width, height);
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        Presenter.stop();
    }
}
