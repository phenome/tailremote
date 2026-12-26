/* tr_service.c with a pretended systemd and host */
#include "panel/tr_panel_state.h"
#include "tr_proc.h"
#include "tr_service.h"
#include "tr_settings.h"

#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { NOTHING, HOST, DIRECT_HOST, PROGRAM, SILENT };

static struct {
    bool no_systemctl, hangs, no_session, active, crashes, silent, edited, direct, foreign, no_link;
    int port; /* what answers there without the service */
    const char *load, *result, *journal, *error;
    int starts, restarts, stops, asked;
    void (*meanwhile)(void); /* what another command does after the first look */
} sys;
static char g_env[300], g_key[300], g_err[512];
static bool g_stable; /* how the service's host runs */
static int64_t g_now;

bool tr_proc_find_in_path(const char *cmd) {
    (void)cmd;
    return !sys.no_systemctl;
}

int tr_proc_capture(const char *const *argv, int timeout_ms, size_t max_bytes, bool merge_stderr,
                    char **out, size_t *out_len, int *rc) {
    (void)timeout_ms, (void)max_bytes, (void)merge_stderr, (void)out_len;
    if (strcmp(argv[0], "journalctl") == 0) {
        assert(strcmp(argv[7], "_SYSTEMD_INVOCATION_ID=abc") == 0);
        *out = strdup(sys.journal);
        return 0;
    }
    if (sys.hangs) return -1;
    const char *state = !sys.active ? "inactive" : sys.crashes ? "activating" : "active";
    *rc = sys.no_session;
    return asprintf(out, "Result=%s\nInvocationID=abc\nLoadState=%s\nActiveState=%s\n", sys.result, sys.load, state) < 0;
}

bool tr_panel_systemctl(const char *action, const char *unit) {
    if (strcmp(action, "daemon-reload") == 0) return true;
    assert(strcmp(unit, "tailremote-host.service") == 0);
    if (strcmp(action, "stop") == 0) {
        sys.active = false;
        sys.stops++;
    } else if (strcmp(action, "restart") == 0 || (strcmp(action, "start") == 0 && !sys.active)) {
        if (action[0] == 'r') sys.restarts++;
        else sys.starts++;
        sys.active = true;
        g_stable = sys.edited || access(g_env, F_OK) == 0;
        if (g_stable) assert(tr_settings_write_atomic_0600(g_key, "key", 3));
    }
    return true;
}

int usleep(useconds_t us) {
    g_now += us / 1000;
    return 0;
}

int64_t tr_panel_monotonic_ms(void) { return g_now += 10; }

bool tr_panel_local_http_request(uint16_t port, const char *method, const char *path, const char *json, int timeout_ms,
                                 char *buf, size_t cap, const char **body, size_t *len, int *status) {
    (void)method, (void)path, (void)json;
    assert(port == 7442);
    if (sys.asked++ == 1 && sys.meanwhile) sys.meanwhile();
    int who = sys.port ? sys.port : !sys.active || sys.crashes ? NOTHING : sys.silent ? SILENT : sys.direct ? DIRECT_HOST : HOST;
    if (who == NOTHING || who >= PROGRAM) {
        if (who == SILENT) g_now += timeout_ms;
        errno = who == NOTHING ? ECONNREFUSED : who == SILENT ? ETIMEDOUT : 0;
        return false;
    }
    *status = who == DIRECT_HOST ? 401 : sys.foreign ? 403 : 200;
    snprintf(buf, cap, "{%s,\"tailcat\":{\"url\":\"%s\",\"error\":\"%s\",\"stable\":%s}}",
             sys.foreign ? "\"error\":\"Private connection required.\"" : "\"platform\":\"linux\"", sys.no_link ? "" : "https://x", sys.error, g_stable ? "true" : "false");
    *body = buf;
    *len = strlen(buf);
    return true;
}

static void reset(void) {
    memset(&sys, 0, sizeof(sys));
    sys.load = "loaded";
    sys.result = "success";
    sys.journal = "";
    sys.error = "";
    g_stable = false;
    g_err[0] = '\0';
    unlink(g_env);
    unlink(g_key);
}

static bool start(tr_link_t link) { return tr_service_start(link, NULL, g_err, sizeof(g_err)); }
static int stop(void) { return tr_service_stop(g_err, sizeof(g_err)); }
static bool said(const char *text) { return strcmp(g_err, text) == 0; }
static bool exists(const char *path) { return access(path, F_OK) == 0; }

static void test_link_choice(void) {
    reset();
    assert(start(TR_LINK_NEW) && sys.starts == 1 && !g_stable && !exists(g_env));
    assert(start(TR_LINK_NEW) && start(TR_LINK_KEEP) && !sys.restarts); /* already running */
    assert(start(TR_LINK_STABLE) && sys.restarts == 1 && g_stable && exists(g_key));
    struct stat st;
    assert(stat(g_env, &st) == 0 && (st.st_mode & 0777) == 0600);
    assert(start(TR_LINK_STABLE) && sys.starts + sys.restarts == 2);
    assert(stop() == 1 && stop() == 0);
    assert(start(TR_LINK_KEEP) && g_stable); /* the Hub */
    assert(start(TR_LINK_NEW) && !g_stable && !exists(g_env) && !exists(g_key));

    /* The key goes even if nothing can be started */
    assert(tr_settings_write_atomic_0600(g_key, "key", 3) && stop() == 1);
    sys.crashes = true;
    assert(!start(TR_LINK_NEW) && !exists(g_key));

    /* A service file which decides for itself */
    reset();
    sys.edited = true;
    assert(!start(TR_LINK_NEW) && strstr(g_err, "ignores the link choice") && sys.restarts == 1);
    sys.direct = true;
    assert(start(TR_LINK_NEW) && !start(TR_LINK_STABLE) && strstr(g_err, "ignores the link choice"));

    /* The choice cannot be stored or removed */
    reset();
    assert(mkdir(g_env, 0700) == 0);
    assert(!start(TR_LINK_STABLE) && said("Could not write service.env: Is a directory") && !sys.starts);
    assert(!start(TR_LINK_NEW) && said("Could not remove service.env: Is a directory") && !sys.starts);
    assert(rmdir(g_env) == 0);
}

static void test_failures(void) {
    static const char *const other = "Another TailRemote is running. Stop it where you started it";

    reset();
    sys.no_systemctl = true;
    assert(!start(TR_LINK_NEW) && said("This system has no systemd. Use `tailremote up` instead"));
    assert(stop() == 0);
    reset();
    sys.no_session = true;
    assert(!start(TR_LINK_NEW) && said("There is no systemd user session. Use `tailremote up` instead"));
    assert(stop() == 0);
    sys.port = HOST;
    assert(!start(TR_LINK_NEW) && said(other));
    assert(stop() == -1 && said(other));
    reset();
    sys.hangs = true;
    assert(!start(TR_LINK_NEW) && said("systemctl did not answer"));
    assert(stop() == -1 && said("systemctl did not answer"));

    reset();
    sys.load = "not-found";
    assert(!start(TR_LINK_STABLE) && said("tailremote-host.service is not installed") && !exists(g_env));
    sys.load = "masked";
    assert(!start(TR_LINK_NEW) && said("systemd cannot use tailremote-host.service: masked"));

    for (int who = HOST; who <= SILENT; ++who) {
        reset();
        sys.port = who;
        assert(!start(TR_LINK_STABLE) && !sys.starts && !exists(g_env));
        assert(said(who == PROGRAM  ? "Another program is using port 7442"
                    : who == SILENT ? "Port 7442 is in use, but does not answer"
                                    : other));
        assert(start(TR_LINK_KEEP) == (who < PROGRAM) && !sys.starts); /* the Hub uses any host */
        assert(stop() == (who == PROGRAM ? 0 : -1));
    }

    reset();
    sys.crashes = true;
    sys.result = "exit-code";
    sys.journal = "Could not write local.key: Permission denied\n";
    assert(!start(TR_LINK_NEW) && said("TailRemote exited: Could not write local.key: Permission denied"));
    assert(!sys.stops); /* it may already be the host of another command */
    sys.result = "core-dump";
    assert(!start(TR_LINK_NEW) && said("TailRemote exited: core-dump"));

    /* Busy or starting: wait 15 s, but do not replace it */
    reset();
    sys.active = sys.silent = true;
    int64_t began = g_now;
    assert(!start(TR_LINK_NEW) && said("Timed out waiting for TailRemote host on 127.0.0.1:7442"));
    assert(g_now - began >= 15000 && g_now - began < 16000 && !sys.starts && !sys.restarts);
    atomic_bool cancel = true;
    assert(tr_service_start(TR_LINK_KEEP, &cancel, g_err, sizeof(g_err)) && !sys.starts);

    reset();
    sys.foreign = sys.active = true;
    assert(!start(TR_LINK_NEW) && strstr(g_err, "XDG_CONFIG_HOME") && !sys.restarts);
    sys.active = false;
    sys.port = HOST;
    assert(stop() == -1 && said(other));

    reset();
    sys.no_link = true;
    assert(!start(TR_LINK_STABLE) && said("TailRemote runs, but Tailcat has no link yet"));
    sys.error = "Could not read tailcat.key: it is damaged";
    assert(!start(TR_LINK_STABLE) && said("TailRemote runs, but has no link: Could not read tailcat.key: it is damaged"));
    assert(start(TR_LINK_NEW)); /* the LAN still works */
}

static void other_stops(void) { sys.active = false; }
static void other_wants_stable(void) {
    assert(tr_settings_write_atomic_0600(g_env, "x", 1));
    g_stable = true;
}

static void test_overlaps(void) {
    reset();
    sys.meanwhile = other_stops;
    assert(!start(TR_LINK_NEW) && said("TailRemote was stopped") && sys.starts == 1);
    reset();
    sys.meanwhile = other_wants_stable;
    assert(!start(TR_LINK_NEW) && said("Another `tailremote start` changed the link choice") && !sys.restarts);
    reset();
    sys.no_link = sys.active = true; /* a host someone else has just started */
    sys.meanwhile = other_stops;
    assert(!start(TR_LINK_NEW) && said("TailRemote was stopped") && !sys.starts);
}

/* The window must not say "Up to date" when nobody knows. */
static void test_update_text(void) {
    static tr_panel_state_t st;
    const char *texts[][2] = { { "ok", "Up to date" }, { "failed", "Could not check for updates" },
                               { "none", "Not checked for updates yet" }, { "", "Restart the host to check for updates" } };
    assert(strcmp(tr_panel_update_text(&st), "Start the host to check for updates") == 0);
    st.host_running = true;
    for (int i = 0; i < 4; ++i) {
        strcpy(st.update_check, texts[i][0]);
        assert(strcmp(tr_panel_update_text(&st), texts[i][1]) == 0);
    }
}

int main(void) {
    char dir[] = "/tmp/tr-service-XXXXXX", path[64];
    assert(mkdtemp(dir));
    snprintf(path, sizeof(path), "%s/settings.json", dir);
    setenv("TAILREMOTE_SETTINGS_PATH", path, 1);
    snprintf(g_env, sizeof(g_env), "%s/service.env", dir);
    snprintf(g_key, sizeof(g_key), "%s/tailcat.key", dir);
    test_link_choice();
    test_failures();
    test_overlaps();
    test_update_text();
    reset();
    snprintf(path, sizeof(path), "%s/service.lock", dir);
    assert(unlink(path) == 0 && rmdir(dir) == 0);
    printf("test_service: ok\n");
    return 0;
}
