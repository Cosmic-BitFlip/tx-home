package com.termux.app;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;

import com.termux.shared.logger.Logger;
import com.termux.shared.termux.TermuxConstants;
import com.termux.shared.termux.TermuxConstants.TERMUX_APP.TERMUX_SERVICE;

import java.io.File;

/**
 * Home do aparelho. Sem UI propria:
 *  - sem bootstrap ou sem setup feito: abre o terminal (o profile.d roda tx-home-setup);
 *  - caso contrario: sincroniza os .desktop, roda ~/.tx-start.sh e abre o X11.
 */
public class HomeActivity extends Activity {

    private static final String LOG_TAG = "HomeActivity";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        boolean ready = TxHomeInstaller.isBootstrapInstalled() && TxHomeInstaller.install(this)
                && new File(TermuxConstants.TERMUX_HOME_DIR_PATH, ".tx-home/setup-done").exists();

        if (!ready) {
            startActivity(new Intent(this, TermuxActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
        } else {
            DesktopSync.syncAsync(getApplicationContext());
            runStartScript();
            startActivity(new Intent(this, com.termux.x11.MainActivity.class)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT));
        }
        finish();
    }

    /** bash -c '. ~/.tx-start.sh' em segundo plano. */
    private void runStartScript() {
        try {
            Uri exe = new Uri.Builder().scheme(TERMUX_SERVICE.URI_SCHEME_SERVICE_EXECUTE)
                    .path(TermuxConstants.TERMUX_BIN_PREFIX_DIR_PATH + "/bash").build();
            Intent i = new Intent(TERMUX_SERVICE.ACTION_SERVICE_EXECUTE, exe);
            i.setClass(this, TermuxService.class);
            i.putExtra(TERMUX_SERVICE.EXTRA_ARGUMENTS, new String[]{"-c", ". \"$HOME/.tx-start.sh\""});
            i.putExtra(TERMUX_SERVICE.EXTRA_BACKGROUND, true);
            i.putExtra(TERMUX_SERVICE.EXTRA_WORKDIR, TermuxConstants.TERMUX_HOME_DIR_PATH);
            i.putExtra(TERMUX_SERVICE.EXTRA_COMMAND_LABEL, "tx-start");
            if (Build.VERSION.SDK_INT >= 26) startForegroundService(i); else startService(i);
        } catch (Exception e) {
            Logger.logStackTraceWithMessage(LOG_TAG, "falha ao rodar .tx-start.sh", e);
        }
    }
}
