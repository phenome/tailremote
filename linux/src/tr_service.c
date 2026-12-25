#include "tr_service.h"

#include "panel/tr_panel_state.h"
#include "tr_json.h"
#include "tr_proc.h"
#include "tr_settings.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PORT 7442
#define UNIT TR_SERVICE_UNIT
#define START_MS 15000

typedef struct {
    bool no_systemd;
    bool active; /* or systemd is about to start it again */
    bool running;
    char load[32];
    char result[32];
    char invocation[40];
} service_t;

typedef struct {
    bool used;       /* something has the port */
    bool silent;     /* and does not answer */
    bool tailremote;
    bool refuses;    /* our local.key is not its own */
    bool direct;     /* runs with --direct, which hides the rest */
    bool linked;
    char error[256]; /* why it has no link */
    tr_link_t link;  /* TR_LINK_KEEP if unknown */
} host_t;

static bool fail(char *err, size_t cap, const char *what, const char *why) {
    snprintf(err, cap, "%s%s", what, why);
    return false;
}

static void property(const char *props, const char *name, char *out, size_t cap) {
    const char *p = strstr(props, name);
    if (p) p += strlen(name);
    snprintf(out, cap, "%.*s", p ? (int)strcspn(p, "\n") : 0, p ? p : "");
}

static bool query_service(service_t *s, char *err, size_t cap) {
    memset(s, 0, sizeof(*s));
    s->no_systemd = !tr_proc_find_in_path("systemctl");
    if (s->no_systemd) return fail(err, cap, "This system has no systemd. Use `tailremote up` instead", "");
    const char *argv[] = { "systemctl", "--user", "show", "-p", "LoadState,ActiveState,Result,InvocationID", UNIT, NULL };
    char *out = NULL, state[32];
    int rc = -1;
    if (tr_proc_capture(argv, 5000, 1024, false, &out, NULL, &rc) != 0 || !out) {
        free(out);
        return fail(err, cap, "systemctl did not answer", "");
    }
    property(out, "LoadState=", s->load, sizeof(s->load));
    property(out, "ActiveState=", state, sizeof(state));
    property(out, "Result=", s->result, sizeof(s->result));
    property(out, "InvocationID=", s->invocation, sizeof(s->invocation));
    free(out);
    s->no_systemd = rc != 0;
    if (rc != 0) return fail(err, cap, "There is no systemd user session. Use `tailremote up` instead", "");
    s->running = strcmp(state, "active") == 0;
    s->active = strcmp(state, "inactive") != 0 && strcmp(state, "failed") != 0;
    return true;
}

static host_t query_host(int timeout_ms) {
    char buf[65536];
    const char *body = NULL;
    size_t len = 0;
    int status = 0;
    errno = 0;
    bool ok = tr_panel_local_http_request(PORT, "GET", "/api/status", NULL, timeout_ms, buf, sizeof(buf), &body, &len, &status);
    host_t h = { .used = ok || errno != ECONNREFUSED, .silent = !ok && errno == ETIMEDOUT,
                 .direct = ok && status == 401,
                 .refuses = ok && status == 403 && strstr(body, "Private connection required"), .link = TR_LINK_KEEP };
    tr_jv_t *root = ok && status == 200 ? tr_json_parse(body, len) : NULL;
    const tr_jv_t *tc = tr_jv_get(root, "tailcat"), *stable = tr_jv_get(tc, "stable");
    h.tailremote = h.direct || h.refuses || tr_jv_get(root, "platform");
    h.linked = tr_jv_str(tr_jv_get(tc, "url"), "")[0];
    snprintf(h.error, sizeof(h.error), "%s", tr_jv_str(tr_jv_get(tc, "error"), ""));
    if (stable) h.link = tr_jv_bool(stable, false) ? TR_LINK_STABLE : TR_LINK_NEW;
    tr_json_free(root);
    return h;
}

static bool fail_other_host(const host_t *h, char *err, size_t cap) {
    return fail(err, cap, h->tailremote ? "Another TailRemote is running. Stop it where you started it"
                          : h->silent   ? "Port 7442 is in use, but does not answer"
                                        : "Another program is using port 7442", "");
}

/* The host's own last words, or how it ended. */
static bool fail_exited(const service_t *s, char *err, size_t cap) {
    if (strcmp(s->result, "success") == 0) return fail(err, cap, "TailRemote was stopped", "");
    char match[80], *out = NULL;
    snprintf(match, sizeof(match), "_SYSTEMD_INVOCATION_ID=%s", s->invocation);
    const char *argv[] = { "journalctl", "--user", "-q", "-o", "cat", "-n", "1", match, NULL };
    /* The journal can be a moment late. */
    for (int i = 0; i < 5 && strcmp(s->result, "exit-code") == 0 && s->invocation[0] && !(out && out[0]); ++i) {
        if (i) usleep(200000);
        free(out);
        out = NULL;
        (void)tr_proc_capture(argv, 5000, 4096, false, &out, NULL, NULL);
    }
    if (out) out[strcspn(out, "\n")] = '\0';
    fail(err, cap, "TailRemote exited: ", out && out[0] ? out : s->result);
    free(out);
    return false;
}

static bool service_file(const char *name, char *path, char *err, size_t cap) {
    return tr_settings_key_path(name, path, PATH_MAX) || fail(err, cap, "There is no home folder for ", name);
}

static bool remove_file(const char *name, char *err, size_t cap) {
    char path[PATH_MAX], what[64];
    if (!service_file(name, path, err, cap)) return false;
    snprintf(what, sizeof(what), "Could not remove %s: ", name);
    return unlink(path) == 0 || errno == ENOENT || fail(err, cap, what, strerror(errno));
}

/* The service reads service.env each time it starts, also from the Hub and at login. */
static bool save_link_choice(tr_link_t link, char *err, size_t cap) {
    static const char env[] = "TAILREMOTE_LINK=--stable-link\n";
    char path[PATH_MAX];
    if (link == TR_LINK_KEEP) return true;
    if (link == TR_LINK_NEW) return remove_file("tailcat.key", err, cap) && remove_file("service.env", err, cap);
    return service_file("service.env", path, err, cap) &&
           (tr_settings_write_atomic_0600(path, env, sizeof(env) - 1) ||
            fail(err, cap, "Could not write service.env: ", strerror(errno)));
}

/* Commands which overlap take turns to look and act, so none acts on what another just changed. */
static int take_turn(void) {
    char path[PATH_MAX];
    return tr_settings_key_path("service", path, sizeof(path)) ? tr_settings_lock_acquire(path) : -1;
}

typedef enum { FAILED, WAITING, READY } step_t;

typedef struct {
    tr_link_t link;
    int64_t deadline;
    bool saved, started, restarted, answers;
} start_t;

static step_t start_step(start_t *st, char *err, size_t cap) {
    int64_t left = st->deadline - tr_panel_monotonic_ms();
    host_t h = query_host(left < 1 ? 1 : left > 3000 ? 3000 : (int)left);
    service_t s;
    if (st->link == TR_LINK_KEEP && h.tailremote) return READY;
    if (!st->saved) (void)tr_panel_systemctl("daemon-reload", NULL); /* after an upgrade */
    bool known = query_service(&s, err, cap);
    if (h.used && (known ? !s.active : s.no_systemd)) return fail_other_host(&h, err, cap);
    if (!known) return FAILED;
    if (strcmp(s.load, "not-found") == 0) return fail(err, cap, UNIT " is not installed", "");
    if (strcmp(s.load, "loaded") != 0) return fail(err, cap, "systemd cannot use " UNIT ": ", s.load);
    if (!st->saved && !save_link_choice(st->link, err, cap)) return FAILED;
    st->saved = true;

    const char *action = "start";
    if (s.running) {
        st->started = true; /* by someone, so if it ends now, say so */
        if (!h.tailremote) return WAITING; /* starting or busy, so not ours to restart */
        if (h.refuses) {
            return fail(err, cap, "TailRemote runs, but with another settings folder. Is XDG_CONFIG_HOME set only here?", "");
        }
        if (h.link == st->link || (h.direct && st->link == TR_LINK_NEW)) {
            if (h.direct || h.linked) return READY;
            st->answers = true;
            if (!h.error[0]) return WAITING;
            return st->link == TR_LINK_NEW ? READY : fail(err, cap, "TailRemote runs, but has no link: ", h.error);
        }
        char path[PATH_MAX];
        if (service_file("service.env", path, err, cap) && (access(path, F_OK) == 0) != (st->link == TR_LINK_STABLE)) {
            return fail(err, cap, "Another `tailremote start` changed the link choice", "");
        }
        if (st->restarted) {
            return fail(err, cap, "TailRemote runs, but its service ignores the link choice. "
                                  "If you edited it, undo that with: systemctl --user revert " UNIT, "");
        }
        action = "restart";
        st->restarted = true;
    } else if (st->started) {
        return fail_exited(&s, err, cap);
    }
    st->started = true;
    (void)tr_panel_systemctl("reset-failed", UNIT);
    return tr_panel_systemctl(action, UNIT) ? WAITING : fail(err, cap, "systemd could not start " UNIT, "");
}

bool tr_service_start(tr_link_t link, const atomic_bool *cancel, char *err, size_t cap) {
    start_t st = { .link = link, .deadline = tr_panel_monotonic_ms() + START_MS };
    while (!cancel || !atomic_load(cancel)) {
        int turn = take_turn();
        step_t step = start_step(&st, err, cap);
        tr_settings_lock_release(turn);
        if (step != WAITING) return step == READY;
        if (tr_panel_monotonic_ms() >= st.deadline) {
            return fail(err, cap, st.answers ? "TailRemote runs, but Tailcat has no link yet"
                                             : "Timed out waiting for TailRemote host on 127.0.0.1:7442", "");
        }
        usleep(250000);
    }
    return true;
}

int tr_service_stop(char *err, size_t cap) {
    service_t s;
    int turn = take_turn(), result = -1;
    bool known = query_service(&s, err, cap);
    if (s.active && !tr_panel_systemctl("stop", UNIT)) {
        fail(err, cap, "systemd could not stop " UNIT, "");
    } else if (known || s.no_systemd) {
        host_t h = query_host(3000);
        if (h.tailremote || h.silent) fail_other_host(&h, err, cap);
        else result = s.active;
    }
    tr_settings_lock_release(turn);
    return result;
}
