#include "private_aux.h"
#include "private_bytes.h"
#include "private_file.h"
#include <pthread.h>
#include <fcntl.h>
#include <errno.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/random.h>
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

static int64_t millis(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool current(const struct request *r) {
    return !inbox.closing && r->generation == inbox.generation && private_live(r->aux, r->epoch);
}

static bool send_reply(const struct request *r, const char *op, json_t *body) {
    bool ok = false;
    int64_t deadline = millis() + TIMEOUT_MS;
    while (body && current(r) && millis() < deadline) {
        if (strcmp(op, "done") && r->id == inbox.cancel) break;
        if (private_send(r->aux, "file", r->epoch, r->id, op, json_incref(body))) {
            ok = true;
            break;
        }
        usleep(2000);
    }
    json_decref(body);
    return ok;
}

// Confined to the disk worker. Only completed results survive presentation loss.
enum result { OK, INVALID, CANCELED, INTERRUPTED, WRITE, LARGE, BUSY, UNKNOWN,
              READ, WITHDRAWN, EXPIRED, UNAVAILABLE };
static const struct { const char *code, *text; } errors[] = {
    [INVALID] = {"invalid", "Invalid file request"},
    [CANCELED] = {"canceled", "Canceled"},
    [INTERRUPTED] = {"interrupted", "Transfer interrupted"},
    [WRITE] = {"write_failed", "Could not save file"},
    [LARGE] = {"too_large", "File too large"},
    [BUSY] = {"busy", "Transfer busy"},
    [UNKNOWN] = {"unknown", "Save status unknown. Check the destination before retrying"},
    [READ] = {"read_failed", "Could not read file"},
    [WITHDRAWN] = {"withdrawn", "Offer withdrawn"},
    [EXPIRED] = {"expired", "Offer expired"},
    [UNAVAILABLE] = {"unavailable", "File sharing unavailable"},
};
#ifndef PRIVATE_TOTAL_BYTES
#define PRIVATE_TOTAL_BYTES (512 << 20)
#endif
enum { MAX_FILE = 64 << 20, MAX_NAME = 180 };
static struct receipt {
    uint32_t id;
    enum result result;
    char name[200];
} receipts[HISTORY];
static unsigned cursor, transferred, jobs;
static struct {
    struct request req;
    struct private_bytes bytes;
    int dir, fd;
    struct offer *source;
    bool ended;
    char name[200];
    int64_t deadline;
} tx;

static bool live(void) {
    return current(&tx.req) && tx.req.id != inbox.cancel && millis() < tx.deadline;
}

static void done(const struct request *r, enum result result, const char *name) {
    json_t *body = result == OK ? json_pack("{s:b,s:{s:s}}", "ok", 1, "value", "name", name) :
        json_pack("{s:b,s:s,s:s}", "ok", 0, "code", errors[result].code, "error", errors[result].text);
    send_reply(r, "done", body);
}

static void finish(enum result result) {
    if (tx.fd >= 0) close(tx.fd);
    if (tx.dir >= 0) close(tx.dir);
    struct receipt *item = &receipts[cursor++ % HISTORY];
    item->id = tx.req.id;
    item->result = result;
    strcpy(item->name, tx.name);
    done(&tx.req, result, tx.name);
    memset(&tx, 0, sizeof(tx));
}

static bool reply(const char *op, json_t *body) {
    if (!send_reply(&tx.req, op, body)) {
        finish(tx.req.id == inbox.cancel ? CANCELED : INTERRUPTED);
        return false;
    }
    tx.deadline = millis() + TIMEOUT_MS;
    return true;
}

static bool safe_name(const char *name) {
    if (!name || !*name || strlen(name) > MAX_NAME || !strcmp(name, ".") ||
        !strcmp(name, "..") || strpbrk(name, "/\\:")) return false;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p)
        if (*p < 32 || *p == 127 || (*p == 0xc2 && p[1] >= 128 && p[1] <= 159)) return false;
    return true;
}

#ifndef PRIVATE_OFFER_MS
#define PRIVATE_OFFER_MS 60000
#endif
static struct offer {
    int fd;
    enum result failure;
    struct stat original;
    char name[MAX_NAME + 1], token[33];
    uint32_t epoch;
    int64_t expires;
    bool claimed;
} offers[8];
static size_t count;

static enum result validate_offer(int fd, const char *expected, struct stat *st) {
    if (fstat(fd, st)) return READ;
    char stamp[128];
    snprintf(stamp, sizeof(stamp), "%ju:%ju:%jd:%jd.%ld", (uintmax_t)st->st_dev,
             (uintmax_t)st->st_ino, (intmax_t)st->st_size, (intmax_t)st->st_ctim.tv_sec,
             st->st_ctim.tv_nsec);
    if (!S_ISREG(st->st_mode) || !st->st_nlink || strcmp(stamp, expected)) return WITHDRAWN;
    if (st->st_size < 0 || st->st_size > MAX_FILE) return LARGE;
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || (flags & (O_ACCMODE | O_PATH)) != O_RDONLY ||
        fcntl(fd, F_SETFD, FD_CLOEXEC)) return READ;
    return OK;
}

bool private_offers(int first_fd, int argc, char **argv) {
    if (argc < 0 || argc % 3 || argc / 3 > 8) return false;
    for (int i = 0; i < argc; i += 3) {
        const char *kind = argv[i], *value = argv[i+1], *name = argv[i+2];
        if (count >= 8 || !safe_name(name)) return false;
        json_t *valid = json_string(name);
        if (!valid) return false;
        json_decref(valid);
        struct offer *item = &offers[count];
        item->fd = -1;
        if (!strcmp(kind, "--offer-fd")) {
            int fd = first_fd++;
            item->failure = validate_offer(fd, value, &item->original);
            if (item->failure == OK) item->fd = fd;
            else close(fd);
        } else if (!strcmp(kind, "--offer-error")) {
            if (!strcmp(value, "withdrawn")) item->failure = WITHDRAWN;
            else if (!strcmp(value, "read_failed")) item->failure = READ;
            else return false;
        } else return false;
        strcpy(item->name, name);
        count++;
    }
    return true;
}

static enum result inspect(struct offer *item) {
    struct stat st;
    if (item->failure) return item->failure;
    if (fstat(item->fd, &st)) return READ;
    if (!st.st_nlink || st.st_dev != item->original.st_dev || st.st_ino != item->original.st_ino ||
        st.st_ctim.tv_sec != item->original.st_ctim.tv_sec ||
        st.st_ctim.tv_nsec != item->original.st_ctim.tv_nsec ||
        st.st_size != item->original.st_size) return WITHDRAWN;
    return OK;
}

static void list_offers(struct request *r) {
    if (json_object_size(r->body)) { done(r, INVALID, NULL); return; }
    json_t *items = json_array();
    if (!items) goto failed;
    for (size_t i = 0; i < count; ++i) {
        struct offer *item = &offers[i];
        if (tx.source == item) continue;
        enum result status = inspect(item);
        if (status == OK && item->expires && millis() >= item->expires) status = EXPIRED;
        if (status != OK) {
            json_t *row = json_pack("{s:s,s:s}", "name", item->name, "error", errors[status].text);
            if (!row || json_array_append_new(items, row)) goto failed;
            continue;
        }
        if (item->epoch != r->epoch || item->claimed) {
            unsigned char random[16];
            if (getrandom(random, sizeof(random), GRND_NONBLOCK) != sizeof(random)) {
                json_decref(items);
                done(r, UNAVAILABLE, NULL);
                return;
            }
            for (size_t k = 0; k < sizeof(random); k++)
                snprintf(item->token + 2*k, 3, "%02x", random[k]);
            item->epoch = r->epoch;
            item->claimed = false;
            if (!item->expires) item->expires = millis() + PRIVATE_OFFER_MS;
        }
        json_t *row = json_pack("{s:s,s:s,s:I}", "name", item->name,
            "token", item->token, "size", (json_int_t)item->original.st_size);
        if (!row || json_array_append_new(items, row)) goto failed;
    }
    json_t *body = json_pack("{s:b,s:{s:O}}", "ok", 1, "value", "offers", items);
    if (!body) goto failed;
    json_decref(items);
    send_reply(r, "done", body);
    return;
failed:
    json_decref(items);
    done(r, READ, NULL);
}

static enum result claim(json_t *body) {
    const char *token;
    if (json_unpack(body, "{s:s!}", "token", &token) || strlen(token) != 32) return INVALID;
    for (size_t i = 0; i < count; ++i) {
        struct offer *item = &offers[i];
        if (strcmp(token, item->token)) continue;
        if (item->epoch != tx.req.epoch || item->claimed) return WITHDRAWN;
        if (millis() >= item->expires) return EXPIRED;
        enum result status = inspect(item);
        if (status != OK) return status;
        item->claimed = true;
        tx.source = item;
        return OK;
    }
    return WITHDRAWN;
}

static void download(void) {
    enum result status = inspect(tx.source);
    if (status != OK) { finish(status); return; }
    if (private_bytes_complete(&tx.bytes)) {
        tx.ended = true;
        reply("end", json_object());
        return;
    }
    uint8_t bytes[PRIVATE_CHUNK];
    size_t n = tx.bytes.size - tx.bytes.next;
    if (n > sizeof(bytes)) n = sizeof(bytes);
    if (!live()) { finish(INTERRUPTED); return; }
    if (pread(tx.source->fd, bytes, n, tx.bytes.next) != (ssize_t)n) { finish(READ); return; }
    status = inspect(tx.source);
    if (status != OK) { finish(status); return; }
    if (reply("chunk", private_bytes_chunk(&tx.bytes, bytes, n))) transferred += n;
}

static int subdir(int parent, const char *name, bool create) {
    if (create && live() && mkdirat(parent, name, 0700) && errno != EEXIST) return -1;
    int fd = openat(parent, name, O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY);
    struct stat st;
    if (fd >= 0 && (fstat(fd, &st) || st.st_uid != geteuid() || (st.st_mode & 0022))) {
        close(fd);
        return -1;
    }
    return fd;
}

static int destination(bool create) {
    const char *home = getenv("HOME");
    if (!home || *home != '/') return -1;
    int root = subdir(AT_FDCWD, home, false);
    if (root < 0) return -1;
    int downloads = subdir(root, "Downloads", create);
    close(root);
    if (downloads < 0) return -1;
    int dir = subdir(downloads, "TailRemote", create);
    close(downloads);
    return dir;
}

// Anonymous until linkat, so no cleanup path ever names an unrelated file.
static enum result publish(void) {
    if (fsync(tx.fd)) return WRITE;
    int current_dir = destination(false);
    if (current_dir < 0) return WRITE;
    struct stat a, b;
    bool same = !fstat(tx.dir, &a) && !fstat(current_dir, &b) &&
                a.st_dev == b.st_dev && a.st_ino == b.st_ino;
    close(current_dir);
    if (!same) return WRITE;
    char source[64], candidate[200];
    snprintf(source, sizeof(source), "/proc/self/fd/%d", tx.fd);
    for (unsigned i = 0; i < 100; ++i) {
        if (i) snprintf(candidate, sizeof(candidate), "%.*s (%u)", MAX_NAME, tx.name, i);
        else strcpy(candidate, tx.name);
        if (!live()) return INTERRUPTED;
        if (!linkat(AT_FDCWD, source, tx.dir, candidate, AT_SYMLINK_FOLLOW)) {
            strcpy(tx.name, candidate);
            return OK;
        }
        if (errno != EEXIST) break;
    }
    return WRITE;
}

static void begin(struct request *r) {
    if (r->canceled) { done(r, CANCELED, NULL); return; }
    if (tx.req.id) { done(r, BUSY, NULL); return; }
    tx.req = *r;
    tx.req.body = NULL;
    tx.fd = tx.dir = -1;
    tx.deadline = millis() + TIMEOUT_MS;
    json_int_t size;
    const char *name;
    if (!strcmp(r->op, "get")) {
        enum result status = claim(r->body);
        if (status != OK) { finish(status); return; }
        name = tx.source->name;
        size = tx.source->original.st_size;
    } else if (json_unpack(r->body, "{s:s,s:I!}", "name", &name, "size", &size) ||
        !safe_name(name) || size < 0) { finish(INVALID); return; }
    // The single active transfer reserves its entire size until finish.
    // Only received or queued payload bytes survive in the session budget.
    if (size > MAX_FILE || size > PRIVATE_TOTAL_BYTES - transferred) { finish(LARGE); return; }
    if (jobs >= 256) { finish(UNAVAILABLE); return; }
    ++jobs;
    tx.bytes.size = size;
    strcpy(tx.name, name);
    if (!live()) { finish(INTERRUPTED); return; }
    if (tx.source) {
        if (reply("ready", json_pack("{s:I}", "size", size))) download();
        return;
    }
    tx.dir = destination(true);
    if (tx.dir < 0 || !live() ||
        (tx.fd = openat(tx.dir, ".", O_TMPFILE | O_WRONLY | O_CLOEXEC, 0600)) < 0) {
        finish(WRITE);
        return;
    }
    reply("ready", json_pack("{s:I}", "size", size));
}

static void handle(struct request *r) {
    if (!current(r)) return;
    bool empty = !json_object_size(r->body);
    if (r->replay) { done(r, INTERRUPTED, NULL); return; }
    if (!strcmp(r->op, "check") && empty) {
        if (tx.req.id == r->id) { send_reply(r, "working", json_object()); return; }
        for (unsigned i = 0; i < HISTORY; i++) {
            if (receipts[i].id == r->id) { done(r, receipts[i].result, receipts[i].name); return; }
        }
        done(r, UNKNOWN, NULL);
        return;
    }
    if (!strcmp(r->op, "offers")) { list_offers(r); return; }
    if (!strcmp(r->op, "put") || !strcmp(r->op, "get")) { begin(r); return; }
    if (tx.req.id != r->id || tx.req.epoch != r->epoch) {
        if (strcmp(r->op, "cancel")) done(r, INTERRUPTED, NULL);
        return;
    }
    if (!live() || (!strcmp(r->op, "cancel") && empty)) { finish(CANCELED); return; }
    if (tx.source) {
        if (!strcmp(r->op, "ack") && private_bytes_ack(&tx.bytes, r->body)) download();
        else if (!strcmp(r->op, "finish") && tx.ended && empty) {
            finish(inspect(tx.source));
        } else finish(INVALID);
    } else if (!strcmp(r->op, "chunk")) {
        uint8_t chunk[PRIVATE_CHUNK];
        size_t n = private_bytes_take(&tx.bytes, r->body, chunk);
        if (!n) { finish(INVALID); return; }
        transferred += n;
        if (!live() || write(tx.fd, chunk, n) != (ssize_t)n) { finish(WRITE); return; }
        reply("ack", private_bytes_accept(&tx.bytes));
    } else if (!strcmp(r->op, "end") && empty && private_bytes_complete(&tx.bytes)) {
        finish(publish());
    } else finish(INVALID);
}

static void *worker(void *unused) {
    (void)unused;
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
        if (tx.req.id && (!live() || millis() >= tx.deadline))
            finish(tx.req.id == inbox.cancel ? CANCELED : INTERRUPTED);
        if (r.id) {
            handle(&r);
            json_decref(r.body);
        } else usleep(2000);
    }
    if (tx.req.id) finish(INTERRUPTED);

    return NULL;
}

static void receive(struct private_aux *aux, const char *lane, uint32_t epoch,
                    uint32_t id, const char *op, json_t *body) {
    if (!strcmp(lane, "probe")) {
        private_send(aux, lane, epoch, id, "done",
                     json_pack("{s:b,s:s,s:s}", "ok", 0, "code", "unavailable", "error", errors[UNAVAILABLE].text));
        return;
    }
    if (strcmp(lane, "file") || !id || !json_is_object(body) || !private_live(aux, epoch)) return;
    pthread_mutex_lock(&inbox.lock);
    if (!inbox.started && !inbox.closing) inbox.started = !pthread_create(&inbox.thread, NULL, worker, NULL);
    struct request r = {.aux = aux, .generation = inbox.generation, .epoch = epoch, .id = id};
    // Reserve IDs at ingress. Reset may discard a queued begin before the
    // worker sees it. A subsequent epoch must still reject that same ID.
    if (!strcmp(op, "put") || !strcmp(op, "get") || !strcmp(op, "offers")) {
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
        private_send(aux, "file", epoch, id, "done",
                     json_pack("{s:b,s:s,s:s}", "ok", 0, "code", "busy", "error", "File sharing unavailable"));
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
    if (closing) {
        while (count) {
            int fd = offers[--count].fd;
            if (fd >= 0) close(fd);
        }
    }
}

const struct private_track private_file = {.receive = receive, .reset = reset};
