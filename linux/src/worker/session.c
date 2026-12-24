#include "session.h"
#include "util/tr_hypr.h"

#include <errno.h>
#include <jansson.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <systemd/sd-login.h>
#include <time.h>
#include <unistd.h>

static pid_t peer(int fd) {
    struct ucred cred;
    socklen_t size = sizeof(cred);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &size) ||
        size != sizeof(cred) || cred.uid != getuid() || cred.pid <= 0) return -1;
    return cred.pid;
}

bool session_matches(struct session *s, struct wl_display *display) {
    return peer(wl_display_get_fd(display)) == s->compositor;
}

/* Include suspend time. Never continue an authorization across a long pause. */
static int64_t boot_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool ready(int fd, short events, int64_t deadline) {
    struct pollfd p = {fd, events, 0};
    int64_t left = deadline - boot_ms();
    return left > 0 && poll(&p, 1, left) == 1 && !(p.revents & (POLLERR | POLLNVAL)) &&
           (p.revents & (events | POLLHUP)) && boot_ms() < deadline;
}

static const char *query(int fd, pid_t pid, int64_t deadline) {
    static const char request[] = "j/locked";
    if (!ready(fd, POLLOUT, deadline) || peer(fd) != pid ||
        send(fd, request, sizeof(request) - 1, MSG_NOSIGNAL) != sizeof(request) - 1)
        return "session_failed";

    char reply[257];
    size_t used = 0;
    for (;;) {
        if (!ready(fd, POLLIN, deadline)) return "session_failed";
        ssize_t n = recv(fd, reply + used, sizeof(reply) - used, 0);
        if (n < 0) return "session_failed";
        if (!n) break;
        used += n;
        if (used == sizeof(reply)) return "session_failed";
    }
    json_t *obj = json_loadb(reply, used, JSON_REJECT_DUPLICATES, NULL);
    int locked;
    int rc = json_unpack(obj, "{s:b!}", "locked", &locked);
    json_decref(obj);
    if (rc) return "session_failed";
    return locked ? "session_locked" : NULL;
}

const char *session_check(struct session *s) {
    int64_t deadline = boot_ms() + 200;
    int locked, active;
    const char *service = "org.freedesktop.login1";
    const char *interface = "org.freedesktop.login1.Session";
    if (sd_bus_get_property_trivial(s->bus, service, s->path, interface,
                                    "LockedHint", NULL, 'b', &locked) < 0 ||
        sd_bus_get_property_trivial(s->bus, service, s->path, interface,
                                    "Active", NULL, 'b', &active) < 0)
        return "session_failed";
    if (locked || !active) return "session_locked";

    struct stat st;
    if (lstat(s->socket, &st) || st.st_dev != s->device || st.st_ino != s->inode)
        return "session_failed";
    int fd = tr_hypr_connect_socket(s->socket, true);
    if (fd < 0) return "session_failed";
    const char *error = query(fd, s->compositor, deadline);
    close(fd);
    return boot_ms() < deadline ? error : "session_failed";
}

/* A systemd --user app scope can lack a session cgroup. ENODATA alone
 * permits that case. An inherited ID never overrides a kernel association. */
static bool login_or_user_scope(pid_t pid, char **id) {
    int rc = sd_pid_get_session(pid, id);
    if (rc >= 0) return true;
    uid_t uid;
    return rc == -ENODATA && sd_pid_get_owner_uid(pid, &uid) >= 0 && uid == getuid();
}

static bool login_path(struct session *s) {
    char *worker = NULL, *compositor = NULL, **ids = NULL;
    const char *env = getenv("XDG_SESSION_ID");
    int count = 0;
    bool ok = false;
    if (!login_or_user_scope(0, &worker) || !login_or_user_scope(s->compositor, &compositor)) goto out;
    const char *id = compositor ? compositor : worker ? worker : env;
    if (!id || !*id || (worker && strcmp(worker, id)) || (env && strcmp(env, id))) goto out;

    count = sd_uid_get_sessions(getuid(), 0, &ids);
    int candidates = 0;
    bool found = false;
    for (int i = 0; i < count; ++i) {
        char *type = NULL;
        if (sd_session_get_type(ids[i], &type) < 0) goto out;
        bool wayland = !strcmp(type, "wayland");
        free(type);
        if (!wayland) continue;
        int remote = sd_session_is_remote(ids[i]);
        if (remote < 0) goto out;
        if (remote) continue;
        candidates++;
        if (!strcmp(ids[i], id)) found = true;
    }
    if (!found || ((!worker || !compositor) && candidates != 1)) goto out;
    uid_t uid;
    char *class = NULL;
    if (sd_session_get_uid(id, &uid) < 0 || uid != getuid() ||
        sd_session_get_class(id, &class) < 0) goto out;
    ok = !strcmp(class, "user") &&
         sd_bus_path_encode("/org/freedesktop/login1/session", id, &s->path) >= 0;
    free(class);
out:
    for (int i = 0; i < count; ++i) free(ids[i]);
    free(ids);
    free(worker);
    free(compositor);
    return ok;
}

const char *session_open(struct session *s, struct wl_display *display) {
    s->compositor = peer(wl_display_get_fd(display));
    char dir[sizeof(s->socket)];
    if (s->compositor < 0 || !tr_hypr_validate_sig(getenv("HYPRLAND_INSTANCE_SIGNATURE")) ||
        !tr_hypr_resolve_dir(dir, sizeof(dir), false)) return "session_failed";
    int n = snprintf(s->socket, sizeof(s->socket), "%s/.socket.sock", dir);
    struct stat st;
    if (n <= 0 || (size_t)n >= sizeof(s->socket) || lstat(s->socket, &st) ||
        !S_ISSOCK(st.st_mode) || st.st_uid != getuid()) return "session_failed";
    s->device = st.st_dev;
    s->inode = st.st_ino;

    if (!login_path(s) || sd_bus_open_system(&s->bus) < 0 ||
        sd_bus_set_method_call_timeout(s->bus, 80000) < 0) return "session_failed";
    return session_check(s);
}
