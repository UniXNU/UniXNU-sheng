/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SHENG_AUDIO_OOB_H
#define SHENG_AUDIO_OOB_H
#include "ShengAudioReach.h"
/* One mapped scratch lease. Unknown ownership is terminal for this mapping.
 * No stream or subsequent command may overwrite a held/poisoned lease. */
typedef struct {GprCommand expected; uint32_t held, poisoned, bytes;} ArOobLease;
static inline int ar_oob_begin(ArOobLease *s, const uint8_t *p, uint32_t n) {
    GprPacket q;
    if (!s || s->held || s->poisoned || gpr_decode(p, n, &q) != GprOk ||
        (q.opcode != AR_OP_GRAPH_OPEN && q.opcode != AR_OP_SET_CFG) || q.payload_bytes != 16 ||
        !q.token || gpr_command_init(&s->expected, p, n, GPR_OP_BASIC_RESULT) != GprOk) return 0;
    s->held = 1; return 1;
}
static inline int ar_oob_terminal(ArOobLease *s, const ArAnswer *a) {
    if (!s || !a || !s->held || s->poisoned || !ar_answer_matches(&s->expected, a)) return 0;
    s->held = 0; return 1;
}
/* Check all APM headers, exact body bounds, independent align8, and the error
 * words written by APM. Input and response must use the same frozen layout. */
static inline uint32_t ar_oob_word(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static inline int ar_oob_parameters(const uint8_t *p, uint32_t n) {
    if (!p || !n || (n & 7)) return 0;
    for (uint32_t at = 0; at < n;) {
        if (n-at < 16 || !ar_oob_word(p+at) || !ar_oob_word(p+at+4) || ar_oob_word(p+at+12)) return 0;
        const uint32_t bytes = ar_oob_word(p+at+8);
        if (!bytes || bytes > n-at-16) return 0;
        const uint32_t pad = (8-(bytes&7))&7;
        if (pad > n-at-16-bytes) return 0;
        at += 16+bytes+pad;
    }
    return 1;
}
static inline int ar_oob_response(const uint8_t *input, const uint8_t *reply, uint32_t n) {
    if (!ar_oob_parameters(input, n) || !ar_oob_parameters(reply, n)) return 0;
    for (uint32_t at = 0; at < n;) {
        for (uint32_t i = 0; i < 12; ++i) if (input[at+i] != reply[at+i]) return 0;
        at += 16 + ((ar_oob_word(input+at+8)+7)&~7u);
    }
    return 1;
}
#endif
