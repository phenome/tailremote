#include "private_aux.h"
#include "tr_audio.h"

#include <errno.h>
#include <openssl/evp.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

enum { SLOTS = 6, MAX_OPUS = 1200 };

struct packet {
    uint8_t bytes[MAX_OPUS];
    size_t len;
    uint32_t seq;
    int64_t pts, captured;
};

struct ring {
    struct packet slots[SLOTS];
    atomic_uint head, tail;
    uint32_t seq;
    int64_t offset_us;
};

struct subscription {
    struct private_aux *aux;
    uint32_t epoch, id;
};

static struct {
    pthread_mutex_t lock;
    pthread_t thread;
    int wake;
    bool started, closing, cancel;
    uint32_t high;
    struct subscription current;
} sound = { .lock = PTHREAD_MUTEX_INITIALIZER, .wake = -1 };

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void notify(void) {
    while (eventfd_write(sound.wake, 1) < 0 && errno == EINTR) {}
}

static void wait_for_work(int ms) {
    struct pollfd p = { .fd = sound.wake, .events = POLLIN };
    eventfd_t count;
    if (poll(&p, 1, ms) > 0) (void)eventfd_read(sound.wake, &count);
}

/* Single PipeWire producer. Never wait for the network or allocate here.
 * Count dropped packets too so the viewer can detect an overrun. */
static void capture(const uint8_t *bytes, size_t len, int64_t pts, void *data) {
    struct ring *r = data;
    unsigned head = atomic_load_explicit(&r->head, memory_order_relaxed);
    uint32_t seq = ++r->seq;
    if (!len || len > MAX_OPUS || head - atomic_load(&r->tail) >= SLOTS) return;
    struct packet *p = &r->slots[head % SLOTS];
    p->seq = seq;
    p->captured = now_ms();
    // Sample time stops during a monitor pause. Keep the 20 ms cadence
    // through ordinary callback jitter, but realign after a discontinuity.
    int64_t drift = p->captured * 1000 - (pts + r->offset_us);
    if (drift > 40000 || drift < -40000) r->offset_us += drift;
    p->pts = pts + r->offset_us;
    p->len = len;
    memcpy(p->bytes, bytes, len);
    atomic_store(&r->head, head + 1);
    notify();
}

static bool active(struct subscription s) {
    pthread_mutex_lock(&sound.lock);
    bool current = sound.current.id == s.id && !sound.cancel;
    pthread_mutex_unlock(&sound.lock);
    return current && private_live(s.aux, s.epoch);
}

static bool permitted(void *arg) {
    return active(*(struct subscription *)arg);
}

static json_t *result(const char *code, const char *message) {
    if (!code) return json_pack("{s:b,s:{}}", "ok", 1, "value");
    return json_pack("{s:b,s:s,s:s}", "ok", 0, "code", code, "error", message);
}

static json_t *completion(enum tr_monitor_result outcome) {
    if (sound.cancel || outcome == TR_MONITOR_CANCELLED) return result(NULL, NULL);
    if (outcome == TR_MONITOR_UNAVAILABLE) return result("unavailable", "Sound unavailable");
    return result("capture_failed", "Could not capture sound");
}

static void finish(struct subscription s, enum tr_monitor_result outcome) {
    for (;;) {
        pthread_mutex_lock(&sound.lock);
        if (sound.current.id != s.id) {
            pthread_mutex_unlock(&sound.lock);
            return;
        }
        bool sent = !private_live(s.aux, s.epoch) ||
            private_send(s.aux, "audio", s.epoch, s.id, "done", completion(outcome));
        if (sent) sound.current = (struct subscription){0};
        pthread_mutex_unlock(&sound.lock);
        if (sent) return;
        wait_for_work(10);
    }
}

static void stream(struct subscription s) {
    struct ring r = {0};
    int64_t deadline = now_ms() + 5000;
    bool ready = false;
    tr_audio_t *audio = tr_audio_create(capture, &r);
    enum tr_monitor_result outcome = active(s) ?
        tr_audio_start_monitor(audio, permitted, &s) : TR_MONITOR_CANCELLED;
    if (outcome == TR_MONITOR_STARTED) {
        // Both initial starvation and loss of an active stream are failures.
        outcome = TR_MONITOR_FAILED;
        while (active(s) && !tr_audio_failed(audio) && now_ms() < deadline) {
            unsigned tail = atomic_load_explicit(&r.tail, memory_order_relaxed);
            if (tail == atomic_load(&r.head)) {
                wait_for_work(50);
                continue;
            }
            struct packet *p = &r.slots[tail % SLOTS];
            if (now_ms() - p->captured < 120) {
                if (!ready)
                    ready = private_send(s.aux, "audio", s.epoch, s.id, "ready", json_object());
                if (ready && active(s)) {
                    deadline = now_ms() + 2000;
                    unsigned char data[4 * (MAX_OPUS / 3) + 1];
                    EVP_EncodeBlock(data, p->bytes, (int)p->len);
                    private_send(s.aux, "audio", s.epoch, s.id, "packet",
                                 json_pack("{s:i,s:I,s:s}", "seq", (int)p->seq,
                                           "ptsUs", (json_int_t)p->pts, "data", data));
                }
            }
            atomic_store(&r.tail, tail + 1);
        }
    }
    tr_audio_destroy(audio);
    finish(s, outcome);
}

static void *run(void *unused) {
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&sound.lock);
        struct subscription s = sound.current;
        bool closing = sound.closing;
        pthread_mutex_unlock(&sound.lock);
        if (closing) return NULL;
        if (s.id) stream(s);
        else wait_for_work(-1);
    }
}

static void receive(struct private_aux *aux, const char *lane, uint32_t epoch,
                    uint32_t id, const char *op, json_t *body) {
    if (!private_live(aux, epoch)) return;
    pthread_mutex_lock(&sound.lock);
    json_t *error = NULL;
    if (!json_is_object(body) || json_object_size(body) || !id) {
        error = result("invalid", "Invalid sound request");
    } else if (!strcmp(op, "cancel")) {
        if (sound.current.id == id && sound.current.epoch == epoch) {
            sound.cancel = true;
            notify();
        }
    } else if (strcmp(op, "start") || id <= sound.high) {
        error = result("invalid", "Invalid sound request");
    } else {
        sound.high = id;
        if (sound.current.id) {
            error = result("busy", "Sound already active");
        } else {
            if (!sound.started) {
                sound.wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
                sound.started = sound.wake >= 0 && pthread_create(&sound.thread, NULL, run, NULL) == 0;
                if (!sound.started && sound.wake >= 0) close(sound.wake);
            }
            if (sound.started) {
                sound.current = (struct subscription){aux, epoch, id};
                sound.cancel = false;
                notify();
            } else error = result("capture_failed", "Could not capture sound");
        }
    }
    pthread_mutex_unlock(&sound.lock);
    if (error) private_send(aux, lane, epoch, id, "done", error);
}

static void reset(bool closing) {
    pthread_mutex_lock(&sound.lock);
    sound.current = (struct subscription){0};
    sound.closing = closing;
    bool started = sound.started;
    if (started) notify();
    pthread_mutex_unlock(&sound.lock);
    if (started && closing) {
        pthread_join(sound.thread, NULL);
        close(sound.wake);
        sound.started = false;
        sound.wake = -1;
    }
}

const struct private_track private_audio = { .receive = receive, .reset = reset };
