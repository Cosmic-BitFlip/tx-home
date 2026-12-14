/*
 * libtermux-gui-c.so "fake": implementa a API tgui_* que o backend `tgui` do wlroots do Termux usa,
 * mas fala com o host do tx-home ($TMPDIR/txwl.sock) em vez do Termux:GUI.
 *   buffers : AHardwareBuffer alocado aqui e enviado ao app (M_BUFFER)
 *   quadros : M_FRAME (slot)         toque : M_TOUCH         teclas : M_KEY
 *   vsync   : gerado por timer (TXWL_HZ, padrao 60), vira TGUI_EVENT_FRAME_COMPLETE
 * Uso: LD_LIBRARY_PATH=$PREFIX/lib/txwl WLR_BACKENDS=tgui mango   (veja txwl/mango-wl)
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <termuxgui/termuxgui.h>

#define MAGIC 0x31575854u
#define MAXBUF 8
#define MAXPTR 10
enum { M_HELLO = 0, M_BUFFER = 1, M_FRAME = 2, M_TOUCH = 3, M_KEY = 4 };
typedef struct { uint32_t magic, type, a, b; } Msg;
typedef struct { uint32_t width, height, layers, format; uint64_t usage; uint32_t stride, rfu0; uint64_t rfu1; } Desc;

struct tgui_connection_ {
    int sock, wake;
    uint32_t w, h;
    pthread_mutex_t tx;           /* serializa envios no socket */
    atomic_int activity;          /* 0 ate o backend criar a activity */
    int stage;                    /* 0 create 1 start 2 resume 3 surface 4 rodando */
    bool dead_sent;
    bool slot_used[MAXBUF];
    struct { int id, x, y; } ptr[MAXPTR];
    int nptr;
    int primary;                  /* id do primeiro dedo */
    long long period_ns, next_tick;
};

static int (*ah_alloc)(const Desc *, void **);
static void (*ah_release)(void *);
static int (*ah_send)(void *, int);

static bool load_ahb(void) {
    if (ah_alloc) return true;
    const char *libs[] = {"libandroid.so", "libnativewindow.so", "/system/lib64/libnativewindow.so"};
    for (int i = 0; i < 3 && !ah_alloc; i++) {
        void *h = dlopen(libs[i], RTLD_NOW);
        if (!h) continue;
        ah_alloc = dlsym(h, "AHardwareBuffer_allocate");
        ah_release = dlsym(h, "AHardwareBuffer_release");
        ah_send = dlsym(h, "AHardwareBuffer_sendHandleToUnixSocket");
        if (!ah_alloc || !ah_release || !ah_send) ah_alloc = NULL;
    }
    return ah_alloc != NULL;
}

static long long now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}

static bool send_msg(tgui_connection c, uint32_t type, uint32_t a, uint32_t b) {
    Msg m = {MAGIC, type, a, b};
    return send(c->sock, &m, sizeof m, MSG_NOSIGNAL) == (ssize_t)sizeof m;
}

tgui_err tgui_connection_create(tgui_connection *out) {
    const char *path = getenv("TXWL_SOCK");
    char buf[256];
    if (!path) {
        const char *t = getenv("TMPDIR");
        snprintf(buf, sizeof buf, "%s/txwl.sock", t ? t : "/data/data/com.termux/files/usr/tmp");
        path = buf;
    }
    tgui_connection c = calloc(1, sizeof *c);
    if (!c) return TGUI_ERR_NOMEM;
    c->sock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un sa = {.sun_family = AF_UNIX};
    strncpy(sa.sun_path, path, sizeof sa.sun_path - 1);
    Msg h;
    if (c->sock < 0 || connect(c->sock, (struct sockaddr *)&sa, sizeof sa) < 0) {
        fprintf(stderr, "txwl: sem host em %s (abra o tx-home em modo wayland)\n", path);
        goto fail;
    }
    struct pollfd p = {c->sock, POLLIN, 0};
    if (poll(&p, 1, 3000) <= 0 || recv(c->sock, &h, sizeof h, MSG_WAITALL) != (ssize_t)sizeof h ||
        h.magic != MAGIC || h.type != M_HELLO) {
        fprintf(stderr, "txwl: hello invalido\n");
        goto fail;
    }
    c->w = h.a;
    c->h = h.b;
    c->wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    pthread_mutex_init(&c->tx, NULL);
    const char *hz = getenv("TXWL_HZ");
    int f = hz ? atoi(hz) : 60;
    c->period_ns = 1000000000LL / (f >= 10 && f <= 240 ? f : 60);
    c->primary = -1;
    *out = c;
    return TGUI_ERR_OK;
fail:
    if (c->sock >= 0) close(c->sock);
    free(c);
    return TGUI_ERR_SYSTEM;
}

void tgui_connection_destroy(tgui_connection c) {
    if (!c) return;
    eventfd_write(c->wake, 1); /* acorda o tgui_wait_event; a lib fica viva ate o processo sair */
}

/* ---- eventos ---- */
static void ev_init(tgui_connection c, tgui_event *e, tgui_event_type t) {
    memset(e, 0, sizeof *e);
    e->type = t;
    e->activity = atomic_load(&c->activity);
}

static uint32_t map_mod(uint32_t m) {
    uint32_t r = 0;
    if (m & 0x40) r |= TGUI_MOD_LSHIFT;
    if (m & 0x80) r |= TGUI_MOD_RSHIFT;
    if (m & 0x2000) r |= TGUI_MOD_LCTRL;
    if (m & 0x4000) r |= TGUI_MOD_RCTRL;
    if (m & 0x32) r |= TGUI_MOD_ALT; /* ALT_ON | LEFT | RIGHT */
    return r;
}

static void touch_event(tgui_connection c, tgui_event *e, tgui_touch_action act, int changed) {
    int n = c->nptr;
    ev_init(c, e, TGUI_EVENT_TOUCH);
    e->touch.action = act;
    e->touch.events = 1;
    e->touch.num_pointers = (uint32_t)n;
    e->touch.index = 0;
    e->touch.pointers = calloc(1, sizeof(tgui_touch_pointer *));
    tgui_touch_pointer *arr = calloc((size_t)n + 1, sizeof *arr);
    e->touch.pointers[0] = arr;
    int k = 0;
    if (act != TGUI_TOUCH_MOVE) { /* o dedo que mudou vai na posicao 0 */
        arr[k].id = c->ptr[changed].id; arr[k].x = c->ptr[changed].x; arr[k].y = c->ptr[changed].y; k++;
    }
    for (int i = 0; i < n; i++) {
        if (act != TGUI_TOUCH_MOVE && i == changed) continue;
        arr[k].id = c->ptr[i].id; arr[k].x = c->ptr[i].x; arr[k].y = c->ptr[i].y; k++;
    }
    if (act == TGUI_TOUCH_MOVE && c->primary >= 0) { /* primario primeiro (o backend so segue ele) */
        for (int i = 1; i < n; i++)
            if (arr[i].id == c->primary) { tgui_touch_pointer t = arr[0]; arr[0] = arr[i]; arr[i] = t; break; }
    }
}

static bool handle_msg(tgui_connection c, const Msg *m, tgui_event *e) {
    if (m->magic != MAGIC) return false;
    if (m->type == M_KEY) {
        ev_init(c, e, TGUI_EVENT_KEY);
        e->key.code = m->a & 0xffff;
        e->key.down = (m->a >> 16) & 1;
        e->key.mod = (tgui_key_modifier)map_mod(m->b);
        return true;
    }
    if (m->type != M_TOUCH) return false;
    unsigned act = m->a & 0xff;
    int id = (int)(m->a >> 8), x = (int)(m->b & 0xffff), y = (int)(m->b >> 16);
    int i;
    for (i = 0; i < c->nptr; i++)
        if (c->ptr[i].id == id) break;
    if (act == 0) {
        if (i == c->nptr) {
            if (c->nptr == MAXPTR) return false;
            c->ptr[c->nptr].id = id;
            c->nptr++;
        }
        c->ptr[i].x = x;
        c->ptr[i].y = y;
        if (c->nptr == 1) c->primary = id;
        touch_event(c, e, c->nptr == 1 ? TGUI_TOUCH_DOWN : TGUI_TOUCH_POINTER_DOWN, i);
        return true;
    }
    if (i == c->nptr) return false;
    c->ptr[i].x = x;
    c->ptr[i].y = y;
    if (act == 2) {
        if (id != c->primary) return false; /* um evento por rodada de moves, pelo dedo primario */
        touch_event(c, e, TGUI_TOUCH_MOVE, i);
        return true;
    }
    touch_event(c, e, c->nptr == 1 ? TGUI_TOUCH_UP : TGUI_TOUCH_POINTER_UP, i);
    memmove(&c->ptr[i], &c->ptr[i + 1], sizeof c->ptr[0] * (size_t)(c->nptr - i - 1));
    c->nptr--;
    if (c->nptr == 0) c->primary = -1;
    else if (id == c->primary) c->primary = c->ptr[0].id;
    return true;
}

tgui_err tgui_wait_event(tgui_connection c, tgui_event *e) {
    for (;;) {
        if (atomic_load(&c->activity) && c->stage < 4) {
            static const tgui_event_type seq[] = {TGUI_EVENT_CREATE, TGUI_EVENT_START, TGUI_EVENT_RESUME, TGUI_EVENT_SURFACE_CHANGED};
            ev_init(c, e, seq[c->stage]);
            if (seq[c->stage] == TGUI_EVENT_SURFACE_CHANGED) {
                e->surfaceChanged.width = c->w;
                e->surfaceChanged.height = c->h;
                c->next_tick = now_ns() + c->period_ns;
            }
            c->stage++;
            return TGUI_ERR_OK;
        }
        long long now = now_ns();
        if (c->stage == 4 && now >= c->next_tick) {
            c->next_tick += c->period_ns;
            if (c->next_tick < now) c->next_tick = now + c->period_ns; /* atrasou: nao acumula */
            ev_init(c, e, TGUI_EVENT_FRAME_COMPLETE);
            e->frame.timestamp = (uint64_t)now;
            return TGUI_ERR_OK;
        }
        int to = c->stage == 4 ? (int)((c->next_tick - now) / 1000000) + 1 : 10;
        struct pollfd p[2] = {{c->sock, POLLIN, 0}, {c->wake, POLLIN, 0}};
        if (poll(p, 2, to) < 0 && errno != EINTR) return TGUI_ERR_SYSTEM;
        if (p[1].revents) return TGUI_ERR_CONNECTION_LOST;
        if (p[0].revents & (POLLERR | POLLHUP | POLLNVAL)) goto dead;
        if (p[0].revents & POLLIN) {
            Msg m;
            ssize_t r = recv(c->sock, &m, sizeof m, MSG_DONTWAIT);
            if (r == 0) goto dead;
            if (r == (ssize_t)sizeof m && handle_msg(c, &m, e)) return TGUI_ERR_OK;
        }
        continue;
    dead:
        if (!c->dead_sent) {
            c->dead_sent = true;
            ev_init(c, e, TGUI_EVENT_DESTROY);
            return TGUI_ERR_OK;
        }
        return TGUI_ERR_CONNECTION_LOST;
    }
}

void tgui_event_destroy(tgui_event *e) {
    if (e->type == TGUI_EVENT_TOUCH && e->touch.pointers) {
        free(e->touch.pointers[0]);
        free(e->touch.pointers);
        e->touch.pointers = NULL;
    }
}

/* ---- buffers e quadros ---- */
tgui_err tgui_hardware_buffer_create(tgui_connection c, tgui_hardware_buffer *b, tgui_hardware_buffer_format fmt,
                                     uint32_t w, uint32_t h, tgui_hardware_buffer_cpu_frequency rd,
                                     tgui_hardware_buffer_cpu_frequency wr) {
    int slot = -1;
    if (!load_ahb()) return TGUI_ERR_API_LEVEL;
    pthread_mutex_lock(&c->tx);
    for (int i = 0; i < MAXBUF; i++)
        if (!c->slot_used[i]) { slot = i; c->slot_used[i] = true; break; }
    pthread_mutex_unlock(&c->tx);
    if (slot < 0) return TGUI_ERR_NOMEM;
    static const uint32_t formats[] = {1, 2, 3, 4}; /* RGBA8888 RGBX8888 RGB888 RGB565 */
    static const uint64_t cpur[] = {0, 0x2, 0x3}, cpuw[] = {0, 0x20, 0x30};
    /* TXWL_PAD=N: arredonda largura e altura do buffer p/ multiplo de N (alguns drivers Mali exigem fd maior) */
    const char *pe = getenv("TXWL_PAD");
    uint32_t pad = pe ? (uint32_t)atoi(pe) : 0;
    if (pad > 1) { w = (w + pad - 1) / pad * pad; h = (h + pad - 1) / pad * pad; }
    if (getenv("TXWL_DEBUG")) fprintf(stderr, "txwl: buffer %ux%u slot %d\n", w, h, slot);
    Desc d = {w, h, 1, formats[fmt], (getenv("TXWL_USAGE") ? strtoull(getenv("TXWL_USAGE"), 0, 16) : 0x300ULL) | cpur[rd] | cpuw[wr], 0, 0, 0};
    void *ab = NULL;
    if (ah_alloc(&d, &ab) || !ab) goto fail;
    pthread_mutex_lock(&c->tx);
    bool ok = send_msg(c, M_BUFFER, (uint32_t)slot, 0) && ah_send(ab, c->sock) == 0;
    pthread_mutex_unlock(&c->tx);
    if (!ok) { ah_release(ab); goto fail; }
    b->id = slot;
    b->buffer = ab;
    return TGUI_ERR_OK;
fail:
    pthread_mutex_lock(&c->tx);
    c->slot_used[slot] = false;
    pthread_mutex_unlock(&c->tx);
    return TGUI_ERR_SYSTEM;
}

tgui_err tgui_hardware_buffer_destroy(tgui_connection c, tgui_hardware_buffer *b) {
    if (b->buffer) ah_release(b->buffer);
    pthread_mutex_lock(&c->tx);
    if (b->id >= 0 && b->id < MAXBUF) c->slot_used[b->id] = false;
    pthread_mutex_unlock(&c->tx);
    b->buffer = NULL;
    return TGUI_ERR_OK;
}

tgui_err tgui_surface_view_set_buffer(tgui_connection c, tgui_activity a, tgui_view v, tgui_hardware_buffer *b) {
    (void)a; (void)v;
    pthread_mutex_lock(&c->tx);
    bool ok = send_msg(c, M_FRAME, (uint32_t)b->id, 0);
    pthread_mutex_unlock(&c->tx);
    return ok ? TGUI_ERR_OK : TGUI_ERR_CONNECTION_LOST;
}

/* ---- o resto so precisa existir ---- */
tgui_err tgui_activity_create(tgui_connection c, tgui_activity *a, tgui_activity_type t, tgui_task *k, bool i) {
    (void)t; (void)k; (void)i;
    *a = 1;
    atomic_store(&c->activity, 1);
    return TGUI_ERR_OK;
}
tgui_err tgui_activity_finish(tgui_connection c, tgui_activity a) { (void)c; (void)a; return TGUI_ERR_OK; }
tgui_err tgui_activity_set_task_description(tgui_connection c, tgui_activity a, const void *i, size_t s, const char *l) {
    (void)c; (void)a; (void)i; (void)s; (void)l; return TGUI_ERR_OK;
}
tgui_err tgui_activity_set_orientation(tgui_connection c, tgui_activity a, tgui_orientation o) {
    (void)c; (void)a; (void)o; return TGUI_ERR_OK;
}
tgui_err tgui_activity_configure_insets(tgui_connection c, tgui_activity a, tgui_inset v, tgui_inset_behaviour b) {
    (void)c; (void)a; (void)v; (void)b; return TGUI_ERR_OK;
}
tgui_err tgui_create_surface_view(tgui_connection c, tgui_activity a, tgui_view *v, const tgui_view *p,
                                  tgui_view_visibility vis, bool kb) {
    (void)c; (void)a; (void)p; (void)vis; (void)kb; *v = 1; return TGUI_ERR_OK;
}
tgui_err tgui_surface_view_config(tgui_connection c, tgui_activity a, tgui_view v, tgui_color bg,
                                  tgui_surface_view_dimension_mismatch x, tgui_surface_view_dimension_mismatch y, float fr) {
    (void)c; (void)a; (void)v; (void)bg; (void)x; (void)y; (void)fr; return TGUI_ERR_OK;
}
tgui_err tgui_send_touch_event(tgui_connection c, tgui_activity a, tgui_view v, bool s) {
    (void)c; (void)a; (void)v; (void)s; return TGUI_ERR_OK;
}
tgui_err tgui_focus(tgui_connection c, tgui_activity a, tgui_view v, bool f) {
    (void)c; (void)a; (void)v; (void)f; return TGUI_ERR_OK;
}
