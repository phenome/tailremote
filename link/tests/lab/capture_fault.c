// Lab-only Wayland fault. Stop the capture connection before it can dispatch
// global_remove, without interfering with the independent login/lock guard.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>

static _Thread_local int capture;

int wl_proxy_add_listener(struct wl_proxy *proxy, void (**listener)(void), void *data) {
    typeof(&wl_proxy_add_listener) next = dlsym(RTLD_NEXT, "wl_proxy_add_listener");
    if (!strcmp(wl_proxy_get_class(proxy), "zwlr_screencopy_frame_v1")) capture = 1;
    return next(proxy, listener, data);
}

static _Thread_local int failed;

int wl_display_prepare_read(struct wl_display *display) {
    typeof(&wl_display_prepare_read) next = dlsym(RTLD_NEXT, "wl_display_prepare_read");
    int rc = next(display);
    if (!rc && capture && !rename("/work/fail-capture", "/work/paused")) {
        for (int i = 0; i < 5000 && !access("/work/paused", F_OK); ++i) usleep(1000);
        failed = 1;
    }
    return rc;
}

int wl_display_flush(struct wl_display *display) {
    typeof(&wl_display_flush) next = dlsym(RTLD_NEXT, "wl_display_flush");
    if (!failed) return next(display);
    errno = EPIPE;
    return -1;
}

struct wl_display *wl_display_connect(const char *name) {
    typeof(&wl_display_connect) next = dlsym(RTLD_NEXT, "wl_display_connect");
    if (unlink("/work/fail-inventory")) return next(name);
    errno = ECONNREFUSED;
    return NULL;
}
