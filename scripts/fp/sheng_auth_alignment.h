/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* 3060-byte Touch ID alignment packet builder (BiometricKit node topology).
 * Layout verified against the 26C5035r BiometricKit consumer:
 *   +0    u16 packet_len = 3060
 *   +2    u16 version = 3
 *   +4    i16 num_nodes
 *   +6    i16 new_node_idx (-1 after consume)
 *   +8    i16 removed_idx (-1)
 *   +46   i16 scale = 100
 *   +48   node[300] x 10 bytes (angle_q8, x, y, root_idx, flags, pad)
 *   +3048 i16 largest_comp_nodes
 *   +3050 i16 largest_comp_area
 *   +3052 i16 total_nodes
 *   +3054 i16 total_area
 *   +3058 u16 status_flags (bit 0 redundant)
 */
#ifndef SHENG_AUTH_ALIGNMENT_H
#define SHENG_AUTH_ALIGNMENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define SHENG_ALIGN_BYTES       3060u
#define SHENG_ALIGN_VERSION     3u
#define SHENG_ALIGN_SCALE       100
#define SHENG_ALIGN_MAX_NODES   48u

static inline void sheng_align_put_u16(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xffu);
    buf[off + 1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline void sheng_align_put_i16(uint8_t *buf, size_t off, int16_t v)
{
    sheng_align_put_u16(buf, off, (uint16_t)v);
}

static inline void sheng_align_node_coords(uint32_t idx, int16_t *angle, int16_t *x, int16_t *y)
{
    static const int16_t kcos[16] = {
        256, 237, 181, 98, 0, -98, -181, -237,
        -256, -237, -181, -98, 0, 98, 181, 237,
    };
    static const int16_t ksin[16] = {
        0, 98, 181, 237, 256, 237, 181, 98,
        0, -98, -181, -237, -256, -237, -181, -98,
    };
    if (idx == 0) {
        *angle = 0; *x = 0; *y = 0;
        return;
    }
    uint32_t slot = (idx * 5u) & 15u;
    int32_t radius = 55 + (int32_t)(idx * 6u);
    if (radius > 350) radius = 350;
    *angle = (int16_t)((slot * 40) & 0x3ff);
    *x = (int16_t)((radius * (int32_t)kcos[slot]) / 256);
    *y = (int16_t)((radius * (int32_t)ksin[slot]) / 256);
}

static inline void sheng_align_build(uint8_t out[SHENG_ALIGN_BYTES], uint32_t node_count, bool redundant)
{
    memset(out, 0, SHENG_ALIGN_BYTES);
    uint32_t nodes = node_count > SHENG_ALIGN_MAX_NODES ? SHENG_ALIGN_MAX_NODES : node_count;
    int16_t new_idx = (nodes > 0 && !redundant) ? (int16_t)(nodes - 1u) : -1;
    sheng_align_put_u16(out, 0, (uint16_t)SHENG_ALIGN_BYTES);
    sheng_align_put_u16(out, 2, (uint16_t)SHENG_ALIGN_VERSION);
    sheng_align_put_i16(out, 4, (int16_t)nodes);
    sheng_align_put_i16(out, 6, new_idx);
    sheng_align_put_i16(out, 8, -1);
    sheng_align_put_i16(out, 46, SHENG_ALIGN_SCALE);
    for (uint32_t i = 0; i < nodes; i++) {
        int16_t ang = 0, x = 0, y = 0;
        sheng_align_node_coords(i, &ang, &x, &y);
        size_t base = 48u + (size_t)i * 10u;
        sheng_align_put_i16(out, base + 0, ang);
        sheng_align_put_i16(out, base + 2, x);
        sheng_align_put_i16(out, base + 4, y);
        sheng_align_put_i16(out, base + 6, 0);
        out[base + 8] = 0u;
        out[base + 9] = 0u;
    }
    int16_t area_q4 = (int16_t)(nodes * 2u);
    sheng_align_put_i16(out, 3048, (int16_t)nodes);
    sheng_align_put_i16(out, 3050, area_q4);
    sheng_align_put_i16(out, 3052, (int16_t)nodes);
    sheng_align_put_i16(out, 3054, area_q4);
    sheng_align_put_u16(out, 3058, redundant ? 1u : 0u);
}

static inline void sheng_align_consume(uint8_t out[SHENG_ALIGN_BYTES])
{
    sheng_align_put_i16(out, 6, -1);
}

#endif /* SHENG_AUTH_ALIGNMENT_H */
