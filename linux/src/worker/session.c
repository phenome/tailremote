#include "session.h"
#include "util/tr_hypr.h"

#include <stdlib.h>
#include <systemd/sd-login.h>
#include <unistd.h>

const char *session_open(struct session *s) {
    const char *id = getenv("XDG_SESSION_ID");
    char *local = NULL;
    if (!id || !*id) {
        if (sd_pid_get_session(0, &local) < 0) {
            /* Standalone wlroots compositors can run without a login session. */
            if (!tr_hypr_detect()) return NULL;
            if (sd_uid_get_display(getuid(), &local) < 0) return "session_failed";
        }
        id = local;
    }
    int rc = sd_bus_path_encode("/org/freedesktop/login1/session", id, &s->path);
    free(local);
    if (rc < 0 || sd_bus_open_system(&s->bus) < 0 ||
        sd_bus_set_method_call_timeout(s->bus, 250000) < 0) return "session_failed";
    return session_check(s, 0);
}

const char *session_check(struct session *s, int64_t now) {
    if (!s->bus || now < s->next_check) return NULL;
    s->next_check = now + 100;
    int locked, active;
    const char *service = "org.freedesktop.login1";
    const char *interface = "org.freedesktop.login1.Session";
    if (sd_bus_get_property_trivial(s->bus, service, s->path, interface,
                                    "LockedHint", NULL, 'b', &locked) < 0 ||
        sd_bus_get_property_trivial(s->bus, service, s->path, interface,
                                    "Active", NULL, 'b', &active) < 0)
        return "session_failed";
    return locked || !active ? "session_locked" : NULL;
}
