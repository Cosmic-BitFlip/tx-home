/*
 * txwl.c: apresentador Wayland do tx-home (fase 1).
 *
 * O app escuta um socket unix em $PREFIX/tmp/txwl.sock. O compositor (ou o txwl-send de teste)
 * conecta e manda AHardwareBuffers + fence de aquisicao; aqui cada quadro vira uma
 * ASurfaceTransaction na SurfaceView. As APIs de ASurfaceControl (API 29+) e AHardwareBuffer
 * (API 26+) sao resolvidas com dlsym, entao o app continua instalando no minSdk 24.
 *
 * Protocolo (16 bytes por mensagem, little endian):
 *   app -> cliente   HELLO  {magic, 0, largura, altura}
 *   cliente -> app   BUFFER {magic, 1, slot, 0}   seguido do handle do AHardwareBuffer
 *   cliente -> app   FRAME  {magic, 2, slot, tem_fence}   com o fence fd em SCM_RIGHTS
 */
#include <android/log.h>
#include <android/native_window_jni.h>
#include <dlfcn.h>
#include <errno.h>
#include <jni.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <unistd.h>

#define TAG "txwl"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

#define MAGIC 0x31575854u /* "TXW1" */
#define MAXBUF 8
enum { M_HELLO = 0, M_BUFFER = 1, M_FRAME = 2 };

typedef struct {
    uint32_t magic, type, a, b;
} Msg;

static struct {
    void *(*sc_create)(ANativeWindow *, const char *);
    void (*sc_release)(void *);
    void *(*tx_create)(void);
    void (*tx_delete)(void *);
    void (*tx_apply)(void *);
    void (*tx_buffer)(void *, void *, void *, int);
    void (*tx_visible)(void *, void *, int8_t);
    int (*ab_recv)(int, void **);
    void (*ab_release)(void *);
} A;

static struct {
    ANativeWindow *win;
    void *sc;
    void *bufs[MAXBUF];
    int w, h, shown, running;
    char path[108];
    pthread_t th;
    volatile int stop;
} S;

static int load_api(void) {
    static int tried, ok;
    if (tried) return ok;
    tried = 1;
    void *h = dlopen("libandroid.so", RTLD_NOW);
    if (!h) {
        LOGE("dlopen libandroid.so: %s", dlerror());
        return 0;
    }
#define L(f, n) *(void **)(&A.f) = dlsym(h, n)
    L(sc_create, "ASurfaceControl_createFromWindow");
    L(sc_release, "ASurfaceControl_release");
    L(tx_create, "ASurfaceTransaction_create");
    L(tx_delete, "ASurfaceTransaction_delete");
    L(tx_apply, "ASurfaceTransaction_apply");
    L(tx_buffer, "ASurfaceTransaction_setBuffer");
    L(tx_visible, "ASurfaceTransaction_setVisibility");
    L(ab_recv, "AHardwareBuffer_recvHandleFromUnixSocket");
    L(ab_release, "AHardwareBuffer_release");
#undef L
    ok = A.sc_create && A.sc_release && A.tx_create && A.tx_delete && A.tx_apply && A.tx_buffer
         && A.ab_recv && A.ab_release;
    if (!ok) LOGE("faltam funcoes de ASurfaceControl/AHardwareBuffer (precisa de Android 10+)");
    return ok;
}

static int recv_msg(int fd, Msg *m, int *fence) {
    union {
        char buf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } cu;
    struct iovec iov = {m, sizeof *m};
    struct msghdr mh;
    memset(&mh, 0, sizeof mh);
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    mh.msg_control = cu.buf;
    mh.msg_controllen = sizeof cu.buf;
    *fence = -1;
    ssize_t n;
    do {
        n = recvmsg(fd, &mh, 0);
    } while (n < 0 && errno == EINTR);
    if (n != (ssize_t)sizeof *m) return -1;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) memcpy(fence, CMSG_DATA(c), sizeof(int));
    return 0;
}

static void present(int slot, int fence) {
    void *t = A.tx_create();
    if (!t) {
        if (fence >= 0) close(fence);
        return;
    }
    if (!S.shown && A.tx_visible) {
        A.tx_visible(t, S.sc, 1);
        S.shown = 1;
    }
    A.tx_buffer(t, S.sc, S.bufs[slot], fence); /* o framework passa a ser dono do fence fd */
    A.tx_apply(t);
    A.tx_delete(t);
}

static void release_bufs(void) {
    for (int i = 0; i < MAXBUF; i++)
        if (S.bufs[i]) {
            A.ab_release(S.bufs[i]);
            S.bufs[i] = NULL;
        }
}

static void session(int c) {
    Msg hello = {MAGIC, M_HELLO, (uint32_t)S.w, (uint32_t)S.h};
    if (send(c, &hello, sizeof hello, MSG_NOSIGNAL) != (ssize_t)sizeof hello) return;
    LOGI("cliente conectado (%dx%d)", S.w, S.h);
    while (!S.stop) {
        struct pollfd p = {c, POLLIN, 0};
        int r = poll(&p, 1, 200);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) break;
        if (r == 0) continue;
        Msg m;
        int fence;
        if (recv_msg(c, &m, &fence) < 0) break;
        if (m.magic != MAGIC) {
            if (fence >= 0) close(fence);
            break;
        }
        if (m.type == M_BUFFER && m.a < MAXBUF) {
            void *ab = NULL;
            if (fence >= 0) close(fence);
            if (A.ab_recv(c, &ab) != 0 || !ab) {
                LOGE("falha ao receber o AHardwareBuffer");
                break;
            }
            if (S.bufs[m.a]) A.ab_release(S.bufs[m.a]);
            S.bufs[m.a] = ab;
        } else if (m.type == M_FRAME && m.a < MAXBUF && S.bufs[m.a]) {
            int f = m.b ? fence : -1;
            if (!m.b && fence >= 0) close(fence);
            present((int)m.a, f);
        } else if (fence >= 0) {
            close(fence);
        }
    }
    LOGI("cliente desconectado");
}

static void *run(void *arg) {
    (void)arg;
    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, S.path, sizeof sa.sun_path - 1);
    unlink(S.path);
    if (srv < 0 || bind(srv, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(srv, 1) < 0) {
        LOGE("socket %s: %s", S.path, strerror(errno));
        if (srv >= 0) close(srv);
        return NULL;
    }
    LOGI("ouvindo em %s", S.path);
    while (!S.stop) {
        struct pollfd p = {srv, POLLIN, 0};
        if (poll(&p, 1, 200) <= 0) continue;
        int c = accept(srv, NULL, NULL);
        if (c < 0) continue;
        session(c);
        close(c);
        release_bufs();
    }
    close(srv);
    unlink(S.path);
    return NULL;
}

static void do_stop(void) {
    if (S.running) {
        S.stop = 1;
        pthread_join(S.th, NULL);
        S.running = 0;
    }
    release_bufs();
    if (S.sc) {
        A.sc_release(S.sc);
        S.sc = NULL;
    }
    if (S.win) {
        ANativeWindow_release(S.win);
        S.win = NULL;
    }
}

JNIEXPORT jboolean JNICALL Java_com_termux_wayland_Presenter_start(JNIEnv *env, jclass cls, jobject surface,
                                                                   jstring path, jint w, jint h) {
    (void)cls;
    do_stop();
    if (!load_api()) return JNI_FALSE;
    S.win = ANativeWindow_fromSurface(env, surface);
    if (!S.win) return JNI_FALSE;
    S.sc = A.sc_create(S.win, "txwl");
    if (!S.sc) {
        LOGE("ASurfaceControl_createFromWindow falhou");
        do_stop();
        return JNI_FALSE;
    }
    const char *p = (*env)->GetStringUTFChars(env, path, NULL);
    if (!p) {
        do_stop();
        return JNI_FALSE;
    }
    strncpy(S.path, p, sizeof S.path - 1);
    S.path[sizeof S.path - 1] = 0;
    (*env)->ReleaseStringUTFChars(env, path, p);
    S.w = w;
    S.h = h;
    S.shown = 0;
    S.stop = 0;
    if (pthread_create(&S.th, NULL, run, NULL) != 0) {
        do_stop();
        return JNI_FALSE;
    }
    S.running = 1;
    return JNI_TRUE;
}

JNIEXPORT void JNICALL Java_com_termux_wayland_Presenter_stop(JNIEnv *env, jclass cls) {
    (void)env;
    (void)cls;
    do_stop();
}
