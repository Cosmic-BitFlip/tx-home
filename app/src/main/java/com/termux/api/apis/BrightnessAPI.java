package com.termux.api.apis;

import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.provider.Settings;

import com.termux.api.TermuxApiReceiver;
import com.termux.api.util.ResultReturner;
import com.termux.shared.logger.Logger;

public class BrightnessAPI {

    private static final String LOG_TAG = "BrightnessAPI";

    public static void onReceive(final TermuxApiReceiver receiver, final Context context, final Intent intent) {
        Logger.logDebug(LOG_TAG, "onReceive");

        final ContentResolver contentResolver = context.getContentResolver();

        if (intent.getBooleanExtra("get", false)) {
            // Le o brilho atual (0-255) para o brightnessctl do sxmo.
            ResultReturner.returnData(receiver, intent, new ResultReturner.ResultWriter() {
                @Override
                public void writeResult(java.io.PrintWriter out) {
                    int cur = Settings.System.getInt(contentResolver, Settings.System.SCREEN_BRIGHTNESS, 128);
                    out.println(Math.max(0, Math.min(255, cur)));
                }
            });
            return;
        }

        if (!Settings.System.canWrite(context)) {
            // Sem a permissao "Modificar configuracoes do sistema" o putInt lanca SecurityException.
            Logger.logError(LOG_TAG, "WRITE_SETTINGS nao concedida: ative \"Modificar configuracoes do sistema\" para o app");
            ResultReturner.noteDone(receiver, intent);
            return;
        }

        if (intent.hasExtra("auto")) {
            boolean auto = intent.getBooleanExtra("auto", false);
            Settings.System.putInt(contentResolver, Settings.System.SCREEN_BRIGHTNESS_MODE, auto?Settings.System.SCREEN_BRIGHTNESS_MODE_AUTOMATIC:Settings.System.SCREEN_BRIGHTNESS_MODE_MANUAL);
        }

        // So altera o brilho quando ele foi informado ("termux-brightness auto" nao deve zerar a tela).
        if (intent.hasExtra("brightness")) {
            int brightness = Math.max(0, Math.min(255, intent.getIntExtra("brightness", 0)));
            Settings.System.putInt(contentResolver, Settings.System.SCREEN_BRIGHTNESS, brightness);
        }
        ResultReturner.noteDone(receiver, intent);
    }
}
