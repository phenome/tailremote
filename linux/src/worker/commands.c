#include "commands.h"
#include <arpa/inet.h>
#include <errno.h>
#include <jansson.h>
#include <poll.h>
#include <string.h>
#include <unistd.h>

static const char *input(tr_input_t *in, const char *type, json_t *obj) {
    if (strcmp(type, "move") && strcmp(type, "wheel") && strcmp(type, "button") &&
        strcmp(type, "key") && strcmp(type, "release")) return "protocol_failed";
    if (!in) return "control_denied";
    double x, y;
    int down;
    json_int_t button, mods;
    const char *code;
    if (!strcmp(type, "move")) {
        if (json_unpack(obj, "{s:s,s:F,s:F!}", "t", &type, "x", &x, "y", &y) ||
            !(x >= 0 && x <= 1 && y >= 0 && y <= 1)) return "protocol_failed";
        tr_input_mouse_move(in, x, y);
    } else if (!strcmp(type, "wheel")) {
        if (json_unpack(obj, "{s:s,s:F,s:F!}", "t", &type, "dx", &x, "dy", &y) ||
            !(x >= -1000 && x <= 1000 && y >= -1000 && y <= 1000)) return "protocol_failed";
        tr_input_mouse_wheel(in, x, y);
    } else if (!strcmp(type, "button")) {
        if (json_unpack(obj, "{s:s,s:I,s:b!}", "t", &type, "button", &button, "down", &down) ||
            button < 0 || button > 4) return "protocol_failed";
        tr_input_mouse_button(in, button, down);
    } else if (!strcmp(type, "key")) {
        if (json_unpack(obj, "{s:s,s:s,s:b,s:I!}", "t", &type, "code", &code,
                        "down", &down, "mods", &mods) ||
            mods < 0 || mods > 15 || !tr_input_supports_key(code)) return "protocol_failed";
        tr_input_key(in, code, down, mods);
    } else if (!strcmp(type, "release") && json_object_size(obj) == 1) {
        if (!tr_input_release_all(in)) return "input_failed";
    } else {
        return "protocol_failed";
    }
    return NULL;
}

static const char *dispatch(tr_input_t *in, struct video *v, json_t *obj) {
    const char *type;
    if (json_unpack(obj, "{s:s}", "t", &type)) return "protocol_failed";
    if (!strcmp(type, "quality")) {
        json_int_t fps, bps;
        if (json_unpack(obj, "{s:s,s:I,s:I!}", "t", &type, "fps", &fps, "bps", &bps) ||
            fps < 1 || fps > 60 || bps < 100000 || bps > 50000000)
            return "protocol_failed";
        atomic_store(&v->fps, fps);
        atomic_store(&v->bps, bps);
        tr_capture_set_fps(v->cap, fps);
    } else if (strcmp(type, "idr") || json_object_size(obj) != 1) {
        return input(in, type, obj);
    }
    atomic_store(&v->idr, true);
    tr_capture_request_settle(v->cap);
    return NULL;
}

const char *read_command(struct commands *c, struct video *v, int64_t now, bool started, bool *eof) {
    size_t target = c->target ? c->target : 4;
    ssize_t n = read(0, c->buf + c->used, target - c->used);
    if (n < 0) return errno == EINTR ? NULL : "read_failed";
    if (!n) {
        *eof = true;
        return c->used ? "protocol_failed" : NULL;
    }
    if (!started) return "protocol_failed";
    c->used += n;
    if (c->used == 4) {
        uint32_t len;
        memcpy(&len, c->buf, 4);
        if (ntohl(len) < 2 || ntohl(len) > 65537) return "protocol_failed";
        c->target = 4 + ntohl(len);
        return NULL;
    }
    if (c->used < target) return NULL;
    if (c->buf[4] != 1) return "protocol_failed";
    if (now - c->window >= 1000) {
        c->window = now;
        c->count = 0;
    }
    if (++c->count > 500) return "protocol_failed";
    json_t *obj = json_loadb((char *)c->buf + 5, target - 5, JSON_REJECT_DUPLICATES, NULL);
    if (!obj) return "protocol_failed";
    // The host may have closed its end while we read or parsed this record.
    struct pollfd host = {STDIN_FILENO, 0, 0};
    const char *error = NULL;
    if (poll(&host, 1, 0) < 0 || (host.revents & (POLLERR | POLLNVAL)))
        error = "read_failed";
    else if (host.revents & POLLHUP)
        error = "protocol_failed";
    else
        error = dispatch(c->input, v, obj);
    json_decref(obj);
    c->used = c->target = 0;
    return error;
}
