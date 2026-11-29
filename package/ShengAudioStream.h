/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Single audio-thread ownership. A timeline period is never a transaction ID.
 * Tokens come from the same monotonic allocator as commands and never restart.
 * Stop retires identities before waiting, so late completions cannot refill. */
#ifndef SHENG_AUDIO_STREAM_H
#define SHENG_AUDIO_STREAM_H
#include "ShengAudioReach.h"
#define AR_STREAM_SLOTS 8u
typedef struct {
    uint32_t token, active;
} ArStreamSlot;
typedef struct {
    uint64_t base;
    uint32_t bytes, slots, handle, port, endpoint, capture, active, poisoned;
    uint32_t pending, cursor, rejected;
    ArStreamSlot slot[AR_STREAM_SLOTS];
} ArStream;

static inline void ar_stream_retire(ArStream *s) {
    s->active = s->pending = 0;
    for (unsigned i = 0; i < AR_STREAM_SLOTS; ++i) s->slot[i].active = 0;
}
static inline int ar_stream_begin(ArStream *s, uint64_t base, uint32_t bytes, uint32_t slots,
                                  uint32_t handle, uint32_t port, uint32_t endpoint, int capture) {
    if (s->poisoned || !base || !bytes || !slots || slots > AR_STREAM_SLOTS || !handle || !port ||
        (capture != 0 && capture != 1) || base > UINT64_MAX - (uint64_t)bytes * slots) return 0;
    ar_stream_retire(s);
    s->base = base; s->bytes = bytes; s->slots = slots; s->handle = handle;
    s->port = port; s->endpoint = endpoint; s->capture = (uint32_t)capture;
    s->cursor = 0; s->active = 1;
    return 1;
}
/* Reserve before writing memory or sending; cancel only on a definite send failure. */
static inline int ar_stream_reserve(ArStream *s, uint32_t token, uint32_t *slot) {
    if (!s->active || s->poisoned || !token || !slot) return 0;
    for (unsigned i = 0; i < s->slots; ++i)
        if (s->slot[i].active && s->slot[i].token == token) return 0;
    for (unsigned n = 0; n < s->slots; ++n) {
        unsigned i = (s->cursor + n) % s->slots;
        if (!s->slot[i].active) {
            s->slot[i].token = token; s->slot[i].active = 1;
            s->pending++; s->cursor = (i + 1) % s->slots; *slot = i; return 1;
        }
    }
    return 0;
}
static inline void ar_stream_cancel(ArStream *s, uint32_t slot) {
    if (slot < s->slots && s->slot[slot].active) {s->slot[slot].active = 0; s->pending--;}
}
/* 1 successful completion, -1 identified DSP error (consumed), 0 untrusted/stale.
 * Malformed bounds do not consume the active identity; timeout recovery owns it. */
static inline int ar_stream_complete(ArStream *s, const ArAnswer *a, uint32_t *slot) {
    const uint32_t opcode = s->capture ? AR_OP_READ_DONE : AR_OP_WRITE_DONE;
    const int kind = s->capture ? ArReadDone : ArWriteDone;
    if (!s->active || s->poisoned || a->opcode != opcode || a->kind != kind ||
        a->src_domain != GPR_DOMAIN_ADSP || a->dst_domain != GPR_DOMAIN_APPS ||
        a->src_port != s->endpoint || a->dst_port != s->port || a->handle != s->handle ||
        a->address < s->base || a->address - s->base >= (uint64_t)s->bytes * s->slots ||
        (a->address - s->base) % s->bytes) {s->rejected++; return 0;}
    const uint32_t i = (uint32_t)((a->address - s->base) / s->bytes);
    if (!a->token || !s->slot[i].active || s->slot[i].token != a->token ||
        (s->capture && !a->status && ((a->offset & 1u) || (a->data_bytes & 1u) ||
            a->offset > s->bytes || a->data_bytes > s->bytes - a->offset))) {s->rejected++; return 0;}
    ar_stream_cancel(s, i); *slot = i;
    return a->status ? -1 : 1;
}
/* Basic errors have no DMA address. Match the live token without releasing its
 * slot: STOP must resolve ownership before that memory can be reused. */
static inline int ar_stream_error(const ArStream *s, const ArAnswer *a) {
    if (!s->active || s->poisoned || a->kind != ArBasicResult || a->opcode != GPR_OP_BASIC_RESULT ||
        !a->status || a->result_opcode != (s->capture ? AR_OP_READ : AR_OP_WRITE) ||
        a->src_domain != GPR_DOMAIN_ADSP || a->dst_domain != GPR_DOMAIN_APPS ||
        a->src_port != s->endpoint || a->dst_port != s->port || !a->token) return 0;
    for (unsigned i = 0; i < s->slots; ++i)
        if (s->slot[i].active && s->slot[i].token == a->token) return 1;
    return 0;
}
#endif
