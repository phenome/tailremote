#pragma once

#include "private_aux.h"
#include <stdatomic.h>
#include <pthread.h>

enum { PRIVATE_CONTROL = 1, PRIVATE_AUDIO = 2, PRIVATE_CLIP = 4, PRIVATE_FILE = 8 };

struct private_record {
    char *bytes;
    size_t size;
    bool packet, chunk;
};

struct private_aux {
    const struct private_track *audio, *clip, *file;
    atomic_bool *revoked;
    atomic_uint epoch;
    unsigned grants;
    int wake;
    pthread_mutex_t lock;
    struct private_record queue[20];
    unsigned count, packets, chunks;
};

bool private_init(struct private_aux *a, atomic_bool *revoked, unsigned grants);
void private_present(struct private_aux *a, uint32_t epoch);
bool private_receive(struct private_aux *a, json_t *msg, size_t size);
char *private_pop(struct private_aux *a, size_t *size);
void private_reset(struct private_aux *a, bool closing);
