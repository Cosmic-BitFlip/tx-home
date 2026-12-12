// txprobe - sonda de GPU, buffers e dispositivos do tx-home.
//
// Descobre o que o aparelho realmente oferece para rodar compositores Wayland
// nativos: EGL/GLES, Vulkan, AHardwareBuffer (gralloc), dmabuf, fences e os nos
// de /dev. Nao depende de nenhum cabecalho de GPU: tudo e carregado com dlopen e
// as declaracoes minimas estao aqui. Se algo faltar, o programa diz o que faltou.
//
// Uso:  txprobe              relatorio completo
//       txprobe > ~/txprobe.txt   para salvar e compartilhar

#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

#define VERSION "1"


// Tenta os caminhos absolutos do sistema primeiro (como o spike validado no aparelho) e so
// depois o nome simples, para nunca cair numa libEGL do Mesa do Termux por engano.
static void *open_lib(const char *name) {
    static const char *const dirs[] = {"/system/lib64/", "/system/lib/", "/vendor/lib64/",
                                       "/vendor/lib/", "", NULL};
    char path[160];
    for (int i = 0; dirs[i]; i++) {
        snprintf(path, sizeof path, "%s%s", dirs[i], name);
        void *h = dlopen(path, RTLD_NOW);
        if (h) return h;
    }
    return NULL;
}

// ------------------------------------------------------------------ saida

static const char *g_step = "init";

static void on_crash(int sig) {
    char buf[200];
    int n = snprintf(buf, sizeof buf, "\n[CRASH] sinal %d durante: %s\n", sig, g_step);
    if (n > 0) (void)!write(1, buf, (size_t)n);
    _exit(128 + sig);
}

static void sec(const char *t) { printf("\n== %s ==\n", t); fflush(stdout); }

static void row(const char *tag, const char *fmt, ...) {
    char msg[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    printf("[%s] %s\n", tag, msg);
    fflush(stdout);
}
#define OK(...) row(" OK ", __VA_ARGS__)
#define NO(...) row("FAIL", __VA_ARGS__)
#define NA(...) row(" -- ", __VA_ARGS__)
#define IN(...) row("info", __VA_ARGS__)

static int has_tok(const char *list, const char *tok) {
    if (!list) return 0;
    size_t n = strlen(tok);
    const char *p = list;
    while ((p = strstr(p, tok))) {
        int start_ok = (p == list) || p[-1] == ' ';
        int end_ok = p[n] == ' ' || p[n] == '\0';
        if (start_ok && end_ok) return 1;
        p += n;
    }
    return 0;
}

// resumo final
static struct {
    int gles3, ahb_alloc, ahb_scanout, egl_from_ahb, render_ahb, dmabuf_fd, dmabuf_import,
        dmabuf_shared, native_fence, vk, vk_ahb, vk_dmabuf, vk_modifiers, node_dri, node_mali,
        node_kgsl, dma_heap, dma_heap_alloc;
} cap;

// ------------------------------------------------------------------ sistema

static void prop(const char *key) {
#ifdef __ANDROID__
    char v[PROP_VALUE_MAX] = "";
    __system_property_get(key, v);
    IN("%-34s %s", key, v[0] ? v : "(vazio)");
#else
    NA("%-34s (nao e Android)", key);
#endif
}

static const char *node_state(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return "ausente";
    int r = access(path, R_OK) == 0, w = access(path, W_OK) == 0;
    return r && w ? "rw" : r ? "so leitura" : w ? "so escrita" : "sem acesso";
}

static void list_dir(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) {
        NA("%s: %s", dir, errno == ENOENT ? "ausente" : strerror(errno));
        return;
    }
    char buf[256] = "";
    struct dirent *e;
    int n = 0;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        if (strlen(buf) + strlen(e->d_name) + 2 < sizeof buf) {
            strcat(buf, e->d_name);
            strcat(buf, " ");
        }
        n++;
    }
    closedir(d);
    IN("%s: %d entradas: %s", dir, n, buf);
}

static void probe_system(void) {
    sec("SISTEMA");
    prop("ro.product.manufacturer");
    prop("ro.product.model");
    prop("ro.build.version.release");
    prop("ro.build.version.sdk");
    prop("ro.soc.manufacturer");
    prop("ro.soc.model");
    prop("ro.board.platform");
    prop("ro.hardware");
    prop("ro.hardware.egl");
    prop("ro.hardware.vulkan");
    prop("ro.hardware.gralloc");
#ifdef __ANDROID__
    char v[PROP_VALUE_MAX] = "";
    __system_property_get("ro.opengles.version", v);
    if (v[0]) {
        int n = atoi(v);
        IN("%-34s %d.%d (%s)", "ro.opengles.version", n >> 16, n & 0xffff, v);
    }
#endif

    sec("NOS DE DISPOSITIVO");
    static const char *nodes[] = {"/dev/dri/card0", "/dev/dri/renderD128", "/dev/mali0",
                                  "/dev/kgsl-3d0", "/dev/ion", "/dev/dma_heap/system",
                                  "/dev/dma_heap/system-uncached", "/dev/uinput",
                                  "/dev/graphics/fb0", "/dev/fb0", NULL};
    for (int i = 0; nodes[i]; i++) {
        const char *s = node_state(nodes[i]);
        IN("%-30s %s", nodes[i], s);
        if (strcmp(s, "ausente") && strcmp(s, "sem acesso")) {
            if (strstr(nodes[i], "/dri/")) cap.node_dri = 1;
            if (strstr(nodes[i], "mali")) cap.node_mali = 1;
            if (strstr(nodes[i], "kgsl")) cap.node_kgsl = 1;
            if (strstr(nodes[i], "dma_heap")) cap.dma_heap = 1;
        }
    }
    list_dir("/dev/dri");
    list_dir("/dev/dma_heap");

    int readable = 0, total = 0;
    for (int i = 0; i < 64; i++) {
        char p[64];
        snprintf(p, sizeof p, "/dev/input/event%d", i);
        struct stat st;
        if (stat(p, &st) != 0) continue;
        total++;
        if (access(p, R_OK) == 0) readable++;
    }
    IN("/dev/input/event*: %d existem, %d legiveis", total, readable);
}


// ------------------------------------------------------------------ DRM card0

struct tx_drm_version {
    int version_major, version_minor, version_patchlevel;
    size_t name_len;
    char *name;
    size_t date_len;
    char *date;
    size_t desc_len;
    char *desc;
};
struct tx_drm_get_cap { uint64_t capability, value; };
#define TX_DRM_IOCTL_VERSION _IOWR('d', 0x00, struct tx_drm_version)
#define TX_DRM_IOCTL_GET_CAP _IOWR('d', 0x0c, struct tx_drm_get_cap)

static void probe_drm(void) {
    sec("DRM /dev/dri/card0 (so consultas)");
    g_step = "open card0";
    int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        NA("nao abriu: %s", strerror(errno));
        return;
    }
    char name[64] = "", date[64] = "", desc[128] = "";
    struct tx_drm_version v;
    memset(&v, 0, sizeof v);
    v.name = name; v.name_len = sizeof name - 1;
    v.date = date; v.date_len = sizeof date - 1;
    v.desc = desc; v.desc_len = sizeof desc - 1;
    g_step = "DRM_IOCTL_VERSION";
    if (ioctl(fd, TX_DRM_IOCTL_VERSION, &v) == 0) {
        OK("driver DRM: %s %d.%d.%d (%s)", name, v.version_major, v.version_minor,
           v.version_patchlevel, date);
        IN("descricao: %s", desc);
    } else {
        NO("DRM_IOCTL_VERSION: %s", strerror(errno));
    }
    static const struct { uint64_t c; const char *n; } caps[] = {
        {1, "DUMB_BUFFER"}, {5, "PRIME (1=import 2=export)"}, {0x10, "ADDFB2_MODIFIERS"}};
    g_step = "DRM_IOCTL_GET_CAP";
    for (unsigned i = 0; i < sizeof caps / sizeof caps[0]; i++) {
        struct tx_drm_get_cap c = {caps[i].c, 0};
        if (ioctl(fd, TX_DRM_IOCTL_GET_CAP, &c) == 0) IN("cap %-26s = %llu", caps[i].n, (unsigned long long)c.value);
        else IN("cap %-26s indisponivel (%s)", caps[i].n, strerror(errno));
    }
    close(fd);
}


// ------------------------------------------------------------------ dma-heap

struct tx_dma_heap_alloc { uint64_t len; uint32_t fd; uint32_t fd_flags; uint64_t heap_flags; };
#define TX_DMA_HEAP_IOCTL_ALLOC _IOWR('H', 0x0, struct tx_dma_heap_alloc)

// Alocar em dma-heap so exige abrir o no com O_RDONLY e chamar o ioctl.
static void probe_dma_heap(void) {
    sec("DMA-BUF HEAP (alocacao direta de dmabuf)");
    static const char *const heaps[] = {"system", "system-uncached", "mtk_mm", "mtk_mm-uncached", NULL};
    for (int i = 0; heaps[i]; i++) {
        char path[96];
        snprintf(path, sizeof path, "/dev/dma_heap/%s", heaps[i]);
        g_step = "dma_heap open";
        int hfd = open(path, O_RDONLY | O_CLOEXEC);
        if (hfd < 0) {
            NA("%-16s open(O_RDONLY): %s", heaps[i], strerror(errno));
            continue;
        }
        struct tx_dma_heap_alloc a;
        memset(&a, 0, sizeof a);
        a.len = 4u << 20;
        a.fd_flags = O_RDWR | O_CLOEXEC;
        g_step = "DMA_HEAP_IOCTL_ALLOC";
        if (ioctl(hfd, TX_DMA_HEAP_IOCTL_ALLOC, &a) != 0) {
            NO("%-16s ALLOC: %s", heaps[i], strerror(errno));
            close(hfd);
            continue;
        }
        int bfd = (int)a.fd;
        char link[128] = "", p2[64];
        snprintf(p2, sizeof p2, "/proc/self/fd/%d", bfd);
        ssize_t n = readlink(p2, link, sizeof link - 1);
        link[n > 0 ? n : 0] = 0;
        g_step = "dma_heap mmap";
        void *m = mmap(NULL, a.len, PROT_READ | PROT_WRITE, MAP_SHARED, bfd, 0);
        int rw = 0;
        if (m != MAP_FAILED) {
            volatile uint32_t *w = (volatile uint32_t *)m;
            w[0] = 0xC0FFEE11u;
            rw = w[0] == 0xC0FFEE11u;
            munmap(m, a.len);
        }
        row(rw ? " OK " : "FAIL", "%-16s aloca 4 MB (%s); mmap rw %s", heaps[i], link[0] ? link : "?",
            rw ? "ok" : "falhou");
        if (rw && i < 2) cap.dma_heap_alloc = 1;
        close(bfd);
        close(hfd);
    }
}

// ------------------------------------------------------------------ AHardwareBuffer

typedef struct {
    uint32_t width, height, layers, format;
    uint64_t usage;
    uint32_t stride, rfu0;
    uint64_t rfu1;
} AHBDesc;

typedef struct {
    int version, numFds, numInts;
    int data[];
} NativeHandle;

#define AHB_USAGE_CPU_READ_OFTEN 3ull
#define AHB_USAGE_CPU_WRITE_OFTEN 0x30ull
#define AHB_USAGE_GPU_SAMPLED 0x100ull
#define AHB_USAGE_GPU_FRAMEBUFFER 0x200ull
#define AHB_USAGE_COMPOSER_OVERLAY 0x800ull

#define AHB_FMT_RGBA8888 1u

static struct {
    void *lib;
    int (*allocate)(const AHBDesc *, void **);
    void (*release)(void *);
    void (*describe)(const void *, AHBDesc *);
    int (*is_supported)(const AHBDesc *);
    const NativeHandle *(*get_handle)(const void *);
    int (*lock)(void *, uint64_t, int32_t, const void *, void **);
    int (*unlock)(void *, int32_t *);
} ahb;

static int ahb_load(void) {
    ahb.lib = open_lib("libnativewindow.so");
    if (!ahb.lib) ahb.lib = open_lib("libandroid.so");
    if (!ahb.lib) {
        NO("libnativewindow.so / libandroid.so: %s", dlerror());
        return 0;
    }
    ahb.allocate = dlsym(ahb.lib, "AHardwareBuffer_allocate");
    ahb.release = dlsym(ahb.lib, "AHardwareBuffer_release");
    ahb.describe = dlsym(ahb.lib, "AHardwareBuffer_describe");
    ahb.is_supported = dlsym(ahb.lib, "AHardwareBuffer_isSupported");
    ahb.get_handle = dlsym(ahb.lib, "AHardwareBuffer_getNativeHandle");
    ahb.lock = dlsym(ahb.lib, "AHardwareBuffer_lock");
    ahb.unlock = dlsym(ahb.lib, "AHardwareBuffer_unlock");
    if (!ahb.allocate || !ahb.release || !ahb.describe) {
        NO("AHardwareBuffer_* ausente (libnativewindow/libandroid)");
        return 0;
    }
    IN("isSupported (API 29): %s | getNativeHandle (API 31): %s",
       ahb.is_supported ? "sim" : "nao", ahb.get_handle ? "sim" : "nao");
    return 1;
}

static void *ahb_alloc(uint32_t w, uint32_t h, uint32_t fmt, uint64_t usage, uint32_t *stride) {
    AHBDesc d;
    memset(&d, 0, sizeof d);
    d.width = w;
    d.height = h;
    d.layers = 1;
    d.format = fmt;
    d.usage = usage;
    void *b = NULL;
    if (ahb.allocate(&d, &b) != 0 || !b) return NULL;
    if (stride) {
        AHBDesc o;
        memset(&o, 0, sizeof o);
        ahb.describe(b, &o);
        *stride = o.stride;
    }
    return b;
}

static void probe_ahb_matrix(void) {
    sec("AHardwareBuffer (gralloc) 256x256");
    static const struct { uint32_t f; const char *n; } fmts[] = {
        {1, "RGBA8888"}, {2, "RGBX8888"}, {3, "RGB888"}, {4, "RGB565"},
        {0x16, "RGBA16F"}, {0x2b, "RGB10A2"}, {0x38, "R8"}, {0x23, "YCbCr420"}};
    static const struct { uint64_t u; const char *n; } sets[] = {
        {AHB_USAGE_GPU_SAMPLED | AHB_USAGE_GPU_FRAMEBUFFER, "gpu"},
        {AHB_USAGE_GPU_SAMPLED | AHB_USAGE_GPU_FRAMEBUFFER | AHB_USAGE_COMPOSER_OVERLAY, "scanout"},
        {AHB_USAGE_GPU_SAMPLED | AHB_USAGE_GPU_FRAMEBUFFER | AHB_USAGE_CPU_READ_OFTEN |
             AHB_USAGE_CPU_WRITE_OFTEN, "cpu+gpu"}};
    IN("%-10s %-14s %-14s %-14s", "formato", "gpu", "scanout", "cpu+gpu");
    for (unsigned i = 0; i < sizeof fmts / sizeof fmts[0]; i++) {
        char cells[3][24];
        for (int s = 0; s < 3; s++) {
            g_step = "AHB alloc";
            AHBDesc d;
            memset(&d, 0, sizeof d);
            d.width = d.height = 256;
            d.layers = 1;
            d.format = fmts[i].f;
            d.usage = sets[s].u;
            const char *sup = "?";
            if (ahb.is_supported) sup = ahb.is_supported(&d) ? "S" : "n";
            uint32_t stride = 0;
            void *b = ahb_alloc(256, 256, fmts[i].f, sets[s].u, &stride);
            if (b) {
                snprintf(cells[s], sizeof cells[s], "ok(str %u)%s", stride, sup);
                if (i == 0 && s == 0) cap.ahb_alloc = 1;
                if (i == 0 && s == 1) cap.ahb_scanout = 1;
                ahb.release(b);
            } else {
                snprintf(cells[s], sizeof cells[s], "nao%s", sup);
            }
        }
        IN("%-10s %-14s %-14s %-14s", fmts[i].n, cells[0], cells[1], cells[2]);
    }
    IN("legenda: S=isSupported sim, n=nao, ?=API indisponivel; str=stride em pixels");
}

// ------------------------------------------------------------------ EGL / GLES

typedef void *EGLDisplay, *EGLConfig, *EGLContext, *EGLSurface, *EGLImage, *EGLClientBuffer, *EGLSync;
typedef int32_t EGLint;
typedef unsigned int EGLBoolean, EGLenum;

#define EGL_EXTENSIONS 0x3055
#define EGL_VENDOR 0x3053
#define EGL_VERSION 0x3054
#define EGL_CLIENT_APIS 0x308D
#define EGL_NONE 0x3038
#define EGL_SURFACE_TYPE 0x3033
#define EGL_PBUFFER_BIT 0x0001
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_OPENGL_ES2_BIT 0x0004
#define EGL_OPENGL_ES3_BIT 0x0040
#define EGL_RED_SIZE 0x3024
#define EGL_GREEN_SIZE 0x3023
#define EGL_BLUE_SIZE 0x3022
#define EGL_ALPHA_SIZE 0x3021
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define EGL_OPENGL_ES_API 0x30A0
#define EGL_WIDTH 0x3057
#define EGL_HEIGHT 0x3056
#define EGL_NATIVE_BUFFER_ANDROID 0x3140
#define EGL_IMAGE_PRESERVED_KHR 0x30D2
#define EGL_LINUX_DMA_BUF_EXT 0x3270
#define EGL_LINUX_DRM_FOURCC_EXT 0x3271
#define EGL_DMA_BUF_PLANE0_FD_EXT 0x3272
#define EGL_DMA_BUF_PLANE0_OFFSET_EXT 0x3273
#define EGL_DMA_BUF_PLANE0_PITCH_EXT 0x3274
#define EGL_SYNC_NATIVE_FENCE_ANDROID 0x3144

#define GL_VENDOR 0x1F00
#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02
#define GL_EXTENSIONS 0x1F03
#define GL_SHADING_LANGUAGE_VERSION 0x8B8C
#define GL_MAX_TEXTURE_SIZE 0x0D33
#define GL_TEXTURE_2D 0x0DE1
#define GL_FRAMEBUFFER 0x8D40
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_COLOR_BUFFER_BIT 0x4000

#define FOURCC(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define DRM_FORMAT_ABGR8888 FOURCC('A', 'B', '2', '4')
#define DRM_FORMAT_XBGR8888 FOURCC('X', 'B', '2', '4')
#define DRM_FORMAT_ARGB8888 FOURCC('A', 'R', '2', '4')
#define DRM_FORMAT_XRGB8888 FOURCC('X', 'R', '2', '4')
#define DRM_FORMAT_RGB565 FOURCC('R', 'G', '1', '6')

static struct {
    void *lib_egl, *lib_gles;
    EGLDisplay (*GetDisplay)(void *);
    EGLBoolean (*Initialize)(EGLDisplay, EGLint *, EGLint *);
    const char *(*QueryString)(EGLDisplay, EGLint);
    EGLBoolean (*ChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
    EGLContext (*CreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
    EGLSurface (*CreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint *);
    EGLBoolean (*MakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
    EGLBoolean (*BindAPI)(EGLenum);
    void *(*GetProcAddress)(const char *);
    EGLint (*GetError)(void);
    EGLImage (*CreateImageKHR)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLint *);
    EGLBoolean (*DestroyImageKHR)(EGLDisplay, EGLImage);
    EGLClientBuffer (*GetNativeClientBufferANDROID)(const void *);
    EGLBoolean (*QueryDmaBufFormatsEXT)(EGLDisplay, EGLint, EGLint *, EGLint *);
    EGLBoolean (*QueryDmaBufModifiersEXT)(EGLDisplay, EGLint, EGLint, uint64_t *, EGLBoolean *, EGLint *);
    EGLSync (*CreateSyncKHR)(EGLDisplay, EGLenum, const EGLint *);
    EGLint (*DupNativeFenceFDANDROID)(EGLDisplay, EGLSync);
    EGLBoolean (*DestroySyncKHR)(EGLDisplay, EGLSync);

    const unsigned char *(*glGetString)(unsigned);
    void (*glGetIntegerv)(unsigned, int *);
    void (*glGenTextures)(int, unsigned *);
    void (*glDeleteTextures)(int, const unsigned *);
    void (*glBindTexture)(unsigned, unsigned);
    void (*glEGLImageTargetTexture2DOES)(unsigned, void *);
    void (*glGenFramebuffers)(int, unsigned *);
    void (*glDeleteFramebuffers)(int, const unsigned *);
    void (*glBindFramebuffer)(unsigned, unsigned);
    void (*glFramebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int);
    unsigned (*glCheckFramebufferStatus)(unsigned);
    void (*glClearColor)(float, float, float, float);
    void (*glClear)(unsigned);
    void (*glFinish)(void);
    void (*glFlush)(void);
    unsigned (*glGetError)(void);

    EGLDisplay dpy;
    EGLContext ctx;
    const char *dpy_ext;
    const char *client_ext;
} g;

static void *egl_sym(const char *name) {
    void *p = g.lib_gles ? dlsym(g.lib_gles, name) : NULL;
    if (!p && g.lib_egl) p = dlsym(g.lib_egl, name);
    if (!p && g.GetProcAddress) p = g.GetProcAddress(name);
    return p;
}

static int count_tokens(const char *s) {
    if (!s || !*s) return 0;
    int n = 1;
    for (; *s; s++) if (*s == ' ' && s[1] && s[1] != ' ') n++;
    return n;
}

static int egl_setup(void) {
    sec("EGL / GLES");
    g_step = "dlopen libEGL";
    g.lib_egl = open_lib("libEGL.so");
    if (!g.lib_egl) {
        NO("libEGL.so: %s", dlerror());
        return 0;
    }
    g.lib_gles = open_lib("libGLESv2.so");
    if (!g.lib_gles) NO("libGLESv2.so: %s", dlerror());

#define L(n) g.n = dlsym(g.lib_egl, "egl" #n)
    L(GetDisplay); L(Initialize); L(QueryString); L(ChooseConfig); L(CreateContext);
    L(CreatePbufferSurface); L(MakeCurrent); L(BindAPI); L(GetProcAddress); L(GetError);
#undef L
    if (!g.GetDisplay || !g.Initialize || !g.QueryString || !g.ChooseConfig || !g.CreateContext ||
        !g.MakeCurrent || !g.BindAPI) {
        NO("simbolos basicos do EGL ausentes");
        return 0;
    }

    g.client_ext = g.QueryString(NULL, EGL_EXTENSIONS);
    IN("extensoes de cliente: %d", count_tokens(g.client_ext));
    static const char *const client_want[] = {"EGL_EXT_platform_base", "EGL_KHR_platform_gbm",
                                              "EGL_KHR_platform_android", "EGL_EXT_device_base",
                                              "EGL_EXT_device_enumeration", "EGL_EXT_device_drm", NULL};
    for (int i = 0; client_want[i]; i++)
        row(has_tok(g.client_ext, client_want[i]) ? " [x]" : " [ ]", "%s", client_want[i]);

    g_step = "eglInitialize";
    g.dpy = g.GetDisplay(NULL);
    EGLint maj = 0, min = 0;
    if (!g.dpy || !g.Initialize(g.dpy, &maj, &min)) {
        NO("eglInitialize falhou (erro 0x%x)", g.GetError ? g.GetError() : 0);
        return 0;
    }
    OK("EGL %d.%d | vendor: %s", maj, min, g.QueryString(g.dpy, EGL_VENDOR));
    IN("versao: %s", g.QueryString(g.dpy, EGL_VERSION));
    IN("apis: %s", g.QueryString(g.dpy, EGL_CLIENT_APIS));

    g.dpy_ext = g.QueryString(g.dpy, EGL_EXTENSIONS);
    IN("extensoes do display: %d", count_tokens(g.dpy_ext));
    static const char *const want[] = {
        "EGL_KHR_surfaceless_context", "EGL_KHR_image_base", "EGL_KHR_gl_texture_2D_image",
        "EGL_EXT_image_dma_buf_import", "EGL_EXT_image_dma_buf_import_modifiers",
        "EGL_ANDROID_image_native_buffer", "EGL_ANDROID_get_native_client_buffer",
        "EGL_ANDROID_native_fence_sync", "EGL_KHR_fence_sync", "EGL_KHR_wait_sync",
        "EGL_KHR_create_context", "EGL_KHR_no_config_context", "EGL_IMG_context_priority",
        "EGL_EXT_protected_content", "EGL_EXT_buffer_age", "EGL_KHR_partial_update", NULL};
    for (int i = 0; want[i]; i++)
        row(has_tok(g.dpy_ext, want[i]) ? " [x]" : " [ ]", "%s", want[i]);

    // funcoes de extensao
#define X(n) g.n = egl_sym("egl" #n)
    X(CreateImageKHR); X(DestroyImageKHR); X(GetNativeClientBufferANDROID);
    X(QueryDmaBufFormatsEXT); X(QueryDmaBufModifiersEXT); X(CreateSyncKHR);
    X(DupNativeFenceFDANDROID); X(DestroySyncKHR);
#undef X

    // contexto GLES (3 se possivel, senao 2)
    g_step = "eglChooseConfig";
    g.BindAPI(EGL_OPENGL_ES_API);
    EGLConfig cfg = NULL;
    EGLint n = 0, version = 3;
    EGLint a3[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                   EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    if (!g.ChooseConfig(g.dpy, a3, &cfg, 1, &n) || n < 1) {
        version = 2;
        a3[3] = EGL_OPENGL_ES2_BIT;
        if (!g.ChooseConfig(g.dpy, a3, &cfg, 1, &n) || n < 1) {
            NO("nenhuma EGLConfig GLES2/3 com pbuffer");
            return 0;
        }
    }
    g_step = "eglCreateContext";
    EGLint ca[] = {EGL_CONTEXT_CLIENT_VERSION, version, EGL_NONE};
    g.ctx = g.CreateContext(g.dpy, cfg, NULL, ca);
    if (!g.ctx) {
        NO("eglCreateContext GLES%d falhou (0x%x)", version, g.GetError());
        return 0;
    }
    g_step = "eglMakeCurrent";
    int surfaceless = 1;
    if (!g.MakeCurrent(g.dpy, NULL, NULL, g.ctx)) {
        surfaceless = 0;
        EGLint pa[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
        EGLSurface pb = g.CreatePbufferSurface ? g.CreatePbufferSurface(g.dpy, cfg, pa) : NULL;
        if (!pb || !g.MakeCurrent(g.dpy, pb, pb, g.ctx)) {
            NO("eglMakeCurrent falhou (0x%x)", g.GetError());
            return 0;
        }
    }
    OK("contexto GLES%d ativo (%s)", version, surfaceless ? "surfaceless" : "pbuffer");

#define G(n) g.n = egl_sym(#n)
    G(glGetString); G(glGetIntegerv); G(glGenTextures); G(glDeleteTextures); G(glBindTexture);
    G(glEGLImageTargetTexture2DOES); G(glGenFramebuffers); G(glDeleteFramebuffers);
    G(glBindFramebuffer); G(glFramebufferTexture2D); G(glCheckFramebufferStatus);
    G(glClearColor); G(glClear); G(glFinish); G(glFlush); G(glGetError);
#undef G
    if (!g.glGetString) {
        NO("glGetString indisponivel");
        return 0;
    }

    g_step = "glGetString";
    IN("GL_VENDOR:   %s", g.glGetString(GL_VENDOR));
    IN("GL_RENDERER: %s", g.glGetString(GL_RENDERER));
    IN("GL_VERSION:  %s", g.glGetString(GL_VERSION));
    IN("GLSL:        %s", g.glGetString(GL_SHADING_LANGUAGE_VERSION));
    const char *ver = (const char *)g.glGetString(GL_VERSION);
    if (ver && (strstr(ver, "OpenGL ES 3") != NULL)) cap.gles3 = 1;
    if (g.glGetIntegerv) {
        int mt = 0;
        g.glGetIntegerv(GL_MAX_TEXTURE_SIZE, &mt);
        IN("GL_MAX_TEXTURE_SIZE: %d", mt);
    }
    const char *gx = (const char *)g.glGetString(GL_EXTENSIONS);
    IN("extensoes GL: %d", count_tokens(gx));
    static const char *const glwant[] = {
        "GL_OES_EGL_image", "GL_OES_EGL_image_external", "GL_OES_EGL_image_external_essl3",
        "GL_EXT_EGL_image_storage", "GL_OES_EGL_sync", "GL_EXT_texture_format_BGRA8888",
        "GL_EXT_unpack_subimage", "GL_EXT_color_buffer_float", "GL_EXT_color_buffer_half_float",
        "GL_EXT_texture_norm16", "GL_EXT_disjoint_timer_query", "GL_EXT_shader_framebuffer_fetch",
        "GL_KHR_debug", NULL};
    for (int i = 0; glwant[i]; i++)
        row(has_tok(gx, glwant[i]) ? " [x]" : " [ ]", "%s", glwant[i]);
    return 1;
}

static int fbo_ok_for_image(EGLImage img, unsigned *tex_out, unsigned *fbo_out) {
    unsigned tex = 0, fbo = 0;
    while (g.glGetError && g.glGetError()) {}
    g.glGenTextures(1, &tex);
    g.glBindTexture(GL_TEXTURE_2D, tex);
    g.glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, img);
    unsigned e = g.glGetError();
    if (e) {
        NO("glEGLImageTargetTexture2DOES: erro GL 0x%x", e);
        g.glDeleteTextures(1, &tex);
        return 0;
    }
    g.glGenFramebuffers(1, &fbo);
    g.glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    g.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    unsigned st = g.glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE) {
        NO("FBO incompleto (status 0x%x)", st);
        g.glBindFramebuffer(GL_FRAMEBUFFER, 0);
        g.glDeleteFramebuffers(1, &fbo);
        g.glDeleteTextures(1, &tex);
        return 0;
    }
    *tex_out = tex;
    *fbo_out = fbo;
    return 1;
}

static void fbo_release(unsigned tex, unsigned fbo) {
    g.glBindFramebuffer(GL_FRAMEBUFFER, 0);
    g.glDeleteFramebuffers(1, &fbo);
    g.glDeleteTextures(1, &tex);
}

// le o primeiro pixel (RGBA) do buffer por CPU
static int cpu_pixel(void *buf, uint8_t out[4]) {
    if (!ahb.lock || !ahb.unlock) return 0;
    void *addr = NULL;
    if (ahb.lock(buf, AHB_USAGE_CPU_READ_OFTEN, -1, NULL, &addr) != 0 || !addr) return 0;
    memcpy(out, addr, 4);
    ahb.unlock(buf, NULL);
    return 1;
}

static int close_enough(int a, int b) { return abs(a - b) <= 3; }

static void probe_modifiers(void) {
    if (!g.QueryDmaBufFormatsEXT || !g.QueryDmaBufModifiersEXT ||
        !has_tok(g.dpy_ext, "EGL_EXT_image_dma_buf_import_modifiers")) {
        NA("modificadores dmabuf: extensao ausente");
        return;
    }
    EGLint nf = 0;
    if (!g.QueryDmaBufFormatsEXT(g.dpy, 0, NULL, &nf) || nf <= 0) {
        NO("eglQueryDmaBufFormatsEXT sem formatos");
        return;
    }
    EGLint *fmts = calloc((size_t)nf, sizeof *fmts);
    if (!fmts) return;
    g.QueryDmaBufFormatsEXT(g.dpy, nf, fmts, &nf);
    IN("formatos dmabuf importaveis: %d", nf);
    static const struct { uint32_t f; const char *n; } want[] = {
        {DRM_FORMAT_ABGR8888, "ABGR8888"}, {DRM_FORMAT_XBGR8888, "XBGR8888"},
        {DRM_FORMAT_ARGB8888, "ARGB8888"}, {DRM_FORMAT_XRGB8888, "XRGB8888"},
        {DRM_FORMAT_RGB565, "RGB565"}};
    for (unsigned w = 0; w < sizeof want / sizeof want[0]; w++) {
        int present = 0;
        for (EGLint i = 0; i < nf; i++) if ((uint32_t)fmts[i] == want[w].f) present = 1;
        if (!present) { NA("%-9s nao listado", want[w].n); continue; }
        uint64_t mods[32];
        EGLBoolean ext[32];
        EGLint nm = 0;
        if (!g.QueryDmaBufModifiersEXT(g.dpy, (EGLint)want[w].f, 32, mods, ext, &nm)) {
            NO("%-9s falha ao listar modificadores", want[w].n);
            continue;
        }
        char line[220] = "";
        for (EGLint m = 0; m < nm && strlen(line) < 170; m++) {
            char one[40];
            snprintf(one, sizeof one, "%s0x%llx%s", m ? " " : "", (unsigned long long)mods[m],
                     ext[m] ? "(ext)" : "");
            strcat(line, one);
        }
        IN("%-9s %d modif.: %s", want[w].n, nm, nm ? line : "-");
    }
    IN("0x0=linear, 0x00ffffffffffffff=invalido; (ext)=so textura externa");
    free(fmts);
}

static void probe_egl_buffers(void) {
    sec("EGL x AHardwareBuffer x dmabuf");
    if (!g.dpy || !g.ctx || !ahb.allocate) {
        NA("pulado (sem EGL ativo ou sem AHardwareBuffer)");
        return;
    }
    const uint64_t u = AHB_USAGE_GPU_SAMPLED | AHB_USAGE_GPU_FRAMEBUFFER |
                       AHB_USAGE_CPU_READ_OFTEN | AHB_USAGE_CPU_WRITE_OFTEN;
    uint32_t stride = 0;
    g_step = "AHB alloc";
    void *buf = ahb_alloc(256, 256, AHB_FMT_RGBA8888, u, &stride);
    if (!buf) {
        NO("alocacao RGBA8888 256x256 gpu+cpu");
        return;
    }
    OK("buffer RGBA8888 256x256 gpu+cpu alocado (stride %u px)", stride);

    // T1: AHB -> EGLImage
    EGLImage img = NULL;
    if (!g.CreateImageKHR || !g.GetNativeClientBufferANDROID ||
        !has_tok(g.dpy_ext, "EGL_ANDROID_image_native_buffer")) {
        NO("AHB -> EGLImage: extensoes/funcoes ausentes");
    } else {
        g_step = "eglCreateImageKHR(AHB)";
        EGLint ia[] = {EGL_IMAGE_PRESERVED_KHR, 1, EGL_NONE};
        img = g.CreateImageKHR(g.dpy, NULL, EGL_NATIVE_BUFFER_ANDROID,
                               g.GetNativeClientBufferANDROID(buf), ia);
        if (img) { OK("AHB -> EGLImage (EGL_NATIVE_BUFFER_ANDROID)"); cap.egl_from_ahb = 1; }
        else NO("AHB -> EGLImage falhou (erro 0x%x)", g.GetError());
    }

    // T2: renderizar no AHB pela GPU e ler pela CPU
    if (img && g.glEGLImageTargetTexture2DOES && g.glGenFramebuffers) {
        g_step = "render no AHB";
        unsigned tex, fbo;
        if (fbo_ok_for_image(img, &tex, &fbo)) {
            g.glClearColor(0.2f, 0.4f, 0.6f, 1.0f);
            g.glClear(GL_COLOR_BUFFER_BIT);
            g.glFinish();
            uint8_t px[4] = {0};
            if (cpu_pixel(buf, px)) {
                int good = close_enough(px[0], 0x33) && close_enough(px[1], 0x66) && close_enough(px[2], 0x99);
                if (good) { OK("GPU renderizou no AHB e a CPU leu %02x%02x%02x%02x", px[0], px[1], px[2], px[3]); cap.render_ahb = 1; }
                else NO("pixel lido %02x%02x%02x%02x (esperado 336699ff)", px[0], px[1], px[2], px[3]);
            } else {
                NO("nao consegui ler o AHB pela CPU (lock)");
            }
            fbo_release(tex, fbo);
        }
    }

    // T3: native handle -> procura qual dos fds e de fato um dmabuf (o handle pode ter varios)
    int fd = -1;
    g_step = "native handle";
    if (!ahb.get_handle) {
        NA("AHardwareBuffer_getNativeHandle indisponivel (API < 31)");
    } else {
        const NativeHandle *h = ahb.get_handle(buf);
        if (!h || h->numFds < 1) {
            NO("native handle sem fd");
        } else {
            IN("native handle: %d fds, %d ints", h->numFds, h->numInts);
            for (int i = 0; i < h->numFds; i++) {
                int f = h->data[i];
                char link[128] = "", path[64];
                snprintf(path, sizeof path, "/proc/self/fd/%d", f);
                ssize_t n = readlink(path, link, sizeof link - 1);
                link[n > 0 ? n : 0] = 0;
                off_t size = lseek(f, 0, SEEK_END);
                if (size >= 0) lseek(f, 0, SEEK_SET);
                int isdma = strstr(link, "dmabuf") != NULL;
                IN("  fd[%d]=%d -> %s (tamanho %lld)%s", i, f, link[0] ? link : "?",
                   (long long)size, isdma ? "  <- dmabuf" : "");
                if (isdma && fd < 0) fd = f;
            }
            if (fd >= 0) { OK("fd dmabuf encontrado no handle: %d", fd); cap.dmabuf_fd = 1; }
            else NO("nenhum dos %d fds do handle e dmabuf", h->numFds);
        }
    }

    // T4: dmabuf -> EGLImage (importacao como um compositor faria)
    if (fd >= 0 && g.CreateImageKHR && has_tok(g.dpy_ext, "EGL_EXT_image_dma_buf_import")) {
        g_step = "eglCreateImageKHR(dmabuf)";
        EGLint da[] = {EGL_WIDTH, 256, EGL_HEIGHT, 256,
                       EGL_LINUX_DRM_FOURCC_EXT, (EGLint)DRM_FORMAT_ABGR8888,
                       EGL_DMA_BUF_PLANE0_FD_EXT, fd,
                       EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
                       EGL_DMA_BUF_PLANE0_PITCH_EXT, (EGLint)(stride * 4),
                       EGL_NONE};
        EGLImage dimg = g.CreateImageKHR(g.dpy, NULL, EGL_LINUX_DMA_BUF_EXT, NULL, da);
        if (!dimg) {
            NO("dmabuf -> EGLImage falhou (erro 0x%x)", g.GetError());
        } else {
            OK("dmabuf -> EGLImage (EGL_EXT_image_dma_buf_import)");
            cap.dmabuf_import = 1;
            // T5: a mesma memoria compartilhada? renderiza pela imagem importada e le pelo AHB original
            if (g.glEGLImageTargetTexture2DOES) {
                unsigned tex, fbo;
                g_step = "render na imagem importada";
                if (fbo_ok_for_image(dimg, &tex, &fbo)) {
                    g.glClearColor(0.9f, 0.1f, 0.2f, 1.0f);
                    g.glClear(GL_COLOR_BUFFER_BIT);
                    g.glFinish();
                    uint8_t px[4] = {0};
                    if (cpu_pixel(buf, px) && close_enough(px[0], 0xE6) && close_enough(px[1], 0x1A) && close_enough(px[2], 0x33)) {
                        OK("memoria compartilhada: render via dmabuf visto no AHB (%02x%02x%02x%02x)", px[0], px[1], px[2], px[3]);
                        cap.dmabuf_shared = 1;
                    } else {
                        NO("render via dmabuf NAO apareceu no AHB (%02x%02x%02x%02x)", px[0], px[1], px[2], px[3]);
                    }
                    fbo_release(tex, fbo);
                }
            }
            g.DestroyImageKHR(g.dpy, dimg);
        }
    } else if (fd >= 0) {
        NA("importacao dmabuf: EGL_EXT_image_dma_buf_import ausente");
    }

    // T6: fence nativo (sincronizacao explicita entre GPU e SurfaceFlinger/compositor)
    if (g.CreateSyncKHR && g.DupNativeFenceFDANDROID && g.glFlush &&
        has_tok(g.dpy_ext, "EGL_ANDROID_native_fence_sync")) {
        g_step = "native fence";
        EGLSync s = g.CreateSyncKHR(g.dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL);
        if (s) {
            g.glFlush();
            EGLint ffd = g.DupNativeFenceFDANDROID(g.dpy, s);
            OK("native fence: fd=%d (-1 = ja sinalizado)", ffd);
            cap.native_fence = 1;
            if (ffd >= 0) close(ffd);
            if (g.DestroySyncKHR) g.DestroySyncKHR(g.dpy, s);
        } else {
            NO("eglCreateSyncKHR(NATIVE_FENCE) falhou (0x%x)", g.GetError());
        }
    } else {
        NA("native fence: extensao ausente");
    }

    probe_modifiers();

    if (img) g.DestroyImageKHR(g.dpy, img);
    ahb.release(buf);
}

// ------------------------------------------------------------------ Vulkan

typedef struct { int sType; const void *pNext; const char *pApplicationName; uint32_t applicationVersion;
                 const char *pEngineName; uint32_t engineVersion; uint32_t apiVersion; } VkAppInfo;
typedef struct { int sType; const void *pNext; uint32_t flags; const VkAppInfo *pApplicationInfo;
                 uint32_t enabledLayerCount; const char *const *ppEnabledLayerNames;
                 uint32_t enabledExtensionCount; const char *const *ppEnabledExtensionNames; } VkInstInfo;
typedef struct { char name[256]; uint32_t spec; } VkExtProps;

static const char *vk_vendor(uint32_t id) {
    switch (id) {
    case 0x13B5: return "ARM (Mali)";
    case 0x5143: return "Qualcomm (Adreno)";
    case 0x1010: return "Imagination (PowerVR)";
    case 0x10DE: return "NVIDIA";
    case 0x1002: return "AMD";
    case 0x8086: return "Intel";
    case 0x1AE0: return "Google (SwiftShader)";
    default: return "desconhecido";
    }
}

static int ext_has(VkExtProps *v, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++) if (!strcmp(v[i].name, name)) return 1;
    return 0;
}

static void probe_vulkan(void) {
    sec("VULKAN");
    g_step = "dlopen libvulkan";
    void *lib = open_lib("libvulkan.so");
    if (!lib) {
        NO("libvulkan.so: %s", dlerror());
        return;
    }
    void *(*gipa)(void *, const char *) = dlsym(lib, "vkGetInstanceProcAddr");
    if (!gipa) { NO("vkGetInstanceProcAddr ausente"); return; }

    int (*enum_ver)(uint32_t *) = gipa(NULL, "vkEnumerateInstanceVersion");
    uint32_t iv = 1u << 22;
    if (enum_ver) enum_ver(&iv);
    IN("versao da instancia: %u.%u.%u", iv >> 22, (iv >> 12) & 0x3ff, iv & 0xfff);

    int (*enum_iext)(const char *, uint32_t *, VkExtProps *) = gipa(NULL, "vkEnumerateInstanceExtensionProperties");
    int (*create_inst)(const VkInstInfo *, const void *, void **) = gipa(NULL, "vkCreateInstance");
    if (!create_inst) { NO("vkCreateInstance ausente"); return; }
    if (enum_iext) {
        uint32_t n = 0;
        enum_iext(NULL, &n, NULL);
        IN("extensoes de instancia: %u", n);
    }

    VkAppInfo app = {0, NULL, "txprobe", 1, "txprobe", 1, (1u << 22) | (1u << 12)};
    VkInstInfo ci = {1, NULL, 0, &app, 0, NULL, 0, NULL};
    void *inst = NULL;
    g_step = "vkCreateInstance";
    int r = create_inst(&ci, NULL, &inst);
    if (r != 0 || !inst) {
        NO("vkCreateInstance falhou (VkResult %d)", r);
        return;
    }
    OK("instancia Vulkan criada");
    cap.vk = 1;

    int (*enum_pd)(void *, uint32_t *, void **) = gipa(inst, "vkEnumeratePhysicalDevices");
    void (*get_props)(void *, void *) = gipa(inst, "vkGetPhysicalDeviceProperties");
    int (*enum_dext)(void *, const char *, uint32_t *, VkExtProps *) = gipa(inst, "vkEnumerateDeviceExtensionProperties");
    void (*destroy_inst)(void *, const void *) = gipa(inst, "vkDestroyInstance");
    if (!enum_pd || !get_props || !enum_dext) { NO("funcoes de dispositivo ausentes"); return; }

    uint32_t nd = 0;
    enum_pd(inst, &nd, NULL);
    if (nd > 4) nd = 4;
    void *devs[4] = {0};
    enum_pd(inst, &nd, devs);
    IN("dispositivos fisicos: %u", nd);

    static const char *const dwant[] = {
        "VK_ANDROID_external_memory_android_hardware_buffer", "VK_EXT_external_memory_dma_buf",
        "VK_KHR_external_memory_fd", "VK_EXT_image_drm_format_modifier",
        "VK_KHR_external_semaphore_fd", "VK_KHR_external_fence_fd", "VK_EXT_queue_family_foreign",
        "VK_KHR_swapchain", "VK_KHR_timeline_semaphore", "VK_KHR_dynamic_rendering",
        "VK_KHR_synchronization2", "VK_KHR_sampler_ycbcr_conversion", "VK_EXT_physical_device_drm",
        "VK_EXT_external_memory_host", NULL};

    for (uint32_t d = 0; d < nd; d++) {
        static uint64_t props[1024];  // VkPhysicalDeviceProperties (~824 bytes), alinhado
        memset(props, 0, sizeof props);
        get_props(devs[d], props);
        const uint8_t *p = (const uint8_t *)props;
        uint32_t api, drv, vid, did, type;
        memcpy(&api, p + 0, 4); memcpy(&drv, p + 4, 4); memcpy(&vid, p + 8, 4);
        memcpy(&did, p + 12, 4); memcpy(&type, p + 16, 4);
        char name[257];
        memcpy(name, p + 20, 256);
        name[256] = 0;
        static const char *const types[] = {"outro", "integrada", "discreta", "virtual", "cpu"};
        OK("GPU %u: %s", d, name);
        IN("  vendor 0x%04x %s | tipo %s | deviceID 0x%x", vid, vk_vendor(vid), type < 5 ? types[type] : "?", did);
        IN("  Vulkan %u.%u.%u | driver 0x%x", api >> 22, (api >> 12) & 0x3ff, api & 0xfff, drv);

        uint32_t ne = 0;
        enum_dext(devs[d], NULL, &ne, NULL);
        VkExtProps *ex = calloc(ne ? ne : 1, sizeof *ex);
        if (!ex) continue;
        enum_dext(devs[d], NULL, &ne, ex);
        IN("  extensoes de dispositivo: %u", ne);
        for (int i = 0; dwant[i]; i++)
            row(ext_has(ex, ne, dwant[i]) ? " [x]" : " [ ]", "%s", dwant[i]);
        if (d == 0) {
            cap.vk_ahb = ext_has(ex, ne, "VK_ANDROID_external_memory_android_hardware_buffer");
            cap.vk_dmabuf = ext_has(ex, ne, "VK_EXT_external_memory_dma_buf");
            cap.vk_modifiers = ext_has(ex, ne, "VK_EXT_image_drm_format_modifier");
        }
        free(ex);
    }
    if (destroy_inst) destroy_inst(inst, NULL);
}

// ------------------------------------------------------------------ resumo

static void need(const char *label, int v, const char *why_if_no) {
    row(v ? " OK " : "FAIL", "%-36s %s", label, v ? "sim" : why_if_no);
}

static void summary(void) {
    sec("RESUMO (copie esta parte)");
    need("GLES 3.x", cap.gles3, "so GLES 2 ou sem EGL");
    need("AHardwareBuffer alocavel", cap.ahb_alloc, "sem gralloc via NDK");
    need("buffer com flag de scanout (overlay)", cap.ahb_scanout, "sem plano de hardware");
    need("AHB -> EGLImage", cap.egl_from_ahb, "sem EGL_ANDROID_image_native_buffer");
    need("GPU renderiza em AHB", cap.render_ahb, "FBO/AHB nao funciona");
    need("AHB exporta fd dmabuf", cap.dmabuf_fd, "nenhum fd do handle e dmabuf");
    need("dma-heap aloca dmabuf de verdade", cap.dma_heap_alloc, "sem permissao ou SELinux");
    need("EGL importa dmabuf", cap.dmabuf_import, "sem image_dma_buf_import");
    need("dmabuf e AHB compartilham memoria", cap.dmabuf_shared, "importacao nao e zero-copy");
    need("native fence (sync explicito)", cap.native_fence, "sem native_fence_sync");
    need("Vulkan", cap.vk, "sem libvulkan acessivel");
    need("Vulkan <-> AHardwareBuffer", cap.vk_ahb, "sem a extensao ANDROID_external_memory");
    need("Vulkan <-> dmabuf", cap.vk_dmabuf, "sem EXT_external_memory_dma_buf");
    need("Vulkan drm format modifier", cap.vk_modifiers, "sem EXT_image_drm_format_modifier");
    row(cap.node_mali ? " OK " : " -- ", "%-36s %s", "/dev/mali0 acessivel (PanVK/kbase)", cap.node_mali ? "sim" : "nao");
    row(cap.node_kgsl ? " OK " : " -- ", "%-36s %s", "/dev/kgsl-3d0 acessivel (Turnip)", cap.node_kgsl ? "sim" : "nao");
    row(cap.node_dri ? " OK " : " -- ", "%-36s %s", "/dev/dri (DRM de verdade)", cap.node_dri ? "sim" : "nao");
    row(cap.dma_heap ? " OK " : " -- ", "%-36s %s", "/dev/dma_heap acessivel", cap.dma_heap ? "sim" : "nao");
}

int main(int argc, char **argv) {
    (void)argv;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_crash;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    setvbuf(stdout, NULL, _IOLBF, 0);

    printf("txprobe %s\n", VERSION);
    if (argc > 1) {
        printf("uso: txprobe   (sem argumentos; use > arquivo.txt para salvar)\n");
        return 0;
    }

    probe_system();
    probe_drm();
    probe_dma_heap();
    sec("LIBNATIVEWINDOW");
    int have_ahb = ahb_load();
    if (have_ahb) probe_ahb_matrix();
    int have_egl = egl_setup();
    if (have_egl) probe_egl_buffers();
    probe_vulkan();
    summary();
    return 0;
}
