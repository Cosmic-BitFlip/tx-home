package com.termux.app;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;

import com.termux.shared.termux.TermuxConstants;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;

/**
 * Home do aparelho. Sem UI propria:
 *  - sem bootstrap ou sem setup feito: abre o terminal (o profile.d roda tx-home-setup);
 *  - caso contrario: pede ao TxService que garanta o desktop. No Wayland, o TxService
 *    também inicia e vigia o mango (evita tela preta após reboot).
 *  - com "wayland" em ~/.tx-home/session: abre a tela Wayland (WaylandActivity) e o TxService
 *    cuida da ponte e do txd, sem subir o X. Sem o arquivo (ou com "x11") nada muda.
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
            boolean wayland = isWaylandSession();
            TxService.start(this, true);
            Class<?> screen = wayland ? com.termux.wayland.WaylandActivity.class : com.termux.x11.MainActivity.class;
            startActivity(new Intent(this, screen)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT));
        }
        finish();
    }

    /** Sessao escolhida em ~/.tx-home/session: "wayland" ou (padrao) "x11". */
    static boolean isWaylandSession() {
        File f = new File(TermuxConstants.TERMUX_HOME_DIR_PATH, ".tx-home/session");
        try (BufferedReader r = new BufferedReader(new FileReader(f))) {
            String line = r.readLine();
            return line != null && line.trim().equals("wayland");
        } catch (Exception e) {
            return false;
        }
    }
}
