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

    /** Solta a surface; o socket e o cliente continuam vivos. */
    static native void stop();

    /** acao: 0 down, 1 up, 2 move. */
    static native void touch(int action, int id, int x, int y);

    /** tecla: down 1/0, keyCode do Android, metaState. */
    static native void key(int down, int code, int meta);

    static native void raw(int type, int a, int b);

    static native int frames();

    static native void mkfifo(String path);

    static native void bridge(String fifo, String lines);
}
