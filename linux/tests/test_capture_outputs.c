/* The captured output when monitors go away and come back, without a compositor. */
#include "capture/tr_capture_wayland.c"

#include <stdarg.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

/* These replace the ones in libwayland-client: every request succeeds. */
static char  g_proxies[64];
static int   g_proxy_count;
static void *g_captured; /* the output of the last capture request */

struct wl_proxy *wl_proxy_marshal_flags(struct wl_proxy *proxy, uint32_t opcode,
                                        const struct wl_interface *interface,
                                        uint32_t version, uint32_t flags, ...) {
    (void)proxy; (void)opcode; (void)version; (void)flags;
    if (interface == &zwlr_screencopy_frame_v1_interface) {
        va_list ap;
        va_start(ap, flags);
        (void)va_arg(ap, void *); /* new_id */
        (void)va_arg(ap, int);    /* overlay_cursor */
        g_captured = va_arg(ap, void *);
        va_end(ap);
    }
    if (!interface) return NULL;
    CHECK(g_proxy_count < (int)sizeof(g_proxies));
    return (struct wl_proxy *)&g_proxies[g_proxy_count++];
}
int wl_proxy_add_listener(struct wl_proxy *p, void (**impl)(void), void *data) {
    (void)p; (void)impl; (void)data;
    return 0;
}
uint32_t wl_proxy_get_version(struct wl_proxy *p) { (void)p; return 4; }
void wl_proxy_destroy(struct wl_proxy *p) { (void)p; }

bool tr_capture_sway_is_owned_headless(const char *name) { (void)name; return false; }

int tr_capture_list_displays(tr_display_t *out, int max_out) {
    (void)max_out;
    memset(out, 0, sizeof(*out));
    snprintf(out->id, sizeof(out->id), "DP-5");
    out->primary = true;
    return 1;
}

static struct wl_output *plug(tr_capture_t *cap, uint32_t global, const char *name) {
    registry_handle_global(cap, NULL, global, wl_output_interface.name, 4);
    for (int i = 0; i < TR_MAX_OUTPUTS; i++) {
        wl_output_entry_t *e = &cap->outputs[i];
        if (!e->output || e->global_name != global) continue;
        output_handle_name(e, e->output, name);
        output_handle_done(e, e->output);
        return e->output;
    }
    CHECK(false);
    return NULL;
}

int main(void) {
    static tr_capture_t cap;
    snprintf(cap.display_id, sizeof(cap.display_id), "DP-4");
    cap.screencopy_mgr = (struct zwlr_screencopy_manager_v1 *)&g_proxies[g_proxy_count++];
    struct wl_output *dp5 = plug(&cap, 1, "DP-5");
    struct wl_output *dp4 = plug(&cap, 2, "DP-4");
    cap.wayland_initialized = true;
    cap.target_output = select_target_output(&cap);
    CHECK(cap.target_output == dp4);

    /* Another monitor shows while the chosen one is away. */
    registry_handle_global_remove(&cap, NULL, 2);
    CHECK(cap.target_output == dp5 && g_captured == dp5);

    /* One which was not chosen changes nothing. */
    struct zwlr_screencopy_frame_v1 *frame = cap.active_frame;
    plug(&cap, 3, "HDMI-A-2");
    CHECK(cap.target_output == dp5 && cap.active_frame == frame);

    /* The chosen one is back, with a request for the other one still open. */
    cap.use_damage_next = true;
    dp4 = plug(&cap, 4, "DP-4");
    CHECK(cap.target_output == dp4 && g_captured == dp4);
    CHECK(cap.active_frame != frame && !cap.use_damage_next);
    CHECK(strcmp(cap.target_output_name, "DP-4") == 0);

    /* A later event of the same output does not start again. */
    frame = cap.active_frame;
    for (int i = 0; i < TR_MAX_OUTPUTS; i++) {
        if (cap.outputs[i].output == dp4) output_handle_done(&cap.outputs[i], dp4);
    }
    CHECK(cap.active_frame == frame);
    puts("test_capture_outputs: ok");
    return 0;
}
