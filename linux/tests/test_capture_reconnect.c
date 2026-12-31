/* The capture thread when the compositor ends its connection, without a compositor. */
#include "capture/tr_capture_hypr.c"

#include <sys/socket.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static atomic_int g_opened, g_errors;
static int g_hang_ups; /* the first connections, which end with an error */
static int g_peer = -1;

/* What Hyprland does with a frame request for a monitor which has just gone. */
static void end_with_error(int fd) {
    struct { uint32_t object, header, about, code, length; char text[16]; } ev =
        {1, (uint32_t)sizeof(ev) << 16, 1, WL_DISPLAY_ERROR_IMPLEMENTATION, 15, "invalid output"};
    CHECK(write(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev));
    close(fd);
}

bool tr_capture_open_wayland(tr_capture_t *cap) {
    int fds[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0);
    cap->dpy = wl_display_connect_to_fd(fds[0]);
    CHECK(cap->dpy);
    if (atomic_fetch_add(&g_opened, 1) < g_hang_ups) end_with_error(fds[1]);
    else g_peer = fds[1];
    return true;
}
void tr_capture_close_wayland(tr_capture_t *cap) {
    if (wl_display_get_error(cap->dpy) == EPROTO) atomic_fetch_add(&g_errors, 1);
    wl_display_disconnect(cap->dpy);
    cap->dpy = NULL;
}
void tr_capture_start_frame(tr_capture_t *cap) {
    wl_callback_destroy(wl_display_sync(cap->dpy)); /* a request on its way when the connection ends */
}

/* Not used here. */
tr_capture_backend_t tr_capture_detect_backend(void) { return (tr_capture_backend_t)0; }
int tr_capture_list_displays(tr_display_t *out, int max_out) { (void)out; (void)max_out; return 0; }
void tr_capture_release_cursor_hide(tr_capture_t *cap) { (void)cap; }
void tr_capture_sync_cursor_hide(tr_capture_t *cap) { (void)cap; }
void tr_capture_release_dmabufs(tr_capture_t *cap) { (void)cap; }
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

static tr_capture_t *start(int hang_ups) {
    g_hang_ups = hang_ups;
    atomic_store(&g_opened, 0);
    atomic_store(&g_errors, 0);
    tr_capture_t *cap = tr_capture_create("DP-4", 60, on_frame, NULL);
    CHECK(cap && tr_capture_start(cap) == 0);
    return cap;
}

int main(void) {
    /* It connects again and goes on, and the compositor's reason was read. */
    tr_capture_t *cap = start(2);
    for (int i = 0; i < 500 && atomic_load(&g_opened) < 3 && tr_capture_is_active(cap); i++) usleep(10000);
    CHECK(atomic_load(&g_opened) == 3 && atomic_load(&g_errors) == 2);
    usleep(200000);
    CHECK(tr_capture_is_active(cap) && atomic_load(&g_opened) == 3);

    /* Stopping it does not connect again. */
    tr_capture_destroy(cap);
    CHECK(atomic_load(&g_opened) == 3);
    close(g_peer);

    /* A compositor which never lets a frame through still ends the capture. */
    cap = start(1000);
    for (int i = 0; i < 1000 && tr_capture_is_active(cap); i++) usleep(10000);
    CHECK(!tr_capture_is_active(cap));
    CHECK(atomic_load(&g_opened) == TR_RECONNECT_TRIES + 1);
    tr_capture_destroy(cap);
    puts("test_capture_reconnect: ok");
    return 0;
}
