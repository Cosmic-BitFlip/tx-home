package com.termux.wayland;

import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;

/**
 * P3/P4/P8: traduz o toque conforme o modo.
 * direct: cada dedo vira wl_touch (precisa do libtxshim no compositor).
 * simulated: ponteiro absoluto (dragScroll = arrastar rola, com inercia).
 * trackpad: cursor relativo, toque = clique, dois dedos = scroll / clique direito.
 */
final class TouchRouter {
    private static final int DOWN = 0, UP = 1, MOVE = 2;
    private static final int NATIVE = 0x800000; /* vira o bit 31 do campo a */
    private static final int M_KEY = 4, M_SCROLL = 5;

    /** gesto de 3 dedos reconhecido: "up", "down", "left" ou "right" */
    interface GestureListener { void onGesture(String g); }

    String mode = "direct";
    boolean dragScroll, shim, directOk, debug;
    boolean gestures = true;
    float density = 3f;
    GestureListener listener;
    private boolean gSwallow, gFired;
    private float gx0, gy0;
    private long gDown, gt0;
    String fifo;
    int bufW, bufH;
    private float cx = -1, cy = -1;

    private final Handler h = new Handler(Looper.getMainLooper());
    private float sx0, sy0, lx, ly, vx, vy;
    private long t0, lt;
    private int fingers;
    private boolean moved, dragging, pinch;
    private float span0, spanLast;
    View view;
    /* o compositor nao desenha o cursor nesta saida: o app desenha a seta por cima */
    View cursor;

    void showCursor() {
        if (cursor == null || view == null) return;
        boolean on = !("direct".equals(mode) && shim && directOk) && cx >= 0 && bufW > 0 && bufH > 0;
        cursor.setVisibility(on ? View.VISIBLE : View.GONE);
        if (!on) return;
        cursor.setTranslationX(view.getLeft() + cx * view.getWidth() / bufW);
        cursor.setTranslationY(view.getTop() + cy * view.getHeight() / bufH);
    }

    private final Runnable longPress = () -> {
        if (moved || fingers != 1) return;
        dragging = true;
        send(DOWN, 0, cx, cy);
    };

    private final Runnable fling = new Runnable() {
        @Override
        public void run() {
            vx *= 0.93f;
            vy *= 0.93f;
            if (Math.abs(vx) < 1 && Math.abs(vy) < 1) {
                scroll(0, 0);
                return;
            }
            scroll(vx, vy);
            h.postDelayed(this, 16);
        }
    };

    private float bx(float x) {
        return bufW > 0 && view.getWidth() > 0 ? x * bufW / view.getWidth() : x;
    }

    private float by(float y) {
        return bufH > 0 && view.getHeight() > 0 ? y * bufH / view.getHeight() : y;
    }

    private void send(int action, int id, float x, float y) {
        Presenter.touch(action, id, Math.max(0, (int) x), Math.max(0, (int) y));
        showCursor();
    }

    /** delta do dedo em pixels do buffer; 0,0 encerra o scroll */
    private void scroll(float dx, float dy) {
        int ix = Math.round(-dx), iy = Math.round(-dy);
        Presenter.raw(M_SCROLL, (ix & 0xffff) | ((iy & 0xffff) << 16), 0);
    }

    private void click(int button) {
        Presenter.raw(M_KEY, 0x80000000 | 0x10000 | button, 0);
        Presenter.raw(M_KEY, 0x80000000 | button, 0);
    }

    /** move sem botao: forca damage no compositor (P1) */
    void nudge() {
        if (cx < 0) {
            cx = bufW / 2f;
            cy = bufH / 2f;
        }
        send(MOVE, 0, cx, cy);
    }

    private float span(MotionEvent e) {
        return (float) Math.hypot(bx(e.getX(1)) - bx(e.getX(0)), by(e.getY(1)) - by(e.getY(0)));
    }

    /** dois dedos abrindo/fechando viram Ctrl+roda (libtxshim); true = gesto consumido */
    private boolean pinch(MotionEvent e, float x, float y, float slop) {
        if (!shim || fingers != 2) return false;
        if (e.getPointerCount() < 2) return pinch;
        float s = span(e);
        if (!pinch) {
            float d = Math.abs(s - span0);
            if (d < 2 * slop || d < Math.hypot(x - sx0, y - sy0)) return false;
            pinch = moved = true;
            h.removeCallbacks(longPress);
            spanLast = span0;
            if (!"trackpad".equals(mode)) {
                cx = x;
                cy = y;
                send(MOVE, 0, cx, cy);
            }
        }
        float step = Math.max(24, bufW / 14f);
        while (Math.abs(s - spanLast) >= step) {
            int dir = s > spanLast ? -1 : 1;
            Presenter.raw(M_SCROLL, (dir & 0xffff) << 16, 1);
            spanLast += s > spanLast ? step : -step;
        }
        return true;
    }

    void handle(View v, MotionEvent e) {
        view = v;
        if (gestures && gesture(e)) return;
        bridge(e);
        if (debug) Log.i("txwl", "touch " + MotionEvent.actionToString(e.getAction()) + " n=" + e.getPointerCount() + " modo=" + mode);
        if ("direct".equals(mode) && shim && directOk) direct(e);
        else pointer(e);
    }

    /**
     * Gestos de 3 dedos (o desktop; 2 dedos sao sempre dos apps). Nao comecam a menos de 24 dp
     * de uma borda (bordas sao do Android) e exigem distancia e velocidade minimas.
     * Retorna true enquanto o toque pertence ao gesto: nada disso chega ao cliente Wayland.
     */
    private boolean gesture(MotionEvent e) {
        int a = e.getActionMasked(), n = e.getPointerCount();
        if (a == MotionEvent.ACTION_DOWN) {
            gSwallow = false;
            gDown = e.getEventTime();
        }
        if (gSwallow) {
            if (a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_CANCEL) gSwallow = false;
            else if (a == MotionEvent.ACTION_MOVE && !gFired && n == 3) gMove(e);
            else if (n > 3) gFired = true; /* 4 dedos: nao e gesto de 3 */
            return true;
        }
        if (a != MotionEvent.ACTION_POINTER_DOWN || n != 3 || e.getEventTime() - gDown > 450) return false;
        float edge = 24 * density;
        for (int i = 0; i < 3; i++) {
            float x = e.getX(i), y = e.getY(i);
            if (x < edge || y < edge || x > view.getWidth() - edge || y > view.getHeight() - edge) {
                if (debug) Log.i("txwl", "gesto ignorado: dedo na borda");
                return false;
            }
        }
        /* o gesto assume: cancela o que os 2 primeiros dedos ja mandaram ao cliente */
        gSwallow = true;
        gFired = false;
        gx0 = cx3(e, true);
        gy0 = cx3(e, false);
        gt0 = e.getEventTime();
        cancelClient(e);
        if (debug) Log.i("txwl", "gesto de 3 dedos iniciado");
        return true;
    }

    private static float cx3(MotionEvent e, boolean x) {
        float s = 0;
        for (int i = 0; i < 3; i++) s += x ? e.getX(i) : e.getY(i);
        return s / 3;
    }

    private void gMove(MotionEvent e) {
        float dx = (cx3(e, true) - gx0) / density, dy = (cx3(e, false) - gy0) / density; /* em dp */
        float d = (float) Math.hypot(dx, dy);
        long dt = Math.max(1, e.getEventTime() - gt0);
        if (d < 64) {
            if (dt > 900) gFired = true; /* lento demais: nao e gesto */
            return;
        }
        gFired = true;
        if (d / dt < 0.12f) {
            if (debug) Log.i("txwl", "gesto lento demais: " + d + "dp em " + dt + "ms");
            return;
        }
        String g;
        if (Math.abs(dy) > 1.5f * Math.abs(dx)) g = dy < 0 ? "up" : "down";
        else if (Math.abs(dx) > 1.5f * Math.abs(dy)) g = dx < 0 ? "left" : "right";
        else return;
        if (debug) Log.i("txwl", "gesto " + g + " " + d + "dp " + dt + "ms");
        if (listener != null) listener.onGesture(g);
    }

    /** solta o que os dois primeiros dedos ja mandaram ao cliente (um toque curto ainda pode virar clique) */
    private void cancelClient(MotionEvent e) {
        int n = e.getPointerCount();
        if (fifo != null) {
            StringBuilder b = new StringBuilder();
            for (int i = 0; i < n; i++)
                b.append(e.getEventTime()).append(" cancel ").append(e.getPointerId(i)).append(' ')
                        .append((int) bx(e.getX(i))).append(' ').append((int) by(e.getY(i))).append(" 0\n");
            Presenter.bridge(fifo, b.append("frame\n").toString());
        }
        if ("direct".equals(mode) && shim && directOk) {
            for (int i = 0; i < n; i++)
                if (i != e.getActionIndex()) send(UP, (e.getPointerId(i) & 0xff) | NATIVE, bx(e.getX(i)), by(e.getY(i)));
        } else {
            h.removeCallbacks(longPress);
            h.removeCallbacks(fling);
            if (dragging) send(UP, 0, cx, cy);
            if (shim) scroll(0, 0);
            dragging = pinch = false;
            moved = true;
        }
    }

    private void direct(MotionEvent e) {
        int a = e.getActionMasked();
        if (a == MotionEvent.ACTION_DOWN) h.removeCallbacks(fling);
        boolean one = a == MotionEvent.ACTION_DOWN || a == MotionEvent.ACTION_UP
                || a == MotionEvent.ACTION_POINTER_DOWN || a == MotionEvent.ACTION_POINTER_UP;
        int code = a == MotionEvent.ACTION_DOWN || a == MotionEvent.ACTION_POINTER_DOWN ? DOWN
                : a == MotionEvent.ACTION_MOVE ? MOVE : UP;
        if (!one && a != MotionEvent.ACTION_MOVE && a != MotionEvent.ACTION_CANCEL) return;
        for (int i = 0; i < e.getPointerCount(); i++) {
            if (one && i != e.getActionIndex()) continue;
            send(code, (e.getPointerId(i) & 0xff) | NATIVE, bx(e.getX(i)), by(e.getY(i)));
        }
    }

    private void pointer(MotionEvent e) {
        boolean pad = "trackpad".equals(mode);
        /* direct que falhou no compositor vira arrastar=rolar, para o Firefox continuar usavel */
        boolean scrollDrag = !pad && (dragScroll || "direct".equals(mode)) && shim;
        float x = 0, y = 0;
        int n = e.getPointerCount();
        for (int i = 0; i < n; i++) {
            x += bx(e.getX(i)) / n;
            y += by(e.getY(i)) / n;
        }
        float slop = ViewConfiguration.get(view.getContext()).getScaledTouchSlop();
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                h.removeCallbacks(fling);
                sx0 = lx = x;
                sy0 = ly = y;
                vx = vy = 0;
                t0 = lt = e.getEventTime();
                fingers = 1;
                moved = dragging = pinch = false;
                if (!pad) {
                    cx = x;
                    cy = y;
                    if (scrollDrag) send(MOVE, 0, cx, cy);
                    else {
                        send(DOWN, 0, cx, cy);
                        dragging = true;
                        return;
                    }
                } else if (cx < 0) {
                    cx = bufW / 2f;
                    cy = bufH / 2f;
                }
                h.postDelayed(longPress, ViewConfiguration.getLongPressTimeout());
                break;
            case MotionEvent.ACTION_POINTER_DOWN:
                h.removeCallbacks(longPress);
                if (dragging) {
                    send(UP, 0, cx, cy);
                    dragging = false;
                }
                fingers = Math.max(fingers, n);
                if (n == 2) span0 = span(e);
                sx0 = lx = x;
                sy0 = ly = y;
                break;
            case MotionEvent.ACTION_POINTER_UP: {
                float rx = 0, ry = 0;
                for (int i = 0; i < n; i++) {
                    if (i == e.getActionIndex()) continue;
                    rx += bx(e.getX(i)) / (n - 1);
                    ry += by(e.getY(i)) / (n - 1);
                }
                lx = rx;
                ly = ry;
                break;
            }
            case MotionEvent.ACTION_MOVE: {
                if (pinch(e, x, y, slop)) return;
                if (!moved && Math.hypot(x - sx0, y - sy0) < slop) return;
                moved = true;
                h.removeCallbacks(longPress);
                float dx = x - lx, dy = y - ly;
                lx = x;
                ly = y;
                if (shim && (fingers == 2 || (scrollDrag && !dragging && fingers == 1))) {
                    float dt = Math.max(1, e.getEventTime() - lt);
                    vx = dx * 16 / dt;
                    vy = dy * 16 / dt;
                    scroll(dx, dy);
                } else if (pad) {
                    cx = Math.max(0, Math.min(bufW - 1, cx + dx * 1.5f));
                    cy = Math.max(0, Math.min(bufH - 1, cy + dy * 1.5f));
                    send(MOVE, 0, cx, cy);
                } else if (fingers == 1) {
                    cx = x;
                    cy = y;
                    send(MOVE, 0, cx, cy);
                }
                lt = e.getEventTime();
                break;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL: {
                h.removeCallbacks(longPress);
                boolean tap = !moved && e.getActionMasked() == MotionEvent.ACTION_UP
                        && e.getEventTime() - t0 < ViewConfiguration.getLongPressTimeout();
                if (pinch) pinch = false;
                else if (dragging) send(UP, 0, cx, cy);
                else if (tap && fingers == 1) {
                    send(DOWN, 0, cx, cy);
                    send(UP, 0, cx, cy);
                } else if (tap && fingers == 2 && shim) click(0x111);
                else if (moved && shim && (fingers == 2 || scrollDrag)) {
                    if (e.getEventTime() - lt < 80) h.post(fling);
                    else scroll(0, 0);
                }
                dragging = false;
                break;
            }
        }
    }

    /** P8: uma linha por dedo e "frame" no fim do pacote. */
    private void bridge(MotionEvent e) {
        if (fifo == null) return;
        int a = e.getActionMasked();
        String type = a == MotionEvent.ACTION_DOWN || a == MotionEvent.ACTION_POINTER_DOWN ? "down"
                : a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_POINTER_UP ? "up"
                : a == MotionEvent.ACTION_MOVE ? "move"
                : a == MotionEvent.ACTION_CANCEL ? "cancel" : null;
        if (type == null) return;
        boolean all = a == MotionEvent.ACTION_MOVE || a == MotionEvent.ACTION_CANCEL;
        StringBuilder b = new StringBuilder();
        for (int i = 0; i < e.getPointerCount(); i++) {
            if (!all && i != e.getActionIndex()) continue;
            b.append(e.getEventTime()).append(' ').append(type).append(' ').append(e.getPointerId(i)).append(' ')
                    .append((int) bx(e.getX(i))).append(' ').append((int) by(e.getY(i))).append(' ')
                    .append(e.getPressure(i)).append('\n');
        }
        Presenter.bridge(fifo, b.append("frame\n").toString());
    }
}
