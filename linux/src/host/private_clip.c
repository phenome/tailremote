#include "private_aux.h"
#include "private_bytes.h"
#include "private_selection.h"
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { QUEUE = 8, HISTORY = 16, TIMEOUT_MS = 10000 };

struct request {
    struct private_aux *aux;
    uint32_t generation, epoch, id;
    char op[8];
    bool replay, canceled;
    json_t *body;
};

struct receipt { uint32_t id; enum clip_result result; };
static struct {
    pthread_t thread;
    pthread_mutex_t lock;
    bool started;
    atomic_bool closing;
    atomic_uint generation, cancel;
    struct request queue[QUEUE];
    unsigned head, count;
    uint32_t high, processing;
} inbox = {.lock = PTHREAD_MUTEX_INITIALIZER};

// Only the worker accesses the Wayland connection, transaction and receipts.
static struct selection *desktop;
static struct receipt receipts[HISTORY], *publication;
static unsigned cursor;
static struct {
    struct request req;
    struct private_bytes bytes;
    uint8_t *data;
    size_t html;
    bool put, ended, submitted;
    int64_t deadline;
} tx;

static const struct { const char *code, *error; } errors[] = {
    [CLIP_UNKNOWN] = {"unknown", "Clipboard status unknown. Check the host clipboard before retrying"},
    [CLIP_EMPTY] = {"empty", "Clipboard empty"},
    [CLIP_CHANGED] = {"changed", "Clipboard changed"},
    [CLIP_FORMAT] = {"format", "Clipboard format unavailable"},
    [CLIP_PROTECTED] = {"protected", "Protected clipboard content cannot be shared"},
    [CLIP_READ] = {"read_failed", "Could not read clipboard"},
    [CLIP_WRITE] = {"write_failed", "Could not write clipboard"},
    [CLIP_LARGE] = {"too_large", "Clipboard too large"},
    [CLIP_UNAVAILABLE] = {"unavailable", "Clipboard unavailable"},
    [CLIP_EXPIRED] = {"expired", "Clipboard request expired"},
    [CLIP_CANCELED] = {"canceled", "Canceled"},
    [CLIP_INVALID] = {"invalid", "Invalid clipboard request"},
    [CLIP_BUSY] = {"busy", "Clipboard busy"},
    [CLIP_DENIED] = {"denied", "Clipboard not permitted"},
};

static int64_t millis(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool current(const struct request *r) {
    return !inbox.closing && r->generation == inbox.generation && private_live(r->aux, r->epoch);
}

static bool live(void) {
    return current(&tx.req) && private_clipboard(tx.req.aux) && tx.req.id != inbox.cancel;
}

static bool send_reply(const struct request *r, const char *op, json_t *body) {
    bool ok = false;
    int64_t deadline = millis() + TIMEOUT_MS;
    while (body && current(r) && millis() < deadline) {
        if (strcmp(op, "done") && (!private_clipboard(r->aux) ||
            (strcmp(op, "working") && r->id == inbox.cancel))) break;
        if (private_send(r->aux, "clip", r->epoch, r->id, op, json_incref(body))) {
            ok = true;
            break;
        }
        if (desktop) selection_poll(desktop, 2);
        else usleep(2000);
    }
    json_decref(body);
    return ok;
}

static void done(const struct request *r, enum clip_result result) {
    json_t *body = result == CLIP_OK ? json_pack("{s:b,s:{}}", "ok", 1, "value") :
        json_pack("{s:b,s:s,s:s}", "ok", 0, "code", errors[result].code, "error", errors[result].error);
    send_reply(r, "done", body);
}

static void finish(enum clip_result result) {
    struct receipt *slot = &receipts[cursor++ % HISTORY];
    if (publication == slot) publication = NULL;
    *slot = (struct receipt){tx.req.id, result};
    if (tx.submitted && desktop) publication = slot;
    free(tx.data);
    // Release the transaction on deadline. The source and its barrier can
    // still resolve the bounded receipt, without holding up the next begin.
    if (result != CLIP_PENDING) done(&tx.req, result);
    memset(&tx, 0, sizeof(tx));
}

static void reply(const char *op, json_t *body) {
    if (!send_reply(&tx.req, op, body))
        finish(tx.req.id == inbox.cancel ? CLIP_CANCELED : CLIP_EXPIRED);
    else tx.deadline = millis() + TIMEOUT_MS;
}

static bool valid_text(const uint8_t *data, size_t len) {
    if (memchr(data, 0, len)) return false;
    json_t *checked = json_stringn((const char *)data, len);
    if (!checked) return false;
    json_decref(checked);
    return true;
}

static void download(void) {
    if (private_bytes_complete(&tx.bytes)) {
        tx.ended = true;
        reply("end", json_object());
        return;
    }
    size_t n = tx.bytes.size - tx.bytes.next;
    reply("chunk", private_bytes_chunk(&tx.bytes, tx.data + tx.bytes.next,
                                      n > PRIVATE_CHUNK ? PRIVATE_CHUNK : n));
}

static void begin(struct request *r, bool put) {
    if (r->replay) { done(r, CLIP_EXPIRED); return; }
    if (r->canceled) { done(r, CLIP_CANCELED); return; }
    if (tx.req.id) { done(r, CLIP_BUSY); return; }
    tx.req = *r;
    tx.req.body = NULL;
    tx.put = put;
    if (put) {
        json_int_t size, html;
        if (json_unpack(r->body, "{s:I,s:I!}", "size", &size, "htmlBytes", &html) ||
            size < 0 || html < 0 || html > size) { finish(CLIP_INVALID); return; }
        if (size > CLIP_LIMIT) { finish(CLIP_LARGE); return; }
        if (!size) { finish(CLIP_EMPTY); return; }
        tx.bytes.size = size;
        tx.html = html;
    } else if (json_object_size(r->body)) { finish(CLIP_INVALID); return; }
    enum clip_result status = desktop ? selection_watch(desktop, live) : selection_open(&desktop, live);
    if (!live()) { finish(CLIP_CANCELED); return; }
    if (status != CLIP_OK) { finish(put && status == CLIP_READ ? CLIP_WRITE : status); return; }
    if (put) {
        tx.data = malloc(tx.bytes.size);
        if (!tx.data) { finish(CLIP_WRITE); return; }
    } else {
        size_t len = 0;
        enum clip_result result = selection_read(desktop, &tx.data, &len, live);
        if (!live()) { finish(CLIP_CANCELED); return; }
        if (result != CLIP_OK) { finish(result); return; }
        if (!valid_text(tx.data, len)) { finish(CLIP_READ); return; }
        tx.bytes.size = len;
    }
    reply("ready", json_pack("{s:I}", "size", (json_int_t)tx.bytes.size));
    if (tx.req.id && !put) download();
}

static void handle(struct request *r) {
    if (!current(r)) return;
    if (r->canceled && strcmp(r->op, "put") && strcmp(r->op, "get")) return;
    if (!private_clipboard(r->aux)) { done(r, CLIP_DENIED); return; }
    bool empty = !json_object_size(r->body);
    if (!strcmp(r->op, "check") && empty) {
        if (tx.req.id == r->id) { send_reply(r, "working", json_object()); return; }
        for (unsigned i = 0; i < HISTORY; i++) {
            if (receipts[i].id != r->id) continue;
            if (receipts[i].result == CLIP_PENDING) send_reply(r, "working", json_object());
            else done(r, receipts[i].result);
            return;
        }
        done(r, CLIP_UNKNOWN);
        return;
    }
    if (!strcmp(r->op, "put") || !strcmp(r->op, "get")) {
        begin(r, !strcmp(r->op, "put"));
        return;
    }
    if (tx.req.id != r->id || tx.req.epoch != r->epoch) {
        if (strcmp(r->op, "cancel")) done(r, CLIP_EXPIRED);
        return;
    }
    if (tx.submitted) return;
    if (!live() || (!strcmp(r->op, "cancel") && empty)) { finish(CLIP_CANCELED); return; }
    if (tx.put && !strcmp(r->op, "chunk")) {
        uint8_t chunk[PRIVATE_CHUNK];
        size_t n = private_bytes_take(&tx.bytes, r->body, chunk);
        if (!n) { finish(CLIP_INVALID); return; }
        memcpy(tx.data + tx.bytes.next, chunk, n);
        reply("ack", private_bytes_accept(&tx.bytes));
    } else if (tx.put && !strcmp(r->op, "end") && empty && private_bytes_complete(&tx.bytes)) {
        if (!valid_text(tx.data, tx.html) || !valid_text(tx.data + tx.html, tx.bytes.size - tx.html))
            finish(CLIP_INVALID);
        else {
            enum clip_result result = selection_publish(desktop, &tx.data, tx.bytes.size, tx.html, live);
            if (result == CLIP_PENDING) {
                if (publication) publication->result = CLIP_CHANGED;
                publication = NULL;
                tx.submitted = true;
            } else finish(result);
        }
    } else if (!tx.put && !strcmp(r->op, "ack") && private_bytes_ack(&tx.bytes, r->body)) {
        download();
    } else if (!tx.put && tx.ended && !strcmp(r->op, "finish") && empty) {
        finish(selection_check(desktop, live));
    } else finish(CLIP_INVALID);
}

static void *worker(void *unused) {
    (void)unused;
    sigset_t blocked;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &blocked, NULL);
    while (!inbox.closing) {
        struct request r = {0};
        pthread_mutex_lock(&inbox.lock);
        inbox.processing = tx.req.id;
        if (inbox.count) {
            r = inbox.queue[inbox.head++ % QUEUE];
            inbox.count--;
            if (!inbox.processing) inbox.processing = r.id;
        }
        pthread_mutex_unlock(&inbox.lock);
        if (desktop && !selection_poll(desktop, r.id ? 0 : tx.req.id ? 2 : 16)) {
            if (publication && publication->result == CLIP_PENDING) publication->result = CLIP_UNKNOWN;
            publication = NULL;
            selection_close(desktop);
            desktop = NULL;
            if (tx.req.id && !tx.submitted) finish(tx.put ? CLIP_WRITE : CLIP_READ);
        }
        if (publication) publication->result = selection_status(desktop);
        if (tx.submitted) {
            enum clip_result result = selection_status(desktop);
            if (result != CLIP_PENDING || millis() >= tx.deadline) finish(result);
        } else if (tx.req.id && (!live() || millis() >= tx.deadline))
            finish(tx.req.id == inbox.cancel ? CLIP_CANCELED : CLIP_EXPIRED);
        if (r.id) {
            handle(&r);
            json_decref(r.body);
        } else if (!desktop) usleep(16000);
    }
    if (tx.req.id) finish(tx.submitted ? CLIP_UNKNOWN : CLIP_EXPIRED);
    selection_close(desktop);
    desktop = NULL;
    return NULL;
}

static void receive(struct private_aux *aux, const char *lane, uint32_t epoch,
                    uint32_t id, const char *op, json_t *body) {
    if (strcmp(lane, "clip") || !id || !json_is_object(body) || !private_live(aux, epoch)) return;
    pthread_mutex_lock(&inbox.lock);
    if (!inbox.started && !inbox.closing) inbox.started = !pthread_create(&inbox.thread, NULL, worker, NULL);
    struct request r = {.aux = aux, .generation = inbox.generation, .epoch = epoch, .id = id};
    // Reserve IDs at ingress. Reset may discard a queued begin before the
    // worker sees it. A subsequent epoch must still reject that same ID.
    if (!strcmp(op, "put") || !strcmp(op, "get")) {
        r.replay = id <= inbox.high;
        if (!r.replay) inbox.high = id;
    }
    if (!strcmp(op, "cancel") && !json_object_size(body)) {
        if (id == inbox.processing) inbox.cancel = id;
        for (unsigned i = 0; i < inbox.count; i++) {
            struct request *queued = &inbox.queue[(inbox.head + i) % QUEUE];
            if (queued->id == id) queued->canceled = true;
        }
    }
    if (!inbox.started || inbox.count == QUEUE || strlen(op) >= sizeof(r.op)) {
        pthread_mutex_unlock(&inbox.lock);
        private_send(aux, "clip", epoch, id, "done",
                     json_pack("{s:b,s:s,s:s}", "ok", 0, "code", "busy", "error", "Clipboard busy"));
        return;
    }
    strcpy(r.op, op);
    r.body = json_incref(body);
    inbox.queue[(inbox.head + inbox.count++) % QUEUE] = r;
    pthread_mutex_unlock(&inbox.lock);
}

static void reset(bool closing) {
    pthread_mutex_lock(&inbox.lock);
    inbox.generation++;
    while (inbox.count) {
        json_decref(inbox.queue[inbox.head++ % QUEUE].body);
        inbox.count--;
    }
    bool join = closing && inbox.started;
    if (closing) inbox.closing = true;
    pthread_mutex_unlock(&inbox.lock);
    if (join) {
        pthread_join(inbox.thread, NULL);
        inbox.started = false;
    }
}

const struct private_track private_clip = {.receive = receive, .reset = reset};
