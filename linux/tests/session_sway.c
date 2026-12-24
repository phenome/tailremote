/* Only linked into tailremote-capture-sway. No desktop login in the lab. */
#include "worker/session.h"
#include <stdlib.h>

const char *session_open(struct session *s, struct wl_display *display) {
    (void)s;
    (void)display;
    return getenv("XDG_SESSION_ID") ? "session_failed" : NULL;
}

const char *session_check(struct session *s) {
    (void)s;
    return NULL;
}

bool session_matches(struct session *s, struct wl_display *display) {
    (void)s;
    (void)display;
    return true;
}
