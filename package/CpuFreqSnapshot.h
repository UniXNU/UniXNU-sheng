// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef SHENG_CPU_FREQ_SNAPSHOT_H
#define SHENG_CPU_FREQ_SNAPSHOT_H
#include <stddef.h>
#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

enum { SHENG_CPUFREQ_SNAPSHOT_TEXT = 2048 };
enum {
    SHENG_CPUFREQ_LUT_VERSION = 2,
    SHENG_CPUFREQ_LUT_DOMAINS = 3,
    SHENG_CPUFREQ_LUT_ENTRIES = 40,
    SHENG_CPUFREQ_LUT_FLAG_CAPTURED = 1u << 0,
    SHENG_CPUFREQ_LUT_FLAG_ENABLED = 1u << 1,
    SHENG_CPUFREQ_LUT_FLAG_DUPLICATE_FREQUENCY = 1u << 2
};
#define SHENG_CPUFREQ_LUT_NO_DUPLICATE_INDEX UINT32_C(0xffffffff)

enum {
    SHENG_CPUFREQ_PM_AUTO = 0u,
    SHENG_CPUFREQ_PM_LOW_POWER = 1u,
    SHENG_CPUFREQ_PM_HIGH_POWER = 2u,
    SHENG_CPUFREQ_HID_NONE = 0u,
    SHENG_CPUFREQ_HID_GENTLE = 1u,
    SHENG_CPUFREQ_HID_FULL = 2u,
    SHENG_CPUFREQ_L3_MIN = 0u,
    SHENG_CPUFREQ_L3_ADAPTIVE = 1u,
    SHENG_CPUFREQ_L3_MAX = 2u,
    SHENG_CPUFREQ_LPM_D1_MAX_KHZ = 1600000u,
    SHENG_CPUFREQ_LPM_D2_MAX_KHZ = 1800000u,
    SHENG_CPUFREQ_PANEL_OFF_D1_MAX_KHZ = 1400000u,
    SHENG_CPUFREQ_PANEL_OFF_D2_MAX_KHZ = 1500000u,
    SHENG_CPUFREQ_LPM_HID_MAX_MS = 200u,
    SHENG_CPUFREQ_LPM_HID_PCT = 60u,
    SHENG_CPUFREQ_PANEL_PARK_OFF = 0u,
    SHENG_CPUFREQ_PANEL_PARK_ECORES = 1u,
    SHENG_CPUFREQ_PANEL_PARK_BOOT = 2u,
    SHENG_CPUFREQ_PANEL_PARK_MAX = 2u
};
#define SHENG_CPUFREQ_PANEL_PARK_HOLD_NS UINT64_C(1000000000)

/* Effective governor policy computed purely from (power_mode, panel_off, thermal_level) and boot defaults. */
typedef struct {
    uint32_t max_khz[3];         /* 0 = uncapped non-turbo max; otherwise domain d ceiling in kHz */
    uint8_t  thermal_pct;        /* percentage of non-turbo max allowed under thermal pressure (40..100) */
    uint8_t  allow_turbo;        /* 0 = disable turbo (l.count), 1 = allow turbo when boostAdmitted */
    uint8_t  hid_boost_mode;     /* 0 = none, 1 = gentle (60% of effMax, <=200ms), 2 = full effMax */
    uint8_t  allow_framing;      /* 0 = suppress frame floors, 1 = apply frame_pct[d] */
    uint8_t  allow_quiet_floor;  /* 0 = suppress P-domain 50% quiet floor, 1 = keep */
    uint8_t  frame_pct[3];       /* effective frame floor percentage for d0, d1, d2 */
    uint8_t  l3_mode;            /* SHENG_CPUFREQ_L3_MIN / ADAPTIVE / MAX */
    uint8_t  mem_bcm_max_tier;   /* 0 = Tier 0, 1 = Tier 1 (no ACV), 2 = Tier 2 + ACV */
    uint8_t  sched_low_power;    /* 1 = bias AMP P-cluster scheduler toward A710 before waking X3 */
    uint16_t poll_active_ms;     /* governor active window in ms */
    uint16_t poll_idle_ms;       /* governor idle window in ms */
} sheng_cpufreq_policy;

static inline uint8_t sheng_cpufreq_u8_min(uint8_t a, uint8_t b)
{
    return a < b ? a : b;
}

static inline uint32_t sheng_cpufreq_u32_cap(uint32_t cur, uint32_t cap)
{
    if (cap == 0u) return cur;
    return (cur == 0u || cap < cur) ? cap : cur;
}

static inline uint32_t sheng_cpufreq_effective_e_floor_khz(
    uint32_t base_e_floor_khz,
    uint32_t panel_off,
    uint32_t panel_off_save)
{
    return (panel_off && panel_off_save) ? 0u : base_e_floor_khz;
}

static inline uint32_t sheng_cpufreq_effective_e_floor_khz_ex(
    uint32_t base_e_floor_khz,
    uint32_t panel_off,
    uint32_t panel_off_save,
    uint32_t bright_save,
    int bright_quiet)
{
    if (panel_off && panel_off_save) return 0u;
    if (!panel_off && bright_save && bright_quiet) return 0u;
    return base_e_floor_khz;
}

/* Wave B1 bright-screen quiet tracker: enters quiet after 200 ms of light bright-screen idle
 * (max_busy_pm < 300, sum_busy_pm < 450, no HID boost, no framing, no active GPU render, gpu < 50 pm).
 * Tolerates a single-window spike (< 500 pm) without thrashing; resets immediately on HID/GPU/sustained load. */
static inline int sheng_cpufreq_bright_quiet_step(
    uint64_t *quiet_ns,
    uint8_t *burst_count,
    uint64_t dt_ns,
    uint32_t bright_save,
    uint32_t panel_off,
    uint32_t power_mode,
    int boost,
    int framing,
    int has_gpu_render,
    uint32_t gpu_busy_pm,
    uint32_t max_busy_pm,
    uint32_t sum_busy_pm)
{
    if (!quiet_ns || !burst_count) return 0;
    if (!bright_save || panel_off || power_mode != SHENG_CPUFREQ_PM_AUTO ||
        boost || framing || has_gpu_render || gpu_busy_pm >= 50u ||
        max_busy_pm >= 500u || sum_busy_pm >= 550u) {
        *quiet_ns = 0ull;
        *burst_count = 0u;
        return 0;
    }
    if (max_busy_pm >= 250u || sum_busy_pm >= 400u) {
        if (*burst_count == 0u) {
            *burst_count = 1u;
            return *quiet_ns >= 200000000ull ? 1 : 0;
        }
        *quiet_ns = 0ull;
        *burst_count = 0u;
        return 0;
    }
    *burst_count = 0u;
    if (*quiet_ns < 200000000ull) *quiet_ns += dt_ns;
    return *quiet_ns >= 200000000ull ? 1 : 0;
}

/* Under bright_save, suppress the 50% P-domain quiet_floor on light idle (busy < 150 pm) so d1
 * drops to 499 MHz and releases the shared SM8550 VDD_APC1 rail (letting d2 drop from 1708 to 595 MHz). */
static inline int sheng_cpufreq_use_p_quiet_floor(
    uint8_t allow_quiet_floor,
    uint32_t bright_save,
    int framing,
    int boost,
    int has_gpu_render,
    uint64_t domain_busy_pm,
    uint64_t quiet_ns)
{
    if (!allow_quiet_floor || quiet_ns >= 192000000ull) return 0;
    if (!bright_save) return 1;
    return (framing || boost || has_gpu_render || domain_busy_pm >= 150ull) ? 1 : 0;
}

/* Wave B1 DDR mem_bcm desktop debounce: preserves instant tier=2 + 960 ms hold during gaming/framing,
 * while requiring 2 consecutive heavy windows (>= 32 ms) to enter tier=2 on non-framing bright desktop
 * and shortening desktop release hold from 960 ms to 240 ms. */
static inline uint32_t sheng_mem_bcm_want_tier_ex(
    uint8_t *hi_streak,
    uint32_t bright_save,
    int framing,
    int has_gpu_render,
    uint64_t busy1,
    uint64_t busy2,
    uint32_t sum_busy_pm,
    uint64_t *down_hold_ns_out)
{
    const bool game = (framing != 0) || (has_gpu_render != 0);
    if (down_hold_ns_out) {
        *down_hold_ns_out = (!game && bright_save) ? 240000000ull : 960000000ull;
    }
    const bool high = (busy2 >= 700ull) || (busy1 >= 700ull) || (sum_busy_pm >= 2400u);
    const bool mid = (busy2 >= 500ull) || (busy1 >= 500ull) || (sum_busy_pm >= 1200u);
    if (game || !bright_save) {
        if (hi_streak) *hi_streak = high ? 2u : 0u;
        if (framing || high) return 2u;
        return mid ? 1u : 0u;
    }
    if (high) {
        uint8_t s = hi_streak ? *hi_streak : 0u;
        if (s < 4u) ++s;
        if (hi_streak) *hi_streak = s;
        return s >= 2u ? 2u : 1u;
    }
    if (hi_streak) *hi_streak = 0u;
    return mid ? 1u : 0u;
}

static inline sheng_cpufreq_policy sheng_cpufreq_compute_policy_ex(
    uint32_t power_mode,
    uint32_t panel_off,
    uint32_t thermal_level,
    uint32_t base_frame_e,
    uint32_t base_frame_p,
    uint32_t base_frame_prime,
    uint32_t panel_off_save)
{
    sheng_cpufreq_policy p;
    p.max_khz[0] = 0u;
    p.max_khz[1] = 0u;
    p.max_khz[2] = 0u;
    p.thermal_pct = 100u;
    p.allow_turbo = 1u;
    p.hid_boost_mode = SHENG_CPUFREQ_HID_FULL;
    p.allow_framing = 1u;
    p.allow_quiet_floor = 1u;
    p.frame_pct[0] = (uint8_t)(base_frame_e > 100u ? 100u : base_frame_e);
    p.frame_pct[1] = (uint8_t)(base_frame_p > 100u ? 100u : base_frame_p);
    p.frame_pct[2] = (uint8_t)(base_frame_prime > 100u ? 100u : base_frame_prime);
    p.l3_mode = SHENG_CPUFREQ_L3_MAX;
    p.mem_bcm_max_tier = 2u;
    p.sched_low_power = 0u;
    p.poll_active_ms = 8u;
    p.poll_idle_ms = 16u;

    if (power_mode == SHENG_CPUFREQ_PM_LOW_POWER) {
        p.max_khz[1] = SHENG_CPUFREQ_LPM_D1_MAX_KHZ;
        p.max_khz[2] = SHENG_CPUFREQ_LPM_D2_MAX_KHZ;
        p.allow_turbo = 0u;
        p.hid_boost_mode = SHENG_CPUFREQ_HID_GENTLE;
        p.frame_pct[0] = sheng_cpufreq_u8_min(p.frame_pct[0], 50u);
        p.frame_pct[1] = sheng_cpufreq_u8_min(p.frame_pct[1], 55u);
        p.frame_pct[2] = sheng_cpufreq_u8_min(p.frame_pct[2], 60u);
        p.l3_mode = SHENG_CPUFREQ_L3_ADAPTIVE;
        p.mem_bcm_max_tier = 1u;
        p.sched_low_power = 1u;
    }

    if (panel_off) {
        p.allow_turbo = 0u;
        p.hid_boost_mode = SHENG_CPUFREQ_HID_NONE;
        p.allow_framing = 0u;
        p.allow_quiet_floor = 0u;
        if (panel_off_save) {
            p.max_khz[1] = sheng_cpufreq_u32_cap(p.max_khz[1], SHENG_CPUFREQ_PANEL_OFF_D1_MAX_KHZ);
            p.max_khz[2] = sheng_cpufreq_u32_cap(p.max_khz[2], SHENG_CPUFREQ_PANEL_OFF_D2_MAX_KHZ);
            p.l3_mode = SHENG_CPUFREQ_L3_MIN;
            p.mem_bcm_max_tier = 0u;
            p.poll_active_ms = 64u;
            p.poll_idle_ms = 200u;
        } else {
            p.l3_mode = sheng_cpufreq_u8_min(p.l3_mode, SHENG_CPUFREQ_L3_ADAPTIVE);
            p.mem_bcm_max_tier = sheng_cpufreq_u8_min(p.mem_bcm_max_tier, 1u);
            p.poll_active_ms = 32u;
            p.poll_idle_ms = 50u;
        }
    }

    if (thermal_level >= 1u) {
        p.allow_turbo = 0u;
        p.l3_mode = sheng_cpufreq_u8_min(p.l3_mode, SHENG_CPUFREQ_L3_ADAPTIVE);
        p.mem_bcm_max_tier = sheng_cpufreq_u8_min(p.mem_bcm_max_tier, 1u);
        if (thermal_level == 1u) {
            p.thermal_pct = 85u;
        } else if (thermal_level == 2u) {
            p.thermal_pct = 70u;
            p.hid_boost_mode = sheng_cpufreq_u8_min(p.hid_boost_mode, SHENG_CPUFREQ_HID_GENTLE);
        } else if (thermal_level == 3u) {
            p.thermal_pct = 55u;
            p.hid_boost_mode = SHENG_CPUFREQ_HID_NONE;
            p.allow_framing = 0u;
            p.allow_quiet_floor = 0u;
            p.l3_mode = SHENG_CPUFREQ_L3_MIN;
            p.mem_bcm_max_tier = 0u;
        } else {
            p.thermal_pct = 40u;
            p.hid_boost_mode = SHENG_CPUFREQ_HID_NONE;
            p.allow_framing = 0u;
            p.allow_quiet_floor = 0u;
            p.l3_mode = SHENG_CPUFREQ_L3_MIN;
            p.mem_bcm_max_tier = 0u;
        }
    }

    return p;
}

static inline sheng_cpufreq_policy sheng_cpufreq_compute_policy(
    uint32_t power_mode,
    uint32_t panel_off,
    uint32_t thermal_level,
    uint32_t base_frame_e,
    uint32_t base_frame_p,
    uint32_t base_frame_prime)
{
    return sheng_cpufreq_compute_policy_ex(
        power_mode, panel_off, thermal_level,
        base_frame_e, base_frame_p, base_frame_prime, 1u);
}

/* Lowest safe OPP index for domain d during sleep quiesce or ceiling enforcement, respecting d0 E-floor. */
static inline unsigned sheng_cpufreq_min_safe_index(
    const uint32_t *khz,
    unsigned count,
    unsigned domain,
    uint32_t e_floor_khz)
{
    if (!count || !khz) return 0u;
    const unsigned top = count - 1u;
    if (domain == 0u && e_floor_khz > 0u && khz[top] >= 1500000u) {
        unsigned idx = 0u;
        while (idx < top && khz[idx] < e_floor_khz) ++idx;
        return idx;
    }
    return 0u;
}

/* Highest non-turbo LUT index allowed under domain kHz ceiling and thermal percentage, never violating d0 E-floor. */
static inline unsigned sheng_cpufreq_effective_max_index(
    const uint32_t *khz,
    unsigned count,
    unsigned domain,
    uint32_t max_khz,
    uint8_t thermal_pct,
    uint32_t e_floor_khz)
{
    if (!count || !khz) return 0u;
    const unsigned top = count - 1u;
    const unsigned min_idx = sheng_cpufreq_min_safe_index(khz, count, domain, e_floor_khz);
    uint32_t cap = khz[top];
    if (max_khz > 0u && max_khz < cap) cap = max_khz;
    if (thermal_pct > 0u && thermal_pct < 100u) {
        const uint32_t therm_cap = (uint32_t)((uint64_t)khz[top] * (uint64_t)thermal_pct / 100ull);
        if (therm_cap < cap) cap = therm_cap;
    }
    unsigned best = min_idx;
    for (unsigned i = min_idx; i <= top; ++i) {
        if (khz[i] <= cap) best = i;
    }
    return best;
}

/* Target L3 LUT index for the active policy and cluster load. */
static inline unsigned sheng_cpufreq_l3_target_index(
    unsigned l3_count,
    uint8_t l3_mode,
    uint32_t max_busy_pm,
    int framing)
{
    if (!l3_count) return 0u;
    const unsigned top = l3_count - 1u;
    if (l3_mode >= SHENG_CPUFREQ_L3_MAX) return top;
    if (l3_mode == SHENG_CPUFREQ_L3_MIN) return 0u;
    if (max_busy_pm >= 700u) return (top * 2u) / 3u;
    if (max_busy_pm >= 350u || framing) return top / 2u;
    return 0u;
}

/* Extended L3 target with bright-screen idle scaling (cpufreq-idle-l3-save=1):
 * holds top L3 during HID boost, framing, active GPU load (>= 50 pm), heavy CPU load (>= 500 pm),
 * or before the 200 ms idle quiet hold completes; steps down on truly quiet bright desktops while
 * allowing single-window peripheral SPI bursts (300..499 pm, gated by sheng_cpufreq_l3_idle_step). */
static inline unsigned sheng_cpufreq_l3_target_index_ex(
    unsigned l3_count,
    uint8_t l3_mode,
    uint32_t max_busy_pm,
    int framing,
    int boost,
    uint32_t gpu_busy_pm,
    int idle_l3_save,
    int idle_quiet)
{
    if (!l3_count) return 0u;
    const unsigned top = l3_count - 1u;
    if (l3_mode < SHENG_CPUFREQ_L3_MAX) {
        return sheng_cpufreq_l3_target_index(l3_count, l3_mode, max_busy_pm, framing);
    }
    if (!idle_l3_save || !idle_quiet || boost || framing ||
        gpu_busy_pm >= 50u || max_busy_pm >= 500u) {
        return top;
    }
    if (max_busy_pm < 150u && gpu_busy_pm < 30u) return 0u;
    return top / 3u;
}

typedef struct {
    uint64_t quiet_ns;
    uint8_t  burst_count;
} sheng_cpufreq_l3_idle_state;

/* 2-window SPI-burst filter for bright-screen L3 idle quiet tracking:
 * immediate reset on panel_off, non-AUTO mode, HID boost, framing, active GPU render,
 * gpu_busy_pm >= 50, max_busy_pm >= 500, or sum_busy_pm >= 600.
 * Tolerates a single-window peripheral SPI burst (300 <= max_busy_pm < 500 && sum_busy_pm < 600)
 * without resetting quiet_ns; 2 consecutive burst windows reset quiet_ns to 0. */
static inline int sheng_cpufreq_l3_idle_step(
    sheng_cpufreq_l3_idle_state *st,
    uint64_t dt_ns,
    uint32_t panel_off,
    uint32_t power_mode,
    int boost,
    int framing,
    int has_gpu_render,
    uint32_t gpu_busy_pm,
    uint32_t max_busy_pm,
    uint32_t sum_busy_pm)
{
    if (!st) return 0;
    if (panel_off || power_mode != SHENG_CPUFREQ_PM_AUTO || boost || framing ||
        has_gpu_render || gpu_busy_pm >= 50u || max_busy_pm >= 500u || sum_busy_pm >= 600u) {
        st->quiet_ns = 0ull;
        st->burst_count = 0u;
        return 0;
    }
    if (max_busy_pm >= 300u) {
        if (st->burst_count == 0u) {
            st->burst_count = 1u;
            return st->quiet_ns >= 200000000ull ? 1 : 0;
        }
        st->quiet_ns = 0ull;
        st->burst_count = 0u;
        return 0;
    }
    st->burst_count = 0u;
    if (st->quiet_ns < 200000000ull) {
        st->quiet_ns += dt_ns;
    }
    return st->quiet_ns >= 200000000ull ? 1 : 0;
}

/* Desired scheduler recommended-core mask during panel_off=1 (1.0 s debounce, instant 0 ms restore on wake). */
static inline uint32_t sheng_cpufreq_panel_off_rec_mask(
    uint32_t park_mode,
    uint32_t panel_off,
    uint64_t panel_off_quiet_ns,
    int sleeping,
    int sched_ready)
{
    if (park_mode == SHENG_CPUFREQ_PANEL_PARK_OFF || !panel_off || sleeping || !sched_ready) {
        return 0xffu;
    }
    if (panel_off_quiet_ns < SHENG_CPUFREQ_PANEL_PARK_HOLD_NS) {
        return 0xffu;
    }
    if (park_mode == SHENG_CPUFREQ_PANEL_PARK_ECORES) {
        return 0x07u;
    }
    return 0x01u;
}

// Versioned, fixed-width copy of the EPSS frequency LUT. Rows contain the exact
// 32-bit MMIO value. A captured domain always contains all 40 rows;
// duplicate_frequency_index marks the second row of the first adjacent equal-
// frequency pair as an analysis candidate, not a proven table terminator. No
// pointer or live register mapping crosses this ABI.
typedef struct {
    uint32_t flags;
    uint32_t row_count;
    uint32_t first_cpu;
    uint32_t cpu_count;
    uint64_t register_base;
    uint64_t sample_ns;
    uint32_t duplicate_frequency_index;
    uint32_t row[SHENG_CPUFREQ_LUT_ENTRIES];
} sheng_cpufreq_lut_domain;

typedef struct {
    uint32_t version;
    uint32_t byte_size;
    uint32_t domain_count;
    uint32_t entries_per_domain;
    sheng_cpufreq_lut_domain domain[SHENG_CPUFREQ_LUT_DOMAINS];
} sheng_cpufreq_lut_snapshot;

#ifdef __cplusplus
extern "C" {
#endif
// Copies a cached sample under the governor lock; formats after unlocking. No hardware or storage access.
size_t sheng_cpufreq_snapshot_text(char *out, size_t capacity);
// Copies only the cached LUT under the sampler lock. Returns 0 for a short buffer.
size_t sheng_cpufreq_lut_snapshot_copy(void *out, size_t capacity);
int sheng_cpufreq_bright_save_control(int set, int value);
int sheng_cpufreq_panel_off_park_control(int set, int value);
#ifdef __cplusplus
}
#endif
#endif
