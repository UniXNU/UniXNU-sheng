// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure C integer math, IOHIDEvent field constants, and container UUID helper
// for ShengPenHidService (direct kernel IOHIDEventService bypassing
// AppleUserHIDEventDriver DEXT on macOS 27.3 / 26C5035r).
#ifndef SHENG_PEN_HID_CORE_H
#define SHENG_PEN_HID_CORE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Panel dimensions (12.4" 3:2 display: 262.1 mm x 174.7 mm) in 16.16 IOFixed mm.
#define SHENG_PEN_WIDTH_MM_FIXED           ((262u << 16) + 6554u)
#define SHENG_PEN_HEIGHT_MM_FIXED          ((174u << 16) + 45875u)
#define SHENG_PEN_POINTER_RESOLUTION_FIXED (400u << 16)

// Raw NT36532E active-pen coordinate span (0..30479 x 0..20319).
#define SHENG_PEN_RAW_X_MAX        30479
#define SHENG_PEN_RAW_Y_MAX        20319
#define SHENG_PEN_TILT_MAX_DEG     70

// Pressure scaling modes for touch-pen-pscale=<0|1> in ShengPenHidService.
#define SHENG_PEN_PRESSURE_SCALE_NORM  0u  // 0.0..1.0 in 16.16 IOFixed (0..0x10000 via setFixedValue)
#define SHENG_PEN_PRESSURE_SCALE_U16   1u  // 0..65535 integer double (via setIntegerValue)

// Tilt scaling modes for touch-pen-tilt-scale=<0|1|2> in ShengPenHidService.
#define SHENG_PEN_TILT_SCALE_NORM  0u  // deg / 90.0 in 16.16 IOFixed ([-1.0, +1.0])
#define SHENG_PEN_TILT_SCALE_DEG   1u  // raw degrees in 16.16 IOFixed ([-70.0, +70.0])
#define SHENG_PEN_TILT_SCALE_S16   2u  // (deg * 32767 / 90) exact integer ([-32767, +32767])

// HID Digitizer usage page & usages required for BackBoard:HID pen matching.
#define SHENG_HID_USAGE_PAGE_DIGITIZER          0x0du
#define SHENG_HID_USAGE_DIG_PEN                 0x02u
#define SHENG_HID_USAGE_DIG_STYLUS              0x20u

// Verified 26C5035r IOHIDFamily Digitizer event type & field constants
// (cross-checked directly against 26C5035r IOHIDEvent::setIntegerValue/setFixedValue).
#define SHENG_HID_EVENT_TYPE_DIGITIZER          11u
#define SHENG_HID_SUPPORTED_EVENT_MASK_DIG      (1ULL << SHENG_HID_EVENT_TYPE_DIGITIZER)
#define SHENG_HID_TRANSDUCER_TYPE_STYLUS        0u
#define SHENG_HID_TRANSDUCER_TYPE_FINGER        2u
#define SHENG_HID_TRANSDUCER_TYPE_HAND          3u
#define SHENG_HID_ORIENTATION_TYPE_TILT         0u

#define SHENG_HID_FIELD_DIG_X                   0x000b0000u
#define SHENG_HID_FIELD_DIG_Y                   0x000b0001u
#define SHENG_HID_FIELD_DIG_Z                   0x000b0002u
#define SHENG_HID_FIELD_DIG_BUTTON_MASK         0x000b0003u
#define SHENG_HID_FIELD_DIG_TYPE                0x000b0004u
#define SHENG_HID_FIELD_DIG_INDEX               0x000b0005u
#define SHENG_HID_FIELD_DIG_IDENTITY            0x000b0006u
#define SHENG_HID_FIELD_DIG_EVENT_MASK          0x000b0007u
#define SHENG_HID_FIELD_DIG_RANGE               0x000b0008u
#define SHENG_HID_FIELD_DIG_TOUCH               0x000b0009u
#define SHENG_HID_FIELD_DIG_PRESSURE            0x000b000au
#define SHENG_HID_FIELD_DIG_AUX_PRESSURE        0x000b000bu
#define SHENG_HID_FIELD_DIG_TWIST               0x000b000cu
#define SHENG_HID_FIELD_DIG_TILT_X              0x000b000du
#define SHENG_HID_FIELD_DIG_TILT_Y              0x000b000eu
#define SHENG_HID_FIELD_DIG_COLLECTION          0x000b0016u
#define SHENG_HID_FIELD_DIG_DISPLAY_INT         0x000b0019u

#define SHENG_HID_DIG_EVENT_RANGE               (1u << 0)
#define SHENG_HID_DIG_EVENT_TOUCH               (1u << 1)
#define SHENG_HID_DIG_EVENT_POSITION            (1u << 2)
#define SHENG_HID_DIG_EVENT_ATTRIBUTE           (1u << 6)

#define SHENG_HID_TRANSDUCER_OPT_RANGE          0x00010000u
#define SHENG_HID_TRANSDUCER_OPT_TOUCH          0x00020000u
#define SHENG_HID_TRANSDUCER_OPT_DISPLAY_INT    0x00080000u

static inline int32_t sheng_pen_scale_axis_fixed(int coord, int max_coord)
{
    if (max_coord <= 0 || coord <= 0) return 0;
    if (coord >= max_coord) return 0x10000;
    return (int32_t)(((int64_t)coord * 65536LL + (max_coord / 2)) / max_coord);
}

static inline int32_t sheng_pen_scale_pressure_fixed(uint32_t pressure, uint32_t pmax)
{
    if (!pressure || !pmax) return 0;
    if (pressure >= pmax) return 0x10000;
    return (int32_t)(((uint64_t)pressure * 65536ULL + (pmax / 2u)) / pmax);
}

static inline uint32_t sheng_pen_scale_pressure_u16(uint32_t pressure, uint32_t pmax)
{
    if (!pressure || !pmax) return 0u;
    if (pressure >= pmax) return 65535u;
    return (uint32_t)(((uint64_t)pressure * 65535ULL + (pmax / 2u)) / pmax);
}

static inline int sheng_pen_clamp_tilt_deg(int deg)
{
    if (deg < -SHENG_PEN_TILT_MAX_DEG) return -SHENG_PEN_TILT_MAX_DEG;
    if (deg > SHENG_PEN_TILT_MAX_DEG) return SHENG_PEN_TILT_MAX_DEG;
    return deg;
}

static inline int32_t sheng_pen_scale_tilt_fixed(int deg, uint32_t scale_mode)
{
    const int d = sheng_pen_clamp_tilt_deg(deg);
    if (scale_mode == SHENG_PEN_TILT_SCALE_DEG) {
        return (int32_t)((int64_t)d * 65536LL);
    }
    if (scale_mode == SHENG_PEN_TILT_SCALE_S16) {
        const int64_t s16 = ((int64_t)d * 32767LL) / 90LL;
        return (int32_t)(s16 * 65536LL);
    }
    // Default (SHENG_PEN_TILT_SCALE_NORM): deg / 90.0 in 16.16 IOFixed ([-1.0, +1.0]).
    return (int32_t)(((int64_t)d * 65536LL) / 90LL);
}

static inline int16_t sheng_pen_scale_tilt_s16(int deg)
{
    const int d = sheng_pen_clamp_tilt_deg(deg);
    int32_t v = (int32_t)(((int64_t)d * 32767LL) / 90LL);
    if (v < -32767) v = -32767;
    else if (v > 32767) v = 32767;
    return (int16_t)v;
}

static inline uint32_t sheng_pen_hid_button_mask_ex(unsigned flags, int tip_contact, unsigned barrel_enable)
{
    // flags bit0 = inRange, bit1 = tip, bit2 = lower barrel (0x4E), bit3 = upper barrel (0x4B)
    uint32_t mask = 0u;
    if (tip_contact) mask |= 1u;         // bit 0: Primary / Tip (leftMouseDown)
    if (barrel_enable) {
        if (flags & 4u) mask |= 2u;      // bit 1: Barrel Switch (right/secondary)
        if (flags & 8u) mask |= 4u;      // bit 2: Secondary Barrel Switch
    }
    return mask;
}

static inline uint32_t sheng_pen_hid_button_mask(unsigned flags, int tip_contact)
{
    return sheng_pen_hid_button_mask_ex(flags, tip_contact, 1u);
}

static inline uint32_t sheng_pen_hid_event_mask(int in_range, int prev_in_range,
                                                int touch, int prev_touch,
                                                int pos_changed, int attr_changed)
{
    uint32_t mask = 0u;
    if (in_range != prev_in_range) mask |= SHENG_HID_DIG_EVENT_RANGE;
    if (touch != prev_touch) mask |= SHENG_HID_DIG_EVENT_TOUCH;
    if (in_range && pos_changed) mask |= SHENG_HID_DIG_EVENT_POSITION;
    if (in_range && attr_changed) mask |= SHENG_HID_DIG_EVENT_ATTRIBUTE;
    return mask;
}

// Pure-C 4-phase dispatch planner for kern.unixnu_pen_hover_move (0 or 1).
// hover_move=0 (default): suppresses mid-air cursor motion while maintaining clean BackBoard
// proximity enter/touch-down on contact and touch-up/proximity-exit on lift.
// hover_move=1: full One-Euro stabilized hover + contact dispatch.
typedef struct {
    uint8_t in_range;
    uint8_t touch;
} ShengPenHidStep;

typedef struct {
    uint8_t count;
    ShengPenHidStep steps[2];
} ShengPenHidPlan;

static inline ShengPenHidPlan sheng_pen_hid_plan_dispatch(int hover_move,
                                                          int in_range,
                                                          int touch,
                                                          int prev_in_range,
                                                          int prev_touch)
{
    ShengPenHidPlan plan;
    plan.count = 0u;
    plan.steps[0].in_range = 0u;
    plan.steps[0].touch = 0u;
    plan.steps[1].in_range = 0u;
    plan.steps[1].touch = 0u;

    if (hover_move) {
        if (!in_range && !prev_in_range) return plan;
        // Dual-edge transitions take the same 2-step split as hover_move=0 below: a fast
        // lift (1,1)->(0,0) leaves through an in-range Touch-Up (buttons=0, pressure=0) so
        // the ATTRIBUTE change is emitted before proximity exit, and a fast touch-down
        // (0,0)->(1,1) enters through an in-range Proximity Enter before the Touch-Down.
        if (!in_range && prev_touch) {
            plan.count = 2u;
            plan.steps[0].in_range = 1u;
            plan.steps[0].touch = 0u;
            plan.steps[1].in_range = 0u;
            plan.steps[1].touch = 0u;
            return plan;
        }
        if (in_range && touch && !prev_in_range) {
            plan.count = 2u;
            plan.steps[0].in_range = 1u;
            plan.steps[0].touch = 0u;
            plan.steps[1].in_range = 1u;
            plan.steps[1].touch = 1u;
            return plan;
        }
        plan.count = 1u;
        plan.steps[0].in_range = in_range ? 1u : 0u;
        plan.steps[0].touch = (in_range && touch) ? 1u : 0u;
        return plan;
    }

    if (in_range && touch) {
        if (!prev_in_range) {
            plan.count = 2u;
            plan.steps[0].in_range = 1u;
            plan.steps[0].touch = 0u;
            plan.steps[1].in_range = 1u;
            plan.steps[1].touch = 1u;
        } else {
            plan.count = 1u;
            plan.steps[0].in_range = 1u;
            plan.steps[0].touch = 1u;
        }
        return plan;
    }

    if (prev_touch) {
        plan.count = 2u;
        plan.steps[0].in_range = 1u;
        plan.steps[0].touch = 0u;
        plan.steps[1].in_range = 0u;
        plan.steps[1].touch = 0u;
        return plan;
    }

    if (prev_in_range) {
        plan.count = 1u;
        plan.steps[0].in_range = 0u;
        plan.steps[0].touch = 0u;
        return plan;
    }

    return plan;
}

// Deterministic built-in display container/display UUID matching NativeLegacyDisplay
// (IOMFBUUID), NativeHidInput::publishContainerID, and ShengAlsHidCore.h bit-for-bit
// (sequential FNV-1a of little-endian unique-chip-id + "builtin-display-container", UUID v5).
static inline void sheng_pen_format_container_uuid(uint64_t seed, char out[37])
{
    static const char kLabel[] = "builtin-display-container";
    static const char kHex[] = "0123456789ABCDEF";
    static const uint8_t kDashAfter[16] = { 0, 0, 0, 1, 0, 1, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0 };
    uint8_t u[16];
    uint64_t h = 0xcbf29ce484222325ULL;
    for (unsigned i = 0; i < 8u; ++i) {
        h = (h ^ ((seed >> (8u * i)) & 0xffu)) * 0x100000001b3ULL;
    }
    for (unsigned half = 0; half < 2u; ++half) {
        for (unsigned k = 0; kLabel[k]; ++k) {
            h = (h ^ (uint8_t)kLabel[k]) * 0x100000001b3ULL;
        }
        h = (h ^ (uint64_t)half) * 0x100000001b3ULL;
        for (unsigned i = 0; i < 8u; ++i) {
            u[half * 8u + i] = (uint8_t)(h >> (8u * i));
        }
    }
    u[6] = (uint8_t)((u[6] & 0x0fu) | 0x50u);
    u[8] = (uint8_t)((u[8] & 0x3fu) | 0x80u);
    unsigned pos = 0u;
    for (unsigned i = 0; i < 16u; ++i) {
        out[pos++] = kHex[(u[i] >> 4) & 0x0fu];
        out[pos++] = kHex[u[i] & 0x0fu];
        if (kDashAfter[i]) out[pos++] = '-';
    }
    out[pos] = '\0';
}

#ifdef __cplusplus
}
#endif

#endif
