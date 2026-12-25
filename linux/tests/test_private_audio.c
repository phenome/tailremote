// Exercise the public subscription against an isolated, silent PipeWire graph.
// Include the implementation here to intercept PipeWire's inline APIs too.
#include "private_aux.h"
#include <assert.h>
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#include <unistd.h>

static const char *fault;
#define FAULT(name) (!strcmp(fault, (name)))
static atomic_bool paused;
#ifdef TAILREMOTE_HAS_PIPEWIRE
#include <pipewire/pipewire.h>
#define pw_core_get_registry(...) (FAULT("registry") ? NULL : pw_core_get_registry(__VA_ARGS__))
#define pw_core_sync(...) (FAULT("sync") ? -EIO : pw_core_sync(__VA_ARGS__))
#define pw_thread_loop_timed_wait_full(...) \
    (FAULT("timeout") ? -ETIMEDOUT : pw_thread_loop_timed_wait_full(__VA_ARGS__))
#define pw_stream_connect(...) \
    (FAULT("connect") ? -EIO : FAULT("starved") || FAULT("cancel") ? 0 : pw_stream_connect(__VA_ARGS__))
// Model a monitor that provides no samples for part of a live subscription.
static struct pw_buffer *dequeue(struct pw_stream *stream) {
    struct pw_buffer *buffer = pw_stream_dequeue_buffer(stream);
    if (!buffer || !paused) return buffer;
    pw_stream_queue_buffer(stream, buffer);
    return NULL;
}
#define pw_stream_dequeue_buffer dequeue
#endif
#include "../src/tr_audio_pipewire.c"

struct private_aux { int unused; };
static struct private_aux host;
static atomic_bool done;
static atomic_int_fast64_t pts;

bool private_live(struct private_aux *a, uint32_t epoch) {
    return a == &host && epoch == 1;
}

bool private_send(struct private_aux *a, const char *lane, uint32_t epoch,
                  uint32_t id, const char *op, json_t *body) {
    assert(private_live(a, epoch) && !strcmp(lane, "audio") && id == 1);
    if (FAULT("pause")) {
        if (!strcmp(op, "packet")) pts = json_integer_value(json_object_get(body, "ptsUs"));
        else assert(!strcmp(op, "ready"));
        json_decref(body);
        return true;
    }
    assert(!strcmp(op, "done"));
    if (FAULT("cancel")) {
        assert(json_is_true(json_object_get(body, "ok")));
    } else {
        const char *code = json_string_value(json_object_get(body, "code"));
        const char *error = json_string_value(json_object_get(body, "error"));
        assert(!strcmp(code, FAULT("absent") ? "unavailable" : "capture_failed"));
        assert(!strcmp(error, FAULT("absent") ? "Sound unavailable" : "Could not capture sound"));
    }
    json_decref(body);
    done = true;
    return true;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    fault = argv[1];
    json_t *body = json_object();
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    private_audio.receive(&host, "audio", 1, 1, "start", body);
    if (FAULT("pause")) {
        for (int i = 0; i < 300 && !pts; i++) usleep(10000);
        assert(pts);
        paused = true;
        usleep(350000);
        int64_t before = pts;
        paused = false;
        for (int i = 0; i < 100 && pts == before; i++) usleep(10000);
        assert(pts - before > 250000);
        done = true;
    }
    if (FAULT("cancel")) {
        usleep(100000);
        private_audio.receive(&host, "audio", 1, 1, "cancel", body);
    }
    for (int i = 0; i < 650 && !done; i++) usleep(10000);
    assert(done);
    clock_gettime(CLOCK_MONOTONIC, &end);
    if (FAULT("starved")) assert(end.tv_sec - start.tv_sec >= 4);
    private_audio.reset(true);
    json_decref(body);
    printf("%s passed\n", fault);
}
