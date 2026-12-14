package com.termux.app;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.os.Build;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.IBinder;

import androidx.annotation.Nullable;

import com.termux.R;
import com.termux.shared.logger.Logger;
import com.termux.shared.shell.command.ExecutionCommand;
import com.termux.shared.shell.command.ExecutionCommand.Runner;
import com.termux.shared.shell.command.runner.app.AppShell;
import com.termux.shared.termux.TermuxConstants;
import com.termux.shared.termux.shell.TermuxShellManager;
import com.termux.shared.termux.shell.command.environment.TermuxShellEnvironment;

import java.io.File;

/**
 * Dono do desktop. Servico em primeiro plano que:
 *  - instala/atualiza os scripts embutidos e sincroniza os .desktop;
 *  - garante que o servidor X esteja de pe (roda ~/.tx-start.sh quando nao esta);
 *  - vigia o servidor e o reinicia se ele morrer.
 *
 * As telas (HomeActivity, com.termux.x11.MainActivity) viram so janelas: podem ser
 * recriadas pelo Android a qualquer momento sem derrubar o X nem os apps.
 */
public final class TxService extends Service implements AppShell.AppShellClient {

    static final String ACTION_START = "com.termux.app.action.TX_START";
    static final String EXTRA_DESKTOP = "desktop";
    static final String ACTION_STOP = "com.termux.app.action.TX_STOP";

    private static final String LOG_TAG = "TxService";
    private static final String CHANNEL_ID = "tx_home_service";
    private static final int NOTIFICATION_ID = 1338;

    /** Intervalo entre verificacoes do X. */
    private static final long CHECK_MS = 3_000;
    /** Tempo para o X subir depois de lancado, antes de considerar falha. */
    private static final long BOOT_GRACE_MS = 25_000;
    /** Tempo minimo entre duas tentativas de subir o txd. */
    private static final long TXD_GRACE_MS = 15_000;
    /** Batimento do arquivo .awake (o cliente do termux-api exige idade <= 20 s). */
    private static final long BEAT_MS = 5_000;
    /** Depois de varias falhas seguidas, vigia mais devagar. */
    private static final int FAILURES_BEFORE_BACKOFF = 5;
    private static final long BACKOFF_CHECK_MS = 60_000;

    private HandlerThread mThread;
    private Handler mHandler;

    private boolean mPrepared;       // so mexe no mHandler thread
    private long mLastLaunchMs;      // idem
    private long mLastTxdLaunchMs;   // idem
    private int mFailures;           // idem
    private volatile boolean mStopping;
    /** true depois que alguem pediu o desktop (Home); so entao o X e vigiado. */
    private volatile boolean mWantDesktop;
    private volatile String mLastNote = "";
    private final Runnable mTick = this::tick;
    private final Runnable mBeat = this::beat;

    /** Inicia o servico (idempotente). desktop=true tambem sobe e vigia o servidor X. */
    public static void start(Context ctx, boolean desktop) {
        try {
            Intent i = new Intent(ctx, TxService.class).setAction(ACTION_START).putExtra(EXTRA_DESKTOP, desktop);
            if (Build.VERSION.SDK_INT >= 26) ctx.startForegroundService(i); else ctx.startService(i);
        } catch (Exception e) {
            Logger.logStackTraceWithMessage(LOG_TAG, "falha ao iniciar o TxService", e);
        }
    }

    /**
     * Boot e atualizacao do app: sobe a ponte rapida e o txd, mas NAO o desktop (pesado).
     * Opcoes em ~/.tx-home/: "no-autostart" desliga tudo; "autostart-desktop" sobe o X junto.
     */
    public static void startInBackground(Context ctx) {
        File dir = new File(TermuxConstants.TERMUX_HOME_DIR_PATH, ".tx-home");
        if (!TxHomeInstaller.isBootstrapInstalled() || !new File(dir, "setup-done").exists()) return;
        if (new File(dir, "no-autostart").exists()) return;
        start(ctx, new File(dir, "autostart-desktop").exists());
    }

    @Override
    public void onCreate() {
        super.onCreate();
        mThread = new HandlerThread("tx-service");
        mThread.start();
        mHandler = new Handler(mThread.getLooper());
        setupNotificationChannel();
        startForeground(NOTIFICATION_ID, buildNotification("ponte ativa"));
        mHandler.post(mBeat);
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        // intent == null: o Android recriou o servico depois de matar o processo (START_STICKY)
        String action = intent == null ? ACTION_START : intent.getAction();

        if (ACTION_STOP.equals(action)) {
            mStopping = true;
            mHandler.removeCallbacksAndMessages(null);
            awakeFile().delete();
            stopForeground(true);
            stopSelf();
            return START_NOT_STICKY;
        }

        final boolean desktop = intent != null && intent.getBooleanExtra(EXTRA_DESKTOP, false);
        if (desktop) mWantDesktop = true;

        // reforca o primeiro plano (startForegroundService exige startForeground a cada start)
        startForeground(NOTIFICATION_ID, buildNotification(mLastNote.isEmpty() ? "ponte ativa" : mLastNote));
        mHandler.post(() -> onStartRequested(desktop));
        return START_STICKY;
    }

    @Override
    public void onDestroy() {
        mStopping = true;
        awakeFile().delete();
        if (mThread != null) mThread.quitSafely();
        super.onDestroy();
    }

    @Nullable
    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    // ---------------------------------------------------------------- worker thread

    private void onStartRequested(boolean desktop) {
        if (mStopping) return;

        if (!TxHomeInstaller.isBootstrapInstalled()) {
            // bootstrap ainda nao instalado: tenta de novo depois
            mHandler.removeCallbacks(mTick);
            mHandler.postDelayed(mTick, CHECK_MS);
            return;
        }

        if (!mPrepared) {
            mPrepared = TxHomeInstaller.install(this);
        }
        // a cada pedido de desktop: mantem os atalhos .desktop em dia (e idempotente)
        if (desktop) DesktopSync.syncAsync(getApplicationContext());

        mHandler.removeCallbacks(mTick);

        if (desktop) {
            new File(TermuxConstants.TERMUX_HOME_DIR_PATH, ".tx-home/wayland-stopped").delete();
            mFailures = 0;
        }
        tick();
    }

    /** Vigia o txd e (se pedido) o X; relanca o que caiu. Reagenda a si mesmo. */
    private void tick() {
        if (mStopping) return;

        long next = CHECK_MS;
        if (TxHomeInstaller.isBootstrapInstalled()) {
            if (!mPrepared) mPrepared = TxHomeInstaller.install(this);
            if (mPrepared && mWantDesktop)
            next = HomeActivity.isWaylandSession() ? superviseWayland() : superviseX();
            else updateNotification("ponte ativa");
        }
        superviseTxd();

        mHandler.postDelayed(mTick, next);
    }

    /** Garante o servidor X de pe. Devolve o atraso ate a proxima verificacao. */
    private long superviseX() {
        if (isXAlive()) {
            if (mFailures != 0) Logger.logInfo(LOG_TAG, "X voltou depois de " + mFailures + " falha(s)");
            mFailures = 0;
            updateNotification("desktop ativo");
            return CHECK_MS;
        }
        if (System.currentTimeMillis() - mLastLaunchMs <= BOOT_GRACE_MS) {
            return CHECK_MS; // ainda dando tempo para o X subir
        }

        if (mLastLaunchMs != 0) mFailures++;
        launchStartScript();
        if (mFailures >= FAILURES_BEFORE_BACKOFF) {
            updateNotification("X nao sobe - veja ~/.tx-home/start.log");
            return BACKOFF_CHECK_MS;
        }
        updateNotification(mFailures > 0 ? "reiniciando o X..." : "iniciando o X...");
        return CHECK_MS;
    }

    /** Garante o mango de pe (modo Wayland). */
    private long superviseWayland() {
        if (isMangoAlive()) {
            mFailures = 0;
            updateNotification("desktop ativo");
            return CHECK_MS;
        }
        if (new File(TermuxConstants.TERMUX_HOME_DIR_PATH, ".tx-home/wayland-stopped").exists()) {
            updateNotification("desktop parado");
            return CHECK_MS;
        }
        if (System.currentTimeMillis() - mLastLaunchMs <= BOOT_GRACE_MS) return CHECK_MS;

        if (mLastLaunchMs != 0) mFailures++;
        launchWayland();
        if (mFailures >= FAILURES_BEFORE_BACKOFF) {
            updateNotification("mango nao sobe - veja ~/.tx-home/start.log");
            return BACKOFF_CHECK_MS;
        }
        updateNotification("iniciando o mango...");
        return CHECK_MS;
    }

    private boolean isMangoAlive() {
        File[] files = new File(TermuxConstants.TERMUX_TMP_PREFIX_DIR_PATH).listFiles();
        if (files == null) return false;
        for (File f : files) {
            if (!f.getName().startsWith("mango-") || !f.getName().endsWith(".sock")) continue;
            LocalSocket s = new LocalSocket();
            try {
                s.connect(new LocalSocketAddress(f.getAbsolutePath(), LocalSocketAddress.Namespace.FILESYSTEM));
                return true;
            } catch (Exception ignored) {
                // socket velho
            } finally {
                try { s.close(); } catch (Exception ignored) { }
            }
        }
        return false;
    }

    private void launchWayland() {
        mLastLaunchMs = System.currentTimeMillis();
        ExecutionCommand cmd = new ExecutionCommand(TermuxShellManager.getNextShellId(),
                TermuxConstants.TERMUX_BIN_PREFIX_DIR_PATH + "/bash",
                new String[]{"-c",
                        "mkdir -p \"$HOME/.tx-home\"; TXWAIT_SECS=20 \"$HOME/.local/bin/tx-wayland\" >>\"$HOME/.tx-home/start.log\" 2>&1"},
                null, TermuxConstants.TERMUX_HOME_DIR_PATH, Runner.APP_SHELL.getName(), false);
        cmd.commandLabel = "tx-wayland";
        cmd.setShellCommandShellEnvironment = true;
        if (AppShell.execute(this, cmd, this, new TermuxShellEnvironment(), null, false) == null)
            Logger.logError(LOG_TAG, "falha ao executar tx-wayland");
    }

    // ---------------------------------------------------------------- heartbeat

    private static File awakeFile() {
        return new File(TermuxConstants.TERMUX_PREFIX_DIR_PATH + "/var/android/.awake");
    }

    /**
     * Marca "o processo esta ativo". Enquanto este arquivo estiver fresco, o libexec/termux-api
     * fala direto com o SocketListener em vez de chamar `am broadcast` (segundos a menos por comando).
     */
    private void beat() {
        if (mStopping) return;
        try {
            File f = awakeFile();
            File dir = f.getParentFile();
            if (dir != null && !dir.exists()) dir.mkdirs();
            if (!f.exists()) f.createNewFile();
            f.setLastModified(System.currentTimeMillis());
        } catch (Exception e) {
            Logger.logWarn(LOG_TAG, "heartbeat: " + e.getMessage());
        }
        mHandler.postDelayed(mBeat, BEAT_MS);
    }

    // ---------------------------------------------------------------- txd (Android como arquivos)

    private static File txdBinary() {
        return new File(TermuxConstants.TERMUX_BIN_PREFIX_DIR_PATH, "txd");
    }

    private static File txdSocket() {
        return new File(TermuxConstants.TERMUX_PREFIX_DIR_PATH + "/var/android/.txd.sock");
    }

    /** O txd esta vivo se o socket de controle aceita conexao. */
    private boolean isTxdAlive() {
        File socket = txdSocket();
        if (!socket.exists()) return false;
        LocalSocket s = new LocalSocket();
        try {
            s.connect(new LocalSocketAddress(socket.getAbsolutePath(), LocalSocketAddress.Namespace.FILESYSTEM));
            return true;
        } catch (Exception e) {
            return false;
        } finally {
            try { s.close(); } catch (Exception ignored) { }
        }
    }

    /** Sobe o txd se ele existir no APK e nao estiver rodando. */
    private void superviseTxd() {
        if (!txdBinary().canExecute()) return;
        if (isTxdAlive()) return;
        long now = System.currentTimeMillis();
        if (now - mLastTxdLaunchMs < TXD_GRACE_MS) return;
        mLastTxdLaunchMs = now;

        ExecutionCommand cmd = new ExecutionCommand(TermuxShellManager.getNextShellId(),
                txdBinary().getAbsolutePath(), new String[]{"run"},
                null, TermuxConstants.TERMUX_HOME_DIR_PATH, Runner.APP_SHELL.getName(), false);
        cmd.commandLabel = "txd";
        cmd.setShellCommandShellEnvironment = true;

        AppShell shell = AppShell.execute(this, cmd, this, new TermuxShellEnvironment(), null, false);
        if (shell == null)
            Logger.logError(LOG_TAG, "falha ao executar o txd");
        else
            Logger.logInfo(LOG_TAG, "txd lancado");
    }

    /** O X esta de pe se o socket existe E aceita conexao (socket velho recusa). */
    private boolean isXAlive() {
        File socket = xSocketFile();
        if (!socket.exists()) return false;
        LocalSocket s = new LocalSocket();
        try {
            s.connect(new LocalSocketAddress(socket.getAbsolutePath(), LocalSocketAddress.Namespace.FILESYSTEM));
            return true;
        } catch (Exception e) {
            return false;
        } finally {
            try { s.close(); } catch (Exception ignored) { }
        }
    }

    private static File xSocketFile() {
        return new File(TermuxConstants.TERMUX_TMP_PREFIX_DIR_PATH + "/.X11-unix/X0");
    }

    /** Remove restos de um X que morreu, senao o novo servidor se recusa a subir. */
    private void cleanStaleX() {
        File socket = xSocketFile();
        if (socket.exists() && !socket.delete())
            Logger.logWarn(LOG_TAG, "nao consegui remover socket velho: " + socket);
        File lock = new File(TermuxConstants.TERMUX_TMP_PREFIX_DIR_PATH + "/.X0-lock");
        if (lock.exists()) lock.delete();
    }

    private void launchStartScript() {
        cleanStaleX();
        mLastLaunchMs = System.currentTimeMillis();

        File script = new File(TermuxConstants.TERMUX_HOME_DIR_PATH, ".tx-start.sh");
        if (!script.exists()) {
            Logger.logWarn(LOG_TAG, "~/.tx-start.sh nao existe; abra o terminal para rodar o setup");
            return;
        }

        ExecutionCommand cmd = new ExecutionCommand(TermuxShellManager.getNextShellId(),
                TermuxConstants.TERMUX_BIN_PREFIX_DIR_PATH + "/bash",
                new String[]{"-c",
                        "mkdir -p \"$HOME/.tx-home\"; . \"$HOME/.tx-start.sh\" >>\"$HOME/.tx-home/start.log\" 2>&1"},
                null, TermuxConstants.TERMUX_HOME_DIR_PATH, Runner.APP_SHELL.getName(), false);
        cmd.commandLabel = "tx-start";
        cmd.setShellCommandShellEnvironment = true;

        AppShell shell = AppShell.execute(this, cmd, this, new TermuxShellEnvironment(), null, false);
        if (shell == null)
            Logger.logError(LOG_TAG, "falha ao executar .tx-start.sh");
        else
            Logger.logInfo(LOG_TAG, "tx-start lancado");
    }

    @Override
    public void onAppShellExited(AppShell appShell) {
        // O script termina logo (o X e o desktop ficam em segundo plano). Quem decide se o X
        // esta vivo e o tick(); aqui so registramos erro do proprio script.
        if (appShell == null) return;
        Integer exit = appShell.getExecutionCommand().resultData.exitCode;
        if (exit != null && exit != 0)
            Logger.logWarn(LOG_TAG, appShell.getExecutionCommand().commandLabel + " saiu com codigo " + exit);
    }

    // ---------------------------------------------------------------- notificacao

    private void setupNotificationChannel() {
        if (Build.VERSION.SDK_INT < 26) return;
        NotificationManager nm = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
        if (nm == null) return;
        NotificationChannel ch = new NotificationChannel(CHANNEL_ID, "tx-home desktop",
                NotificationManager.IMPORTANCE_MIN);
        ch.setDescription("Mantem o servidor X e o desktop ativos");
        ch.setShowBadge(false);
        nm.createNotificationChannel(ch);
    }

    private Notification buildNotification(String text) {
        Intent open = new Intent(this, HomeActivity.isWaylandSession()
                ? com.termux.wayland.WaylandActivity.class : com.termux.x11.MainActivity.class)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT);
        int piFlags = PendingIntent.FLAG_UPDATE_CURRENT | (Build.VERSION.SDK_INT >= 23 ? PendingIntent.FLAG_IMMUTABLE : 0);
        PendingIntent pi = PendingIntent.getActivity(this, 0, open, piFlags);

        Notification.Builder b = Build.VERSION.SDK_INT >= 26
                ? new Notification.Builder(this, CHANNEL_ID)
                : new Notification.Builder(this).setPriority(Notification.PRIORITY_MIN);
        b.setContentTitle("tx-home")
                .setContentText(text)
                .setSmallIcon(R.drawable.ic_service_notification)
                .setContentIntent(pi)
                .setOngoing(true)
                .setShowWhen(false);
        return b.build();
    }

    private void updateNotification(String text) {
        if (text.equals(mLastNote)) return;
        mLastNote = text;
        NotificationManager nm = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
        if (nm != null) nm.notify(NOTIFICATION_ID, buildNotification(text));
    }
}
