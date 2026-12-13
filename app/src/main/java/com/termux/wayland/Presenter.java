package com.termux.wayland;

import android.view.Surface;

/** Ponte para libtxwl.so: recebe quadros do compositor Wayland e apresenta na Surface. */
final class Presenter {
    static {
        System.loadLibrary("txwl");
    }

    private Presenter() { }

    /** Abre o socket e passa a apresentar os quadros recebidos na surface (w x h pixels). */
    static native boolean start(Surface surface, String socketPath, int w, int h);

    static native void stop();
}
