#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <jansson.h>

enum { PRIVATE_CHUNK = 8192 };

// One chunk of credit. Accept only after a successful write. Retry the same
// owned JSON body on backpressure. Never advance next on partial I/O.
struct private_bytes {
    uint64_t size, next;
    size_t pending;
};

json_t *private_bytes_chunk(struct private_bytes *, const uint8_t *, size_t);
bool private_bytes_ack(struct private_bytes *, json_t *);
size_t private_bytes_take(struct private_bytes *, json_t *, uint8_t buf[PRIVATE_CHUNK]);
json_t *private_bytes_accept(struct private_bytes *);
bool private_bytes_complete(const struct private_bytes *);
