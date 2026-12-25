#include "private_aux_internal.h"

#include <arpa/inet.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>

bool private_init(struct private_aux *a, atomic_bool *revoked, unsigned grants) {
    if (grants > 15 || ((grants & PRIVATE_AUDIO) && !a->audio) ||
        ((grants & PRIVATE_CLIP) && !a->clip) || ((grants & PRIVATE_FILE) && !a->file))
        return false;
    a->grants = grants;
    a->revoked = revoked;
    atomic_init(&a->epoch, 0);
    a->wake = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC | EFD_SEMAPHORE);
    return a->wake >= 0 && !pthread_mutex_init(&a->lock, NULL);
}

bool private_control(struct private_aux *a) { return a->grants & PRIVATE_CONTROL; }
bool private_clipboard(struct private_aux *a) { return a->grants & PRIVATE_CLIP; }

void private_present(struct private_aux *a, uint32_t epoch) {
    atomic_store(&a->epoch, epoch);
}

bool private_live(struct private_aux *a, uint32_t epoch) {
    return epoch && epoch == atomic_load(&a->epoch) && !atomic_load(a->revoked);
}

static const struct private_track *track(struct private_aux *a, const char *lane) {
    if (!strcmp(lane, "audio") && (a->grants & PRIVATE_AUDIO)) return a->audio;
    if (!strcmp(lane, "clip") && private_clipboard(a)) return a->clip;
    if ((!strcmp(lane, "file") || (!strcmp(lane, "probe") && private_control(a))) &&
        (a->grants & PRIVATE_FILE)) return a->file;
    return NULL;
}

static bool permitted(const char *lane, const char *op, bool reply) {
    if (reply && !strcmp(op, "done")) return true;
    if (!strcmp(lane, "probe")) return !reply && !strcmp(op, "target");
    if (!reply && !strcmp(op, "cancel")) return true;
    if (!strcmp(lane, "audio"))
        return reply ? !strcmp(op, "ready") || !strcmp(op, "packet") : !strcmp(op, "start");
    if (!strcmp(op, "chunk") || !strcmp(op, "ack") || !strcmp(op, "end")) return true;
    if (reply) return !strcmp(op, "ready") || !strcmp(op, "working");
    return !strcmp(op, "get") || !strcmp(op, "put") || !strcmp(op, "check") ||
           !strcmp(op, "finish") ||
           (!strcmp(lane, "file") && !strcmp(op, "offers"));
}

static size_t operation_limit(const char *op) {
    return !strcmp(op, "chunk") ? 12288u : 4096u;
}

bool private_receive(struct private_aux *a, json_t *msg, size_t size) {
    const char *type, *lane, *op;
    json_int_t epoch, id;
    json_t *body;
    if (json_unpack(msg, "{s:s,s:I,s:s,s:I,s:s,s:o!}", "t", &type, "epoch", &epoch,
                    "lane", &lane, "id", &id, "op", &op, "body", &body) ||
        strcmp(type, "aux") || !json_is_object(body) || epoch <= 0 || epoch > UINT32_MAX ||
        id <= 0 || id > UINT32_MAX || size > operation_limit(op))
        return false;
    const struct private_track *t = track(a, lane);
    if (!t || !permitted(lane, op, false) || !private_live(a, epoch)) return false;
    t->receive(a, lane, epoch, id, op, body);
    return true;
}

bool private_send(struct private_aux *a, const char *lane, uint32_t epoch, uint32_t id,
                  const char *op, json_t *body) {
    if (!id || !json_is_object(body) || !track(a, lane) || !permitted(lane, op, true) ||
        !private_live(a, epoch)) {
        json_decref(body);
        return false;
    }
    json_t *msg = json_pack("{s:s,s:I,s:s,s:I,s:s,s:o}", "t", "aux", "epoch",
                            (json_int_t)epoch, "lane", lane, "id", (json_int_t)id,
                            "op", op, "body", body);
    if (!msg) return false;
    bool packet = !strcmp(op, "packet"), chunk = !strcmp(op, "chunk");
    size_t n = json_dumpb(msg, NULL, 0, JSON_COMPACT);
    char *bytes = n && n <= operation_limit(op) ? malloc(n + 6) : NULL;
    bool ok = bytes && json_dumpb(msg, bytes + 5, n, JSON_COMPACT) == n;
    json_decref(msg);
    if (!ok) {
        free(bytes);
        return false;
    }
    uint32_t length = htonl(n + 1);
    memcpy(bytes, &length, 4);
    bytes[4] = 1;
    bytes[n + 5] = 0;
    pthread_mutex_lock(&a->lock);
    ok = private_live(a, epoch) && a->count < 20 && (!packet || a->packets < 6) &&
         (!chunk || a->chunks < 4) && !eventfd_write(a->wake, 1);
    if (ok) {
        a->queue[a->count++] = (struct private_record){bytes, n + 5, packet, chunk};
        a->packets += packet;
        a->chunks += chunk;
    } else free(bytes);
    pthread_mutex_unlock(&a->lock);
    return ok;
}

char *private_pop(struct private_aux *a, size_t *size) {
    pthread_mutex_lock(&a->lock);
    char *bytes = NULL;
    if (a->count) {
        eventfd_t count;
        eventfd_read(a->wake, &count);
        struct private_record r = a->queue[0];
        memmove(a->queue, a->queue + 1, --a->count * sizeof(r));
        a->packets -= r.packet;
        a->chunks -= r.chunk;
        *size = r.size;
        bytes = r.bytes;
    }
    pthread_mutex_unlock(&a->lock);
    return bytes;
}

void private_reset(struct private_aux *a, bool closing) {
    atomic_store(&a->epoch, 0);
    if (a->grants & PRIVATE_AUDIO) a->audio->reset(closing);
    if (a->grants & PRIVATE_CLIP) a->clip->reset(closing);
    if (a->grants & PRIVATE_FILE) a->file->reset(closing);
    size_t size;
    char *record;
    while ((record = private_pop(a, &size))) free(record);
    if (closing) {
        close(a->wake);
        pthread_mutex_destroy(&a->lock);
    }
}
