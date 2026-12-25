#pragma once

#include <jansson.h>
#include <stdbool.h>
#include <stdint.h>

struct private_aux;
struct private_track {
    // Command thread only. All arguments are borrowed until return.
    void (*receive)(struct private_aux *aux, const char *lane, uint32_t epoch, uint32_t id,
                    const char *op, json_t *body);
    // Fence pending work on reset. Join all producers before returning on close.
    void (*reset)(bool closing);
};

extern const struct private_track private_audio, private_clip, private_file;

bool private_live(struct private_aux *aux, uint32_t epoch);
bool private_control(struct private_aux *aux);
bool private_clipboard(struct private_aux *aux);
// Non-realtime threads only. Consumes body even on rejection or backpressure.
bool private_send(struct private_aux *aux, const char *lane, uint32_t epoch, uint32_t id,
                  const char *op, json_t *body);
