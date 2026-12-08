package com.termux.app;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.Drawable;
import android.os.Build;

import com.termux.shared.logger.Logger;
import com.termux.shared.termux.TermuxConstants;

import java.io.File;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/**
 * Gera um .desktop (e um PNG de icone) para cada app Android instalado, em
 * ~/.local/share/applications, e mantem a lista sincronizada com instalacoes e remocoes.
 * O Exec chama android-launch <pacote>.
 */
final class DesktopSync {

    private static final String LOG_TAG = "DesktopSync";
    private static final String PREFIX_FILE = "android-";
    private static final int ICON_SIZE = 128;
    private static volatile boolean sRegistered;

    static void register(final Context app) {
        if (sRegistered) return;
        sRegistered = true;
        IntentFilter f = new IntentFilter();
        f.addAction(Intent.ACTION_PACKAGE_ADDED);
        f.addAction(Intent.ACTION_PACKAGE_REMOVED);
        f.addAction(Intent.ACTION_PACKAGE_REPLACED);
        f.addDataScheme("package");
        app.registerReceiver(new BroadcastReceiver() {
            @Override
            public void onReceive(Context c, Intent i) {
                syncAsync(app);
            }
        }, f);
    }

    static void syncAsync(final Context ctx) {
        new Thread(() -> syncAll(ctx), "desktop-sync").start();
    }

    static synchronized void syncAll(Context ctx) {
        try {
            File apps = new File(TermuxConstants.TERMUX_HOME_DIR_PATH, ".local/share/applications");
            File icons = new File(TermuxConstants.TERMUX_HOME_DIR_PATH, ".local/share/icons/hicolor/128x128/apps");
            apps.mkdirs();
            icons.mkdirs();

            PackageManager pm = ctx.getPackageManager();
            Intent main = new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER);
            List<ResolveInfo> list = pm.queryIntentActivities(main, 0);

            Set<String> keep = new HashSet<>();
            for (ResolveInfo ri : list) {
                String pkg = ri.activityInfo.packageName;
                String fileName = PREFIX_FILE + pkg + ".desktop";
                if (!keep.add(fileName)) continue; // varios launchers no mesmo pacote: um so
                String label = String.valueOf(ri.loadLabel(pm)).replace('\n', ' ');
                File png = new File(icons, PREFIX_FILE + pkg + ".png");
                if (!png.exists() || png.length() == 0) writeIcon(ri.loadIcon(pm), png);
                boolean game = isGame(ri.activityInfo.applicationInfo);

                StringBuilder sb = new StringBuilder();
                sb.append("[Desktop Entry]\n");
                sb.append("Type=Application\n");
                sb.append("Name=").append(label).append('\n');
                sb.append("Comment=App Android (").append(pkg).append(")\n");
                sb.append("Exec=android-launch ").append(pkg).append('\n');
                sb.append("Icon=").append(png.getAbsolutePath()).append('\n');
                sb.append("Terminal=false\n");
                sb.append("StartupNotify=false\n");
                sb.append("Categories=").append(game ? "Game;" : "Utility;").append("Android;\n");
                sb.append("X-Android-Package=").append(pkg).append('\n');
                writeIfChanged(new File(apps, fileName), sb.toString());
            }

            File[] existing = apps.listFiles();
            if (existing != null) {
                for (File f : existing) {
                    String n = f.getName();
                    if (n.startsWith(PREFIX_FILE) && n.endsWith(".desktop") && !keep.contains(n)) {
                        f.delete();
                        new File(icons, n.substring(0, n.length() - ".desktop".length()) + ".png").delete();
                    }
                }
            }
            Logger.logInfo(LOG_TAG, keep.size() + " apps Android sincronizados");
        } catch (Throwable t) {
            Logger.logStackTraceWithMessage(LOG_TAG, "falha ao sincronizar .desktop", t);
        }
    }

    private static boolean isGame(ApplicationInfo ai) {
        if (Build.VERSION.SDK_INT >= 26) return ai.category == ApplicationInfo.CATEGORY_GAME;
        //noinspection deprecation
        return (ai.flags & ApplicationInfo.FLAG_IS_GAME) != 0;
    }

    private static void writeIcon(Drawable d, File png) {
        if (d == null) return;
        try {
            Bitmap b = Bitmap.createBitmap(ICON_SIZE, ICON_SIZE, Bitmap.Config.ARGB_8888);
            Canvas c = new Canvas(b);
            d.setBounds(0, 0, ICON_SIZE, ICON_SIZE);
            d.draw(c);
            try (FileOutputStream out = new FileOutputStream(png)) {
                b.compress(Bitmap.CompressFormat.PNG, 100, out);
            }
            b.recycle();
        } catch (Throwable t) {
            Logger.logStackTraceWithMessage(LOG_TAG, "icone falhou: " + png.getName(), t);
        }
    }

    private static void writeIfChanged(File f, String text) throws Exception {
        byte[] data = text.getBytes(StandardCharsets.UTF_8);
        if (f.exists() && f.length() == data.length) {
            byte[] old = java.nio.file.Files.readAllBytes(f.toPath());
            if (java.util.Arrays.equals(old, data)) return;
        }
        try (FileOutputStream out = new FileOutputStream(f)) {
            out.write(data);
        }
    }
}
