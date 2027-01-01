/* The capture thread when the compositor ends its connection, against a stand-in for one. */
#include "capture/tr_capture_hypr.c"

#include <stdarg.h>
#include <sys/socket.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static atomic_int g_opened, g_errors;
static int g_hang_ups; /* the first connections, which end with an error */
static int g_away_ms;  /* how long the only monitor is missing on the connections after these */
static int g_server = -1;

static void send_event(int fd, uint32_t object, uint32_t opcode, const void *args, size_t len) {
    uint32_t msg[32] = {object, (uint32_t)(8 + len) << 16 | opcode};
    if (len) memcpy(msg + 2, args, len);
    (void)!send(fd, msg, 8 + len, MSG_NOSIGNAL);
}

static void send_global(int fd, uint32_t registry, uint32_t name, const char *interface, uint32_t version) {
    uint32_t args[16] = {name, (uint32_t)strlen(interface) + 1};
    size_t words = 2 + (args[1] + 3) / 4;
    memcpy(args + 2, interface, args[1]);
    args[words++] = version;
    send_event(fd, registry, 0, args, words * 4);
}

/* A compositor with one monitor, as far as the capture needs it before the first frame. */
static void *serve(void *arg) {
    int fd = g_server, away_ms = *(int *)arg;
    free(arg);
    uint32_t registry = 0, buf[1024];
    int64_t start = mono_us();
    bool announced = false;
    for (;;) {
        if (registry && !announced && away_ms >= 0 && mono_us() - start >= away_ms * 1000LL) {
            send_global(fd, registry, 3, "wl_output", 4);
            announced = true;
        }
        struct pollfd p = {.fd = fd, .events = POLLIN};
        if (poll(&p, 1, 10) <= 0) continue;
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        for (uint32_t *m = buf; m < buf + n / 4; m += m[1] >> 18) {
            uint32_t opcode = m[1] & 0xffff, last = m[(m[1] >> 18) - 1];
            if (m[0] == 1 && opcode == 1) { /* get_registry */
                registry = last;
                send_global(fd, registry, 1, "wl_shm", 1);
                send_global(fd, registry, 2, "zwlr_screencopy_manager_v1", 3);
                if (away_ms == 0) {
                    send_global(fd, registry, 3, "wl_output", 4);
                    announced = true;
                }
            } else if (m[0] == 1 && opcode == 0) { /* sync */
                send_event(fd, last, 0, &(uint32_t){1}, 4);
            } else if (m[0] == registry && m[2] == 3) { /* bind the monitor */
                struct { uint32_t length; char text[8]; } name = {5, "DP-4"};
                send_event(fd, last, 4, &name, sizeof(name));
                send_event(fd, last, 2, NULL, 0);
            }
        }
    }
    close(fd);
    return NULL;
}

/* This replaces the one in libwayland-client. */
struct wl_display *wl_display_connect(const char *name) {
    (void)name;
    int fds[2], n = atomic_fetch_add(&g_opened, 1), *away_ms = malloc(sizeof(int));
    pthread_t t;
    CHECK(away_ms && socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0);
    *away_ms = n < g_hang_ups ? 0 : g_away_ms;
    g_server = fds[1];
    CHECK(pthread_create(&t, NULL, serve, away_ms) == 0 && pthread_detach(t) == 0);
    return wl_display_connect_to_fd(fds[0]);
}

/* Called between reading and the next write: what Hyprland does with a frame request for a
 * monitor which has just gone, with another request on its way. */
void tr_capture_sync_cursor_hide(tr_capture_t *cap) {
    if (atomic_load(&g_opened) > g_hang_ups) return;
    struct { uint32_t about, code, length; char text[16]; } error =
        {1, WL_DISPLAY_ERROR_IMPLEMENTATION, 15, "invalid output"};
    send_event(g_server, 1, 0, &error, sizeof(error));
    shutdown(g_server, SHUT_RDWR);
    wl_callback_destroy(wl_display_sync(cap->dpy));
}

static void on_log(const char *format, va_list args) {
    char line[256];
    vsnprintf(line, sizeof(line), format, args);
    if (strstr(line, "invalid output")) atomic_fetch_add(&g_errors, 1);
}

/* Not used here. */
tr_capture_backend_t tr_capture_detect_backend(void) { return (tr_capture_backend_t)0; }
int tr_capture_list_displays(tr_display_t *out, int max_out) { (void)out; (void)max_out; return 0; }
void tr_capture_release_cursor_hide(tr_capture_t *cap) { (void)cap; }
bool tr_capture_sway_is_owned_headless(const char *name) { (void)name; return false; }
void tr_capture_wake_dpms(void) {}
tr_capture_pw_t *tr_capture_pw_create_ex(tr_portal_session_t *portal, uint32_t node_id, uint32_t w,
                                         uint32_t h, int fps, bool no_dmabuf, bool cursor,
                                         tr_frame_cb cb, void *userdata) {
    (void)portal; (void)node_id; (void)w; (void)h; (void)fps; (void)no_dmabuf; (void)cursor;
    (void)cb; (void)userdata;
    return NULL;
}
void tr_capture_pw_destroy(tr_capture_pw_t *pw) { (void)pw; }
void tr_capture_pw_disable_dmabuf(tr_capture_pw_t *pw) { (void)pw; }
void tr_capture_pw_request_settle(tr_capture_pw_t *pw) { (void)pw; }
void tr_capture_pw_set_fps(tr_capture_pw_t *pw, int fps) { (void)pw; (void)fps; }
void tr_capture_pw_set_hdr(tr_capture_pw_t *pw, bool hdr) { (void)pw; (void)hdr; }
void tr_capture_pw_set_show_cursor(tr_capture_pw_t *pw, bool show) { (void)pw; (void)show; }
tr_portal_session_t *tr_portal_physical_acquire(bool cursor, const tr_display_t *outputs, int count,
                                                tr_portal_startup_t *startup) {
    (void)cursor; (void)outputs; (void)count; (void)startup;
    return NULL;
}
void tr_portal_physical_release(tr_portal_session_t *ps) { (void)ps; }
uint32_t tr_portal_session_display_node(tr_portal_session_t *ps, char *id, size_t cap) {
    (void)ps; (void)id; (void)cap;
    return 0;
}
uint32_t tr_portal_session_stream_node_id(const tr_portal_session_t *ps) { (void)ps; return 0; }
void tr_portal_session_unref(tr_portal_session_t *ps) { (void)ps; }
tr_portal_session_t *tr_portal_virtual_acquire(uint32_t *w, uint32_t *h) { (void)w; (void)h; return NULL; }
bool tr_portal_virtual_is_id(const char *id) { (void)id; return false; }

static void on_frame(const tr_frame_t *frame, void *userdata) { (void)frame; (void)userdata; }

static tr_capture_t *start(int hang_ups, int away_ms) {
    g_hang_ups = hang_ups;
    g_away_ms = away_ms;
    atomic_store(&g_opened, 0);
    atomic_store(&g_errors, 0);
    tr_capture_t *cap = tr_capture_create("DP-4", 60, on_frame, NULL);
    CHECK(cap && tr_capture_start(cap) == 0);
    return cap;
}

static void wait_opened(tr_capture_t *cap, int count) {
    for (int i = 0; i < 500 && atomic_load(&g_opened) < count && tr_capture_is_active(cap); i++) usleep(10000);
    CHECK(atomic_load(&g_opened) == count);
}

/* How long it takes until the capture has ended by itself. */
static int64_t ended_after_ms(tr_capture_t *cap) {
    int64_t t = mono_us();
    while (tr_capture_is_active(cap) && mono_us() - t < 20000000LL) usleep(10000);
    CHECK(!tr_capture_is_active(cap));
    tr_capture_destroy(cap);
    return (mono_us() - t) / 1000;
}

int main(void) {
    wl_log_set_handler_client(on_log);

    /* It connects again and goes on, and the compositor's reason was read. */
    tr_capture_t *cap = start(2, 0);
    wait_opened(cap, 3);
    CHECK(atomic_load(&g_errors) == 2);
    usleep(200000);
    CHECK(tr_capture_is_active(cap) && atomic_load(&g_opened) == 3 && cap->active_frame);
    /* Stopping it does not connect again. */
    tr_capture_destroy(cap);
    CHECK(atomic_load(&g_opened) == 3);

    /* The only monitor is away when it connects again, and comes back after two seconds. */
    cap = start(1, 2000);
    wait_opened(cap, 2);
    usleep(1500000);
    CHECK(tr_capture_is_active(cap) && !cap->active_frame);
    usleep(1000000);
    CHECK(tr_capture_is_active(cap) && cap->active_frame && atomic_load(&g_opened) == 2);
    tr_capture_destroy(cap);

    /* Stopping during that wait is quick. */
    cap = start(1, -1);
    wait_opened(cap, 2);
    usleep(300000);
    int64_t t = mono_us();
    tr_capture_destroy(cap);
    CHECK(mono_us() - t < 1000000LL);

    /* It ends if no monitor comes back, and at once if there was none to begin with. */
    int64_t ms = ended_after_ms(start(1, -1));
    CHECK(ms > 4000 && atomic_load(&g_opened) == 2);
    ms = ended_after_ms(start(0, -1));
    CHECK(ms < 1000 && atomic_load(&g_opened) == 1);

    /* A compositor which never lets a frame through still ends the capture. */
    ended_after_ms(start(1000, 0));
    CHECK(atomic_load(&g_opened) == TR_RECONNECT_TRIES + 1);
    puts("test_capture_reconnect: ok");
    return 0;
}
