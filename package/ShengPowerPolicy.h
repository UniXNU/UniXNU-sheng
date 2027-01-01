// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared power-policy ABI between IOPMrootDomain PM settings, root-only sysctls (BootDiagExport.c),
// and board hardware drivers (battery, backlight, buttons, sleep, CPU/GPU DVFS, audio, keyboard, LED).
// Pure inline helpers are freestanding C11/C++17 safe for host unit tests.
#ifndef SHENG_POWER_POLICY_H
#define SHENG_POWER_POLICY_H

#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __cplusplus
#define SHENG_PM_ENUM enum : uint32_t
#else
#define SHENG_PM_ENUM enum
#endif

// Effective platform power mode (kern.unixnu_power_mode).
SHENG_PM_ENUM {
    SHENG_PM_AUTO = 0u,
    SHENG_PM_LOW_POWER = 1u,
    SHENG_PM_HIGH_POWER = 2u,
};

// Bitmask of IOPMrootDomain PM settings and live AC state (sheng_pm_settings_mask).
SHENG_PM_ENUM {
    SHENG_PM_BIT_SLEEP_ON_PWR_BTN  = (1u << 0),
    SHENG_PM_BIT_WAKE_ON_CLAMSHELL = (1u << 1),
    SHENG_PM_BIT_WAKE_ON_AC        = (1u << 2),
    SHENG_PM_BIT_DISPLAY_DIM       = (1u << 3),
    SHENG_PM_BIT_SILENT_RUNNING    = (1u << 4),
    SHENG_PM_BIT_PRO_MODE          = (1u << 5),
    SHENG_PM_BIT_AC_CONNECTED      = (1u << 16),
    SHENG_PM_SETTINGS_DEFAULT      = SHENG_PM_BIT_SLEEP_ON_PWR_BTN |
                                     SHENG_PM_BIT_WAKE_ON_CLAMSHELL |
                                     SHENG_PM_BIT_WAKE_ON_AC |
                                     SHENG_PM_BIT_DISPLAY_DIM,
};

// Bounds for opt-in charge limit, keyboard backlight, front LED mode, and LPM backlight scaling.
SHENG_PM_ENUM {
    SHENG_CHARGE_LIMIT_OFF   = 0u,
    SHENG_CHARGE_LIMIT_MIN   = 60u,
    SHENG_CHARGE_LIMIT_MAX   = 95u,
    SHENG_CHARGE_LIMIT_HYST  = 2u,
    SHENG_CHARGE_HYST_DEFAULT_TARGET = 80u,
    SHENG_CHARGE_HYST_TARGET_MIN     = 65u,
    SHENG_CHARGE_HYST_DEFAULT_BAND   = 5u,
    SHENG_CHARGE_HYST_BAND_MIN       = 2u,
    SHENG_CHARGE_HYST_BAND_MAX       = 20u,
    SHENG_KB_BACKLIGHT_MAX   = 100u,
    SHENG_LED_MODE_AUTO      = 0u,
    SHENG_LED_MODE_OFF       = 1u,
    SHENG_LED_MODE_ON        = 2u,
    // KTZ8866 exponential mode: 1.003040572^(-54) ~= 0.8487 (~85% physical nits).
    // Floor matches SharkyWoA Adreno740-KMD g_PctToDbv[0] = 100 (dim-readable, never off).
    SHENG_BL_LPM_EXP_STEP    = 54u,
    SHENG_BL_MACOS_MIN_LEVEL = 100u,
};

#undef SHENG_PM_ENUM

#if defined(SHENG_POWER_POLICY_IMPL)
#define SHENG_PM_WEAK
#define SHENG_PM_PRESENT(sym) (1)
#else
#define SHENG_PM_WEAK __attribute__((weak_import))
#define SHENG_PM_PRESENT(sym) (&(sym) != 0)
#endif

// Shared atomic globals defined in ShengPowerPolicy.cpp.
extern volatile uint32_t sheng_power_mode SHENG_PM_WEAK;
extern volatile uint32_t sheng_pm_settings_mask SHENG_PM_WEAK;
extern volatile uint32_t sheng_charge_limit_pct SHENG_PM_WEAK;
extern volatile uint32_t sheng_charge_hyst_target SHENG_PM_WEAK;
extern volatile uint32_t sheng_charge_hyst_band SHENG_PM_WEAK;
extern volatile uint32_t sheng_charge_full_once SHENG_PM_WEAK;
extern volatile uint32_t sheng_charge_hyst_legacy_reqs SHENG_PM_WEAK;
extern volatile uint32_t sheng_kb_backlight_level SHENG_PM_WEAK;
extern volatile uint32_t sheng_led_mode SHENG_PM_WEAK;
// [0] stage (1 probing, 2 registered, -1 no root domain, -2 thread fail), [1] PMSetting callbacks,
// [2] userspace mode overrides, [3] AC state updates.
extern volatile int32_t sheng_power_policy_stats[4] SHENG_PM_WEAK;

// Policy controller entry point and atomic mutators (ShengPowerPolicy.cpp).
void sheng_power_policy_probe(void) SHENG_PM_WEAK;
void sheng_power_policy_set_mode(uint32_t mode, int from_userspace) SHENG_PM_WEAK;
void sheng_power_policy_set_ac(int connected) SHENG_PM_WEAK;

// Weak-import sleep quiesce and runtime actuation hooks provided by board drivers.
void sheng_cpufreq_sleep_quiesce(void) __attribute__((weak_import));
void sheng_gpu_sleep_quiesce(void) __attribute__((weak_import));
void sheng_audio_sleep_quiesce(void) __attribute__((weak_import));
void sheng_bt_sleep_quiesce(void) __attribute__((weak_import));
void sheng_backlight_policy_refresh(void) __attribute__((weak_import));
void sheng_battery_charge_limit_refresh(void) __attribute__((weak_import));
void sheng_kb_backlight_apply(uint32_t level) __attribute__((weak_import));
void sheng_led_refresh(void) __attribute__((weak_import));
void sheng_led_probe(void) __attribute__((weak_import));

// Pure policy validation and evaluation helpers (freestanding, no global state access).
static inline bool sheng_power_mode_valid(uint32_t mode)
{
    return mode <= SHENG_PM_HIGH_POWER;
}

static inline uint32_t sheng_power_setting_apply(uint32_t mask, uint32_t bit, bool enabled)
{
    return enabled ? (mask | bit) : (mask & ~bit);
}

static inline bool sheng_power_setting_enabled(uint32_t settings_mask, uint32_t bit)
{
    return (settings_mask & bit) != 0u;
}

// Effective mode: once userspace sets kern.unixnu_power_mode, that choice takes precedence;
// before any userspace override, IOPMrootDomain SilentRunning / ProMode control the mode.
static inline uint32_t sheng_power_effective_mode(uint32_t user_mode, bool user_override, uint32_t settings_mask)
{
    if (user_override) return sheng_power_mode_valid(user_mode) ? user_mode : SHENG_PM_AUTO;
    if (settings_mask & SHENG_PM_BIT_SILENT_RUNNING) return SHENG_PM_LOW_POWER;
    if (settings_mask & SHENG_PM_BIT_PRO_MODE) return SHENG_PM_HIGH_POWER;
    return SHENG_PM_AUTO;
}

static inline bool sheng_power_charge_limit_valid(uint32_t pct)
{
    return pct == SHENG_CHARGE_LIMIT_OFF || (pct >= SHENG_CHARGE_LIMIT_MIN && pct <= SHENG_CHARGE_LIMIT_MAX);
}

static inline bool sheng_power_charge_hyst_target_valid(uint32_t pct)
{
    return pct == SHENG_CHARGE_LIMIT_OFF || (pct >= SHENG_CHARGE_HYST_TARGET_MIN && pct <= SHENG_CHARGE_LIMIT_MAX);
}

static inline bool sheng_power_charge_hyst_band_valid(uint32_t band)
{
    return band >= SHENG_CHARGE_HYST_BAND_MIN && band <= SHENG_CHARGE_HYST_BAND_MAX;
}

static inline bool sheng_power_kb_backlight_valid(uint32_t level)
{
    return level <= SHENG_KB_BACKLIGHT_MAX;
}

static inline bool sheng_power_led_mode_valid(uint32_t mode)
{
    return mode <= SHENG_LED_MODE_ON;
}

static inline bool sheng_power_should_hold_power_btn(uint32_t settings_mask)
{
    return (settings_mask & SHENG_PM_BIT_SLEEP_ON_PWR_BTN) != 0u;
}

static inline uint32_t sheng_power_lid_sleep_cfg(uint32_t saved_cfg, uint32_t armed_cfg,
                                                 uint32_t intr_enable_bit, uint32_t settings_mask)
{
    return (settings_mask & SHENG_PM_BIT_WAKE_ON_CLAMSHELL) ? armed_cfg : (saved_cfg & ~intr_enable_bit);
}

// Balanced Low Power Mode backlight scaling: keeps 0 completely off, leaves Auto/HighPower unchanged,
// and in Low Power Mode scales physical output to ~85% nits monotonically without ever turning a
// non-zero level into 0. Never mutates the stored user brightness level.
static inline uint32_t sheng_backlight_lpm_scale(uint32_t level, uint32_t power_mode)
{
    if (level == 0u || power_mode != SHENG_PM_LOW_POWER) return level;
    if (level <= SHENG_BL_MACOS_MIN_LEVEL) return level;
    const uint32_t scaled = level > SHENG_BL_LPM_EXP_STEP ? (level - SHENG_BL_LPM_EXP_STEP) : SHENG_BL_MACOS_MIN_LEVEL;
    return scaled < SHENG_BL_MACOS_MIN_LEVEL ? SHENG_BL_MACOS_MIN_LEVEL : scaled;
}

// Convenience weak-safe readers for kernel drivers (only linked if called).
static inline uint32_t sheng_power_read_mode(void)
{
    return SHENG_PM_PRESENT(sheng_power_mode) ? __atomic_load_n(&sheng_power_mode, __ATOMIC_ACQUIRE) : SHENG_PM_AUTO;
}

static inline uint32_t sheng_power_read_settings(void)
{
    return SHENG_PM_PRESENT(sheng_pm_settings_mask) ? __atomic_load_n(&sheng_pm_settings_mask, __ATOMIC_ACQUIRE) : SHENG_PM_SETTINGS_DEFAULT;
}

static inline bool sheng_power_bit_enabled(uint32_t bit)
{
    return (sheng_power_read_settings() & bit) != 0u;
}

static inline uint32_t sheng_power_read_charge_limit(void)
{
    return SHENG_PM_PRESENT(sheng_charge_limit_pct) ? __atomic_load_n(&sheng_charge_limit_pct, __ATOMIC_ACQUIRE) : SHENG_CHARGE_LIMIT_OFF;
}

static inline uint32_t sheng_power_read_charge_hyst_target(void)
{
    return SHENG_PM_PRESENT(sheng_charge_hyst_target) ? __atomic_load_n(&sheng_charge_hyst_target, __ATOMIC_ACQUIRE) : SHENG_CHARGE_LIMIT_OFF;
}

static inline uint32_t sheng_power_read_charge_hyst_band(void)
{
    return SHENG_PM_PRESENT(sheng_charge_hyst_band) ? __atomic_load_n(&sheng_charge_hyst_band, __ATOMIC_ACQUIRE) : SHENG_CHARGE_HYST_DEFAULT_BAND;
}

static inline uint32_t sheng_power_read_charge_full_once(void)
{
    return SHENG_PM_PRESENT(sheng_charge_full_once) ? __atomic_load_n(&sheng_charge_full_once, __ATOMIC_ACQUIRE) : 0u;
}

static inline uint32_t sheng_power_read_kb_backlight(void)
{
    return SHENG_PM_PRESENT(sheng_kb_backlight_level) ? __atomic_load_n(&sheng_kb_backlight_level, __ATOMIC_ACQUIRE) : 0u;
}

static inline uint32_t sheng_power_read_led_mode(void)
{
    return SHENG_PM_PRESENT(sheng_led_mode) ? __atomic_load_n(&sheng_led_mode, __ATOMIC_ACQUIRE) : SHENG_LED_MODE_AUTO;
}

#undef SHENG_PM_WEAK
#undef SHENG_PM_PRESENT

#ifdef __cplusplus
}
#endif

#endif
