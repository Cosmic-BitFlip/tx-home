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
 *   app -> cliente   TOUCH  {magic, 3, acao | id<<8, x | y<<16}  acao: 0 down, 1 up, 2 move
 *   cliente -> app   FRAME  {magic, 2, slot, tem_fence}   com o fence fd em SCM_RIGHTS
 */
#include <android/log.h>
#include <android/native_window_jni.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <jni.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <unistd.h>

#define TAG "txwl"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

#define MAGIC 0x31575854u /* "TXW1" */
#define MAXBUF 8
enum { M_HELLO = 0, M_BUFFER = 1, M_FRAME = 2, M_TOUCH = 3, M_KEY = 4 };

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
    void (*ab_describe)(void *, void *);
    int (*ab_recv)(int, void **);
    void (*ab_release)(void *);
} A;

static struct {
    ANativeWindow *win;
    void *sc;
    void *bufs[MAXBUF];
    int bw[MAXBUF], bh[MAXBUF]; /* tamanho real de cada buffer (AHardwareBuffer_describe) */
    int w, h, shown, running, cli, last;
    int pending, dropped; /* depois de uma rotacao: ainda sem quadro do tamanho novo */
    long long t0;
    unsigned frames;
    char path[108];
} S = {.cli = -1, .last = -1};

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

/* protege sc, win, w, h e cli (thread da UI x thread do socket) */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;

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
    L(ab_describe, "AHardwareBuffer_describe");
    L(ab_recv, "AHardwareBuffer_recvHandleFromUnixSocket");
    L(ab_release, "AHardwareBuffer_release");
#undef L
    ok = A.sc_create && A.sc_release && A.tx_create && A.tx_delete && A.tx_apply && A.tx_buffer
         && A.ab_describe && A.ab_recv && A.ab_release;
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

/* chamar com mu travado. Devolve 1 se o quadro foi apresentado.
 * Buffer de tamanho diferente da surface (compositor ainda no tamanho antigo apos girar) e
 * descartado: a tela fica no ultimo quadro valido (ou vazia, se a surface e nova). */
static int present(int slot, int fence) {
    void *t = S.sc ? A.tx_create() : NULL;
    if (!t) { /* app em segundo plano: descarta o quadro, mas mantem a conexao */
        if (fence >= 0) close(fence);
        return 0;
    }
    if (S.bw[slot] != S.w || S.bh[slot] != S.h) {
        if (!S.dropped++) LOGI("rot: descartando quadros %dx%d (surface %dx%d)", S.bw[slot], S.bh[slot], S.w, S.h);
        if (fence >= 0) close(fence);
        A.tx_delete(t);
        return 0;
    }
    if (S.pending) {
        LOGI("rot: primeiro quadro %dx%d apresentado %lld ms apos surfaceChanged (%d descartados)", S.w, S.h,
             now_ms() - S.t0, S.dropped);
        S.pending = 0;
    }
    if (!S.shown && A.tx_visible) {
        A.tx_visible(t, S.sc, 1);
        S.shown = 1;
    }
    A.tx_buffer(t, S.sc, S.bufs[slot], fence); /* o framework passa a ser dono do fence fd */
    A.tx_apply(t);
    A.tx_delete(t);
    return 1;
}

static void release_bufs(void) {
    for (int i = 0; i < MAXBUF; i++)
        if (S.bufs[i]) {
            A.ab_release(S.bufs[i]);
            S.bufs[i] = NULL;
        }
}

static void session(int c) {
    pthread_mutex_lock(&mu);
    Msg hello = {MAGIC, M_HELLO, (uint32_t)S.w, (uint32_t)S.h};
    int ok = send(c, &hello, sizeof hello, MSG_NOSIGNAL) == (ssize_t)sizeof hello;
    if (ok) S.cli = c;
    pthread_mutex_unlock(&mu);
    if (!ok) return;
    LOGI("cliente conectado (%ux%u)", hello.a, hello.b);
    for (;;) {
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
            pthread_mutex_lock(&mu);
            if (S.bufs[m.a]) A.ab_release(S.bufs[m.a]);
            S.bufs[m.a] = ab;
            struct { uint32_t w, h, l, f; uint64_t u; uint32_t st, r0; uint64_t r1; } d = {0};
            A.ab_describe(ab, &d);
            S.bw[m.a] = (int)d.w;
            S.bh[m.a] = (int)d.h;
            if (S.last == (int)m.a) S.last = -1;
            pthread_mutex_unlock(&mu);
        } else if (m.type == M_FRAME && m.a < MAXBUF && S.bufs[m.a]) {
            int f = m.b ? fence : -1;
            if (!m.b && fence >= 0) close(fence);
            pthread_mutex_lock(&mu);
            if (present((int)m.a, f)) {
                S.last = (int)m.a;
                S.frames++;
            }
            pthread_mutex_unlock(&mu);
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
        pthread_mutex_lock(&mu);
        S.running = 0;
        pthread_mutex_unlock(&mu);
        return NULL;
    }
    LOGI("ouvindo em %s", S.path);
    for (;;) { /* vive enquanto o processo do app viver */
        int c = accept(srv, NULL, NULL);
        if (c < 0) {
            usleep(100000);
            continue;
        }
        session(c);
        pthread_mutex_lock(&mu);
        S.cli = -1;
        S.last = -1; /* buffers mudam sob o mesmo lock que o re-present usa */
        release_bufs();
        pthread_mutex_unlock(&mu);
        close(c);
    }
}

/* solta so a tela; socket, cliente e buffers continuam. Chamar com mu travado */
static void detach(void) {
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
    if (!load_api()) return JNI_FALSE;
    const char *p = (*env)->GetStringUTFChars(env, path, NULL);
    if (!p) return JNI_FALSE;
    pthread_mutex_lock(&mu);
    detach();
    int ok = 0;
    S.win = ANativeWindow_fromSurface(env, surface);
    if (S.win) S.sc = A.sc_create(S.win, "txwl");
    if (S.sc) {
        /* tamanho mudou: derruba o cliente pra ele realocar os buffers */
        int changed = w != S.w || h != S.h;
        if (changed) {
            if (S.cli >= 0) shutdown(S.cli, SHUT_RDWR);
            S.last = -1; /* quadro antigo nunca volta a tela */
            S.pending = 1;
            S.dropped = 0;
            S.t0 = now_ms();
        }
        S.w = w;
        S.h = h;
        S.shown = 0;
        ok = 1;
        /* P1: surface nova (mesmo tamanho) mostra ja o ultimo quadro, sem esperar damage */
        if (!changed && S.last >= 0 && S.bufs[S.last]) present(S.last, -1);
        if (!S.running) {
            pthread_t th;
            strncpy(S.path, p, sizeof S.path - 1);
            ok = S.running = pthread_create(&th, NULL, run, NULL) == 0;
            if (ok) pthread_detach(th);
        }
    } else {
        LOGE("ASurfaceControl_createFromWindow falhou");
        detach();
    }
    pthread_mutex_unlock(&mu);
    (*env)->ReleaseStringUTFChars(env, path, p);
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_com_termux_wayland_Presenter_stop(JNIEnv *env, jclass cls) {
    (void)env;
    (void)cls;
    pthread_mutex_lock(&mu);
    detach();
    pthread_mutex_unlock(&mu);
}

JNIEXPORT void JNICALL Java_com_termux_wayland_Presenter_touch(JNIEnv *env, jclass cls, jint action, jint id,
                                                               jint x, jint y) {
    (void)env;
    (void)cls;
    Msg m = {MAGIC, M_TOUCH, (uint32_t)action | ((uint32_t)id << 8), (uint32_t)x | ((uint32_t)y << 16)};
    pthread_mutex_lock(&mu);
    if (S.cli >= 0) send(S.cli, &m, sizeof m, MSG_NOSIGNAL | MSG_DONTWAIT);
    pthread_mutex_unlock(&mu);
}

JNIEXPORT void JNICALL Java_com_termux_wayland_Presenter_key(JNIEnv *env, jclass cls, jint down, jint code, jint meta) {
    (void)env;
    (void)cls;
    Msg m = {MAGIC, M_KEY, ((uint32_t)code & 0xffff) | ((uint32_t)(down ? 1 : 0) << 16), (uint32_t)meta};
    pthread_mutex_lock(&mu);
    if (S.cli >= 0) send(S.cli, &m, sizeof m, MSG_NOSIGNAL | MSG_DONTWAIT);
    pthread_mutex_unlock(&mu);
}

/* mensagem crua ao compositor (teclas evdev e scroll, tratadas pelo libtxshim) */
JNIEXPORT void JNICALL Java_com_termux_wayland_Presenter_raw(JNIEnv *env, jclass cls, jint type, jint a, jint b) {
    (void)env;
    (void)cls;
    Msg m = {MAGIC, (uint32_t)type, (uint32_t)a, (uint32_t)b};
    pthread_mutex_lock(&mu);
    if (S.cli >= 0) send(S.cli, &m, sizeof m, MSG_NOSIGNAL | MSG_DONTWAIT);
    pthread_mutex_unlock(&mu);
}

JNIEXPORT jint JNICALL Java_com_termux_wayland_Presenter_frames(JNIEnv *env, jclass cls) {
    (void)env;
    (void)cls;
    return (jint)S.frames;
}

JNIEXPORT void JNICALL Java_com_termux_wayland_Presenter_mkfifo(JNIEnv *env, jclass cls, jstring path) {
    (void)cls;
    const char *p = (*env)->GetStringUTFChars(env, path, NULL);
    if (!p) return;
    mkfifo(p, 0600);
    (*env)->ReleaseStringUTFChars(env, path, p);
}

/* P8: nunca bloqueia; sem leitor (ENXIO) ou fila cheia, descarta */
JNIEXPORT void JNICALL Java_com_termux_wayland_Presenter_bridge(JNIEnv *env, jclass cls, jstring path, jstring text) {
    (void)cls;
    const char *p = (*env)->GetStringUTFChars(env, path, NULL);
    const char *t = (*env)->GetStringUTFChars(env, text, NULL);
    if (p && t) {
        int fd = open(p, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) {
            ssize_t n = write(fd, t, strlen(t));
            (void)n;
            close(fd);
        }
    }
    if (t) (*env)->ReleaseStringUTFChars(env, text, t);
    if (p) (*env)->ReleaseStringUTFChars(env, path, p);
}
