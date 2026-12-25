#include "tr_host_internal.h"
#include "capture/tr_capture_internal.h"
#include "worker/session.h"
#include "hyprland-lock-notify-v1-client-protocol.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <jansson.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

struct bridge {
    struct session login;
    struct hyprland_lock_notification_v1 *notification;
    const char *pin;
    int replies;
    bool locked, failed;
};

static void transition(void *data, struct hyprland_lock_notification_v1 *notification) {
    (void)notification;
    ((struct bridge *)data)->locked = true;
}

static const struct hyprland_lock_notification_v1_listener lock_events = {
    .locked = transition, .unlocked = transition,
};

static void global(void *data, struct wl_registry *registry, uint32_t name,
                   const char *interface, uint32_t version) {
    (void)version;
    struct bridge *b = data;
    if (strcmp(interface, hyprland_lock_notifier_v1_interface.name) || b->notification) return;
    struct hyprland_lock_notifier_v1 *manager =
        wl_registry_bind(registry, name, &hyprland_lock_notifier_v1_interface, 1);
    if (manager) {
        b->notification = hyprland_lock_notifier_v1_get_lock_notification(manager);
        hyprland_lock_notifier_v1_destroy(manager);
    }
    if (!b->notification ||
        hyprland_lock_notification_v1_add_listener(b->notification, &lock_events, b))
        b->failed = true;
}

static void removed(void *data, struct wl_registry *registry, uint32_t name) {
    (void)data; (void)registry; (void)name;
}

static const struct wl_registry_listener registry_events = {global, removed};

static int64_t boot_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool publish(const char *json) {
    size_t n = strlen(json);
    uint32_t length = htonl(n + 1);
    struct iovec record[] = {{&length, 4}, {"\1", 1}, {(void *)json, n}};
    return n <= 65536 && writev(1, record, 3) == (ssize_t)n + 5;
}

static bool read_all(void *dst, size_t size) {
    while (size) {
        ssize_t n = read(0, dst, size);
        if (n <= 0) return false;
        dst = (char *)dst + n;
        size -= n;
    }
    return true;
}

static uint32_t request(void) {
    uint32_t length;
    char buf[257];
    if (!read_all(&length, 4)) return 0;
    length = ntohl(length);
    if (length < 2 || length > sizeof(buf) || !read_all(buf, length) || buf[0] != 1) return 0;
    json_t *obj = json_loadb(buf + 1, length - 1, JSON_REJECT_DUPLICATES, NULL);
    const char *t, *op;
    json_int_t id;
    bool valid = !json_unpack(obj, "{s:s,s:I,s:s!}", "t", &t, "id", &id, "op", &op) &&
                 !strcmp(t, "rpc") && !strcmp(op, "status") && id > 0 && id <= UINT32_MAX;
    json_decref(obj);
    return valid ? (uint32_t)id : 0;
}

static char *status_result(uint32_t id, tr_display_t *list, int count, const char *pin) {
    tr_jb_t jb;
    tr_jb_init(&jb, 1024);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_str(&jb, "t", "result");
    tr_jb_kv_uint(&jb, "id", id);
    tr_jb_kv_int(&jb, "status", count < 0 ? 503 : 200);
    tr_jb_kv_obj_begin(&jb, "body");
    if (count < 0) {
        tr_jb_kv_str(&jb, "code", "displays_failed");
        tr_jb_kv_str(&jb, "error", "Could not read displays");
    } else {
        tr_jb_kv_str(&jb, "platform", "linux");
        tr_jb_kv_bool(&jb, "virtualDisplays", false);
        tr_jb_kv_bool(&jb, "displayModes", false);
        tr_jb_kv_arr_begin(&jb, "displays");
        for (int i = 0; i < count; i++) {
            if (!pin || !strcmp(pin, list[i].id)) tr_host_write_display_json(&jb, &list[i]);
        }
        tr_jb_arr_end(&jb);
    }
    tr_jb_obj_end(&jb);
    tr_jb_obj_end(&jb);
    return tr_jb_take(&jb, NULL);
}

static void *fail_request(struct bridge *b, const char *code) {
    send(b->replies, code, strlen(code), 0);
    return NULL;
}

/* Never block the guard on a partial request or a compositor roundtrip.
 * Only the guard can publish a reply. The process owns both threads. */
static void *serve(void *data) {
    struct bridge *b = data;
    uint32_t last = 0;
    for (;;) {
        uint32_t id = request();
        if (id <= last) return fail_request(b, "protocol_failed");
        last = id;
        struct wl_display *dpy = wl_display_connect(NULL);
        if (dpy && !session_matches(&b->login, dpy)) {
            wl_display_disconnect(dpy);
            return fail_request(b, "session_failed");
        }
        tr_display_t list[TR_MAX_DISPLAYS];
        int n = tr_capture_list_connected(dpy, list, TR_MAX_DISPLAYS);
        char *json = status_result(id, list, n, b->pin);
        if (!json || send(b->replies, json, strlen(json), 0) < 0) {
            free(json);
            return fail_request(b, "read_failed");
        }
        free(json);
    }
}

static const char *guard(struct bridge *b, struct wl_display *dpy, bool control) {
    // Include suspend time and scheduler pauses between successful checks.
    int64_t deadline = boot_ms() + 500;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    if (!reg || wl_registry_add_listener(reg, &registry_events, b) ||
        wl_display_roundtrip(dpy) < 0 || wl_display_roundtrip(dpy) < 0) return "session_failed";
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair)) return "read_failed";
    b->replies = pair[1];
    pthread_t thread;
    if (pthread_create(&thread, NULL, serve, b)) return "read_failed";
    char reply[65537];
    snprintf(reply, sizeof(reply), "{\"t\":\"bridge\",\"v\":2,\"control\":%s,\"pinned\":%s}",
             control ? "true" : "false", b->pin ? "true" : "false");
    struct pollfd fds[] = {{0, 0, 0}, {1, 0, 0}, {wl_display_get_fd(dpy), POLLIN, 0},
                           {pair[0], POLLIN, 0}};
    for (;;) {
        const char *error = session_check(&b->login);
        if (b->locked) return "session_locked";
        if (error) return error;
        if (b->failed || boot_ms() >= deadline) return "session_failed";
        deadline = boot_ms() + 500;
        if (poll(fds, 4, *reply ? 0 : 50) < 0) return "read_failed";
        if (fds[0].revents || fds[1].revents) return NULL;
        if (fds[2].revents) {
            if (wl_display_dispatch(dpy) < 0) return "session_failed";
            if (b->locked) return "session_locked";
            if (b->failed || wl_display_flush(dpy) < 0) return "session_failed";
        }
        if (*reply) {
            if (!strcmp(reply, "session_failed")) return "session_failed";
            if (!strcmp(reply, "protocol_failed")) return "protocol_failed";
            if (*reply != '{') return "read_failed";
            if (boot_ms() >= deadline) return "session_failed";
            if (!publish(reply)) {
                // Never append after a partial write.
                fputs("Desktop write failed. Sharing stopped.\n", stderr);
                _exit(1);
            }
            *reply = 0;
        }
        if (fds[3].revents) {
            ssize_t n = recv(pair[0], reply, sizeof(reply) - 1, 0);
            if (n <= 0) return "read_failed";
            reply[n] = 0;
        }
    }
}

int tr_host_stdio(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    if (fcntl(1, F_SETFL, O_NONBLOCK) < 0) return 1;
    static struct bridge b;
    if (argc >= 2 && !strcmp(argv[0], "--display")) {
        b.pin = argv[1];
        if (!*b.pin || *b.pin == '-' || strlen(b.pin) > 63 ||
            strspn(b.pin, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-") != strlen(b.pin))
            return 1;
        argc -= 2;
        argv += 2;
    }
    bool control = argc == 1 && !strcmp(argv[0], "--control");
    if (argc && !control) return 1;
    const char *socket = getenv("WAYLAND_DISPLAY");
    struct wl_display *dpy = geteuid() && socket && *socket && !getenv("WAYLAND_SOCKET")
                           ? wl_display_connect(NULL) : NULL;
    const char *error = dpy ? session_open(&b.login, dpy) : "session_failed";
    if (!error) error = guard(&b, dpy, control);
    if (error) {
        char msg[128];
        snprintf(msg, sizeof(msg), "{\"t\":\"error\",\"code\":\"%s\"}", error);
        publish(msg);
    }
    _exit(error != NULL);
}
