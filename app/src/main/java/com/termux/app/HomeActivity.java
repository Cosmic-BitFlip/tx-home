package com.termux.app;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;

import com.termux.shared.termux.TermuxConstants;

import java.io.File;

/**
 * Home do aparelho. Sem UI propria:
 *  - sem bootstrap ou sem setup feito: abre o terminal (o profile.d roda tx-home-setup);
 *  - caso contrario: pede ao TxService (dono do X) que garanta o desktop de pe e traz o X11 pra frente.
 */
public class HomeActivity extends Activity {

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        boolean ready = TxHomeInstaller.isBootstrapInstalled()
                && new File(TermuxConstants.TERMUX_HOME_DIR_PATH, ".tx-home/setup-done").exists();

        if (!ready) {
            startActivity(new Intent(this, TermuxActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
        } else {
            startTxService();
            startActivity(new Intent(this, com.termux.x11.MainActivity.class)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT));
        }
        finish();
    }

    /** Idempotente: se o servico ja esta rodando, so confirma que o desktop esta de pe. */
    private void startTxService() {
        TxService.start(this, true);
    }
}
