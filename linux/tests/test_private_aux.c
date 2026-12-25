#include "private_aux_internal.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static int calls;
static void receive(struct private_aux *a, const char *lane, uint32_t epoch, uint32_t id,
                    const char *op, json_t *body) {
    assert(private_live(a, epoch) && !strcmp(lane, "audio") && id == 1);
    assert(!strcmp(op, "start") && json_is_object(body));
    calls++;
}
static void reset(bool closing) { (void)closing; }

int main(void) {
    atomic_bool revoked = false;
    struct private_track audio = {receive, reset};
    struct private_aux a = {.audio = &audio};
    json_t *msg = json_loads("{\"t\":\"aux\",\"epoch\":7,\"id\":1,\"lane\":\"audio\",\"op\":\"start\",\"body\":{}}", 0, NULL);
    assert(private_init(&a, &revoked, 0));
    private_present(&a, 7);
    assert(!private_receive(&a, msg, 100) && calls == 0);
    private_reset(&a, true);
    assert(private_init(&a, &revoked, 2));
    assert(!private_receive(&a, msg, 100) && calls == 0);
    private_present(&a, 7);
    assert(!private_receive(&a, msg, 4097) && calls == 0);
    assert(private_receive(&a, msg, 100) && calls == 1);
    for (int i = 0; i < 6; i++)
        assert(private_send(&a, "audio", 7, 1, "packet", json_object()));
    assert(!private_send(&a, "audio", 7, 1, "packet", json_object()));
    private_reset(&a, false);
    size_t size;
    assert(!private_pop(&a, &size) && !private_live(&a, 7));
    private_present(&a, 8);
    assert(!private_send(&a, "audio", 7, 1, "ready", json_object()));
    assert(private_send(&a, "audio", 8, 2, "ready", json_object()));
    char *record = private_pop(&a, &size);
    assert(record && record[4] == 1 && size == 5 + strlen(record + 5));
    free(record);
    atomic_store(&revoked, true);
    assert(!private_live(&a, 8));
    private_reset(&a, true);
    json_decref(msg);
}
