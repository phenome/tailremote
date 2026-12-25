#include "tr_host_internal.h"
#include "private_aux_internal.h"
#include "private_file.h"
#include "capture/tr_capture_internal.h"
#include "worker/deadline.h"
#include "worker/output.h"
#include "worker/video.h"
#include "tr_input_wayland_internal.h"
#include "hyprland-lock-notify-v1-client-protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <sys/eventfd.h>
#include <jansson.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

_Static_assert(TR_MAX_OUTPUTS <= TR_INPUT_MAX_OUTPUTS, "Every captured output must support input");

static volatile sig_atomic_t stopping;

static void terminate(int sig) {
    (void)sig;
    stopping = 1;
}

struct bridge {
    struct private_aux aux;
    pthread_t worker;
    int guard_fd;
    atomic_bool revoked;
    struct session owner;
    struct output_lease *lease;
    struct output_info managed;
    bool rollback;
    struct session login;
    struct hyprland_lock_notification_v1 *notification;
    uint32_t notifier_global;
    const char *pin;
    int replies;
    bool locked, failed, partial, control, presented, key_sent, resuming;
    pthread_mutex_t input_mu;
    tr_input_t *active_input;
    uint32_t epoch;
    struct video video;
    tr_session_t *session;
    char *last_result;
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
    b->notifier_global = name;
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
    (void)registry;
    struct bridge *b = data;
    if (name == b->notifier_global) b->failed = true;
}

static const struct wl_registry_listener registry_events = {global, removed};

static bool publish(const char *json) {
    size_t n = strlen(json);
    uint32_t length = htonl(n + 1);
    struct iovec record[] = {{&length, 4}, {"\1", 1}, {(void *)json, n}};
    return n <= 65536 && writev(1, record, 3) == (ssize_t)n + 5;
}

static bool read_all(struct bridge *b, void *dst, size_t size) {
    while (size) {
        if (atomic_load(&b->revoked)) return false;
        struct pollfd fd = {0, POLLIN, 0};
        int rc = poll(&fd, 1, 50);
        if (!rc) continue;
        if (rc < 0 || fd.revents != POLLIN) return false;
        ssize_t n = read(0, dst, size);
        if (n <= 0) return false;
        dst = (char *)dst + n;
        size -= n;
    }
    return true;
}

static char *status_result(uint32_t id, tr_display_t *list, int count, struct bridge *b) {
    const char *pin = b->pin;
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
        tr_jb_kv_obj_begin(&jb, "aux");
        tr_jb_kv_int(&jb, "v", 1);
        tr_jb_kv_bool(&jb, "audio", b->aux.grants & PRIVATE_AUDIO);
        tr_jb_kv_bool(&jb, "clipboard", private_clipboard(&b->aux));
        tr_jb_kv_bool(&jb, "files", b->aux.grants & PRIVATE_FILE);
        tr_jb_obj_end(&jb);
        if (b->session) {
            tr_jb_kv_str(&jb, "displayID", b->session->display_id);
            tr_jb_kv_str(&jb, "sessionID", b->session->id);
            tr_jb_kv_uint(&jb, "epoch", b->epoch);
        }
        tr_jb_kv_bool(&jb, "virtualDisplays", !pin && !b->rollback);
        tr_jb_kv_bool(&jb, "displayModes", !pin && !b->rollback);
        tr_jb_kv_arr_begin(&jb, "displays");
        for (int i = 0; i < count; i++) {
            list[i].headless = !b->rollback && b->lease && !strcmp(b->managed.name, list[i].id);
            if (!pin || !strcmp(pin, list[i].id)) tr_host_write_display_json(&jb, &list[i]);
        }
        tr_jb_arr_end(&jb);
    }
    tr_jb_obj_end(&jb);
    tr_jb_obj_end(&jb);
    return tr_jb_take(&jb, NULL);
}

// Only the guard writes to stdout. Borrow the caller's buffer until it
// acknowledges the complete record. Neither pipe can block lock detection.
struct delivery {
    const void *data;
    size_t size;
    const char *error;
};

static bool deliver(struct bridge *b, struct delivery d) {
    char ack;
    return !atomic_load(&b->revoked) && send(b->replies, &d, sizeof(d), 0) == sizeof(d) &&
           read(b->replies, &ack, 1) == 1 && !atomic_load(&b->revoked);
}

/* Empty delivery requires a fresh guard check without publishing a record. */
static bool guard_barrier(struct bridge *b) {
    return deliver(b, (struct delivery){.data = ""});
}

static void reply(struct bridge *b, char *json) {
    if (!json) {
        deliver(b, (struct delivery){.error = "read_failed"});
        return;
    }
    deliver(b, (struct delivery){.data = json});
    free(b->last_result);
    b->last_result = json;
}

static void result(struct bridge *b, uint32_t id, int status, json_t *body) {
    json_t *msg = json_pack("{s:s,s:I,s:i,s:o}", "t", "result", "id", (json_int_t)id,
                            "status", status, "body", body);
    reply(b, json_dumps(msg, JSON_COMPACT));
    json_decref(msg);
}

static bool stop_stream(struct bridge *b) {
    if (!b->session) return true;
    private_reset(&b->aux, false);
    pthread_mutex_lock(&b->input_mu);
    b->active_input = NULL;
    pthread_mutex_unlock(&b->input_mu);
    bool released = tr_input_release_all(b->session->input);
    b->presented = b->key_sent = false;
    tr_host_teardown_session_resources(b->session);
    b->session = NULL;
    b->video.cap = NULL; // Already joined and destroyed by session teardown.
    video_destroy(&b->video);
    close(b->video.wake);
    memset(&b->video, 0, sizeof(b->video));
    return released;
}

static const char *stream_error(struct bridge *b) {
    struct video *v = &b->video;
    // Observe shutdown before sampling the capture thread's final reason.
    bool active = atomic_load(&v->cap->active);
    if (atomic_load(&v->cap->lock_seen)) return "session_locked";
    if (atomic_load(&v->cap->display_failed)) return "display_failed";
    if (!active) return "capture_failed";
    if (atomic_load(&v->failed)) return "encoder_failed";
    return NULL;
}

static const char *start_stream(struct bridge *b, const char *name) {
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) return "capture_failed";
    if (!session_matches(&b->login, dpy)) {
        wl_display_disconnect(dpy);
        return "session_failed";
    }
    tr_session_t *s = b->session = calloc(1, sizeof(*s));
    if (!s) {
        wl_display_disconnect(dpy);
        return "capture_failed";
    }
    pthread_mutex_init(&s->media_mu, NULL);
    snprintf(s->display_id, sizeof(s->display_id), "%s", name);
    struct video *v = &b->video;
    v->wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    v->frame_epoch = ++b->epoch;
    s->packet_sink = v;
    strcpy(s->id, "desktop"); // Namespaced by the one-shot private pipe.
    s->fps = 60;
    s->show_cursor = true;
    s->target_bitrate_bps = s->max_bitrate_bps = 12000000;
    s->codec = TR_CODEC_H264;
    s->capture_limits = tr_capture_fit_resolve_h264(NULL);
    atomic_store(&s->connected, true);
    s->cap = v->cap = tr_host_create_capture(s);
    if (!s->cap || v->wake < 0) {
        wl_display_disconnect(dpy);
        return "capture_failed";
    }
    atomic_init(&s->cap->lock_seen, false);
    s->cap->pinned = true;
    s->cap->dpy = dpy;
    if (tr_capture_start(s->cap)) {
        wl_display_disconnect(dpy);
        return "capture_failed";
    }
    int64_t deadline = boot_ms() + 8000;
    while (!atomic_load(&v->pending)) {
        if (atomic_load(&b->revoked)) return "session_failed";
        const char *error = stream_error(b);
        if (error) return error;
        struct pollfd fd = {v->wake, POLLIN, 0};
        if (boot_ms() >= deadline || poll(&fd, 1, 50) < 0) return "capture_failed";
    }
    if (!guard_barrier(b)) return "session_failed";
    if (b->control) {
        struct wl_display *input_display = wl_display_connect(NULL);
        if (!input_display) return "input_failed";
        if (!session_matches(&b->login, input_display)) {
            wl_display_disconnect(input_display);
            return "session_failed";
        }
        tr_input_t *in = s->input = tr_input_create_connected(name, input_display);
        if (!in || !in->vkbd || !in->vptr || !in->bound_to_output ||
            wl_display_get_error(in->display)) return "input_failed";
        in->require_bound_output = true;
        pthread_mutex_lock(&b->input_mu);
        b->active_input = in;
        pthread_mutex_unlock(&b->input_mu);
    }
    return stream_error(b);
}

static bool valid_input(uint8_t *p, size_t n) {
    if (n < 2) return false;
    if (p[0] != 7 && p[1] > 15) return false;
    switch (p[0]) {
    case 1: return n == 10;
    case 2: case 3: return n == 11 && p[2] <= 4;
    case 4: {
        if (n != 15 || p[2] > 3) return false;
        for (int i = 7; i <= 11; i += 4) {
            float f;
            memcpy(&f, p + i, sizeof(f));
            if (!isfinite(f) || fabsf(f) > 1000) return false;
        }
        return true;
    }
    case 5: case 6:
        return n >= 5 && p[2] <= 1 && n == 4u + p[3] &&
               !memchr(p + 4, 0, n - 4) && tr_input_supports_key((char *)p + 4);
    case 7: {
        if (n < 4 || p[2] || n != 3u + p[1] || memchr(p + 3, 0, n - 3)) return false;
        json_t *text = json_stringn((char *)p + 3, n - 3);
        if (!text) return false;
        json_decref(text);
        return true;
    }
    default: return false;
    }
}

static const char *apply_input(struct bridge *b, json_t *array) {
    if (!b->control) return "control_denied";
    if (!b->presented || !b->session) return NULL;
    uint8_t bytes[201] = {0};
    size_t n = json_array_size(array);
    if (n >= sizeof(bytes)) return "protocol_failed";
    for (size_t i = 0; i < n; i++) {
        json_t *item = json_array_get(array, i);
        if (!json_is_integer(item) || json_integer_value(item) < 0 || json_integer_value(item) > 255)
            return "protocol_failed";
        bytes[i] = json_integer_value(item);
    }
    if (!valid_input(bytes, n)) return "protocol_failed";
    tr_input_t *in = b->session->input;
    pthread_mutex_lock(&b->input_mu);
    pthread_mutex_lock(&in->lock);
    tr_input_sync_events_locked(in, false, false);
    pthread_mutex_unlock(&in->lock);
    pthread_mutex_unlock(&b->input_mu);
    if (!in->bound_to_output) return "display_failed";
    if (wl_display_get_error(in->display)) return "input_failed";
    // Acknowledge only after another guard check, including queued lock events.
    if (!guard_barrier(b)) return "session_failed";
    const char *error = stream_error(b);
    if (error) return error;
    pthread_mutex_lock(&b->input_mu);
    if (!atomic_load(&b->revoked)) tr_host_media_on_datachannel_message(b->session, bytes, n);
    pthread_mutex_unlock(&b->input_mu);
    return NULL;
}

static bool viewing_owned(struct bridge *b) {
    return b->session && b->managed.name[0] &&
           !strcmp(b->managed.name, b->session->display_id);
}

static void notify_output_loss(struct bridge *b, enum output_result rc) {
    const char *message = "{\"t\":\"display_lost\",\"error\":\"Could not read displays\"}";
    if (rc == OUTPUT_EXPIRED)
        message = "{\"t\":\"display_lost\",\"error\":\"Virtual display disconnected\"}";
    else if (rc == OUTPUT_DENIED)
        message = "{\"t\":\"display_lost\",\"error\":\"Virtual display access denied\"}";
    else if (rc == OUTPUT_LIMIT)
        message = "{\"t\":\"display_lost\",\"error\":\"Too many displays connected\"}";
    deliver(b, (struct delivery){.data = message});
}

static const char *output_failure(struct bridge *b, uint32_t id, enum output_result rc) {
    int status = 409;
    const char *code, *message;
    switch (rc) {
    case OUTPUT_LOCKED: return "session_locked";
    case OUTPUT_SESSION_FAILED: return "session_failed";
    case OUTPUT_LIMIT:
        status = 503; code = "display_limit"; message = "Too many displays to create a virtual display"; break;
    case OUTPUT_READ_FAILED:
        status = 503; code = "output_read_failed"; message = "Could not read displays"; break;
    case OUTPUT_ABSENT:
        code = "output_absent"; message = "No virtual display created"; break;
    case OUTPUT_EXPIRED:
        code = "output_expired"; message = "Virtual display disconnected";
        output_free(b->lease);
        b->lease = NULL;
        b->rollback = false;
        break;
    case OUTPUT_DENIED:
        status = 403; code = "output_denied"; message = "Virtual display access denied"; break;
    case OUTPUT_INVALID:
        status = 422; code = "output_invalid"; message = "Invalid virtual display size or scale"; break;
    case OUTPUT_CREATE_FAILED:
        code = "create_failed"; message = "Could not create virtual display"; break;
    case OUTPUT_RESIZE_FAILED:
        code = "resize_failed"; message = "Could not resize virtual display"; break;
    case OUTPUT_REMOVE_FAILED:
        code = "remove_failed"; message = "Could not remove virtual display"; break;
    default:
        code = "output_unknown"; message = "Virtual display result unknown. Check host displays."; break;
    }
    if (!b->lease) b->managed = (struct output_info){0};
    result(b, id, status, json_pack("{s:s,s:s}", "code", code, "error", message));
    return NULL;
}

static const char *mutate(struct bridge *b, uint32_t id, const char *op, json_t *body) {
    bool create = !strcmp(op, "create"), remove = !strcmp(op, "remove");
    const char *name = NULL;
    json_int_t width = 0, height = 0;
    int hidpi = 0;
    if (remove ? json_unpack(body, "{s:s!}", "displayID", &name)
               : json_unpack(body, "{s:I,s:I,s:b,s?s!}", "width", &width, "height", &height,
                             "hiDPI", &hidpi, "displayID", &name)) return "protocol_failed";
    if (create == (name != NULL) || (name && (!*name || strlen(name) > 63))) return "protocol_failed";
    if (b->pin) return output_failure(b, id, OUTPUT_DENIED);
    if (b->rollback) return output_failure(b, id, OUTPUT_UNKNOWN);
    if (!create && !b->lease) return output_failure(b, id, OUTPUT_ABSENT);
    if (!create && strcmp(name, b->managed.name)) return output_failure(b, id, OUTPUT_DENIED);
    // A failed mode change returns the viewer to the chooser too. Fence
    // the selected output even when validation fails before the IPC call.
    if (!create && viewing_owned(b) && !stop_stream(b)) return "input_failed";
    int scale = hidpi ? 2 : 1;
    if (!guard_barrier(b)) return "session_failed";
    enum output_result rc;
    bool fresh = create && !b->lease;
    if (create) {
        rc = output_create(&b->lease, &b->owner, width, height, scale);
    } else if (remove) {
        rc = output_remove(&b->lease, name);
        if (rc == OUTPUT_OK) b->managed = (struct output_info){0};
        else fputs("Could not remove virtual display.\n", stderr);
    } else {
        rc = output_resize(b->lease, name, width, height, scale);
    }
    if (rc == OUTPUT_OK && !remove) {
        struct output_info info;
        rc = output_inspect(b->lease, &info);
        if (rc == OUTPUT_OK) b->managed = info;
    }
    if (rc != OUTPUT_OK) {
        // Include failures of the final readback. A partial creation must
        // never become a manageable display on the next status refresh.
        if (fresh && b->lease) {
            b->rollback = output_cleanup(&b->lease) != OUTPUT_OK;
            if (b->rollback)
                fputs("Could not remove virtual display. Creation may have left an output.\n", stderr);
        }
        bool lost = viewing_owned(b) && (rc == OUTPUT_EXPIRED || rc == OUTPUT_READ_FAILED || rc == OUTPUT_UNKNOWN);
        if (lost && !stop_stream(b)) return "input_failed";
        const char *error = output_failure(b, id, rc);
        if (lost && !error) notify_output_loss(b, rc);
        return error;
    }
    if (remove) result(b, id, 200, json_object());
    else {
        struct output_info *d = &b->managed;
        result(b, id, 200, json_pack("{s:s,s:s,s:b,s:i,s:i,s:i,s:i}",
               "id", d->name, "name", d->name, "isVirtual", 1,
               "width", (int)(d->width / d->scale), "height", (int)(d->height / d->scale),
               "pixelWidth", d->width, "pixelHeight", d->height));
    }
    return NULL;
}

static void request_keyframe(struct bridge *b) {
    if (!b->session) return;
    atomic_store(&b->session->force_idr, true);
    tr_capture_request_settle(b->video.cap);
}

static const char *read_displays(struct bridge *b, tr_display_t *list, int *count) {
    struct wl_display *dpy = wl_display_connect(NULL);
    if (dpy && !session_matches(&b->login, dpy)) {
        wl_display_disconnect(dpy);
        return "session_failed";
    }
    *count = tr_capture_list_connected(dpy, list, TR_MAX_DISPLAYS);
    return NULL;
}

static const char *command(struct bridge *b, json_t *obj, uint32_t *last) {
    const char *type, *op, *name = NULL;
    if (!json_unpack(obj, "{s:s!}", "t", &type) && !strcmp(type, "reset")) {
        if (b->session) {
            private_reset(&b->aux, false);
            b->presented = b->key_sent = false;
            b->resuming = true;
            pthread_mutex_lock(&b->input_mu);
            bool released = tr_input_release_all(b->session->input);
            pthread_mutex_unlock(&b->input_mu);
            if (!released) return "input_failed";
            b->session->last_pointer_seq = 0;
            pthread_mutex_lock(&b->session->media_mu);
            b->video.frame_epoch = ++b->epoch;
            pthread_mutex_unlock(&b->session->media_mu);
        }
        return NULL;
    }
    json_int_t nonce;
    if (!json_unpack(obj, "{s:s,s:I!}", "t", &type, "nonce", &nonce) && !strcmp(type, "sync")) {
        b->resuming = false;
        // The last reply and current selection are sampled on the same
        // serialized command loop. A lost response never repeats a mutation.
        json_t *state = json_pack("{s:s,s:I,s:I,s:s}", "t", "sync", "nonce", nonce,
                                  "epoch", (json_int_t)b->epoch, "displayID",
                                  b->session ? b->session->display_id : "");
        if (b->last_result)
            json_object_set_new(state, "last", json_loads(b->last_result, 0, NULL));
        char *json = json_dumps(state, JSON_COMPACT);
        json_decref(state);
        if (!json) return "read_failed";
        deliver(b, (struct delivery){.data = json});
        free(json);
        request_keyframe(b);
        return NULL;
    }
    if (!json_unpack(obj, "{s:s!}", "t", &type) && !strcmp(type, "idr")) {
        request_keyframe(b);
        return NULL;
    }
    json_t *body = NULL;
    json_int_t epoch;
    if (!json_unpack(obj, "{s:s,s:I,s?o!}", "t", &type, "epoch", &epoch, "data", &body)) {
        if (epoch != b->epoch || !b->session) return NULL;
        if (!strcmp(type, "input")) return apply_input(b, body);
        if (body) return "protocol_failed";
        if (!strcmp(type, "presented")) {
            b->presented = b->key_sent && !b->resuming;
            if (b->presented) private_present(&b->aux, b->epoch);
        } else if (!strcmp(type, "idr")) request_keyframe(b);
        else return "protocol_failed";
        return NULL;
    }
    json_int_t id;
    if (json_unpack(obj, "{s:s,s:I,s:s,s?o!}", "t", &type, "id", &id, "op", &op, "body", &body) ||
        strcmp(type, "rpc") || id <= *last || id > UINT32_MAX) return "protocol_failed";
    *last = id;
    if (!strcmp(op, "stream") || !strcmp(op, "stats") || !strcmp(op, "stop")) {
        tr_session_t *s = b->session;
        const char *session_id;
        int saver = 0;
        bool stream = !strcmp(op, "stream");
        if (json_unpack(body, stream ? "{s:s,s:I,s:b!}" : "{s:s,s:I!}",
                        "sessionID", &session_id, "epoch", &epoch, "dataSaver", &saver))
            return "protocol_failed";
        if (!s || strcmp(s->id, session_id) || epoch != b->epoch) {
            result(b, id, 409, json_pack("{s:s}", "error", "Selection changed"));
        } else if (!strcmp(op, "stop")) {
            if (!stop_stream(b)) return "input_failed";
            result(b, id, 200, json_object());
        } else {
            pthread_mutex_lock(&s->media_mu);
            if (stream) {
                s->fps = saver ? 30 : 60;
                s->target_bitrate_bps = s->max_bitrate_bps = saver ? 3000000 : 12000000;
                atomic_store(&s->force_idr, true);
            }
            json_t *stats = json_pack("{s:i,s:I,s:I}", "fps", s->fps,
                                      "bps", (json_int_t)s->target_bitrate_bps,
                                      "frames", (json_int_t)atomic_load(&s->frames_encoded));
            pthread_mutex_unlock(&s->media_mu);
            if (stream) {
                tr_capture_set_fps(s->cap, s->fps);
                tr_capture_request_settle(s->cap);
            }
            result(b, id, 200, stats);
        }
        return NULL;
    }
    if (!strcmp(op, "create") || !strcmp(op, "mode") || !strcmp(op, "remove"))
        return mutate(b, id, op, body);
    if (!strcmp(op, "select")) {
        if (json_unpack(body, "{s:s!}", "displayID", &name) || !*name || strlen(name) > 63)
            return "protocol_failed";
        if (!stop_stream(b)) return "input_failed";
    } else if (strcmp(op, "status") || body) return "protocol_failed";
    tr_display_t list[TR_MAX_DISPLAYS];
    int n;
    const char *failure = read_displays(b, list, &n);
    if (failure) return failure;
    if (b->lease && !b->rollback && (!name || !strcmp(name, b->managed.name))) {
        struct output_info info;
        enum output_result rc = output_inspect(b->lease, &info);
        if (rc != OUTPUT_OK) {
            bool lost = viewing_owned(b);
            if (lost && !stop_stream(b)) return "input_failed";
            const char *error = output_failure(b, id, rc);
            if (lost && !error) notify_output_loss(b, rc);
            return error;
        }
        b->managed = info;
    }
    if (n == TR_DISPLAY_OVERFLOW) {
        result(b, id, 503, json_pack("{s:s,s:s}", "code", "display_limit", "error",
               name ? "Could not switch display. Too many displays connected" : "Too many displays connected"));
        return NULL;
    }
    if (name && n < 0) {
        result(b, id, 503, json_pack("{s:s,s:s}", "code", "displays_failed",
               "error", "Could not switch display. Could not read displays"));
        return NULL;
    }
    if (!name) {
        reply(b, status_result(id, list, n, b));
        return NULL;
    }
    bool found = false;
    for (int i = 0; i < n; i++) if (!strcmp(name, list[i].id)) found = true;
    if (!guard_barrier(b)) return "session_failed";
    const char *error = found && (!b->pin || !strcmp(name, b->pin))
                      ? start_stream(b, name) : "display_failed";
    if (!error && viewing_owned(b)) {
        struct output_info info;
        enum output_result rc = output_inspect(b->lease, &info);
        if (rc != OUTPUT_OK) {
            if (!stop_stream(b)) return "input_failed";
            return output_failure(b, id, rc);
        }
    }
    if (error) {
        bool released = stop_stream(b);
        if (!strcmp(error, "session_failed") || !strcmp(error, "session_locked")) return error;
        if (!released) return "input_failed";
        result(b, id, !strcmp(error, "display_failed") ? 404 : 503, json_pack("{s:s,s:s}", "code", error, "error", "Could not switch display"));
    } else {
        result(b, id, 200, json_pack("{s:s,s:s,s:I}", "sessionID", b->session->id, "displayID", name, "epoch", (json_int_t)b->epoch));
    }
    return NULL;
}

static const char *handle_lease_failure(struct bridge *b, enum output_result rc) {
    if (rc == OUTPUT_SESSION_FAILED) return "session_failed";
    if (rc == OUTPUT_LOCKED) return "session_locked";
    if (!stop_stream(b)) return "input_failed";
    if (rc == OUTPUT_EXPIRED) {
        output_free(b->lease);
        b->lease = NULL;
        b->managed = (struct output_info){0};
    }
    notify_output_loss(b, rc);
    return NULL;
}

static const char *handle_stream_error(struct bridge *b, const char *error) {
    bool removed = !strcmp(error, "display_failed");
    if (!b->session || (!removed && strcmp(error, "capture_failed") && strcmp(error, "encoder_failed")))
        return error;

    // A pinned screencopy can fail before its connection dispatches global_remove.
    // Release input and discard queued media before checking the same compositor.
    bool owned = viewing_owned(b);
    char name[sizeof(b->session->display_id)];
    strcpy(name, b->session->display_id);
    if (!stop_stream(b)) return "input_failed";
    if (owned) {
        struct output_info info;
        enum output_result rc = output_inspect(b->lease, &info);
        if (rc != OUTPUT_OK) return handle_lease_failure(b, rc);
    }
    if (!removed) {
        tr_display_t list[TR_MAX_DISPLAYS];
        int n;
        const char *failure = read_displays(b, list, &n);
        if (failure) return failure;
        if (n < 0) {
            notify_output_loss(b, n == TR_DISPLAY_OVERFLOW ? OUTPUT_LIMIT : OUTPUT_READ_FAILED);
            return NULL;
        }
        for (int i = 0; i < n; ++i)
            if (!strcmp(name, list[i].id)) return error;
    }
    deliver(b, (struct delivery){.data = "{\"t\":\"display_lost\"}"});
    return NULL;
}

static const char *serve(struct bridge *b) {
    uint32_t last = 0;
    int64_t verify_at = 0;
    struct video *v = &b->video;
    for (;;) {
        if (atomic_load(&b->revoked)) return NULL;
        struct pollfd fds[] = {{0, POLLIN, 0}, {b->session ? v->wake : -1, POLLIN, 0},
                               {b->aux.wake, POLLIN, 0}};
        if (poll(fds, 3, 50) < 0) return "read_failed";
        if (b->session) {
            if (viewing_owned(b) && boot_ms() >= verify_at) {
                struct output_info info;
                enum output_result rc = output_inspect(b->lease, &info);
                if (rc != OUTPUT_OK) {
                    const char *error = handle_lease_failure(b, rc);
                    if (error) return error;
                    continue;
                }
                verify_at = boot_ms() + 500;
            }
            const char *error = stream_error(b);
            if (error) {
                error = handle_stream_error(b, error);
                if (error) return error;
                continue;
            }
        }
        if (fds[0].revents) {
            uint32_t length;
            char buf[12289];
            if (!read_all(b, &length, 4)) return "read_failed";
            length = ntohl(length);
            if (length < 2 || length > sizeof(buf) || !read_all(b, buf, length) || buf[0] != 1)
                return "protocol_failed";
            json_t *obj = json_loadb(buf + 1, length - 1, JSON_REJECT_DUPLICATES, NULL);
            const char *type = json_string_value(json_object_get(obj, "t"));
            const char *error = NULL;
            if (type && !strcmp(type, "aux")) {
                // Selection loss may race an already authenticated command.
                if (b->presented && b->key_sent && !b->resuming &&
                    json_integer_value(json_object_get(obj, "epoch")) == b->epoch &&
                    (!guard_barrier(b) || !private_receive(&b->aux, obj, length - 1)))
                    error = "protocol_failed";
            } else {
                error = length > 1025 ? "protocol_failed" : command(b, obj, &last);
            }
            json_decref(obj);
            if (error) error = handle_stream_error(b, error);
            if (error) return error;
        }
        if (fds[2].revents) {
            size_t size;
            char *record = private_pop(&b->aux, &size);
            if (record) {
                bool sent = deliver(b, (struct delivery){.data = record, .size = size});
                free(record);
                if (!sent) return NULL;
            }
        }
        if (fds[1].revents && b->session && v->wake == fds[1].fd) {
            eventfd_t count;
            eventfd_read(v->wake, &count);
            struct record *r = atomic_load(&v->pending);
            if (!r) continue;
            uint32_t epoch;
            memcpy(&epoch, r->data + 5, sizeof(epoch));
            if (!b->resuming && ntohl(epoch) == b->epoch) {
                deliver(b, (struct delivery){.data = r->data, .size = r->size});
                if (r->data[21] & 1) b->key_sent = true;
            }
            free(atomic_exchange(&v->pending, NULL));
            if (atomic_load(&b->session->force_idr)) tr_capture_request_settle(v->cap);
        }
    }
}

static void *run(void *data) {
    struct bridge *b = data;
    // Copy only the verified identity. The guard owns its bus exclusively.
    b->owner = b->login;
    b->owner.bus = NULL;
    b->owner.revoked = &b->revoked;
    const char *error = "session_failed";
    if (sd_bus_open_system(&b->owner.bus) >= 0 &&
        sd_bus_set_method_call_timeout(b->owner.bus, 80000) >= 0) error = serve(b);
    if (error) deliver(b, (struct delivery){.error = error});
    stop_stream(b);
    private_reset(&b->aux, true);
    if (b->lease) {
        enum output_result rc = output_cleanup(&b->lease);
        if (rc == OUTPUT_READ_FAILED || rc == OUTPUT_REMOVE_FAILED || rc == OUTPUT_UNKNOWN)
            rc = output_cleanup(&b->lease);
        if (rc != OUTPUT_OK) fputs("Could not remove virtual display. Check Hyprland outputs.\n", stderr);
        output_free(b->lease);
    }
    sd_bus_unref(b->owner.bus);
    return NULL;
}

static const char *guard(struct bridge *b, struct wl_display *dpy, bool control) {
    // Include suspend time and scheduler pauses between successful checks.
    int64_t deadline = boot_ms() + 500;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    if (!reg || wl_registry_add_listener(reg, &registry_events, b) ||
        wl_display_roundtrip(dpy) < 0 || wl_display_roundtrip(dpy) < 0) return "session_failed";
    if (!b->notification || b->failed) return "session_failed";
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair)) return "read_failed";
    b->replies = pair[1];
    if (pthread_create(&b->worker, NULL, run, b)) return "read_failed";
    b->guard_fd = pair[0];
    char reply[128];
    snprintf(reply, sizeof(reply), "{\"t\":\"bridge\",\"v\":2,\"control\":%s,\"pinned\":%s}",
             control ? "true" : "false", b->pin ? "true" : "false");
    if (b->aux.grants & ~PRIVATE_CONTROL) {
        size_t end = strlen(reply) - 1;
        snprintf(reply + end, sizeof(reply) - end, ",\"aux\":1,\"mask\":%u}", b->aux.grants);
    }
    struct pollfd fds[] = {{0, 0, 0}, {1, 0, 0}, {wl_display_get_fd(dpy), POLLIN, 0},
                           {pair[0], POLLIN, 0}};
    struct delivery d = {.data = reply};
    size_t offset = 0;
    int64_t write_deadline = 0;
    for (;;) {
        if (stopping) return NULL;
        const char *error = session_check(&b->login);
        if (b->locked) return "session_locked";
        if (error) return error;
        if (b->failed || boot_ms() >= deadline) return "session_failed";
        deadline = boot_ms() + 500;
        fds[1].events = d.size ? POLLOUT : 0;
        if (poll(fds, 4, d.data && !d.size ? 0 : 50) < 0) return "read_failed";
        if (fds[0].revents || (fds[1].revents & (POLLERR | POLLHUP))) return NULL;
        if (fds[2].revents) {
            if (wl_display_dispatch(dpy) < 0) return "session_failed";
            if (b->locked) return "session_locked";
            if (b->failed || wl_display_flush(dpy) < 0) return "session_failed";
        }
        if (d.error) return d.error;
        if (d.data) {
            if (boot_ms() >= deadline) return "session_failed";
            if (d.size) {
                if (boot_ms() >= write_deadline) return "write_failed";
                if (!(fds[1].revents & POLLOUT)) continue;
                ssize_t n = write(1, (const char *)d.data + offset, d.size - offset);
                if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
                if (n <= 0) return "write_failed";
                offset += n;
                b->partial = offset < d.size;
                if (b->partial) continue;
                offset = 0;
            } else if (*(const char *)d.data && !publish(d.data)) {
                b->partial = true;
                return "write_failed";
            }
            if (d.data != reply && write(pair[0], "!", 1) != 1) return "read_failed";
            d = (struct delivery){0};
        }
        if (fds[3].revents) {
            if (read(pair[0], &d, sizeof(d)) != sizeof(d)) return "read_failed";
            write_deadline = boot_ms() + 5000;
        }
    }
}

int tr_host_stdio(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, terminate);
    signal(SIGINT, terminate);
    signal(SIGHUP, terminate);
    if (fcntl(1, F_SETFL, O_NONBLOCK) < 0) return 1;
    static struct bridge b = {.guard_fd = -1};
    if (argc >= 2 && !strcmp(argv[0], "--display")) {
        b.pin = argv[1];
        if (!*b.pin || *b.pin == '-' || strlen(b.pin) > 63 ||
            strspn(b.pin, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-") != strlen(b.pin))
            return 1;
        argc -= 2;
        argv += 2;
    }
    bool control = argc && !strcmp(argv[0], "--control");
    if (control) { argv++; argc--; }
    unsigned grants = control ? PRIVATE_CONTROL : 0;
    if (argc) {
        if (argc < 2 || strcmp(argv[0], "--aux-v1") || !*argv[1] ||
            strlen(argv[1]) > 2 || strspn(argv[1], "0123456789") != strlen(argv[1])) return 1;
        grants = (unsigned)atoi(argv[1]);
        if (grants < 2 || (grants & PRIVATE_CONTROL) != control) return 1;
        if ((argc - 2) % 3 || argc > 26) return 1;
        for (int i = 2; i < argc; i += 3) {
            if (!(grants & PRIVATE_FILE) || strcmp(argv[i], "--offer-fd") ||
                !private_offer(3 + (i - 2) / 3, argv[i + 1], argv[i + 2])) return 1;
        }
    }
    // Register built-in tracks before accepting any auxiliary grant.
    b.aux.audio = &private_audio;
    b.aux.clip = &private_clip;
    b.aux.file = &private_file;
    if (!private_init(&b.aux, &b.revoked, grants)) return 1;
    const char *socket = getenv("WAYLAND_DISPLAY");
    struct wl_display *dpy = geteuid() && socket && *socket && !getenv("WAYLAND_SOCKET")
                           ? wl_display_connect(NULL) : NULL;
    const char *error = dpy ? session_open(&b.login, dpy) : "session_failed";
    b.control = control;
    pthread_mutex_init(&b.input_mu, NULL);
    if (!error) error = guard(&b, dpy, control);
    atomic_store(&b.revoked, true);
    if (b.guard_fd >= 0) shutdown(b.guard_fd, SHUT_RDWR);
    if (pthread_mutex_trylock(&b.input_mu) == 0) {
        tr_input_release_all(b.active_input);
        pthread_mutex_unlock(&b.input_mu);
    }
    if (error) {
        if (!strcmp(error, "write_failed")) fputs("Desktop write failed. Sharing stopped.\n", stderr);
        char msg[128];
        snprintf(msg, sizeof(msg), "{\"t\":\"error\",\"code\":\"%s\"}", error);
        if (!b.partial) publish(msg);
    }
    if (b.guard_fd >= 0) {
        struct timespec deadline;
        clock_gettime(CLOCK_MONOTONIC, &deadline);
        deadline.tv_sec += 10;
        if (pthread_clockjoin_np(b.worker, NULL, CLOCK_MONOTONIC, &deadline))
            fputs("Could not remove virtual display. Host cleanup timed out.\n", stderr);
    }
    _exit(error != NULL);
}
