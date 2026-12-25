#include "video.h"
#include <arpa/inet.h>
#include <endian.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>

#define MAX_AU (4194304 - 14)

static size_t start_code(const uint8_t *data, size_t size, size_t i) {
    for (; i + 3 < size; i++) {
        if (!data[i] && !data[i+1] && data[i+2] == 1) return i;
    }
    return size;
}

static bool remember(struct record **slot, const uint8_t *data, size_t n) {
    if (n > 65536) return false;
    struct record *copy = malloc(sizeof(*copy) + n);
    if (!copy) return false;
    copy->size = n;
    memcpy(copy->data, data, n);
    free(*slot);
    *slot = copy;
    return true;
}

void video_packet(const tr_encoded_pkt_t *pkt, void *data) {
    struct video *v = data;
    if (!pkt->size || pkt->size > MAX_AU || atomic_load(&v->pending)) goto fail;
    bool idr = false, sps = false, pps = false;
    size_t i = start_code(pkt->data, pkt->size, 0);
    if (i == pkt->size || i > 1 || (i == 1 && pkt->data[0] != 0)) goto fail;
    while (i < pkt->size) {
        size_t end = start_code(pkt->data, pkt->size, i + 4);
        switch (pkt->data[i+3] & 31) {
        case 5: idr = true; break;
        case 7:
            if (!remember(&v->sps, pkt->data + i, end - i)) goto fail;
            sps = true;
            break;
        case 8:
            if (!remember(&v->pps, pkt->data + i, end - i)) goto fail;
            pps = true;
            break;
        }
        i = end;
    }

    if (!v->sequence && !idr) goto fail;
    bool prepend = idr && !(sps && pps);
    if (prepend && (!v->sps || !v->pps)) goto fail;
    size_t extra = prepend ? v->sps->size + v->pps->size : 0;
    size_t prefix = v->frame_epoch ? 4 : 0;
    if (prefix + extra + pkt->size > MAX_AU) goto fail;
    uint32_t length = 14 + prefix + extra + pkt->size;
    struct record *r = malloc(sizeof(*r) + 4 + length);
    if (!r) goto fail;
    r->size = 4 + length;
    uint32_t len = htonl(length), seq = htonl(++v->sequence);
    uint64_t pts = htobe64(pkt->pts_us);
    memcpy(r->data, &len, 4);
    r->data[4] = 2;
    uint32_t epoch = htonl(v->frame_epoch);
    if (prefix) memcpy(r->data + 5, &epoch, 4);
    uint8_t *body = r->data + prefix;
    memcpy(body + 5, &seq, 4);
    memcpy(body + 9, &pts, 8);
    body[17] = idr;
    if (prepend) {
        memcpy(body + 18, v->sps->data, v->sps->size);
        memcpy(body + 18 + v->sps->size, v->pps->data, v->pps->size);
    }
    memcpy(body + 18 + extra, pkt->data, pkt->size);
    atomic_store(&v->pending, r);
    eventfd_write(v->wake, 1);
    return;
fail:
    atomic_store(&v->failed, true);
}

void video_frame(const tr_frame_t *f, void *data) {
    struct video *v = data;
    /* Skip before encoding so a slow reader never loses a reference frame. */
    if (atomic_load(&v->pending) || atomic_load(&v->failed)) return;
    unsigned fps = atomic_load(&v->fps), bps = atomic_load(&v->bps);
    if (!atomic_load(&v->idr) && f->pts_us - v->last_pts < 1000000 / fps - 1000) return;
    v->last_pts = f->pts_us;
    bool force = atomic_exchange(&v->idr, false);
    uint32_t w = f->width & ~1u, h = f->height & ~1u;
    if (!v->encoder || v->cfg.width != w || v->cfg.height != h ||
        v->cfg.fps != fps || v->cfg.bitrate_bps != bps) {
        tr_encoder_destroy(v->encoder);
        free(v->sps);
        free(v->pps);
        v->sps = v->pps = NULL;
        v->cfg = (tr_encoder_cfg_t){
            .codec = TR_CODEC_H264, .width = w, .height = h, .fps = fps,
            .bitrate_bps = bps, .h264_profile_idc = 100,
            .preferred_render_idx = tr_capture_get_drm_render_idx(v->cap)
        };
        v->encoder = tr_encoder_create(&v->cfg, video_packet, v);
        if (!v->encoder) {
            atomic_store(&v->failed, true);
            return;
        }
        force = true;
    }
    uint32_t before = v->sequence;
    int rc = tr_encoder_encode(v->encoder, f, force);
    if (rc || before == v->sequence) {
        if (f->is_dmabuf) tr_capture_disable_dmabuf(v->cap);
        if (++v->failures >= 8) atomic_store(&v->failed, true);
        atomic_store(&v->idr, true);
        tr_capture_request_settle(v->cap);
    } else {
        v->failures = 0;
    }
}

void video_destroy(struct video *v) {
    tr_capture_destroy(v->cap);
    tr_encoder_destroy(v->encoder);
    free(v->sps);
    free(v->pps);
    free(atomic_load(&v->pending));
}
