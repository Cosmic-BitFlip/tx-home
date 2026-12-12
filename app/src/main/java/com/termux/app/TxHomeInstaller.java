package com.termux.app;

import android.content.Context;
import android.content.pm.PackageInfo;
import android.os.Build;
import android.system.Os;

import com.termux.shared.logger.Logger;
import com.termux.shared.termux.TermuxConstants;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;

/**
 * Instala, dentro do $PREFIX, tudo que o tx-home traz embutido no APK:
 * comandos termux-* (API), termux-x11 + loader, android-launch e scripts da sessao X.
 * Idempotente: so refaz quando o APK muda.
 */
final class TxHomeInstaller {

    private static final String LOG_TAG = "TxHomeInstaller";
    private static final String PKG = TermuxConstants.TERMUX_PACKAGE_NAME;
    private static final String PREFIX = TermuxConstants.TERMUX_PREFIX_DIR_PATH;
    static final String API_VERSION = "0.60.1";

    static boolean isBootstrapInstalled() {
        return new File(PREFIX, "bin/apt").exists() && new File(PREFIX, "bin/bash").exists();
    }

    static synchronized boolean install(Context ctx) {
        if (!isBootstrapInstalled()) return false;
        try {
            PackageInfo pi = ctx.getPackageManager().getPackageInfo(ctx.getPackageName(), 0);
            String stamp = String.valueOf(pi.lastUpdateTime);
            File stampFile = new File(PREFIX, "etc/tx-home.stamp");
            if (stampFile.exists() && stamp.equals(readText(stampFile).trim())) return true;

            // 1) comandos do Termux:API
            File bin = new File(PREFIX, "bin");
            for (String name : ctx.getAssets().list("txhome/api")) {
                String out = name.endsWith(".in") ? name.substring(0, name.length() - 3) : name;
                writeText(new File(bin, out), expand(readAsset(ctx, "txhome/api/" + name)), 0700);
            }
            // 2) termux-x11 e termux-x11-preference
            for (String name : ctx.getAssets().list("txhome/x11")) {
                String out = name.endsWith(".in") ? name.substring(0, name.length() - 3) : name;
                writeText(new File(bin, out), expand(readAsset(ctx, "txhome/x11/" + name)), 0700);
            }
            // 3) comandos e configs proprios
            for (String name : ctx.getAssets().list("txhome/bin"))
                writeText(new File(bin, name), expand(readAsset(ctx, "txhome/bin/" + name)), 0700);
            File cfg = new File(PREFIX, "share/tx-home");
            for (String name : ctx.getAssets().list("txhome/config"))
                writeText(new File(cfg, name), expand(readAsset(ctx, "txhome/config/" + name)), 0600);
            writeText(new File(PREFIX, "etc/profile.d/tx-home.sh"), expand(readAsset(ctx, "txhome/profile/tx-home.sh")), 0600);

            // 4) loader do servidor X (somente leitura: Android 14+ exige dex nao gravavel)
            File loader = new File(PREFIX, "libexec/termux-x11/loader.apk");
            loader.getParentFile().mkdirs();
            if (loader.exists()) loader.delete();
            copyAsset(ctx, "txhome/libexec/loader.apk", loader);
            Os.chmod(loader.getAbsolutePath(), 0400);

            // 5) binario do termux-api para a ABI do aparelho
            String abi = pickAbi(ctx);
            if (abi == null) throw new IOException("nenhuma ABI suportada nos assets");
            File api = new File(PREFIX, "libexec/termux-api");
            api.getParentFile().mkdirs();
            if (api.exists()) api.delete();
            copyAsset(ctx, "txhome/native/" + abi + "/termux-api", api);
            Os.chmod(api.getAbsolutePath(), 0700);

            // 6) txd (daemon Rust): opcional, so existe se o build conseguiu compila-lo
            installTxd(ctx, bin);
            installTxprobe(ctx, bin);

            new File(PREFIX, "tmp").mkdirs();
            writeText(stampFile, stamp, 0600);
            Logger.logInfo(LOG_TAG, "tx-home instalado (abi=" + abi + ")");
            return true;
        } catch (Throwable t) {
            Logger.logStackTraceWithMessage(LOG_TAG, "falha ao instalar tx-home", t);
            return false;
        }
    }

    /** Instala a sonda de GPU (txprobe) em $PREFIX/bin; opcional, nunca derruba a instalacao. */
    private static void installTxprobe(Context ctx, File bin) {
        try {
            String abi = pickAbi(ctx);
            File probe = new File(bin, "txprobe");
            if (probe.exists()) probe.delete();
            copyAsset(ctx, "txhome/native/" + abi + "/txprobe", probe);
            Os.chmod(probe.getAbsolutePath(), 0700);
        } catch (Throwable t) {
            Logger.logStackTraceWithMessage(LOG_TAG, "falha ao instalar o txprobe (seguindo sem ele)", t);
        }
    }

    /** Copia o binario do txd da ABI do aparelho para $PREFIX/bin/txd (se vier no APK). */
    private static void installTxd(Context ctx, File bin) {
        try {
            String[] have = ctx.getAssets().list("txhome/rust");
            if (have == null) return;
            for (String abi : Build.SUPPORTED_ABIS) {
                for (String h : have) {
                    if (!h.equals(abi)) continue;
                    File txd = new File(bin, "txd");
                    if (txd.exists()) txd.delete(); // evita "text file busy" se estiver rodando
                    copyAsset(ctx, "txhome/rust/" + abi + "/txd", txd);
                    Os.chmod(txd.getAbsolutePath(), 0700);
                    return;
                }
            }
        } catch (Throwable t) {
            Logger.logStackTraceWithMessage(LOG_TAG, "falha ao instalar o txd (seguindo sem ele)", t);
        }
    }

    private static String pickAbi(Context ctx) throws IOException {
        String[] have = ctx.getAssets().list("txhome/native");
        for (String abi : Build.SUPPORTED_ABIS)
            for (String h : have) if (h.equals(abi)) return abi;
        return null;
    }

    private static String expand(String s) {
        return s.replace("@TERMUX_PREFIX@", PREFIX)
                .replace("@TERMUX__PREFIX@", PREFIX)
                .replace("@PREFIX@", PREFIX)
                .replace("@TERMUX_ENV__S_TERMUX_API@", "TERMUX_API__")
                .replace("@TERMUX_ENV__S_TERMUX@", "TERMUX__")
                .replace("@TERMUX_API_PKG__VERSION@", API_VERSION)
                .replace("@EMBEDDED_APPLICATION_ID@", PKG)
                .replace("@APPLICATION_ID@", PKG);
    }

    private static String readAsset(Context ctx, String path) throws IOException {
        try (InputStream in = ctx.getAssets().open(path)) {
            return new String(readAll(in), StandardCharsets.UTF_8);
        }
    }

    private static String readText(File f) throws IOException {
        try (InputStream in = new java.io.FileInputStream(f)) {
            return new String(readAll(in), StandardCharsets.UTF_8);
        }
    }

    private static byte[] readAll(InputStream in) throws IOException {
        ByteArrayOutputStream bo = new ByteArrayOutputStream();
        byte[] buf = new byte[16384];
        int n;
        while ((n = in.read(buf)) > 0) bo.write(buf, 0, n);
        return bo.toByteArray();
    }

    private static void writeText(File f, String text, int mode) throws Exception {
        File dir = f.getParentFile();
        if (dir != null) dir.mkdirs();
        if (f.exists()) f.delete();
        try (FileOutputStream out = new FileOutputStream(f)) {
            out.write(text.getBytes(StandardCharsets.UTF_8));
        }
        Os.chmod(f.getAbsolutePath(), mode);
    }

    private static void copyAsset(Context ctx, String asset, File dest) throws IOException {
        try (InputStream in = ctx.getAssets().open(asset); FileOutputStream out = new FileOutputStream(dest)) {
            byte[] buf = new byte[65536];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
        }
    }
}
