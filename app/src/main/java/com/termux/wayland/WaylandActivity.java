package com.termux.wayland;

import android.app.Activity;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ActivityInfo;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.preference.PreferenceManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.system.Os;
import android.system.OsConstants;
import android.text.InputType;
import android.util.Log;
import android.view.KeyCharacterMap;
import android.view.KeyEvent;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;
import android.widget.Toast;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.FrameLayout;

import androidx.core.app.NotificationCompat;

import com.termux.app.TermuxActivity;
import com.termux.shared.termux.TermuxConstants;
import com.termux.x11.LorieApp;
import com.termux.x11.LoriePreferences;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.Map;
import java.util.TreeMap;

/**
 * Tela do modo Wayland: uma SurfaceView em tela cheia onde o Presenter (nativo) mostra os
 * quadros do compositor. Escolhida pela HomeActivity quando ~/.tx-home/session contem "wayland".
 * O modo X11 (com.termux.x11.MainActivity) continua intacto como alternativa.
 */
public class WaylandActivity extends Activity implements SurfaceHolder.Callback {

    static final String SOCKET_NAME = "txwl.sock";

    private static final String CHANNEL = "txwl";

    private static final String HOME = TermuxConstants.TERMUX_HOME_DIR_PATH;
    private static final String PREFIX = TermuxConstants.TERMUX_PREFIX_DIR_PATH;
    private static final String RUN = PREFIX + "/var/run/tx-home";

    /** Grava "L A" em RUN/surface: o tx-ctl orient iguala o output do mango a isto e troca o wallpaper. */
    private void publishSurface(int w, int h) {
        try {
            java.io.File d = new java.io.File(TermuxConstants.TERMUX_PREFIX_DIR_PATH + "/var/run/tx-home");
            d.mkdirs();
            java.io.File t = new java.io.File(d, "surface.tmp");
            try (java.io.FileOutputStream o = new java.io.FileOutputStream(t)) {
                o.write((w + " " + h + "\n").getBytes());
            }
            if (!t.renameTo(new java.io.File(d, "surface"))) android.util.Log.w("txwl", "surface: rename falhou");
            android.util.Log.i("txwl", "surface " + w + "x" + h + (w > h ? " paisagem" : " retrato"));
        } catch (Exception e) {
            android.util.Log.e("txwl", "surface", e);
        }
    }


    private static WaylandActivity current;
    private static Thread control;

    private final TouchRouter touch = new TouchRouter();
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final ClipboardManager.OnPrimaryClipChangedListener clipListener = this::pushClipboard;
    private String lastClip;
    private SurfaceView view;
    private android.widget.TextView banner;
    private final Runnable bannerOff = () -> { if (banner != null) banner.setVisibility(View.GONE); };
    private int bufW, bufH;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        timing("app-onCreate");
        getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_NOTHING);
        startControl();
        view = new SurfaceView(this) {
            @Override
            public boolean onCheckIsTextEditor() {
                return true;
            }

            @Override
            public InputConnection onCreateInputConnection(EditorInfo out) {
                out.inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS;
                out.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_FLAG_NO_FULLSCREEN;
                return new Keyboard(this);
            }
        };
        view.setFocusable(true);
        view.setFocusableInTouchMode(true);
        view.getHolder().addCallback(this);
        view.setOnTouchListener((v, e) -> {
            if (e.getActionMasked() == MotionEvent.ACTION_DOWN) loadShim();
            touch.handle(v, e);
            return true;
        });
        view.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> v.post(this::applyResolution));
        FrameLayout root = new FrameLayout(this);
        root.addView(view, new FrameLayout.LayoutParams(-1, -1));
        float dp = getResources().getDisplayMetrics().density;
        /* Como o Termux:X11: o cursor e uma SurfaceView propria (media overlay), acima da
         * imagem do compositor, desenhada uma vez; so a posicao muda. */
        final int aw = (int) (18 * dp), ah = (int) (26 * dp);
        SurfaceView arrow = new SurfaceView(this);
        arrow.setZOrderMediaOverlay(true);
        arrow.getHolder().setFormat(android.graphics.PixelFormat.TRANSLUCENT);
        arrow.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override public void surfaceCreated(SurfaceHolder h) { drawArrow(h, aw, ah); }
            @Override public void surfaceChanged(SurfaceHolder h, int f, int w, int hh) { drawArrow(h, aw, ah); }

            @Override public void surfaceDestroyed(SurfaceHolder h) { }
        });
        arrow.setVisibility(View.GONE);
        root.addView(arrow, new FrameLayout.LayoutParams(aw, ah));
        touch.view = view;
        touch.cursor = arrow;
        /* tx-supervise: "tx-pref banner=<texto>" mostra isto no lugar da tela preta; banner=off esconde */
        banner = new android.widget.TextView(this);
        banner.setBackgroundColor(0xF0101018);
        banner.setTextColor(0xFFE0DEF4);
        banner.setTextSize(22);
        banner.setGravity(android.view.Gravity.CENTER);
        banner.setVisibility(View.GONE);
        banner.setClickable(true); /* engole toques enquanto o compositor reinicia */
        root.addView(banner, new FrameLayout.LayoutParams(-1, -1));
        setContentView(root);
        view.requestFocus();
    }

    private static void drawArrow(SurfaceHolder h, int w, int hgt) {
        Canvas c = null;
        try {
            c = h.lockCanvas();
            if (c == null) return;
            c.drawColor(0, android.graphics.PorterDuff.Mode.CLEAR);
            float k = hgt / 22f;
            float[] p = {1, 1, 1, 18, 5, 14, 8, 21, 11, 20, 8, 13, 13, 13};
            Path path = new Path();
            path.moveTo(p[0] * k, p[1] * k);
            for (int i = 2; i < p.length; i += 2) path.lineTo(p[i] * k, p[i + 1] * k);
            path.close();
            Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(0xffe0def4);
            c.drawPath(path, paint);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(1.4f * k);
            paint.setColor(0xff191724);
            c.drawPath(path, paint);
        } catch (Exception ignored) {
        } finally {
            if (c != null) h.unlockCanvasAndPost(c);
        }
    }

    /** As preferencias sao as mesmas da tela de configuracoes do X11 (LoriePreferences). */
    private SharedPreferences prefs() {
        return PreferenceManager.getDefaultSharedPreferences(this);
    }

    @Override
    protected void onResume() {
        super.onResume();
        current = this;
        timing("app-onResume");
        loadPrefs();
        applyWindowSettings();
        view.post(this::applyResolution);
        showNotification();
        getSystemService(ClipboardManager.class).addPrimaryClipChangedListener(clipListener);
        redraw();
    }

    @Override
    protected void onPause() {
        getSystemService(ClipboardManager.class).removePrimaryClipChangedListener(clipListener);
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
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (!hasFocus) return;
        if (prefs().getBoolean("fullscreen", false)) hideBars();
        pushClipboard(); /* o Android so deixa ler a area de transferencia com foco */
        ui.postDelayed(this::pushClipboard, 400); /* logo apos o foco a leitura pode vir vazia */
        redraw();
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
        touch.bufW = width;
        touch.bufH = height;
        timing("surfaceChanged");
        publishSurface(width, height);
        Presenter.start(holder.getSurface(), TermuxConstants.TERMUX_TMP_PREFIX_DIR_PATH + "/" + SOCKET_NAME,
                width, height);
        redraw();
        waitFirstFrame(Presenter.frames(), 0);
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        Presenter.stop();
    }

    /* ---- P1/P2 ---- */

    private final Runnable nudge = () -> {
        loadShim();
        touch.nudge();
        touch.showCursor();
    };

    private void redraw() {
        ui.removeCallbacks(nudge);
        for (int ms : new int[]{0, 120, 500, 1500}) ui.postDelayed(nudge, ms);
        view.invalidate();
    }

    private void waitFirstFrame(int before, int tries) {
        if (Presenter.frames() != before) timing("primeiro-quadro");
        else if (tries < 200) ui.postDelayed(() -> waitFirstFrame(before, tries + 1), 100);
    }

    private static void timing(String what) {
        File f = new File(HOME, ".cache/tx-start-timing.log");
        try (FileOutputStream o = new FileOutputStream(f, true)) {
            long t = System.currentTimeMillis();
            o.write(String.format(java.util.Locale.ROOT, "%s %d.%03d\n", what, t / 1000, t % 1000).getBytes());
        } catch (IOException ignored) {
        }
    }

    /* ---- P7: tx-pref escreve "set chave valor" no FIFO ---- */

    private void startControl() {
        new File(RUN).mkdirs();
        Presenter.mkfifo(RUN + "/control.fifo");
        Presenter.mkfifo(RUN + "/touchbridge.fifo");
        touch.fifo = RUN + "/touchbridge.fifo";
        Presenter.mkfifo(RUN + "/gesture.fifo"); /* quem ouve: tx-ctl gesturewatch */
        touch.density = getResources().getDisplayMetrics().density;
        touch.listener = g -> {
            if ("down".equals(g)) buzz(35);
            Presenter.bridge(RUN + "/gesture.fifo", g + "\n");
        };
        if (control != null) return;
        control = new Thread(() -> {
            try {
                FileDescriptor fd = Os.open(RUN + "/control.fifo", OsConstants.O_RDWR, 0);
                BufferedReader r = new BufferedReader(new InputStreamReader(new FileInputStream(fd), StandardCharsets.UTF_8));
                String line;
                while ((line = r.readLine()) != null) {
                    String[] p = line.split(" ", 3);
                    if (p.length == 3 && "set".equals(p[0]))
                        new Handler(Looper.getMainLooper()).post(() -> {
                            if (current != null) current.setPref(p[1], p[2]);
                        });
                }
            } catch (Exception e) {
                Log.e("txwl", "control.fifo", e);
            }
        }, "tx-control");
        control.setDaemon(true);
        control.start();
    }

    private void buzz(int ms) {
        try {
            android.os.Vibrator v = (android.os.Vibrator) getSystemService(VIBRATOR_SERVICE);
            if (v != null) v.vibrate(android.os.VibrationEffect.createOneShot(ms, android.os.VibrationEffect.DEFAULT_AMPLITUDE));
        } catch (Exception e) {
            Log.w("txwl", "vibrar", e);
        }
    }

    private void setPref(String key, String value) {
        if ("banner".equals(key)) { /* nao e preferencia: so um aviso temporario */
            ui.removeCallbacks(bannerOff);
            if (banner == null) return;
            if ("off".equals(value)) banner.setVisibility(View.GONE);
            else {
                banner.setText(value);
                banner.setVisibility(View.VISIBLE);
                ui.postDelayed(bannerOff, 90000); /* seguranca: nunca fica preso */
            }
            return;
        }
        if ("gestures".equals(key)) value = ("on".equals(value) || "true".equals(value)) ? "true" : "false";
        SharedPreferences p = prefs();
        if ("touchMode".equals(key)) {
            if ("next".equals(value))
                value = "direct".equals(touch.mode) ? "trackpad" : "trackpad".equals(touch.mode) ? "simulated" : "direct";
            key = "txTouchMode"; /* a chave touchMode do X11 usa outros valores */
        }
        Object old = p.getAll().get(key);
        SharedPreferences.Editor e = p.edit();
        try {
            if (old instanceof Boolean || (old == null && (value.equals("true") || value.equals("false"))))
                e.putBoolean(key, Boolean.parseBoolean(value));
            else if (old instanceof Integer) e.putInt(key, Integer.parseInt(value));
            else e.putString(key, value);
        } catch (NumberFormatException x) {
            return;
        }
        e.apply();
        if ("txTouchMode".equals(key)) {
            loadShim();
            String note = "direct".equals(value) && !touch.shim ? " (sem libtxshim: agindo como simulated)" : "";
            Toast.makeText(this, "Toque: " + value + note, Toast.LENGTH_SHORT).show();
        }
        loadPrefs();
        applyWindowSettings();
        view.post(this::applyResolution);
    }

    private void loadShim() {
        touch.shim = new File(RUN, "shim.ok").exists();
        touch.directOk = !new File(RUN, "direct.fail").exists();
    }

    private void loadPrefs() {
        SharedPreferences p = prefs();
        touch.mode = p.getString("txTouchMode", "direct");
        touch.dragScroll = p.getBoolean("dragScroll", false);
        touch.debug = p.getBoolean("debug", false);
        touch.gestures = p.getBoolean("gestures", true);
        loadShim();
        Map<String, Object> all = new TreeMap<>(p.getAll());
        all.remove("txTouchMode");
        all.put("touchMode", touch.mode);
        all.put("dragScroll", touch.dragScroll);
        all.put("debug", touch.debug);
        all.put("gestures", touch.gestures ? "on" : "off");
        all.put("volumeKeys", p.getString("volumeKeys", "compositor"));
        all.put("backKey", p.getString("backKey", "keyboard"));
        all.put("clipboardSync", p.getBoolean("clipboardSync", true));
        StringBuilder b = new StringBuilder();
        for (Map.Entry<String, Object> x : all.entrySet())
            b.append(x.getKey()).append('=').append(x.getValue()).append('\n');
        try (FileOutputStream o = new FileOutputStream(RUN + "/prefs")) {
            o.write(b.toString().getBytes(StandardCharsets.UTF_8));
        } catch (IOException e) {
            Log.e("txwl", "prefs", e);
        }
    }

    /* ---- P5: teclas e teclado do Android ---- */

    @Override
    public boolean dispatchKeyEvent(KeyEvent e) {
        int c = e.getKeyCode();
        if (touch.debug) Log.i("txwl", "key " + e);
        if (c == KeyEvent.KEYCODE_POWER) return super.dispatchKeyEvent(e);
        if (c == KeyEvent.KEYCODE_VOLUME_UP || c == KeyEvent.KEYCODE_VOLUME_DOWN) {
            loadShim();
            if (!touch.shim || !"compositor".equals(prefs().getString("volumeKeys", "compositor")))
                return super.dispatchKeyEvent(e);
            if (e.getRepeatCount() == 0 || e.getAction() == KeyEvent.ACTION_UP) {
                int evdev = c == KeyEvent.KEYCODE_VOLUME_UP ? 115 : 114;
                int down = e.getAction() == KeyEvent.ACTION_DOWN ? 0x10000 : 0;
                Presenter.raw(4, 0x80000000 | down | evdev, 0);
            }
            return true;
        }
        if (c == KeyEvent.KEYCODE_BACK) {
            String back = prefs().getString("backKey", "keyboard");
            if ("android".equals(back)) return super.dispatchKeyEvent(e);
            if ("keyboard".equals(back)) {
                if (e.getAction() == KeyEvent.ACTION_UP) toggleKeyboard();
                return true;
            }
        }
        if (e.getAction() == KeyEvent.ACTION_MULTIPLE) {
            if (e.getCharacters() != null) type(e.getCharacters());
            return true;
        }
        Presenter.key(e.getAction() == KeyEvent.ACTION_DOWN ? 1 : 0, c, e.getMetaState());
        return true;
    }

    private void toggleKeyboard() {
        InputMethodManager im = (InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE);
        view.requestFocus();
        boolean open = false;
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsets in = view.getRootWindowInsets();
            open = in != null && in.isVisible(WindowInsets.Type.ime());
        }
        if (open) im.hideSoftInputFromWindow(view.getWindowToken(), 0);
        else if (Build.VERSION.SDK_INT >= 30) im.showSoftInput(view, 0);
        else im.toggleSoftInput(0, 0);
    }

    private void tap(int code) {
        Presenter.key(1, code, 0);
        Presenter.key(0, code, 0);
    }

    /** Texto do teclado do Android: teclas quando ha mapa; senao (acentos) wtype. */
    private void type(String text) {
        KeyEvent[] ev = KeyCharacterMap.load(KeyCharacterMap.VIRTUAL_KEYBOARD).getEvents(text.toCharArray());
        if (ev == null) {
            run(null, PREFIX + "/bin/wtype", "--", text);
            return;
        }
        for (KeyEvent k : ev)
            Presenter.key(k.getAction() == KeyEvent.ACTION_DOWN ? 1 : 0, k.getKeyCode(), k.getMetaState());
    }

    private final class Keyboard extends BaseInputConnection {
        private String composing = "";

        Keyboard(View v) {
            super(v, false);
        }

        /* troca o texto em composicao apagando so a parte que mudou */
        private void replace(String s) {
            int i = 0;
            while (i < s.length() && i < composing.length() && s.charAt(i) == composing.charAt(i)) i++;
            for (int k = composing.length(); k > i; k--) tap(KeyEvent.KEYCODE_DEL);
            if (i < s.length()) type(s.substring(i));
        }

        @Override
        public boolean setComposingText(CharSequence t, int pos) {
            replace(t.toString());
            composing = t.toString();
            return true;
        }

        @Override
        public boolean commitText(CharSequence t, int pos) {
            replace(t.toString());
            composing = "";
            return true;
        }

        @Override
        public boolean finishComposingText() {
            composing = "";
            return true;
        }

        @Override
        public boolean deleteSurroundingText(int before, int after) {
            for (int i = 0; i < before; i++) tap(KeyEvent.KEYCODE_DEL);
            return true;
        }

        @Override
        public boolean performEditorAction(int action) {
            tap(KeyEvent.KEYCODE_ENTER);
            return true;
        }

        @Override
        public boolean sendKeyEvent(KeyEvent e) {
            return dispatchKeyEvent(e);
        }
    }

    /* ---- P6: Android -> Wayland (o outro sentido e o tx-clip watch) ---- */

    private void pushClipboard() {
        if (!prefs().getBoolean("clipboardSync", true)) return;
        ClipData c = getSystemService(ClipboardManager.class).getPrimaryClip();
        CharSequence t = c == null || c.getItemCount() == 0 ? null : c.getItemAt(0).coerceToText(this);
        if (t == null || t.length() == 0) {
            clipLog("app: area de transferencia vazia ou sem acesso");
            return;
        }
        if (t.toString().equals(lastClip)) return;
        lastClip = t.toString();
        clipLog("app: enviando " + lastClip.length() + " caracteres");
        run(lastClip, PREFIX + "/bin/bash", HOME + "/.local/bin/tx-clip", "in");
    }

    private static void clipLog(String line) {
        try (FileOutputStream o = new FileOutputStream(HOME + "/.cache/tx/clip.log", true)) {
            o.write((line + "\n").getBytes(StandardCharsets.UTF_8));
        } catch (IOException ignored) {
        }
    }

    private static void run(String stdin, String... cmd) {
        new Thread(() -> {
            try {
                ProcessBuilder b = new ProcessBuilder(cmd);
                Map<String, String> env = b.environment();
                env.put("HOME", HOME);
                env.put("PREFIX", PREFIX);
                env.put("TMPDIR", PREFIX + "/tmp");
                env.put("XDG_RUNTIME_DIR", PREFIX + "/tmp");
                env.put("WAYLAND_DISPLAY", "wayland-0");
                env.put("PATH", PREFIX + "/bin");
                String[] socks = new File(PREFIX + "/tmp").list((d, n) -> n.matches("wayland-\\d+"));
                if (socks != null && socks.length > 0) env.put("WAYLAND_DISPLAY", socks[0]);
                b.redirectErrorStream(true);
                b.redirectOutput(ProcessBuilder.Redirect.appendTo(new File(HOME, ".cache/tx/clip.log")));
                Process p = b.start();
                try (OutputStream o = p.getOutputStream()) {
                    if (stdin != null) o.write(stdin.getBytes(StandardCharsets.UTF_8));
                }
                p.waitFor();
            } catch (Exception e) {
                Log.e("txwl", "run " + cmd[0], e);
            }
        }).start();
    }
}
