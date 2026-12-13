package com.termux.wayland;

import android.app.Activity;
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

import com.termux.shared.termux.TermuxConstants;

/**
 * Tela do modo Wayland: uma SurfaceView em tela cheia onde o Presenter (nativo) mostra os
 * quadros do compositor. Escolhida pela HomeActivity quando ~/.tx-home/session contem "wayland".
 * O modo X11 (com.termux.x11.MainActivity) continua intacto como alternativa.
 */
public class WaylandActivity extends Activity implements SurfaceHolder.Callback {

    static final String SOCKET_NAME = "txwl.sock";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        Window w = getWindow();
        w.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        if (Build.VERSION.SDK_INT >= 28) {
            WindowManager.LayoutParams p = w.getAttributes();
            p.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            w.setAttributes(p);
        }
        SurfaceView view = new SurfaceView(this);
        view.getHolder().addCallback(this);
        view.setOnTouchListener((v, e) -> {
            sendTouch(e);
            return true;
        });
        if (Build.VERSION.SDK_INT >= 30) w.setDecorFitsSystemWindows(false);
        setContentView(view);
        hideBars();
    }

    private static void sendTouch(MotionEvent e) {
        int action = e.getActionMasked();
        boolean down = action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN;
        boolean up = action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP;
        boolean all = action == MotionEvent.ACTION_MOVE || action == MotionEvent.ACTION_CANCEL;
        if (!down && !up && !all) return;
        int code = down ? 0 : action == MotionEvent.ACTION_MOVE ? 2 : 1;
        for (int i = 0; i < e.getPointerCount(); i++) {
            if (!all && i != e.getActionIndex()) continue;
            Presenter.touch(code, e.getPointerId(i), Math.max(0, (int) e.getX(i)), Math.max(0, (int) e.getY(i)));
        }
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) hideBars();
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

    @Override
    public void surfaceCreated(SurfaceHolder holder) { }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        Presenter.start(holder.getSurface(), TermuxConstants.TERMUX_TMP_PREFIX_DIR_PATH + "/" + SOCKET_NAME,
                width, height);
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        Presenter.stop();
    }
}
