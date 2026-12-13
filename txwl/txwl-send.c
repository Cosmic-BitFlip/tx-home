/*
 * txwl-send: remetente de teste do modo Wayland do tx-home (roda no Termux).
 * Conecta no app (socket $TMPDIR/txwl.sock), aloca 3 AHardwareBuffers, desenha uma animacao com a
 * GPU (Mali, EGL do Android) e manda cada quadro com o fence nativo. Uma barra branca varre a tela
 * em velocidade constante: se ela anda lisa, o caminho GPU -> app esta bom.
 *
 * Compilar:  clang txwl-send.c -o txwl-send
 * Rodar:     env -u LD_LIBRARY_PATH ./txwl-send     (com o app aberto em modo wayland)
 */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <dlfcn.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define MAGIC 0x31575854u
#define NBUF 3
typedef struct { uint32_t magic, type, a, b; } Msg;
typedef struct { uint32_t width, height, layers, format; uint64_t usage; uint32_t stride, rfu0; uint64_t rfu1; } Desc;

#define GLF X(glGenTextures) X(glBindTexture) X(glGenFramebuffers) X(glBindFramebuffer) \
  X(glFramebufferTexture2D) X(glCheckFramebufferStatus) X(glViewport) X(glCreateShader) X(glShaderSource) \
  X(glCompileShader) X(glCreateProgram) X(glAttachShader) X(glLinkProgram) X(glUseProgram) \
  X(glGetAttribLocation) X(glGetUniformLocation) X(glUniform1f) X(glUniform2f) X(glEnableVertexAttribArray) \
  X(glVertexAttribPointer) X(glDrawArrays) X(glFlush) X(glGetError)
#define X(n) static typeof(&n) n##_;
GLF
#undef X

static void die(const char *m) { printf("ERRO: %s\n", m); _exit(1); }

static int send_frame(int s, int slot, int fence) {
    Msg m = {MAGIC, 2, (uint32_t)slot, fence >= 0};
    union { char b[CMSG_SPACE(sizeof(int))]; struct cmsghdr a; } cu;
    struct iovec iov = {&m, sizeof m};
    struct msghdr mh;
    memset(&mh, 0, sizeof mh);
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    if (fence >= 0) {
        mh.msg_control = cu.b;
        mh.msg_controllen = sizeof cu.b;
        struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fence, sizeof(int));
    }
    return sendmsg(s, &mh, MSG_NOSIGNAL) == (ssize_t)sizeof m ? 0 : -1;
}

int main(void) {
    setvbuf(stdout, 0, _IONBF, 0);
    signal(SIGPIPE, SIG_IGN);
    void *e = dlopen("/system/lib64/libEGL.so", RTLD_NOW);
    void *nw = dlopen("/system/lib64/libnativewindow.so", RTLD_NOW);
    if (!e || !nw) die("dlopen libEGL/libnativewindow");
    typeof(&eglGetProcAddress) gpa = dlsym(e, "eglGetProcAddress");
    typeof(&eglGetDisplay) getd = dlsym(e, "eglGetDisplay");
    typeof(&eglInitialize) init = dlsym(e, "eglInitialize");
    typeof(&eglChooseConfig) choose = dlsym(e, "eglChooseConfig");
    typeof(&eglCreatePbufferSurface) cps = dlsym(e, "eglCreatePbufferSurface");
    typeof(&eglCreateContext) cctx = dlsym(e, "eglCreateContext");
    typeof(&eglMakeCurrent) mk = dlsym(e, "eglMakeCurrent");
    int (*ah_alloc)(const Desc *, void **) = dlsym(nw, "AHardwareBuffer_allocate");
    int (*ah_send)(void *, int) = dlsym(nw, "AHardwareBuffer_sendHandleToUnixSocket");
    if (!gpa || !getd || !init || !choose || !cps || !cctx || !mk || !ah_alloc || !ah_send) die("simbolos");

    const char *tmp = getenv("TMPDIR");
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s/txwl.sock", tmp ? tmp : "/data/data/com.termux/files/usr/tmp");
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (connect(s, (struct sockaddr *)&sa, sizeof sa) < 0) die("nao conectou: abra o app em modo wayland");
    Msg h;
    if (recv(s, &h, sizeof h, MSG_WAITALL) != (ssize_t)sizeof h || h.magic != MAGIC || h.type != 0) die("hello invalido");
    int W = (int)h.a, H = (int)h.b;
    printf("app pediu %dx%d\n", W, H);

    EGLDisplay d = getd(EGL_DEFAULT_DISPLAY);
    EGLint M, m;
    if (!init(d, &M, &m)) die("eglInitialize");
    EGLint ca[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE};
    EGLConfig c;
    EGLint n;
    choose(d, ca, &c, 1, &n);
    EGLint pa[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    EGLSurface sf = cps(d, c, pa);
    EGLint xa[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLContext x = cctx(d, c, EGL_NO_CONTEXT, xa);
    if (!mk(d, sf, sf, x)) die("eglMakeCurrent");
#define X(n) n##_ = (typeof(&n))gpa(#n);
    GLF
#undef X
    void *(*createImg)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLint *) = (void *)gpa("eglCreateImageKHR");
    EGLClientBuffer (*getCB)(const void *) = (void *)gpa("eglGetNativeClientBufferANDROID");
    void (*target)(GLenum, void *) = (void *)gpa("glEGLImageTargetTexture2DOES");
    void *(*csync)(EGLDisplay, EGLenum, const EGLint *) = (void *)gpa("eglCreateSyncKHR");
    EGLint (*dupfd)(EGLDisplay, void *) = (void *)gpa("eglDupNativeFenceFDANDROID");
    EGLBoolean (*dsync)(EGLDisplay, void *) = (void *)gpa("eglDestroySyncKHR");
    if (!createImg || !getCB || !target || !csync || !dupfd || !dsync) die("extensoes EGL");

    GLuint fbo[NBUF], tex[NBUF];
    for (int i = 0; i < NBUF; i++) {
        Desc ds = {(uint32_t)W, (uint32_t)H, 1, 1, 0x100ULL | 0x200ULL | 0x800ULL, 0, 0, 0}; /* sampled|framebuffer|overlay */
        void *ab = 0;
        if (ah_alloc(&ds, &ab) || !ab) die("AHardwareBuffer_allocate");
        EGLint ia[] = {0x30D2, EGL_TRUE, EGL_NONE};
        void *img = createImg(d, EGL_NO_CONTEXT, 0x3140, getCB(ab), ia);
        if (!img) die("eglCreateImageKHR");
        glGenTextures_(1, &tex[i]);
        glBindTexture_(GL_TEXTURE_2D, tex[i]);
        target(GL_TEXTURE_2D, img);
        glGenFramebuffers_(1, &fbo[i]);
        glBindFramebuffer_(GL_FRAMEBUFFER, fbo[i]);
        glFramebufferTexture2D_(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex[i], 0);
        if (glCheckFramebufferStatus_(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) die("FBO incompleto");
        Msg bm = {MAGIC, 1, (uint32_t)i, 0};
        if (send(s, &bm, sizeof bm, MSG_NOSIGNAL) != (ssize_t)sizeof bm || ah_send(ab, s)) die("enviar buffer");
    }

    const char *vs = "attribute vec2 p;void main(){gl_Position=vec4(p,0.,1.);}";
    const char *fs = "precision mediump float;uniform float t;uniform vec2 r;uniform vec2 d;"
                     "void main(){vec2 u=gl_FragCoord.xy/r;"
                     "float bar=smoothstep(.02,.0,abs(u.x-fract(t*.4)));"
                     "vec3 c=.5+.5*cos(t+u.xyx*vec3(3.,5.,7.)+vec3(0.,2.,4.));"
                     "float k=step(distance(gl_FragCoord.xy,d),60.);"
                     "gl_FragColor=vec4(mix(c,vec3(1.),max(bar,k)),1.);}";
    GLuint v = glCreateShader_(GL_VERTEX_SHADER), f = glCreateShader_(GL_FRAGMENT_SHADER), pr = glCreateProgram_();
    glShaderSource_(v, 1, &vs, 0);
    glCompileShader_(v);
    glShaderSource_(f, 1, &fs, 0);
    glCompileShader_(f);
    glAttachShader_(pr, v);
    glAttachShader_(pr, f);
    glLinkProgram_(pr);
    glUseProgram_(pr);
    float q[] = {-1, -1, 1, -1, -1, 1, 1, 1};
    GLint pl = glGetAttribLocation_(pr, "p"), tl = glGetUniformLocation_(pr, "t"), rl = glGetUniformLocation_(pr, "r");
    glEnableVertexAttribArray_(pl);
    glVertexAttribPointer_(pl, 2, GL_FLOAT, 0, 0, q);
    glUniform2f_(rl, (float)W, (float)H);
    GLint dl = glGetUniformLocation_(pr, "d");
    glUniform2f_(dl, -999.f, -999.f);

    const long period = 1000000000L / 60;
    struct timespec t0, next;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    next = t0;
    long frames = 0, last = 0;
    printf("enviando a 60 fps (Ctrl+C para parar)\n");
    for (;;) {
        int slot = (int)(frames % NBUF);
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        double t = (now.tv_sec - t0.tv_sec) + (now.tv_nsec - t0.tv_nsec) / 1e9;
        glBindFramebuffer_(GL_FRAMEBUFFER, fbo[slot]);
        glViewport_(0, 0, W, H);
        Msg in;
        while (recv(s, &in, sizeof in, MSG_DONTWAIT) == (ssize_t)sizeof in) {
            if (in.magic != MAGIC || in.type != 3) continue;
            unsigned act = in.a & 0xff, id = in.a >> 8, px = in.b & 0xffff, py = in.b >> 16;
            if (act != 2) printf("%s dedo %u em %u,%u\n", act ? "soltou" : "tocou", id, px, py);
            if (id == 0) glUniform2f_(dl, act == 1 ? -999.f : (float)px, act == 1 ? -999.f : (float)py);
        }
        glUniform1f_(tl, (float)t);
        glDrawArrays_(GL_TRIANGLE_STRIP, 0, 4);
        void *sy = csync(d, 0x3144, 0); /* EGL_SYNC_NATIVE_FENCE_ANDROID */
        glFlush_();
        int fd = sy ? dupfd(d, sy) : -1;
        if (sy) dsync(d, sy);
        int rc = send_frame(s, slot, fd);
        if (fd >= 0) close(fd);
        if (rc) { printf("app desconectou\n"); break; }
        frames++;
        if ((long)t > last) { last = (long)t; printf("%ld quadros enviados\n", frames); }
        next.tv_nsec += period;
        if (next.tv_nsec >= 1000000000L) { next.tv_nsec -= 1000000000L; next.tv_sec++; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, 0);
    }
    _exit(0); /* pula o desmonte do libEGL do Android, que aborta ao sair */
}
