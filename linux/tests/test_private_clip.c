#include "private_aux.h"
#include <assert.h>
#include <dlfcn.h>
#include <wayland-client.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

struct private_aux { atomic_uint epoch; atomic_bool granted; } host = {1, true};
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static json_t *reply;
static atomic_bool blocked;

// Faults at the Wayland boundary, on the fixture's private display only.
// Count sync requests from the point where the test arms the fault.
static atomic_int syncs;
static atomic_bool no_globals, fail_dispatch, hold_dispatch, waiting;

int wl_proxy_add_listener(struct wl_proxy *proxy, void (**listener)(void), void *data) {
    const char *type = wl_proxy_get_class(proxy);
    if (no_globals && !strcmp(type, "wl_registry")) return 0;
    if (syncs > 0 && !strcmp(type, "wl_callback")) syncs--;
    typeof(&wl_proxy_add_listener) next = dlsym(RTLD_NEXT, "wl_proxy_add_listener");
    return next(proxy, listener, data);
}

int wl_display_dispatch(struct wl_display *display) {
    if (!syncs && hold_dispatch) {
        waiting = true;
        usleep(1000);
        return 0;
    }
    if (!syncs && fail_dispatch) return -1;
    typeof(&wl_display_dispatch) next = dlsym(RTLD_NEXT, "wl_display_dispatch");
    return next(display);
}

bool private_live(struct private_aux *a, uint32_t epoch) { return epoch == a->epoch; }
bool private_clipboard(struct private_aux *a) { return a->granted; }
bool private_send(struct private_aux *a, const char *lane, uint32_t epoch, uint32_t id,
                  const char *op, json_t *body) {
    assert(!strcmp(lane, "clip"));
    pthread_mutex_lock(&mu);
    bool ok = private_live(a, epoch) && !blocked && !reply;
    if (ok) reply = json_pack("{s:i,s:s,s:O}", "id", id, "op", op, "body", body);
    pthread_mutex_unlock(&mu);
    json_decref(body);
    return ok;
}

static void request(unsigned id, const char *op, const char *json) {
    json_t *body = json_loads(json, 0, NULL);
    assert(body);
    private_clip.receive(&host, "clip", host.epoch, id, op, body);
    json_decref(body);
}

static void expect(unsigned id, const char *op, const char *json) {
    json_t *want = json_loads(json, 0, NULL);
    assert(want);
    for (int i = 0; i < 2500; i++) {
        pthread_mutex_lock(&mu);
        json_t *got = reply;
        reply = NULL;
        pthread_mutex_unlock(&mu);
        if (got) {
            assert(json_integer_value(json_object_get(got,"id")) == id);
            assert(!strcmp(json_string_value(json_object_get(got,"op")), op));
            if (!json_equal(json_object_get(got,"body"), want)) json_dumpf(got, stderr, 0);
            assert(json_equal(json_object_get(got,"body"), want));
            json_decref(got);
            json_decref(want);
            return;
        }
        usleep(1000);
    }
    assert(!"clipboard response timed out");
}

#define SUCCESS "{\"ok\":true,\"value\":{}}"
#define PUT "{\"size\":3,\"htmlBytes\":0}"
#define READY "{\"size\":3}"
#define CHUNK "{\"offset\":0,\"data\":\"YWJj\"}"
#define ACK "{\"next\":3}"

static void delay_publication(unsigned id) {
    request(id, "put", PUT);
    expect(id, "ready", READY);
    request(id, "chunk", CHUNK);
    expect(id, "ack", ACK);
    // One preflight sync and then the barrier following set_selection.
    waiting = false;
    syncs = 2;
    hold_dispatch = true;
    request(id, "end", "{}");
    for (int i = 0; !waiting && i < 2500; i++) usleep(1000);
    assert(waiting);
}

int main(void) {
    // This fixture replaces the selection. Only run on a disposable compositor.
    if (!getenv("TR_DISPOSABLE_CLIPBOARD") || strcmp(getenv("TR_DISPOSABLE_CLIPBOARD"), "1")) return 77;
    private_clip.reset(false);
    no_globals = true;
    request(1, "get", "{}");
    expect(1, "done", "{\"ok\":false,\"code\":\"unavailable\",\"error\":\"Clipboard unavailable\"}");
    no_globals = false;
    fail_dispatch = true;
    syncs = 2;
    request(2, "get", "{}");
    expect(2, "done", "{\"ok\":false,\"code\":\"read_failed\",\"error\":\"Could not read clipboard\"}");
    syncs = 2;
    request(3, "put", PUT);
    expect(3, "done", "{\"ok\":false,\"code\":\"write_failed\",\"error\":\"Could not write clipboard\"}");
    fail_dispatch = false;
    assert(!system("wl-copy --clear"));
    request(4, "get", "{}");
    expect(4, "done", "{\"ok\":false,\"code\":\"empty\",\"error\":\"Clipboard empty\"}");
    blocked = true;
    request(5, "put", PUT);
    usleep(30000);
    blocked = false;
    expect(5, "ready", READY);
    request(5, "chunk", CHUNK);
    expect(5, "ack", ACK);
    request(5, "end", "{}");
    expect(5, "done", SUCCESS);
    assert(!system("test \"$(wl-paste -n)\" = abc"));
    request(6, "get", "{}");
    expect(6, "ready", READY);
    expect(6, "chunk", CHUNK);
    request(6, "ack", ACK);
    expect(6, "end", "{}");
    request(6, "finish", "{}");
    expect(6, "done", SUCCESS);
    host.epoch++;
    private_clip.reset(false);
    request(5, "check", "{}");
    expect(5, "done", SUCCESS);
    host.granted = false;
    request(7, "get", "{}");
    expect(7, "done", "{\"ok\":false,\"code\":\"denied\",\"error\":\"Clipboard not permitted\"}");
    host.granted = true;
    request(8, "put", "{\"size\":16777217,\"htmlBytes\":0}");
    expect(8, "done", "{\"ok\":false,\"code\":\"too_large\",\"error\":\"Clipboard too large\"}");
    request(9, "put", PUT);
    expect(9, "ready", READY);
    request(9, "cancel", "{}");
    expect(9, "done", "{\"ok\":false,\"code\":\"canceled\",\"error\":\"Canceled\"}");
    request(10, "put", PUT);
    expect(10, "ready", READY);
    request(10, "chunk", CHUNK);
    expect(10, "ack", ACK);
    assert(!system("printf newer | wl-copy"));
    request(10, "end", "{}");
    expect(10, "done", "{\"ok\":false,\"code\":\"changed\",\"error\":\"Clipboard changed\"}");
    request(11, "put", "{\"size\":3,\"htmlBytes\":1}");
    expect(11, "ready", READY);
    request(11, "chunk", "{\"offset\":0,\"data\":\"4piA\"}");
    expect(11, "ack", ACK);
    request(11, "end", "{}");
    expect(11, "done", "{\"ok\":false,\"code\":\"invalid\",\"error\":\"Invalid clipboard request\"}");
    request(12, "put", PUT);
    expect(12, "ready", READY);
    request(12, "chunk", CHUNK);
    expect(12, "ack", ACK);
    host.epoch++;
    private_clip.reset(false);
    request(12, "end", "{}");
    expect(12, "done", "{\"ok\":false,\"code\":\"expired\",\"error\":\"Clipboard request expired\"}");
    assert(!system("test \"$(wl-paste -n)\" = newer"));
    request(13, "put", "{\"size\":10,\"htmlBytes\":8}");
    expect(13, "ready", "{\"size\":10}");
    request(13, "chunk", "{\"offset\":0,\"data\":\"PGI+eDwvYj5vaw==\"}");
    expect(13, "ack", "{\"next\":10}");
    request(13, "end", "{}");
    expect(13, "done", SUCCESS);
    assert(!system("test \"$(wl-paste -nt text/html)\" = '<b>x</b>' && test \"$(wl-paste -nt text/plain)\" = ok"));
    request(14, "put", PUT);
    expect(14, "ready", READY);
    request(14, "chunk", CHUNK);
    expect(14, "ack", ACK);
    blocked = true;
    request(14, "check", "{}");
    request(15, "put", PUT);
    host.epoch++;
    private_clip.reset(false);
    blocked = false;
    request(15, "put", PUT);
    expect(15, "done", "{\"ok\":false,\"code\":\"expired\",\"error\":\"Clipboard request expired\"}");
    host.epoch = 0;
    json_t *end = json_object();
    private_clip.receive(&host, "clip", 2, 14, "end", end);
    json_decref(end);
    assert(!system("test \"$(wl-paste -nt text/plain)\" = ok"));
    host.epoch = 4;
    delay_publication(16);
    request(16, "cancel", "{}");
    usleep(30000);
    hold_dispatch = false;
    expect(16, "done", SUCCESS);
    request(16, "check", "{}");
    expect(16, "done", SUCCESS);
    assert(!system("test \"$(wl-paste -n)\" = abc"));

    delay_publication(17);
    host.epoch++;
    private_clip.reset(false);
    request(17, "check", "{}");
    expect(17, "working", "{}");
    hold_dispatch = false;
    usleep(30000);
    request(17, "check", "{}");
    expect(17, "done", SUCCESS);

    delay_publication(18);
    usleep(1600000);
    assert(!system("printf replacement | wl-copy"));
    hold_dispatch = false;
    expect(18, "done", "{\"ok\":false,\"code\":\"changed\",\"error\":\"Clipboard changed\"}");
    assert(!system("test \"$(wl-paste -n)\" = replacement"));

    request(17, "check", "{}");
    expect(17, "done", "{\"ok\":false,\"code\":\"changed\",\"error\":\"Clipboard changed\"}");

    delay_publication(19);
    fail_dispatch = true;
    hold_dispatch = false;
    expect(19, "done", "{\"ok\":false,\"code\":\"unknown\",\"error\":\"Clipboard status unknown. Check the host clipboard before retrying\"}");
    fail_dispatch = false;
    request(19, "check", "{}");
    expect(19, "done", "{\"ok\":false,\"code\":\"unknown\",\"error\":\"Clipboard status unknown. Check the host clipboard before retrying\"}");
    delay_publication(20);
    usleep(10100000);
    request(20, "check", "{}");
    expect(20, "working", "{}");
    hold_dispatch = false;
    usleep(30000);
    request(20, "check", "{}");
    expect(20, "done", SUCCESS);
    assert(!system("test \"$(wl-paste -n)\" = abc"));

    assert(!system("printf untouched | wl-copy"));
    request(21, "put", PUT);
    expect(21, "ready", READY);
    request(21, "chunk", CHUNK);
    expect(21, "ack", ACK);
    syncs = 1;
    fail_dispatch = true;
    request(21, "end", "{}");
    expect(21, "done", "{\"ok\":false,\"code\":\"write_failed\",\"error\":\"Could not write clipboard\"}");
    fail_dispatch = false;
    assert(!system("test \"$(wl-paste -n)\" = untouched"));

    request(1, "check", "{}");
    expect(1, "done", "{\"ok\":false,\"code\":\"unknown\",\"error\":\"Clipboard status unknown. Check the host clipboard before retrying\"}");
    private_clip.reset(true);
    private_clip.reset(true);
}
