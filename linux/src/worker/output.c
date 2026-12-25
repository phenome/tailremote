#include "deadline.h"
#include "output.h"
#include "tr_capture.h"
#include "util/tr_hypr.h"

#include <errno.h>
#include <jansson.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

struct output_lease {
    struct session *session;
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_output *output;
    char name[48];
    uint32_t global;
    unsigned initial_outputs;
    json_int_t monitor;
    bool watching, named, removed, uncertain, configured;
};

/* No hyprctl subprocess or environment lookup after admission. A failed
 * exchange after sending a command has an indeterminate outcome. */
static enum output_result request(struct session *s, const char *command,
                                  char *reply, size_t cap, int64_t end) {
    struct stat st;
    if (lstat(s->socket, &st) || st.st_dev != s->device || st.st_ino != s->inode)
        return OUTPUT_SESSION_FAILED;
    int fd = tr_hypr_connect_socket(s->socket, true);
    if (fd < 0) return OUTPUT_SESSION_FAILED;
    struct ucred cred;
    socklen_t size = sizeof(cred);
    enum output_result rc = OUTPUT_SESSION_FAILED;
    if (!ready_before(fd, POLLOUT, end) || getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &size) ||
        size != sizeof(cred) || cred.uid != getuid() || cred.pid != s->compositor) goto done;

    // Revocation permits only verified removal and inventory for teardown.
    if (s->revoked && atomic_load(s->revoked) &&
        (!strncmp(command, "/output create ", 15) || !strncmp(command, "/eval ", 6))) goto done;
    rc = OUTPUT_UNKNOWN;
    size_t len = strlen(command);
    if (send(fd, command, len, MSG_NOSIGNAL) != (ssize_t)len) goto done;
    size_t used = 0;
    while (used < cap && ready_before(fd, POLLIN, end)) {
        ssize_t n = recv(fd, reply + used, cap - used, 0);
        if (n < 0) break;
        if (!n) {
            if (used && !memchr(reply, 0, used)) {
                reply[used] = 0;
                rc = OUTPUT_OK;
            }
            break;
        }
        used += n;
    }
done:
    close(fd);
    return rc;
}

static int output_event(const void *data, void *proxy, uint32_t opcode,
                        const struct wl_message *message, union wl_argument *args) {
    (void)proxy;
    (void)opcode;
    if (strcmp(message->name, "name")) return 0;
    struct output_lease *l = (struct output_lease *)data;
    const char *name = args[0].s;
    if (strcmp(name, l->name)) l->uncertain = true;
    else l->named = true;
    return 0;
}

static void added(void *data, struct wl_registry *registry, uint32_t id,
                  const char *interface, uint32_t version) {
    struct output_lease *l = data;
    if (strcmp(interface, "wl_output")) return;
    if (!l->watching) {
        if (!l->global) l->initial_outputs++;
        return;
    }
    /* During creation accept exactly one new output. After binding, retain
     * that global for the entire lease, even across unrelated hotplug. */
    if (l->global || version < 4) {
        l->uncertain = true;
        return;
    }
    l->global = id;
    l->output = wl_registry_bind(registry, id, &wl_output_interface, 4);
    if (!l->output || wl_proxy_add_dispatcher((struct wl_proxy *)l->output, output_event, l, NULL)) l->uncertain = true;
}

static void removed(void *data, struct wl_registry *registry, uint32_t id) {
    struct output_lease *l = data;
    (void)registry;
    if (l->global == id) l->removed = true;
}

static void synced(void *data, struct wl_callback *callback, uint32_t serial) {
    (void)callback;
    (void)serial;
    *(bool *)data = true;
}

/* Private connection, one dispatcher. Never block on a compositor roundtrip. */
static bool sync_registry(struct output_lease *l, int64_t end) {
    static const struct wl_callback_listener listener = {.done = synced};
    bool done = false;
    struct wl_callback *cb = wl_display_sync(l->display);
    if (!cb) return false;
    int fd = wl_display_get_fd(l->display);
    if (wl_callback_add_listener(cb, &listener, &done)) goto out;
    while (!done && boot_ms() < end) {
        if (wl_display_dispatch_pending(l->display) < 0) break;
        if (done) break;
        if (wl_display_flush(l->display) < 0) {
            if (errno == EAGAIN && ready_before(fd, POLLOUT, end)) continue;
            break;
        }
        if (!ready_before(fd, POLLIN, end) || wl_display_dispatch(l->display) < 0) break;
    }
out:
    wl_callback_destroy(cb);
    return done && boot_ms() < end;
}

void output_free(struct output_lease *l) {
    if (!l) return;
    if (l->output) wl_output_destroy(l->output);
    if (l->registry) wl_registry_destroy(l->registry);
    if (l->display) wl_display_disconnect(l->display);
    free(l);
}

static bool watch(struct output_lease *l) {
    const char *display = getenv("WAYLAND_DISPLAY"), *dir = getenv("XDG_RUNTIME_DIR");
    char path[sizeof(l->session->socket)];
    if (!display || !*display || !dir) return false;
    int n = *display == '/' ? snprintf(path, sizeof(path), "%s", display)
                             : snprintf(path, sizeof(path), "%s/%s", dir, display);
    if (n <= 0 || (size_t)n >= sizeof(path)) return false;
    int fd = tr_hypr_connect_socket(path, true);
    if (fd < 0) return false;
    l->display = wl_display_connect_to_fd(fd);
    if (!l->display || !session_matches(l->session, l->display)) return false;
    l->registry = wl_display_get_registry(l->display);
    static const struct wl_registry_listener listener = {added, removed};
    return l->registry && !wl_registry_add_listener(l->registry, &listener, l) &&
           sync_registry(l, boot_ms() + 500);
}

static enum output_result inventory(struct output_lease *l, struct output_info *info,
                                    int64_t end) {
    char buf[131072];
    enum output_result rc = request(l->session, "j/monitors all", buf, sizeof(buf), end);
    if (rc != OUTPUT_OK) return rc == OUTPUT_UNKNOWN ? OUTPUT_READ_FAILED : rc;
    json_t *list = json_loads(buf, JSON_REJECT_DUPLICATES, NULL);
    rc = OUTPUT_READ_FAILED;
    if (!json_is_array(list)) goto done;
    json_t *match = NULL, *row;
    size_t i;
    json_array_foreach(list, i, row) {
        const char *name;
        if (json_unpack(row, "{s:s}", "name", &name) || !*name) goto done;
        if (strcmp(name, l->name)) continue;
        if (match) goto done;
        match = row;
    }
    if (!match) {
        rc = OUTPUT_ABSENT;
        goto done;
    }
    if (!l->global) {
        rc = OUTPUT_DENIED;
        goto done;
    }
    const char *backend;
    json_int_t id, width, height;
    int disabled;
    double scale;
    if (json_unpack(match, "{s:I,s:I,s:I,s:F,s:b,s:{s:s}}", "id", &id, "width", &width,
                    "height", &height, "scale", &scale, "disabled", &disabled,
                    "hardwareDetails", "backend", &backend) ||
        id < 0 || width < 0 || width > INT32_MAX || height < 0 || height > INT32_MAX ||
        scale < 0.1 || scale > 100)
        goto done;
    if (strcmp(backend, "headless") || (l->monitor >= 0 && id != l->monitor)) {
        l->removed = true;
        rc = OUTPUT_EXPIRED;
        goto done;
    }
    l->monitor = id;
    *info = (struct output_info){.width = disabled ? 0 : (int)width,
                                 .height = (int)height, .scale = scale};
    strcpy(info->name, l->name);
    rc = OUTPUT_OK;
done:
    json_decref(list);
    return rc;
}

static enum output_result inspect(struct output_lease *l, struct output_info *info, int64_t end) {
    if (l->removed) return OUTPUT_EXPIRED;
    if (l->uncertain) return OUTPUT_UNKNOWN;
    enum output_result rc = inventory(l, info, end);
    if (!sync_registry(l, end)) return OUTPUT_READ_FAILED;
    if (l->removed || rc == OUTPUT_ABSENT) {
        l->removed = true;
        return OUTPUT_EXPIRED;
    }
    if (l->uncertain || !l->named) return OUTPUT_UNKNOWN;
    return rc;
}

enum output_result output_inspect(struct output_lease *l, struct output_info *info) {
    *info = (struct output_info){0};
    if (!l) return OUTPUT_ABSENT;
    struct output_info found;
    enum output_result rc = inspect(l, &found, boot_ms() + 500);
    if (rc == OUTPUT_OK) *info = found;
    return rc;
}

static enum output_result allowed(struct session *s) {
    const char *error = session_check(s);
    if (!error) return OUTPUT_OK;
    return !strcmp(error, "session_locked") ? OUTPUT_LOCKED : OUTPUT_SESSION_FAILED;
}

struct output_mode {
    int width, height, scale;
};

/* Validate logical dimensions before narrowing and aligning pixel sizes. */
static bool make_mode(struct output_mode *mode, int64_t w, int64_t h, int scale) {
    if ((scale != 1 && scale != 2) || w < 640 || w > 7680 / scale ||
        h < 480 || h > 4320 / scale) return false;
    *mode = (struct output_mode){(int)w * scale & ~1, (int)h * scale & ~1, scale};
    return true;
}

static enum output_result configure(struct output_lease *l, struct output_mode mode) {
    struct output_info info;
    enum output_result rc = allowed(l->session);
    if (rc != OUTPUT_OK) return rc;
    rc = output_inspect(l, &info);
    if (rc != OUTPUT_OK) return rc;
    char command[192], reply[512];
    snprintf(command, sizeof(command),
             "/eval hl.monitor({output = \"%s\", mode = \"%dx%d@60\", position = \"auto\", scale = %d})",
             l->name, mode.width, mode.height, mode.scale);
    rc = request(l->session, command, reply, sizeof(reply), boot_ms() + 500);
    if (rc != OUTPUT_OK) return rc;
    if (strcmp(reply, "ok")) return OUTPUT_RESIZE_FAILED;
    int64_t end = boot_ms() + 1000;
    do {
        rc = inspect(l, &info, end);
        if (rc != OUTPUT_OK) return rc;
        if (info.width == mode.width && info.height == mode.height && info.scale == mode.scale) return OUTPUT_OK;
        usleep(20000);
    } while (boot_ms() < end);
    return OUTPUT_RESIZE_FAILED;
}

enum output_result output_create(struct output_lease **slot, struct session *s,
                                 int64_t w, int64_t h, int scale) {
    struct output_mode mode;
    if (!make_mode(&mode, w, h, scale)) return OUTPUT_INVALID;
    struct output_info info;
    if (*slot) {
        if ((*slot)->session != s) return OUTPUT_DENIED;
        if (!(*slot)->configured) return OUTPUT_UNKNOWN;
        enum output_result check = allowed(s);
        return check == OUTPUT_OK ? output_inspect(*slot, &info) : check;
    }
    struct output_lease *l = calloc(1, sizeof(*l));
    if (!l) return OUTPUT_CREATE_FAILED;
    l->session = s;
    l->monitor = -1;
    unsigned char bytes[16];
    enum output_result rc = OUTPUT_CREATE_FAILED;
    if (getrandom(bytes, sizeof(bytes), GRND_NONBLOCK) != sizeof(bytes)) goto fail;
    strcpy(l->name, "TAILREMOTE-");
    for (size_t i = 0; i < sizeof(bytes); ++i)
        snprintf(l->name + 11 + 2*i, 3, "%02x", bytes[i]);
    rc = OUTPUT_SESSION_FAILED;
    if (!watch(l)) goto fail;
    // Capture and input must both be able to bind the new global.
    if (l->initial_outputs >= TR_MAX_OUTPUTS) {
        rc = OUTPUT_LIMIT;
        goto fail;
    }
    rc = allowed(s);
    if (rc != OUTPUT_OK) goto fail;
    rc = inventory(l, &info, boot_ms() + 500);
    if (rc != OUTPUT_ABSENT) goto fail;
    char command[96], reply[512];
    snprintf(command, sizeof(command), "/output create headless %s", l->name);
    rc = request(s, command, reply, sizeof(reply), boot_ms() + 500);
    if (rc == OUTPUT_SESSION_FAILED) goto fail;
    *slot = l;
    if (rc != OUTPUT_OK || strcmp(reply, "ok")) {
        if (rc == OUTPUT_OK && inventory(l, &info, boot_ms() + 500) == OUTPUT_ABSENT) {
            *slot = NULL;
            rc = OUTPUT_CREATE_FAILED;
            goto fail;
        }
        l->uncertain = true;
        return rc == OUTPUT_OK ? OUTPUT_CREATE_FAILED : OUTPUT_UNKNOWN;
    }
    l->watching = true;
    int64_t end = boot_ms() + 500;
    if (!sync_registry(l, end) || !sync_registry(l, end) || !l->named || l->uncertain) {
        l->uncertain = true;
        return OUTPUT_UNKNOWN;
    }
    l->watching = false;
    rc = configure(l, mode);
    if (rc == OUTPUT_OK) l->configured = true;
    else (void)output_cleanup(slot); /* Retain the lease if rollback fails. */
    return rc == OUTPUT_RESIZE_FAILED ? OUTPUT_CREATE_FAILED : rc;
fail:
    output_free(l);
    return rc;
}

static enum output_result authorize(struct output_lease *l, const char *id) {
    if (!l) return OUTPUT_ABSENT;
    if (!id || strcmp(id, l->name)) return OUTPUT_DENIED;
    if (!l->configured) return OUTPUT_UNKNOWN;
    return OUTPUT_OK;
}

enum output_result output_resize(struct output_lease *l, const char *id, int64_t w, int64_t h, int scale) {
    enum output_result rc = authorize(l, id);
    if (rc != OUTPUT_OK) return rc;
    struct output_mode mode;
    if (!make_mode(&mode, w, h, scale)) return OUTPUT_INVALID;
    return configure(l, mode);
}

enum output_result output_remove(struct output_lease **slot, const char *id) {
    enum output_result rc = authorize(*slot, id);
    if (rc == OUTPUT_OK) rc = allowed((*slot)->session);
    return rc == OUTPUT_OK ? output_cleanup(slot) : rc;
}

enum output_result output_cleanup(struct output_lease **slot) {
    struct output_lease *l = *slot;
    struct output_info info;
    enum output_result rc = output_inspect(l, &info);
    if (rc != OUTPUT_OK) return rc;
    char command[96], reply[512];
    snprintf(command, sizeof(command), "/output remove %s", l->name);
    rc = request(l->session, command, reply, sizeof(reply), boot_ms() + 500);
    if (rc != OUTPUT_OK) return rc;
    if (strcmp(reply, "ok")) return OUTPUT_REMOVE_FAILED;
    int64_t end = boot_ms() + 1000;
    do {
        rc = inventory(l, &info, end);
        if (rc != OUTPUT_ABSENT && rc != OUTPUT_OK) return rc;
        if (!sync_registry(l, end)) return OUTPUT_READ_FAILED;
        if (l->removed && rc == OUTPUT_ABSENT) {
            output_free(l);
            *slot = NULL;
            return OUTPUT_OK;
        }
        usleep(20000);
    } while (boot_ms() < end);
    return l->removed ? OUTPUT_EXPIRED : OUTPUT_REMOVE_FAILED;
}
