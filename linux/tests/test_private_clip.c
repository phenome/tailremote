#include "private_aux.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

struct private_aux { atomic_uint epoch; atomic_bool granted; } host = {1, true};
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static json_t *reply;
static atomic_bool blocked;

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

int main(void) {
    // This fixture replaces the selection. Only run on a disposable compositor.
    if (!getenv("TR_DISPOSABLE_CLIPBOARD") || strcmp(getenv("TR_DISPOSABLE_CLIPBOARD"), "1")) return 77;
    private_clip.reset(false);
    blocked = true;
    request(1, "put", PUT);
    usleep(30000);
    blocked = false;
    expect(1, "ready", READY);
    request(1, "chunk", CHUNK);
    expect(1, "ack", ACK);
    request(1, "end", "{}");
    expect(1, "done", SUCCESS);
    assert(!system("test \"$(wl-paste -n)\" = abc"));
    request(2, "get", "{}");
    expect(2, "ready", READY);
    expect(2, "chunk", CHUNK);
    request(2, "ack", ACK);
    expect(2, "end", "{}");
    request(2, "finish", "{}");
    expect(2, "done", SUCCESS);
    host.epoch++;
    private_clip.reset(false);
    request(1, "check", "{}");
    expect(1, "done", SUCCESS);
    host.granted = false;
    request(3, "get", "{}");
    expect(3, "done", "{\"ok\":false,\"code\":\"denied\",\"error\":\"Clipboard not permitted\"}");
    host.granted = true;
    request(4, "put", "{\"size\":16777217,\"htmlBytes\":0}");
    expect(4, "done", "{\"ok\":false,\"code\":\"too_large\",\"error\":\"Clipboard too large\"}");
    request(5, "put", PUT);
    expect(5, "ready", READY);
    request(5, "cancel", "{}");
    expect(5, "done", "{\"ok\":false,\"code\":\"canceled\",\"error\":\"Canceled\"}");
    request(6, "put", PUT);
    expect(6, "ready", READY);
    request(6, "chunk", CHUNK);
    expect(6, "ack", ACK);
    assert(!system("printf newer | wl-copy"));
    request(6, "end", "{}");
    expect(6, "done", "{\"ok\":false,\"code\":\"changed\",\"error\":\"Clipboard changed\"}");
    request(7, "put", "{\"size\":3,\"htmlBytes\":1}");
    expect(7, "ready", READY);
    request(7, "chunk", "{\"offset\":0,\"data\":\"4piA\"}");
    expect(7, "ack", ACK);
    request(7, "end", "{}");
    expect(7, "done", "{\"ok\":false,\"code\":\"invalid\",\"error\":\"Invalid clipboard request\"}");
    request(8, "put", PUT);
    expect(8, "ready", READY);
    request(8, "chunk", CHUNK);
    expect(8, "ack", ACK);
    host.epoch++;
    private_clip.reset(false);
    request(8, "end", "{}");
    expect(8, "done", "{\"ok\":false,\"code\":\"expired\",\"error\":\"Clipboard request expired\"}");
    assert(!system("test \"$(wl-paste -n)\" = newer"));
    request(9, "put", "{\"size\":10,\"htmlBytes\":8}");
    expect(9, "ready", "{\"size\":10}");
    request(9, "chunk", "{\"offset\":0,\"data\":\"PGI+eDwvYj5vaw==\"}");
    expect(9, "ack", "{\"next\":10}");
    request(9, "end", "{}");
    expect(9, "done", SUCCESS);
    assert(!system("test \"$(wl-paste -nt text/html)\" = '<b>x</b>' && test \"$(wl-paste -nt text/plain)\" = ok"));
    request(10, "put", PUT);
    expect(10, "ready", READY);
    request(10, "chunk", CHUNK);
    expect(10, "ack", ACK);
    blocked = true;
    request(10, "check", "{}");
    request(11, "put", PUT);
    host.epoch++;
    private_clip.reset(false);
    blocked = false;
    request(11, "put", PUT);
    expect(11, "done", "{\"ok\":false,\"code\":\"expired\",\"error\":\"Clipboard request expired\"}");
    host.epoch = 0;
    json_t *end = json_object();
    private_clip.receive(&host, "clip", 2, 10, "end", end);
    json_decref(end);
    assert(!system("test \"$(wl-paste -nt text/plain)\" = ok"));
    private_clip.reset(true);
    private_clip.reset(true);
}
