/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure-C11 ambient light sensor HID event helpers for macOS CoreBrightness:
 * millilux-to-lux conversion, report-interval clamping, dispatch filtering,
 * and built-in display container UUID derivation. Zero kernel dependencies;
 * host-tested by scripts/check-qsh-als-host.py. */
#ifndef SHENG_ALS_HID_CORE_H
#define SHENG_ALS_HID_CORE_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHENG_ALS_HID_USAGE_PAGE_APPLE_VENDOR  0xff00u
#define SHENG_ALS_HID_USAGE_ALS                0x0004u
#define SHENG_ALS_HID_EVENT_TYPE_ALS           12u
#define SHENG_ALS_HID_MAX_LUX                  100000u
#define SHENG_ALS_HID_DEFAULT_INTERVAL_US      250000u
#define SHENG_ALS_HID_MIN_INTERVAL_US          50000u
#define SHENG_ALS_HID_MAX_INTERVAL_US          5000000u

typedef struct {
    uint32_t report_interval_us;
    uint32_t last_lux;
    uint64_t last_dispatch_ms;
    uint8_t  has_dispatched;
} ShengAlsHidFilter;

static inline uint32_t sheng_als_mlux_to_lux(uint32_t mlux)
{
    const uint64_t rounded = ((uint64_t)mlux + 500ull) / 1000ull;
    return rounded > SHENG_ALS_HID_MAX_LUX ? SHENG_ALS_HID_MAX_LUX : (uint32_t)rounded;
}

static inline uint32_t sheng_als_clamp_report_interval_us(uint32_t us)
{
    if (us == 0u) return SHENG_ALS_HID_DEFAULT_INTERVAL_US;
    if (us < SHENG_ALS_HID_MIN_INTERVAL_US) return SHENG_ALS_HID_MIN_INTERVAL_US;
    if (us > SHENG_ALS_HID_MAX_INTERVAL_US) return SHENG_ALS_HID_MAX_INTERVAL_US;
    return us;
}

static inline void sheng_als_hid_filter_init(ShengAlsHidFilter *f, uint32_t interval_us)
{
    if (!f) return;
    f->report_interval_us = sheng_als_clamp_report_interval_us(interval_us);
    f->last_lux = 0u;
    f->last_dispatch_ms = 0u;
    f->has_dispatched = 0u;
}

static inline void sheng_als_hid_filter_set_interval(ShengAlsHidFilter *f, uint32_t interval_us)
{
    if (!f) return;
    f->report_interval_us = sheng_als_clamp_report_interval_us(interval_us);
}

/* Returns 1 when ALS HID dispatch is permitted (never while system sleep is active,
 * preventing post-WillSleep lux changes from aborting macOS sleep via HID activity). */
static inline int sheng_als_hid_should_dispatch(uint32_t system_sleeping)
{
    return system_sleeping == 0u ? 1 : 0;
}

/* Returns 1 when a HID ALS event should be dispatched to IOHIDEventService clients:
 * always on the first valid sample, whenever integer lux changes, or once per report interval. */
static inline int sheng_als_hid_filter_accept(ShengAlsHidFilter *f, uint32_t lux, uint64_t now_ms)
{
    if (!f) return 0;
    if (lux > SHENG_ALS_HID_MAX_LUX) lux = SHENG_ALS_HID_MAX_LUX;
    const uint64_t min_ms = (uint64_t)f->report_interval_us / 1000ull;
    if (!f->has_dispatched ||
        lux != f->last_lux ||
        now_ms < f->last_dispatch_ms ||
        (now_ms - f->last_dispatch_ms) >= min_ms) {
        f->has_dispatched = 1u;
        f->last_lux = lux;
        f->last_dispatch_ms = now_ms;
        return 1;
    }
    return 0;
}

/* Derives the built-in display container UUID identically to NativeLegacyDisplay::containerID
 * and NativeHidInput::publishContainerID (FNV-1a of unique-chip-id + "builtin-display-container"). */
static inline void sheng_als_format_container_uuid(uint64_t seed, char out[37])
{
    static const char label[] = "builtin-display-container";
    static const char hex[] = "0123456789ABCDEF";
    uint8_t u[16];
    uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned i = 0; i < 8u; ++i) {
        h = (h ^ ((seed >> (8u * i)) & 0xffu)) * 0x100000001b3ull;
    }
    for (unsigned half = 0; half < 2u; ++half) {
        for (unsigned k = 0; label[k]; ++k) {
            h = (h ^ (uint8_t)label[k]) * 0x100000001b3ull;
        }
        h = (h ^ (uint64_t)half) * 0x100000001b3ull;
        for (unsigned i = 0; i < 8u; ++i) {
            u[half * 8u + i] = (uint8_t)(h >> (8u * i));
        }
    }
    u[6] = (uint8_t)((u[6] & 0x0fu) | 0x50u);
    u[8] = (uint8_t)((u[8] & 0x3fu) | 0x80u);
    static const uint8_t dash_after[16] = { 0, 0, 0, 1, 0, 1, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0 };
    unsigned p = 0u;
    for (unsigned i = 0; i < 16u; ++i) {
        out[p++] = hex[(u[i] >> 4) & 0xfu];
        out[p++] = hex[u[i] & 0xfu];
        if (dash_after[i]) out[p++] = '-';
    }
    out[p] = '\0';
}

#ifdef __cplusplus
}
#endif

#endif /* SHENG_ALS_HID_CORE_H */
