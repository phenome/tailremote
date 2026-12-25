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
#define UNIT "tailremote-host.service"

typedef struct {
    bool no_systemd;
    bool active; /* or systemd is about to start it again */
    bool running;
    char load[32];
    char result[32];
    char invocation[40];
} service_t;

typedef struct {
    bool used; /* something has the port */
    bool tailremote;
    bool direct;     /* runs with --direct, which hides the rest */
    bool tailcat;    /* its link or error is known */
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

static host_t query_host(void) {
    char buf[65536];
    const char *body = NULL;
    size_t len = 0;
    int status = 0;
    errno = 0;
    bool ok = tr_panel_local_http_request(PORT, "GET", "/api/status", NULL, 3000, buf, sizeof(buf), &body, &len, &status);
    host_t h = { .used = ok || errno != ECONNREFUSED, .direct = ok && status == 401, .link = TR_LINK_KEEP };
    tr_jv_t *root = ok && status == 200 ? tr_json_parse(body, len) : NULL;
    const tr_jv_t *tc = tr_jv_get(root, "tailcat");
    h.tailremote = h.direct || tr_jv_get(root, "platform");
    h.tailcat = tr_jv_str(tr_jv_get(tc, "url"), "")[0] || tr_jv_str(tr_jv_get(tc, "error"), "")[0];
    if (tr_jv_get(tc, "stable")) h.link = tr_jv_bool(tr_jv_get(tc, "stable"), false) ? TR_LINK_STABLE : TR_LINK_NEW;
    tr_json_free(root);
    return h;
}

static bool fail_other_host(const host_t *h, char *err, size_t cap) {
    return fail(err, cap, h->tailremote ? "Another TailRemote is running. Stop it where you started it"
                                        : "Another program is using port 7442", "");
}

/* The host's own last words, or how it ended. */
static bool fail_exited(const service_t *s, char *err, size_t cap) {
    char match[80], *out = NULL;
    snprintf(match, sizeof(match), "_SYSTEMD_INVOCATION_ID=%s", s->invocation);
    const char *argv[] = { "journalctl", "--user", "-q", "-o", "cat", "-n", "1", match, NULL };
    if (strcmp(s->result, "exit-code") == 0 && s->invocation[0]) {
        (void)tr_proc_capture(argv, 5000, 4096, false, &out, NULL, NULL);
    }
    if (out) out[strcspn(out, "\n")] = '\0';
    fail(err, cap, "TailRemote exited: ", out && out[0] ? out : s->result);
    free(out);
    (void)tr_panel_systemctl("stop", UNIT); /* no more retries after saying that it failed */
    return false;
}

static bool remove_file(const char *name, char *err, size_t cap) {
    char path[PATH_MAX], what[64];
    snprintf(what, sizeof(what), "Could not remove %s: ", name);
    if (!tr_settings_key_path(name, path, sizeof(path))) return fail(err, cap, what, "no home folder");
    return unlink(path) == 0 || errno == ENOENT || fail(err, cap, what, strerror(errno));
}

/* The service reads service.env each time it starts, also from the Hub and at login. */
static bool save_link_choice(tr_link_t link, char *err, size_t cap) {
    static const char env[] = "TAILREMOTE_LINK=--stable-link\n";
    char path[PATH_MAX];
    if (link == TR_LINK_KEEP) return true;
    if (link == TR_LINK_NEW) return remove_file("service.env", err, cap);
    if (!tr_settings_key_path("service.env", path, sizeof(path))) {
        return fail(err, cap, "Could not write service.env: ", "no home folder");
    }
    return tr_settings_write_atomic_0600(path, env, sizeof(env) - 1) ||
           fail(err, cap, "Could not write service.env: ", strerror(errno));
}

static bool has_choice(const host_t *h, tr_link_t link) {
    return link == TR_LINK_KEEP || h->link == link || (h->direct && link == TR_LINK_NEW);
}

bool tr_service_start(tr_link_t link, const atomic_bool *cancel, char *err, size_t cap) {
    host_t h = query_host();
    service_t s;
    if (link == TR_LINK_KEEP && h.tailremote) return true;
    (void)tr_panel_systemctl("daemon-reload", NULL); /* after an upgrade */
    bool known = query_service(&s, err, cap);
    if (h.used && (known ? !s.active : s.no_systemd)) return fail_other_host(&h, err, cap);
    if (!known) return false;
    if (strcmp(s.load, "not-found") == 0) return fail(err, cap, UNIT " is not installed", "");
    if (strcmp(s.load, "loaded") != 0) return fail(err, cap, "systemd cannot use " UNIT ": ", s.load);
    if (!save_link_choice(link, err, cap)) return false;

    if (link == TR_LINK_KEEP ? !s.running : !h.tailremote || !has_choice(&h, link)) {
        (void)tr_panel_systemctl("reset-failed", UNIT);
        if (!tr_panel_systemctl("restart", UNIT)) return fail(err, cap, "systemd could not start " UNIT, "");
    }
    for (int i = 0; i < 60; ++i) {
        if (cancel && atomic_load(cancel)) return true;
        if (!query_service(&s, err, cap)) return false;
        if (!s.running) return fail_exited(&s, err, cap);
        h = query_host();
        if (h.tailremote && (link == TR_LINK_KEEP || h.direct || h.tailcat)) break;
        usleep(250000);
    }
    if (!h.tailremote) return fail(err, cap, "Timed out waiting for TailRemote host on 127.0.0.1:7442", "");
    if (!has_choice(&h, link)) {
        return fail(err, cap, "TailRemote runs, but its service ignores the link choice. "
                              "If you edited it, undo that with: systemctl --user revert " UNIT, "");
    }
    return link != TR_LINK_NEW || remove_file("tailcat.key", err, cap);
}

int tr_service_stop(char *err, size_t cap) {
    service_t s;
    if (!query_service(&s, err, cap) && !s.no_systemd) return -1;
    if (s.active && !tr_panel_systemctl("stop", UNIT)) {
        fail(err, cap, "systemd could not stop " UNIT, "");
        return -1;
    }
    host_t h = query_host();
    if (h.tailremote) {
        fail_other_host(&h, err, cap);
        return -1;
    }
    return s.active;
}
