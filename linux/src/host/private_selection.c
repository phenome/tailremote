#include "private_selection.h"
#include "wlr-data-control-unstable-v1-client-protocol.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char *const text_types[] = {"text/plain;charset=utf-8", "text/plain", "UTF8_STRING"};

struct offer {
    struct zwlr_data_control_offer_v1 *proxy;
    const char *text;
    bool secret, files;
};

struct outgoing {
    int fd;
    const uint8_t *ptr;
    size_t left;
    int64_t deadline;
};

struct selection {
    struct wl_display *display;
    struct wl_callback *publication;
    struct wl_registry *registry;
    struct wl_seat *seat;
    struct zwlr_data_control_manager_v1 *manager;
    struct zwlr_data_control_device_v1 *device;
    struct offer incoming, current;
    bool seen, changed, broken, synced;
    struct zwlr_data_control_source_v1 *source;
    uint8_t *bytes;
    size_t size, html;
    struct outgoing sends[8];
};

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void global(void *data, struct wl_registry *registry, uint32_t id,
                   const char *type, uint32_t version) {
    struct selection *s = data;
    (void)version;
    if (!s->seat && !strcmp(type, "wl_seat"))
        s->seat = wl_registry_bind(registry, id, &wl_seat_interface, 1);
    if (!s->manager && !strcmp(type, zwlr_data_control_manager_v1_interface.name))
        s->manager = wl_registry_bind(registry, id, &zwlr_data_control_manager_v1_interface, 1);
}

static void removed(void *data, struct wl_registry *registry, uint32_t id) {
    (void)data; (void)registry; (void)id;
}

static const struct wl_registry_listener registry_events = {global, removed};

static void mime(void *data, struct zwlr_data_control_offer_v1 *proxy, const char *type) {
    struct selection *s = data;
    struct offer *o = &s->incoming;
    if (o->proxy != proxy) { s->broken = true; return; }
    if (!strcasecmp(type, "x-kde-passwordManagerHint")) o->secret = true;
    if (!strcasecmp(type, "text/uri-list") || !strcasecmp(type, "x-special/gnome-copied-files"))
        o->files = true;
    for (size_t i = 0; i < sizeof(text_types)/sizeof(*text_types); i++) {
        if (o->text == text_types[i]) break;
        if (!strcmp(type, text_types[i])) { o->text = text_types[i]; break; }
    }
}

static const struct zwlr_data_control_offer_v1_listener offer_events = {mime};

static void discard(struct offer *o) {
    if (o->proxy) zwlr_data_control_offer_v1_destroy(o->proxy);
    *o = (struct offer){0};
}

static void offered(void *data, struct zwlr_data_control_device_v1 *device,
                    struct zwlr_data_control_offer_v1 *proxy) {
    struct selection *s = data;
    (void)device;
    discard(&s->incoming);
    s->incoming.proxy = proxy;
    zwlr_data_control_offer_v1_add_listener(proxy, &offer_events, s);
}

static void selected(void *data, struct zwlr_data_control_device_v1 *device,
                     struct zwlr_data_control_offer_v1 *proxy) {
    struct selection *s = data;
    (void)device;
    if (proxy != s->incoming.proxy) { s->broken = true; return; }
    discard(&s->current);
    s->current = s->incoming;
    s->incoming = (struct offer){0};
    s->changed = s->seen;
    s->seen = true;
}

static void finished(void *data, struct zwlr_data_control_device_v1 *device) {
    (void)device;
    ((struct selection *)data)->broken = true;
}

static const struct zwlr_data_control_device_v1_listener device_events = {
    .data_offer = offered, .selection = selected, .finished = finished,
};

static void synced(void *data, struct wl_callback *cb, uint32_t serial) {
    struct selection *s = data;
    (void)serial;
    if (cb == s->publication) {
        wl_callback_destroy(cb);
        s->publication = NULL;
    } else s->synced = true;
}

static const struct wl_callback_listener sync_events = {synced};

static void close_send(struct outgoing *out) {
    if (out->ptr) close(out->fd);
    *out = (struct outgoing){0};
}

static void retire(struct selection *s) {
    for (size_t i = 0; i < sizeof(s->sends)/sizeof(*s->sends); i++) close_send(&s->sends[i]);
    if (s->source) zwlr_data_control_source_v1_destroy(s->source);
    s->source = NULL;
    free(s->bytes);
    s->bytes = NULL;
}

static void send_data(void *data, struct zwlr_data_control_source_v1 *source,
                      const char *type, int32_t fd) {
    struct selection *s = data;
    bool html = !strcmp(type, "text/html");
    bool text = false;
    for (size_t i = 0; i < sizeof(text_types)/sizeof(*text_types); i++)
        if (!strcmp(type, text_types[i])) text = true;
    size_t len = html ? s->html : s->size - s->html;
    if (source == s->source && len && (html || text) && fcntl(fd, F_SETFL, O_NONBLOCK) == 0) {
        for (size_t i = 0; i < sizeof(s->sends)/sizeof(*s->sends); i++) {
            if (s->sends[i].ptr) continue;
            s->sends[i] = (struct outgoing){fd, s->bytes + (html ? 0 : s->html), len, now_ms() + 5000};
            return;
        }
    }
    close(fd);
}

static void cancelled(void *data, struct zwlr_data_control_source_v1 *source) {
    struct selection *s = data;
    if (s->source == source) retire(s);
}

static const struct zwlr_data_control_source_v1_listener source_events = {send_data, cancelled};

// Only the clipboard thread reads this display. Bound all waits, including
// registry discovery, so a stuck compositor cannot block teardown.
bool selection_poll(struct selection *s, int timeout) {
    if (s->broken || wl_display_dispatch_pending(s->display) < 0) return false;
    struct pollfd fds[1 + sizeof(s->sends)/sizeof(*s->sends)];
    fds[0] = (struct pollfd){.fd = wl_display_get_fd(s->display), .events = POLLIN};
    if (wl_display_flush(s->display) < 0) {
        if (errno != EAGAIN) return false;
        fds[0].events |= POLLOUT;
    }
    for (size_t i = 0; i < sizeof(s->sends)/sizeof(*s->sends); i++) {
        struct outgoing *out = &s->sends[i];
        if (out->ptr && now_ms() >= out->deadline) close_send(out);
        fds[i+1] = (struct pollfd){.fd = out->ptr ? out->fd : -1, .events = POLLOUT};
    }
    int n = poll(fds, sizeof(fds)/sizeof(*fds), timeout);
    if (n < 0) return errno == EINTR;
    if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) return false;
    for (size_t i = 0; i < sizeof(s->sends)/sizeof(*s->sends); i++) {
        struct outgoing *out = &s->sends[i];
        if (!fds[i+1].revents) continue;
        ssize_t sent = write(out->fd, out->ptr, out->left);
        if (sent < 0 && (errno == EAGAIN || errno == EINTR)) continue;
        if (sent <= 0 || (size_t)sent == out->left) close_send(out);
        else { out->ptr += sent; out->left -= sent; }
    }
    if ((fds[0].revents & POLLIN) && wl_display_dispatch(s->display) < 0) return false;
    return !s->broken;
}

static bool sync_display(struct selection *s, clip_live_fn live) {
    struct wl_callback *cb = wl_display_sync(s->display);
    if (!cb) return false;
    s->synced = false;
    wl_callback_add_listener(cb, &sync_events, s);
    int64_t deadline = now_ms() + 1500;
    while (!s->synced && live() && now_ms() < deadline && selection_poll(s, 10)) {}
    wl_callback_destroy(cb);
    return s->synced && !s->broken && live();
}

void selection_close(struct selection *s) {
    if (!s) return;
    retire(s);
    if (s->publication) wl_callback_destroy(s->publication);
    discard(&s->incoming);
    discard(&s->current);
    if (s->device) zwlr_data_control_device_v1_destroy(s->device);
    if (s->manager) zwlr_data_control_manager_v1_destroy(s->manager);
    if (s->seat) wl_seat_destroy(s->seat);
    if (s->registry) wl_registry_destroy(s->registry);
    if (s->display) wl_display_disconnect(s->display);
    free(s);
}

enum clip_result selection_open(struct selection **out, clip_live_fn live) {
    struct selection *s = calloc(1, sizeof(*s));
    if (!s) return CLIP_READ;
    enum clip_result result = CLIP_READ;
    s->display = wl_display_connect(NULL);
    if (!s->display) goto fail;
    s->registry = wl_display_get_registry(s->display);
    if (!s->registry || wl_registry_add_listener(s->registry, &registry_events, s) ||
        !sync_display(s, live)) goto fail;
    if (!s->manager || !s->seat) {
        result = CLIP_UNAVAILABLE;
        goto fail;
    }
    s->device = zwlr_data_control_manager_v1_get_data_device(s->manager, s->seat);
    if (!s->device || zwlr_data_control_device_v1_add_listener(s->device, &device_events, s) ||
        selection_watch(s, live) != CLIP_OK) goto fail;
    *out = s;
    return CLIP_OK;
fail:
    selection_close(s);
    return result;
}

enum clip_result selection_watch(struct selection *s, clip_live_fn live) {
    if (!sync_display(s, live) || !s->seen) return CLIP_READ;
    s->changed = false;
    return CLIP_OK;
}

enum clip_result selection_check(struct selection *s, clip_live_fn live) {
    if (!sync_display(s, live)) return CLIP_READ;
    return s->changed ? CLIP_CHANGED : CLIP_OK;
}

enum clip_result selection_read(struct selection *s, uint8_t **bytes, size_t *len, clip_live_fn live) {
    if (!s->current.proxy) return CLIP_EMPTY;
    if (s->current.secret) return CLIP_PROTECTED;
    if (s->current.files || !s->current.text) return CLIP_FORMAT;
    int p[2];
    if (pipe2(p, O_CLOEXEC)) return CLIP_READ;
    if (fcntl(p[0], F_SETFL, O_NONBLOCK) < 0) {
        close(p[0]); close(p[1]); return CLIP_READ;
    }
    zwlr_data_control_offer_v1_receive(s->current.proxy, s->current.text, p[1]);
    close(p[1]);
    size_t used = 0, cap = 8192;
    uint8_t *buf = malloc(cap);
    int64_t deadline = now_ms() + 5000;
    enum clip_result result = CLIP_READ;
    while (buf && live() && now_ms() < deadline && selection_poll(s, 0)) {
        if (s->changed) { result = CLIP_CHANGED; break; }
        ssize_t n = read(p[0], buf + used, cap - used);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno != EAGAIN) break;
            struct pollfd fd = {.fd = p[0], .events = POLLIN};
            poll(&fd, 1, 2);
            continue;
        }
        if (!n) {
            result = selection_check(s, live);
            if (result == CLIP_OK && !used) result = CLIP_EMPTY;
            break;
        }
        used += (size_t)n;
        if (used > CLIP_LIMIT) { result = CLIP_LARGE; break; }
        if (used == cap) {
            cap = cap == CLIP_LIMIT ? cap + 1 : cap * 2;
            uint8_t *larger = realloc(buf, cap);
            if (!larger) break;
            buf = larger;
        }
    }
    close(p[0]);
    if (result == CLIP_OK) { *bytes = buf; *len = used; }
    else free(buf);
    return result;
}

// Publish both representations in one selection. Applications without HTML
// support can request the supplied plain text without a second clipboard write.
enum clip_result selection_publish(struct selection *s, uint8_t **bytes, size_t size,
                                   size_t html, clip_live_fn live) {
    struct zwlr_data_control_source_v1 *source = zwlr_data_control_manager_v1_create_data_source(s->manager);
    if (!source) return CLIP_WRITE;
    if (zwlr_data_control_source_v1_add_listener(source, &source_events, s)) {
        zwlr_data_control_source_v1_destroy(source);
        return CLIP_WRITE;
    }
    if (html) zwlr_data_control_source_v1_offer(source, "text/html");
    if (size > html) {
        for (size_t i = 0; i < sizeof(text_types)/sizeof(*text_types); i++)
            zwlr_data_control_source_v1_offer(source, text_types[i]);
    }
    enum clip_result result = selection_check(s, live);
    if (result != CLIP_OK || !live()) {
        zwlr_data_control_source_v1_destroy(source);
        return result == CLIP_CHANGED ? result : CLIP_WRITE;
    }
    zwlr_data_control_device_v1_set_selection(s->device, source);
    retire(s);
    s->source = source;
    s->bytes = *bytes;
    *bytes = NULL;
    s->size = size;
    s->html = html;
    // set_selection cannot be withdrawn. Keep its barrier separate from
    // cancellable reads and let the worker service it across route resets.
    s->publication = wl_display_sync(s->display);
    if (!s->publication || wl_callback_add_listener(s->publication, &sync_events, s)) {
        s->broken = true;
        return CLIP_UNKNOWN;
    }
    return CLIP_PENDING;
}

enum clip_result selection_status(struct selection *s) {
    if (!s || s->broken) return CLIP_UNKNOWN;
    if (!s->source) return CLIP_CHANGED;
    return s->publication ? CLIP_PENDING : CLIP_OK;
}
