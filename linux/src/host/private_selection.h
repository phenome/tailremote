#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { CLIP_LIMIT = 16 * 1024 * 1024 };
enum clip_result {
    CLIP_OK, CLIP_EMPTY, CLIP_CHANGED, CLIP_FORMAT, CLIP_PROTECTED,
    CLIP_READ, CLIP_WRITE, CLIP_LARGE, CLIP_UNAVAILABLE, CLIP_EXPIRED,
    CLIP_CANCELED, CLIP_INVALID, CLIP_BUSY, CLIP_DENIED, CLIP_PENDING, CLIP_UNKNOWN
};

struct selection;
typedef bool (*clip_live_fn)(void);
enum clip_result selection_open(struct selection **, clip_live_fn);
void selection_close(struct selection *);
bool selection_poll(struct selection *, int timeout);
enum clip_result selection_watch(struct selection *, clip_live_fn);
enum clip_result selection_check(struct selection *, clip_live_fn);
enum clip_result selection_read(struct selection *, uint8_t **bytes, size_t *len, clip_live_fn);
enum clip_result selection_publish(struct selection *, uint8_t **bytes, size_t size, size_t html, clip_live_fn);
enum clip_result selection_status(struct selection *);
