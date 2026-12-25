#pragma once

#include "tr_encoder.h"
#include <stdatomic.h>

struct record {
    size_t size;
    uint8_t data[];
};

struct video {
    tr_capture_t *cap;
    int wake;
    _Atomic(struct record *) pending;
    atomic_bool failed, idr;
    atomic_uint fps, bps;

    /* Only touched on the capture encoder thread until capture joins. */
    uint32_t frame_epoch;
    tr_encoder_t *encoder;
    tr_encoder_cfg_t cfg;
    uint32_t sequence;
    unsigned failures;
    int64_t last_pts;
    struct record *sps, *pps;
};

void video_packet(const tr_encoded_pkt_t *pkt, void *data);
void video_frame(const tr_frame_t *frame, void *data);
void video_destroy(struct video *v);
