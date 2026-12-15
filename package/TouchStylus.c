/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "TouchStylus.h"

/* Calibrated electrode centers across the 40 short-axis and 60 long-axis channels of the sheng 3:2 NT36532E panel. */
static const uint16_t kShortCentres[40] = {
    26,   78,   130,  182,  234,  286,  338,  390,  442,  494,
    546,  598,  650,  702,  754,  806,  856,  906,  956,  1006,
    1056, 1106, 1156, 1206, 1256, 1306, 1356, 1406, 1456, 1506,
    1556, 1606, 1656, 1706, 1756, 1806, 1856, 1906, 1956, 2006
};

static const uint16_t kLongCentres[60] = {
    25,   75,   125,  175,  225,  275,  325,  375,  425,  476,
    528,  580,  632,  684,  736,  788,  840,  892,  944,  996,
    1048, 1099, 1149, 1199, 1249, 1299, 1349, 1399, 1449, 1499,
    1549, 1599, 1649, 1699, 1749, 1799, 1849, 1899, 1949, 2000,
    2052, 2104, 2156, 2208, 2260, 2312, 2364, 2416, 2468, 2520,
    2572, 2623, 2673, 2723, 2773, 2823, 2873, 2923, 2973, 3023
};

static const int32_t kTiltAnglesDeg[6] = {0, 15, 30, 45, 60, 70};

static const struct sheng_stylus_profile kProfileNone = {
    ShengStylusNone, 0u, 0u, 0u, 0u, 0u, 0u, 0u, {0, 0, 0, 0, 0, 0}
};

static const struct sheng_stylus_profile kProfileM80p = {
    ShengStylusM80p,
    1u,
    SHENG_STYLUS_BLE_VENDOR_XIAOMI,
    SHENG_STYLUS_BLE_PRODUCT_M80P,
    (uint16_t)SHENG_STYLUS_M80P_PRESSURE_MAX,
    1u,
    0u,
    0u,
    {0, 500, 650, 870, 1010, 1080}
};

static const struct sheng_stylus_profile kProfileP81c = {
    ShengStylusP81c,
    3u,
    SHENG_STYLUS_BLE_VENDOR_XIAOMI,
    SHENG_STYLUS_BLE_PRODUCT_P81C,
    (uint16_t)SHENG_STYLUS_P81C_PRESSURE_MAX,
    0u,
    1u,
    1u,
    {0, 290, 370, 490, 600, 640}
};

/* HID Digitizer Pen (0x0D:0x02) Report 4 (12 bytes):
 * - Byte 0: Report ID 0x04
 * - Byte 1: In Range (0x32), Tip Switch (0x42), Barrel Switch (0x44), Secondary Barrel Switch (0x5A),
 *           Invert (0x3C), Eraser (0x45), 2-bit constant pad
 * - Bytes 2..3: X (0x01:0x30) 0..32767, physical 25.38 cm (2538 * 10^-2 cm, unit 0x11)
 * - Bytes 4..5: Y (0x01:0x31) 0..32767, physical 16.92 cm (1692 * 10^-2 cm, unit 0x11)
 * - Bytes 6..7: Tip Pressure (0x0D:0x30) 0..16383 (14-bit)
 * - Byte 8..9:  X Tilt (0x0D:0x3D) and Y Tilt (0x0D:0x3E), -90..+90 deg (unit 0x14)
 * - Bytes 10..11: Twist (0x0D:0x41) 0..359 deg (unit 0x14) */
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX && defined(__APPLE__)
#define STYLUS_DESC_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define STYLUS_DESC_CONST
#endif
static const uint8_t kStylusHidDescriptor[] STYLUS_DESC_CONST = {
    0x05, 0x0d, 0x09, 0x02, 0xa1, 0x01, 0x85, SHENG_STYLUS_HID_REPORT_ID,
    0x09, 0x20, 0xa1, 0x00,
    0x09, 0x32, 0x09, 0x42, 0x09, 0x44, 0x09, 0x5a, 0x09, 0x3c, 0x09, 0x45,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x06, 0x81, 0x02,
    0x75, 0x02, 0x95, 0x01, 0x81, 0x03,

    0x05, 0x01, 0x65, 0x11, 0x55, 0x0e, 0x15, 0x00, 0x26, 0xff, 0x7f, 0x35, 0x00, 0x75, 0x10, 0x95, 0x01,
    0x09, 0x30, 0x46, 0xea, 0x09, 0x81, 0x02,
    0x09, 0x31, 0x46, 0x9c, 0x06, 0x81, 0x02,
    0x65, 0x00, 0x55, 0x00, 0x45, 0x00,

    0x05, 0x0d, 0x09, 0x30, 0x15, 0x00, 0x26, 0xff, 0x3f, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02,

    0x09, 0x3d, 0x09, 0x3e, 0x15, 0xa6, 0x25, 0x5a, 0x35, 0xa6, 0x45, 0x5a, 0x65, 0x14, 0x55, 0x00,
    0x75, 0x08, 0x95, 0x02, 0x81, 0x02,

    0x09, 0x41, 0x15, 0x00, 0x26, 0x67, 0x01, 0x35, 0x00, 0x46, 0x67, 0x01, 0x65, 0x14, 0x55, 0x00,
    0x75, 0x10, 0x95, 0x01, 0x81, 0x02,
    0x65, 0x00, 0x55, 0x00, 0x35, 0x00, 0x45, 0x00,
    0xc0, 0xc0
};
#undef STYLUS_DESC_CONST

static int32_t clamp_i32(int32_t value, int32_t low, int32_t high)
{
    return value < low ? low : (value > high ? high : value);
}

static int16_t read_le_i16(const uint8_t *bytes)
{
    const uint16_t raw = (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
    return raw < 0x8000u ? (int16_t)raw : (int16_t)((int32_t)raw - 0x10000);
}

static uint32_t read_le_u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static int32_t plane_sample(const uint8_t *plane, unsigned nodes, unsigned lines,
                            int row_major, unsigned node, unsigned line)
{
    const unsigned idx = row_major ? (line * nodes + node) : (node * lines + line);
    return (int32_t)read_le_i16(plane + idx * 2u);
}

/* Decodes one 480-sample plane. When guide_node >= 0 (ring plane), aligns line selection to the tip peak whenever
 * a stray hand/edge maximum lies 3 or more channels away from the tip. */
static int decode_plane_axis(const uint8_t *plane, unsigned nodes, unsigned lines, int row_major,
                             const uint16_t *centres, int32_t threshold, int guide_node,
                             int32_t *out_coord, unsigned *out_peak_node)
{
    unsigned peak_node = 0u, peak_line = 0u;
    int32_t raw_peak = 0;
    for (unsigned n = 0u; n < nodes; ++n) {
        for (unsigned l = 0u; l < lines; ++l) {
            const int32_t v = plane_sample(plane, nodes, lines, row_major, n, l);
            if (v > raw_peak) {
                raw_peak = v;
                peak_node = n;
                peak_line = l;
            }
        }
    }
    if (raw_peak <= 0)
        return 0;

    unsigned anchor_node = peak_node;
    unsigned selected_line = peak_line;
    if (guide_node >= 0 && (unsigned)guide_node < nodes) {
        const unsigned g = (unsigned)guide_node;
        const unsigned dist = peak_node > g ? (peak_node - g) : (g - peak_node);
        if (dist >= 3u) {
            anchor_node = g;
            int32_t best_guide_line = plane_sample(plane, nodes, lines, row_major, g, 0u);
            selected_line = 0u;
            for (unsigned l = 1u; l < lines; ++l) {
                const int32_t v = plane_sample(plane, nodes, lines, row_major, g, l);
                if (v > best_guide_line) {
                    best_guide_line = v;
                    selected_line = l;
                }
            }
        }
    }

    unsigned adj_line = selected_line == 0u ? 1u : (selected_line - 1u);
    if (selected_line + 1u < lines &&
        plane_sample(plane, nodes, lines, row_major, anchor_node, selected_line + 1u) >
            plane_sample(plane, nodes, lines, row_major, anchor_node, adj_line)) {
        adj_line = selected_line + 1u;
    }
    const int blend_div = guide_node >= 0 ? 8 : 6;
    const int do_blend = plane_sample(plane, nodes, lines, row_major, anchor_node, adj_line) > (raw_peak / blend_div);

    int32_t resp[60];
    unsigned resp_peak = 0u;
    for (unsigned n = 0u; n < nodes; ++n) {
        const int32_t sel = plane_sample(plane, nodes, lines, row_major, n, selected_line);
        resp[n] = do_blend
            ? (sel + plane_sample(plane, nodes, lines, row_major, n, adj_line) - sel / blend_div)
            : sel;
        if (n == 0u || resp[n] > resp[resp_peak])
            resp_peak = n;
    }
    if (guide_node >= 0) {
        const unsigned g = (unsigned)guide_node;
        const unsigned dist = resp_peak > g ? (resp_peak - g) : (g - resp_peak);
        if (dist >= 3u)
            return 0;
    }

    int32_t bg_sum = 0;
    unsigned bg_count = 0u;
    for (unsigned n = 0u; n < nodes; ++n) {
        if (n + 3u < resp_peak || n > resp_peak + 3u) {
            bg_sum += resp[n];
            ++bg_count;
        }
    }
    const int32_t bg = bg_count ? (bg_sum / (int32_t)bg_count) : 0;
    const int32_t centre = resp[resp_peak] - bg;
    if (centre <= 0)
        return 0;

    const int32_t left = resp_peak > 0u ? clamp_i32(resp[resp_peak - 1u] - bg, 0, centre) : 0;
    const int32_t right = (resp_peak + 1u < nodes) ? clamp_i32(resp[resp_peak + 1u] - bg, 0, centre) : 0;
    if (centre + left + right < threshold)
        return 0;
    if (guide_node < 0 && (resp_peak == 0u || resp_peak + 1u == nodes) &&
        centre < 650 && (left + right) < (centre / 4)) {
        return 0;
    }

    int32_t offset = 0;
    if (resp_peak > 0u && resp_peak + 1u < nodes) {
        const int32_t strong = left > right ? left : right;
        const int32_t weak = left > right ? right : left;
        const int far_idx = (int)resp_peak + (left > right ? -2 : 2);
        const int32_t far_val = (far_idx >= 0 && far_idx < (int)nodes)
            ? (resp[far_idx] - bg)
            : (int32_t)((int64_t)strong * weak / centre);
        const int32_t denom = (5 * (weak - centre) + 11 * (far_val - strong)) / 8;
        if (denom != 0)
            offset = clamp_i32((left - right) * 500 / denom, -250, 250);
    } else {
        const int32_t neigh = (left + right) > 0 ? (left + right) : 1;
        const int32_t adj = clamp_i32((centre - neigh) * 40 / neigh, 0, 500);
        offset = resp_peak == 0u ? (250 - adj) : (adj - 250);
    }

    *out_coord = (int32_t)centres[resp_peak] * 10 + offset;
    if (out_peak_node)
        *out_peak_node = resp_peak;
    return 1;
}

static int8_t interpolate_tilt(const struct sheng_stylus_profile *profile, int32_t delta)
{
    const int32_t max_dist = (int32_t)profile->tilt_distances[5];
    if (max_dist <= 0)
        return 0;
    const int32_t mag = clamp_i32(delta < 0 ? -delta : delta, 0, max_dist);
    unsigned seg = 0u;
    while (seg < 4u && mag >= (int32_t)profile->tilt_distances[seg + 1u])
        ++seg;
    const int32_t d0 = (int32_t)profile->tilt_distances[seg];
    const int32_t d1 = (int32_t)profile->tilt_distances[seg + 1u];
    const int32_t span = d1 > d0 ? (d1 - d0) : 1;
    const int32_t angle = kTiltAnglesDeg[seg] + (mag - d0) * (kTiltAnglesDeg[seg + 1u] - kTiltAnglesDeg[seg]) / span;
    return (int8_t)(delta < 0 ? -angle : angle);
}

const struct sheng_stylus_profile *sheng_stylus_get_profile(sheng_stylus_model_t model)
{
    switch (model) {
    case ShengStylusM80p: return &kProfileM80p;
    case ShengStylusP81c: return &kProfileP81c;
    default: return &kProfileNone;
    }
}

sheng_stylus_model_t sheng_stylus_identify_ble(uint16_t bus, uint16_t vendor_id, uint16_t product_id)
{
    if (bus != SHENG_STYLUS_BLE_BUS || vendor_id != SHENG_STYLUS_BLE_VENDOR_XIAOMI)
        return ShengStylusNone;
    if (product_id == SHENG_STYLUS_BLE_PRODUCT_M80P)
        return ShengStylusM80p;
    if (product_id == SHENG_STYLUS_BLE_PRODUCT_P81C)
        return ShengStylusP81c;
    return ShengStylusNone;
}

void sheng_stylus_host_switch_cmd(sheng_stylus_model_t model, uint8_t out[2])
{
    if (!out)
        return;
    out[0] = SHENG_STYLUS_HOST_CMD_SWITCH;
    out[1] = sheng_stylus_get_profile(model)->controller_switch;
}

int sheng_stylus_thp_format_valid(const uint8_t *payload, size_t length)
{
    if (!payload || length < SHENG_STYLUS_THP_FORMAT_OFFSET + 4u)
        return 0;
    const uint32_t fmt = read_le_u32(payload + SHENG_STYLUS_THP_FORMAT_OFFSET);
    return fmt == SHENG_STYLUS_THP_FORMAT_A || fmt == SHENG_STYLUS_THP_FORMAT_B;
}

int sheng_stylus_is_pen_payload(const uint8_t *payload, size_t length)
{
    return payload && length > SHENG_STYLUS_KIND_OFFSET &&
           payload[SHENG_STYLUS_KIND_OFFSET] == SHENG_STYLUS_KIND_BYTE;
}

int sheng_stylus_decode_thp(sheng_stylus_model_t model, const uint8_t *payload, size_t length,
                            int tracking, struct sheng_stylus_point *out)
{
    if (!out || !payload || length < SHENG_STYLUS_PLANE_OFFSET + 4u * SHENG_STYLUS_PLANE_BYTES)
        return 0;
    if (!sheng_stylus_is_pen_payload(payload, length))
        return 0;

    const struct sheng_stylus_profile *profile =
        sheng_stylus_get_profile(model == ShengStylusNone ? ShengStylusM80p : model);
    const uint8_t *planes = payload + SHENG_STYLUS_PLANE_OFFSET;
    const int32_t tip_threshold = tracking ? 200 : 260;

    int32_t short_axis = 0, long_axis = 0;
    unsigned tip_short_node = 0u, tip_long_node = 0u;
    if (!decode_plane_axis(planes, 40u, 12u, 0, kShortCentres, tip_threshold, -1, &short_axis, &tip_short_node) ||
        !decode_plane_axis(planes + SHENG_STYLUS_PLANE_BYTES, 60u, 8u, 1, kLongCentres, tip_threshold, -1,
                           &long_axis, &tip_long_node)) {
        return 0;
    }

    out->x = clamp_i32(long_axis, 0, SHENG_STYLUS_X_MAX);
    out->y = SHENG_STYLUS_Y_MAX - clamp_i32(short_axis, 0, SHENG_STYLUS_Y_MAX);
    out->tilt_x = 0;
    out->tilt_y = 0;
    out->ring_valid = 0u;
    out->mutual_block = (uint8_t)(payload[SHENG_STYLUS_MUTUAL_IDX_OFFSET] & 0xffu);
    out->special_state = (uint8_t)(payload[SHENG_STYLUS_SPECIAL_STATE_OFFSET] != 0u);

    int32_t ring_short = 0, ring_long = 0;
    if (decode_plane_axis(planes + 2u * SHENG_STYLUS_PLANE_BYTES, 40u, 12u, 0, kShortCentres, 200,
                          (int)tip_short_node, &ring_short, NULL) &&
        decode_plane_axis(planes + 3u * SHENG_STYLUS_PLANE_BYTES, 60u, 8u, 1, kLongCentres, 200,
                          (int)tip_long_node, &ring_long, NULL)) {
        const int32_t dx = ring_long - long_axis;
        const int32_t dy = short_axis - ring_short;
        if (dx >= -1500 && dx <= 1500 && dy >= -1500 && dy <= 1500) {
            out->tilt_x = interpolate_tilt(profile, dx);
            out->tilt_y = interpolate_tilt(profile, dy);
            out->ring_valid = 1u;
        }
    }
    return 1;
}

void sheng_stylus_mutual_reset(struct sheng_stylus_mutual *mutual)
{
    if (!mutual)
        return;
    mutual->mask = 0u;
    mutual->expected = 0u;
}

int sheng_stylus_mutual_feed(struct sheng_stylus_mutual *mutual, const uint8_t *payload, size_t length)
{
    if (!mutual || !payload || length < SHENG_STYLUS_MUTUAL_OFFSET + SHENG_STYLUS_MUTUAL_BLOCK_BYTES)
        return 0;
    if (!sheng_stylus_is_pen_payload(payload, length))
        return 0;

    const uint8_t block = payload[SHENG_STYLUS_MUTUAL_IDX_OFFSET];
    if (block >= SHENG_STYLUS_MUTUAL_BLOCKS) {
        sheng_stylus_mutual_reset(mutual);
        return 0;
    }
    if (block == 0u) {
        mutual->mask = 1u;
        mutual->expected = 1u;
    } else if (block == mutual->expected) {
        mutual->mask |= (uint8_t)(1u << block);
        mutual->expected = (uint8_t)(block + 1u);
    } else {
        sheng_stylus_mutual_reset(mutual);
        return 0;
    }

    const uint8_t *src = payload + SHENG_STYLUS_MUTUAL_OFFSET;
    int16_t *dst = mutual->nodes + (size_t)block * SHENG_STYLUS_MUTUAL_BLOCK_NODES;
    for (size_t i = 0u; i < SHENG_STYLUS_MUTUAL_BLOCK_NODES; ++i)
        dst[i] = read_le_i16(src + i * 2u);

    if (mutual->mask == 0x0fu) {
        sheng_stylus_mutual_reset(mutual);
        return 1;
    }
    return 0;
}

uint16_t sheng_stylus_scale_pressure_hid14(sheng_stylus_model_t model, uint16_t raw_pressure)
{
    if (model == ShengStylusP81c) {
        return raw_pressure > SHENG_STYLUS_P81C_PRESSURE_MAX
            ? (uint16_t)SHENG_STYLUS_P81C_PRESSURE_MAX : raw_pressure;
    }
    if (model == ShengStylusM80p) {
        const uint32_t clamped = raw_pressure > SHENG_STYLUS_M80P_PRESSURE_MAX
            ? SHENG_STYLUS_M80P_PRESSURE_MAX : raw_pressure;
        return (uint16_t)((clamped * SHENG_STYLUS_HID_PRESSURE_MAX + (SHENG_STYLUS_M80P_PRESSURE_MAX / 2u)) /
                          SHENG_STYLUS_M80P_PRESSURE_MAX);
    }
    return 0u;
}

int sheng_stylus_decode_ble_pressure(sheng_stylus_model_t model, const uint8_t *report, size_t length,
                                     uint16_t *out_raw, uint16_t *out_hid14)
{
    if (!report || length < 3u || report[0] != SHENG_STYLUS_BLE_PRESSURE_REPORT_ID)
        return 0;
    const struct sheng_stylus_profile *profile = sheng_stylus_get_profile(model);
    if (!profile->max_pressure)
        return 0;
    uint16_t raw = (uint16_t)report[1] | ((uint16_t)report[2] << 8);
    if (raw > profile->max_pressure)
        raw = profile->max_pressure;
    if (out_raw)
        *out_raw = raw;
    if (out_hid14)
        *out_hid14 = sheng_stylus_scale_pressure_hid14(model, raw);
    return 1;
}

void sheng_stylus_pressure_reset(struct sheng_stylus_pressure_fifo *fifo)
{
    if (!fifo)
        return;
    fifo->head = 0u;
    fifo->count = 0u;
    fifo->last_raw = 0u;
    fifo->last_hid14 = 0u;
    fifo->last_timestamp_ns = 0ull;
}

int sheng_stylus_pressure_push(struct sheng_stylus_pressure_fifo *fifo, sheng_stylus_model_t model,
                               const uint8_t *report, size_t length, uint64_t now_ns)
{
    if (!fifo)
        return 0;
    uint16_t raw = 0u, hid14 = 0u;
    if (!sheng_stylus_decode_ble_pressure(model, report, length, &raw, &hid14))
        return 0;
    if (fifo->count < SHENG_STYLUS_PRESSURE_FIFO_CAP) {
        const uint8_t tail = (uint8_t)((fifo->head + fifo->count) % SHENG_STYLUS_PRESSURE_FIFO_CAP);
        fifo->samples[tail] = raw;
        ++fifo->count;
    } else {
        fifo->samples[fifo->head] = raw;
        fifo->head = (uint8_t)((fifo->head + 1u) % SHENG_STYLUS_PRESSURE_FIFO_CAP);
    }
    fifo->last_timestamp_ns = now_ns;
    return 1;
}

uint16_t sheng_stylus_pressure_consume_hid14(struct sheng_stylus_pressure_fifo *fifo, sheng_stylus_model_t model,
                                             uint64_t now_ns, uint64_t max_age_ns)
{
    if (!fifo)
        return 0u;
    if (fifo->count > 0u) {
        fifo->last_raw = fifo->samples[fifo->head];
        fifo->last_hid14 = sheng_stylus_scale_pressure_hid14(model, fifo->last_raw);
        fifo->head = (uint8_t)((fifo->head + 1u) % SHENG_STYLUS_PRESSURE_FIFO_CAP);
        --fifo->count;
    }
    if (!fifo->last_timestamp_ns || now_ns < fifo->last_timestamp_ns ||
        (now_ns - fifo->last_timestamp_ns) >= max_age_ns) {
        return 0u;
    }
    return fifo->last_hid14;
}

void sheng_stylus_keys_reset(struct sheng_stylus_key_state *state)
{
    if (!state)
        return;
    state->flags = 0u;
    state->double_tap_events = 0u;
    state->slide_events = 0u;
}

int sheng_stylus_decode_ble_keys(sheng_stylus_model_t model, struct sheng_stylus_key_state *state,
                                 const uint8_t *usages, size_t usage_count)
{
    if (!state || (usage_count && !usages))
        return 0;
    uint32_t next = 0u;
    for (size_t i = 0u; i < usage_count; ++i) {
        const uint8_t code = usages[i];
        if (!code)
            continue;
        if (model == ShengStylusM80p) {
            if (code == 0x4eu) next |= ShengStylusFlagBarrel;
            else if (code == 0x4bu) next |= ShengStylusFlagSecondary;
            else if (code == 0x6eu) next |= ShengStylusFlagFocus;
        } else if (model == ShengStylusP81c) {
            if (code == 0x6eu) next |= ShengStylusFlagBarrel;       /* Squeeze / Pinch */
            else if (code == 0x58u) next |= ShengStylusFlagSecondary; /* Double-Tap */
            else if (code == 0x61u) next |= ShengStylusFlagSlideUp;   /* Slide Up */
            else if (code == 0x5bu) next |= ShengStylusFlagSlideDown; /* Slide Down */
        }
    }
    const uint32_t prev = state->flags;
    state->flags = next;
    if (model == ShengStylusP81c) {
        if ((next & ShengStylusFlagSecondary) && !(prev & ShengStylusFlagSecondary))
            ++state->double_tap_events;
        const uint32_t slide_mask = ShengStylusFlagSlideUp | ShengStylusFlagSlideDown;
        if ((next & slide_mask & ~prev) != 0u)
            ++state->slide_events;
    }
    return next != prev;
}

int sheng_stylus_decode_ble_key_report(sheng_stylus_model_t model, struct sheng_stylus_key_state *state,
                                       const uint8_t *report, size_t length, int *out_changed)
{
    if (out_changed)
        *out_changed = 0;
    if (!state || !report || length < 2u || report[0] != SHENG_STYLUS_BLE_KEY_REPORT_ID)
        return 0;
    const uint8_t *usages = report + 1u;
    size_t count = length - 1u;
    /* Boot-keyboard 9-byte layout [0x02, modifiers, 0x00, k0..k5] vs hardware 2-byte compact array [0x02, keycode]. */
    if (length >= 4u && report[2] == 0x00u && report[1] < 0x4bu) {
        usages = report + 3u;
        count = length - 3u;
    }
    const int changed = sheng_stylus_decode_ble_keys(model, state, usages, count);
    if (out_changed)
        *out_changed = changed;
    return 1;
}

unsigned sheng_stylus_p81c_init_commands(int screen_on, uint8_t out[5][6], uint8_t lengths[5])
{
    if (!out || !lengths)
        return 0u;
    /* 1. Enable double-tap gesture */
    out[0][0] = 0x5fu; out[0][1] = 0x01u; out[0][2] = 0x01u;
    lengths[0] = 3u;
    /* 2. Enable pinch haptic motor */
    out[1][0] = 0x5au; out[1][1] = 0x01u; out[1][2] = 0x03u;
    lengths[1] = 3u;
    /* 3. Configure medium pinch threshold */
    out[2][0] = 0x5cu; out[2][1] = 0x04u; out[2][2] = 0x01u;
    out[2][3] = 0x0eu; out[2][4] = 0x00u; out[2][5] = 0x87u;
    lengths[2] = 6u;
    /* 4. Synchronize display power state */
    out[3][0] = 0x61u; out[3][1] = 0x01u; out[3][2] = screen_on ? 0x01u : 0x00u;
    lengths[3] = 3u;
    /* 5. Enable 6-axis IMU (accelerometer + gyroscope) posture stream */
    out[4][0] = 0x5bu; out[4][1] = 0x01u; out[4][2] = 0x01u;
    lengths[4] = 3u;
    return 5u;
}

unsigned sheng_stylus_p81c_screen_command(int screen_on, uint8_t out[3])
{
    if (!out)
        return 0u;
    out[0] = 0x61u; out[1] = 0x01u; out[2] = screen_on ? 0x01u : 0x00u;
    return 3u;
}

unsigned sheng_stylus_p81c_imu_command(int enable, uint8_t out[3])
{
    if (!out)
        return 0u;
    out[0] = 0x5bu; out[1] = 0x01u; out[2] = enable ? 0x01u : 0x00u;
    return 3u;
}

unsigned sheng_stylus_p81c_haptic_command(uint8_t kind, uint8_t amplitude, uint8_t out[4])
{
    if (!out)
        return 0u;
    out[0] = 0x5eu; out[1] = 0x02u; out[2] = kind; out[3] = amplitude;
    return 4u;
}

const uint8_t *sheng_stylus_hid_descriptor(size_t *out_length)
{
    if (out_length)
        *out_length = sizeof kStylusHidDescriptor;
    return kStylusHidDescriptor;
}

static uint16_t normalize_hid_axis(int32_t value, int32_t maximum)
{
    const int32_t clamped = clamp_i32(value, 0, maximum);
    return (uint16_t)(((int64_t)clamped * SHENG_STYLUS_HID_AXIS_MAX + (maximum / 2)) / maximum);
}

unsigned sheng_stylus_pack_hid_report(const struct sheng_stylus_hid_sample *sample,
                                      uint8_t out[SHENG_STYLUS_HID_REPORT_BYTES])
{
    if (!sample || !out)
        return 0u;
    const int in_range = (sample->flags & ShengStylusFlagInRange) != 0u;
    const uint16_t pressure = (in_range && sample->pressure_14 > 0u)
        ? (sample->pressure_14 > SHENG_STYLUS_HID_PRESSURE_MAX
               ? (uint16_t)SHENG_STYLUS_HID_PRESSURE_MAX : sample->pressure_14)
        : 0u;
    const int tip_down = in_range && ((sample->flags & ShengStylusFlagTip) != 0u || pressure > 0u);
    uint8_t switches = 0u;
    if (in_range) {
        switches |= 0x01u;
        if (tip_down) switches |= 0x02u;
        if (sample->flags & ShengStylusFlagBarrel) switches |= 0x04u;
        if (sample->flags & ShengStylusFlagSecondary) switches |= 0x08u;
        if (sample->flags & ShengStylusFlagInvert) switches |= 0x10u;
        if (tip_down && (sample->flags & ShengStylusFlagEraser)) switches |= 0x20u;
    }

    const uint16_t hx = normalize_hid_axis(sample->x, SHENG_STYLUS_X_MAX);
    const uint16_t hy = normalize_hid_axis(sample->y, SHENG_STYLUS_Y_MAX);
    const int8_t tx = in_range ? (int8_t)clamp_i32(sample->tilt_x, -90, 90) : 0;
    const int8_t ty = in_range ? (int8_t)clamp_i32(sample->tilt_y, -90, 90) : 0;
    const uint16_t twist = in_range ? (uint16_t)(sample->twist_deg % 360u) : 0u;

    out[0] = SHENG_STYLUS_HID_REPORT_ID;
    out[1] = switches;
    out[2] = (uint8_t)(hx & 0xffu);
    out[3] = (uint8_t)(hx >> 8);
    out[4] = (uint8_t)(hy & 0xffu);
    out[5] = (uint8_t)(hy >> 8);
    out[6] = (uint8_t)(pressure & 0xffu);
    out[7] = (uint8_t)(pressure >> 8);
    out[8] = (uint8_t)tx;
    out[9] = (uint8_t)ty;
    out[10] = (uint8_t)(twist & 0xffu);
    out[11] = (uint8_t)(twist >> 8);
    return SHENG_STYLUS_HID_REPORT_BYTES;
}

unsigned sheng_stylus_pack_hid_release(int32_t last_x, int32_t last_y,
                                       uint8_t out[SHENG_STYLUS_HID_REPORT_BYTES])
{
    struct sheng_stylus_hid_sample rel;
    rel.x = last_x;
    rel.y = last_y;
    rel.pressure_14 = 0u;
    rel.flags = 0u;
    rel.tilt_x = 0;
    rel.tilt_y = 0;
    rel.twist_deg = 0u;
    return sheng_stylus_pack_hid_report(&rel, out);
}
