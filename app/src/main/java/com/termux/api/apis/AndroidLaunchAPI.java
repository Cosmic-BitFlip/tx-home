package com.termux.api.apis;

import android.content.Context;
import android.content.Intent;

import com.termux.api.TermuxApiReceiver;
import com.termux.api.util.ResultReturner;
import com.termux.shared.logger.Logger;

import java.io.PrintWriter;

/** Abre um app Android pelo nome do pacote. Usado pelo comando android-launch e pelos .desktop. */
public class AndroidLaunchAPI {

    private static final String LOG_TAG = "AndroidLaunchAPI";

    public static void onReceive(TermuxApiReceiver apiReceiver, Context context, Intent intent) {
        final String pkg = intent.getStringExtra("package");
        ResultReturner.returnData(apiReceiver, intent, new ResultReturner.ResultWriter() {
            @Override
            public void writeResult(PrintWriter out) {
                if (pkg == null || pkg.isEmpty()) {
                    out.println("android-launch: pacote nao informado");
                    return;
                }
                Intent launch = context.getPackageManager().getLaunchIntentForPackage(pkg);
                if (launch == null) {
                    out.println("android-launch: sem atividade de entrada para " + pkg);
                    return;
                }
                launch.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                try {
                    context.startActivity(launch);
                } catch (Exception e) {
                    Logger.logStackTraceWithMessage(LOG_TAG, "startActivity falhou", e);
                    out.println("android-launch: falhou: " + e.getMessage());
                }
            }
        });
    }
}
