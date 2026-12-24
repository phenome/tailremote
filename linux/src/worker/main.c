#include "capture/tr_capture_internal.h"
#include "commands.h"
#include "session.h"
#include "tr_input_wayland_internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/eventfd.h>
#include <unistd.h>

static volatile sig_atomic_t stopping;

static void stop(int sig) {
    (void)sig;
    stopping = 1;
}

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Small control records fit in a single atomic pipe write. */
static bool status(const char *error) {
    char record[128];
    int n = error ? snprintf(record + 5, sizeof(record) - 5,
                             "{\"t\":\"error\",\"code\":\"%s\"}", error)
                  : snprintf(record + 5, sizeof(record) - 5, "{\"t\":\"started\"}");
    uint32_t len = htonl(n + 1);
    memcpy(record, &len, 4);
    record[4] = 1;
    return write(1, record, n + 5) == n + 5;
}

static const char *check_access(struct session *session, struct video *v) {
    if (atomic_load(&v->cap->lock_seen)) return "session_locked";
    const char *error = session_check(session);
    if (atomic_load(&v->cap->lock_seen)) return "session_locked";
    return error;
}

/* Never splice an error into an access unit already on the pipe. Give a
 * draining host a short grace period after input has been revoked. */
static void report(const char *error, struct video *v, size_t offset, struct session *session) {
    struct record *r = atomic_load(&v->pending);
    int64_t deadline = now_ms() + 500;
    while (!stopping && now_ms() < deadline) {
        struct pollfd out = {1, POLLOUT, 0};
        if (poll(&out, 1, 25) <= 0) continue;
        if (!offset) {
            status(error);
            return;
        }
        if (check_access(session, v)) return;
        ssize_t n = write(1, r->data + offset, r->size - offset);
        if (n <= 0) return;
        offset += n;
        if (offset == r->size) offset = 0;
    }
}

static const char *run(struct video *v, struct commands *commands, bool control,
                       struct session *session, size_t *offset) {
    bool started = false;
    int64_t write_deadline = 0;
    int64_t deadline = now_ms() + 8000;
    while (!stopping) {
        const char *state;
        if (atomic_load(&v->cap->display_failed)) return "display_failed";
        if (!atomic_load(&v->cap->active)) return "capture_failed";
        if (atomic_load(&v->failed)) return "encoder_failed";
        struct record *r = atomic_load(&v->pending);
        if (r && !write_deadline) write_deadline = now_ms() + 5000;
        if (write_deadline && now_ms() >= write_deadline) return "write_failed";
        if (!started && r) {
            state = check_access(session, v);
            if (state) return state;
            if (control) {
                struct wl_display *display = wl_display_connect(NULL);
                if (!display) return "input_failed";
                if (!session_matches(session, display)) {
                    wl_display_disconnect(display);
                    return "session_failed";
                }
                tr_input_t *in = tr_input_create_connected(v->cap->display_id, display);
                commands->input = in;
                if (!in || !in->vkbd || !in->vptr || !in->bound_to_output ||
                    wl_display_get_error(in->display)) return "input_failed";
                in->require_bound_output = true;
            }
            state = check_access(session, v);
            if (state) return state;
            if (!status(NULL)) return "write_failed";
            started = true;
        }
        if (commands->input) {
            tr_input_t *in = commands->input;
            pthread_mutex_lock(&in->lock);
            tr_input_sync_events_locked(in, false, false);
            pthread_mutex_unlock(&in->lock);
            if (!in->bound_to_output) return "display_failed";
            if (wl_display_get_error(in->display)) return "input_failed";
        }
        if (!started && now_ms() >= deadline) return "capture_failed";
        struct pollfd fds[] = {{0, POLLIN, 0}, {1, r ? POLLOUT : 0, 0}, {v->wake, POLLIN, 0}};
        if (poll(fds, 3, 50) < 0) {
            if (errno == EINTR) continue;
            return "read_failed";
        }
        /* A lock wins over simultaneously readable input and writable media.
         * The timeout also checks idle and backpressured sessions. */
        state = check_access(session, v);
        if (state) return state;
        if (stopping) break;
        if (fds[0].revents) {
            bool eof = false;
            const char *err = read_command(commands, v, now_ms(), started, &eof);
            if (err || eof) return err;
        }
        if (fds[2].revents) {
            eventfd_t count;
            eventfd_read(v->wake, &count);
        }
        if (fds[1].revents & (POLLERR | POLLHUP)) return "write_failed";
        if (r && (fds[1].revents & POLLOUT)) {
            if (fds[0].revents) {
                state = check_access(session, v);
                if (state) return state;
            }
            ssize_t n = write(1, r->data + *offset, r->size - *offset);
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (n <= 0) return "write_failed";
            *offset += n;
            if (*offset == r->size) {
                free(atomic_exchange(&v->pending, NULL));
                *offset = 0;
                write_deadline = 0;
                if (atomic_load(&v->idr)) tr_capture_request_settle(v->cap);
            }
        }
    }
    return NULL;
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    signal(SIGHUP, stop);
    if (fcntl(1, F_SETFL, O_NONBLOCK) < 0) return 1;
    if (geteuid() == 0) {
        status("session_failed");
        return 1;
    }
    bool control = argc == 4 && !strcmp(argv[3], "--control");
    const char *socket = getenv("WAYLAND_DISPLAY");
    if ((!control && argc != 3) || strcmp(argv[1], "--display") || !*argv[2] ||
        strlen(argv[2]) >= 64 || !socket || !*socket || getenv("WAYLAND_SOCKET")) {
        status("display_failed");
        return 1;
    }
    size_t offset = 0;
    struct session session = {0};
    struct wl_display *display = wl_display_connect(NULL);
    const char *error = display ? session_open(&session, display) : "display_failed";
    if (error) {
        status(error);
        if (display) wl_display_disconnect(display);
        sd_bus_unref(session.bus);
        free(session.path);
        return 1;
    }
    struct commands commands = {0};
    struct video v = {.fps = 8, .bps = 500000, .wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)};
    v.cap = tr_capture_create(argv[2], 8, video_frame, &v);
    error = "capture_failed";
    if (v.cap && v.wake >= 0) {
        atomic_init(&v.cap->lock_seen, false);
        v.cap->pinned = true;
        tr_capture_set_show_cursor(v.cap, true);
        v.cap->dpy = display;
        if (!tr_capture_start(v.cap)) {
            display = NULL; /* The capture thread owns this connection. */
            error = run(&v, &commands, control, &session, &offset);
        }
    }
    if (display) wl_display_disconnect(display);
    bool revoked = error && (!strcmp(error, "session_locked") || !strcmp(error, "session_failed"));
    if (revoked) {
        if (!offset) status(error);
        close(STDOUT_FILENO); /* Never finish even a single partial frame. */
    }
    tr_input_destroy(commands.input);
    if (error && !revoked) report(error, &v, offset, &session);
    sd_bus_unref(session.bus);
    free(session.path);
    video_destroy(&v);
    if (v.wake >= 0) close(v.wake);
    return error != NULL;
}
