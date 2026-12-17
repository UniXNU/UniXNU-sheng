// SPDX-License-Identifier: BSD-2-Clause-Patent
// PMIC GLINK wire facts cross-checked with ianchb/sm8550-mainline
// dad79b2aad08bfda4c18be5e1252d493ca58c5f7, qcom_battmgr.c.
// Separate from BmFields: its battery validity bitmap is already 32 bits.
#ifndef SHENG_PEN_POWER_H
#define SHENG_PEN_POWER_H
#include <stdint.h>
enum { PenMacLow, PenMacHigh, PenIout, PenVout, PenSoc, PenHall3, PenHall4, PenTxState, PenPlaceError, PenPowerFields };
typedef struct {
    uint32_t value[PenPowerFields], staging[PenPowerFields];
    uint32_t valid, pending_valid, sequence, errors;
    uint64_t sampled_ms, started_ms;
    int32_t last_result;
    uint8_t active, in_flight, cursor;
} ShengPenPower;
static inline uint32_t pen_power_u32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline void pen_power_put(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (i * 8));
}
static inline void pen_power_init(ShengPenPower *p) {
    uint8_t *b = (uint8_t *)p;
    for (unsigned i = 0; i < sizeof(*p); ++i) b[i] = 0;
}
static inline void pen_power_invalidate(ShengPenPower *p) {
    p->active = p->in_flight = 0; p->valid = p->pending_valid = 0;
    p->sampled_ms = 0; ++p->sequence;
}
static inline void pen_power_begin(ShengPenPower *p, uint64_t now) {
    if (p->active) return;
    p->active = 1; p->cursor = p->in_flight = 0; p->pending_valid = 0; p->started_ms = now;
}
// Read the address again at the end; do not publish an address assembled across a pen change.
static inline unsigned pen_power_field(const ShengPenPower *p) {
    // Identity and placement first. Optional telemetry must not postpone those requests.
    static const uint8_t order[PenPowerFields + 2] = {PenMacLow, PenMacHigh, PenHall3, PenHall4,
        PenPlaceError, PenSoc, PenTxState, PenIout, PenVout, PenMacLow, PenMacHigh};
    return order[p->cursor];
}
static inline unsigned pen_power_next(ShengPenPower *p, uint8_t out[24]) {
    if (!p->active || p->in_flight) return 0;
    pen_power_put(out, 32778); pen_power_put(out + 4, 1); pen_power_put(out + 8, 0x50);
    pen_power_put(out + 12, 0); pen_power_put(out + 16, 0x53 + pen_power_field(p));
    pen_power_put(out + 20, 0); p->in_flight = 1; return 24;
}
static inline int pen_power_advance(ShengPenPower *p, uint64_t now) {
    p->in_flight = 0;
    if (++p->cursor < PenPowerFields + 2) return 1;
    p->valid = now >= p->started_ms && now - p->started_ms <= 5000 ? p->pending_valid : 0;
    for (unsigned i = 0; i < PenPowerFields; ++i) p->value[i] = p->staging[i];
    p->sampled_ms = p->started_ms; p->active = 0; ++p->sequence; return 2;
}
static inline int pen_power_receive(ShengPenPower *p, const uint8_t *data, unsigned size, uint64_t now) {
    if (!p->in_flight || size < 24 || pen_power_u32(data) != 32778 ||
        pen_power_u32(data + 4) != 1 || pen_power_u32(data + 8) != 0x50 ||
        pen_power_u32(data + 12) != 0x53 + pen_power_field(p)) return 0;
    const unsigned field = pen_power_field(p);
    const uint32_t value = pen_power_u32(data + 16);
    p->last_result = (int32_t)pen_power_u32(data + 20);
    if (p->last_result) { p->pending_valid &= ~(1u << field); ++p->errors; }
    else if (p->cursor < PenPowerFields) { p->staging[field] = value; p->pending_valid |= 1u << field; }
    else if (value != p->staging[field]) p->pending_valid &= ~3u;
    return pen_power_advance(p, now);
}
static inline int pen_power_timeout(ShengPenPower *p, uint64_t now) {
    if (!p->in_flight) return 0;
    p->pending_valid &= ~(1u << pen_power_field(p)); p->last_result = -60; ++p->errors;
    return pen_power_advance(p, now);
}
#endif
