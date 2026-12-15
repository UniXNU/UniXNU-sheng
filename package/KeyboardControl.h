/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Runtime backlight, indicator LED and clamshell notification helpers for the WN8030 keyboard cover.
 * Pure state transitions with no I/O or waits so host unit tests exercise the exact production rules. */
#ifndef SHENG_KEYBOARD_CONTROL_H
#define SHENG_KEYBOARD_CONTROL_H
#include <stdint.h>
#include "Wn8030.h"
#include "LidClamshell.h"

#ifdef __cplusplus
extern "C" {
#endif

/* USB HID Consumer Page (0x0C) keyboard backlight usages (HID Usage Tables 15.16). */
#define SHENG_KB_USAGE_BRIGHTNESS_UP 0x0079u
#define SHENG_KB_USAGE_BRIGHTNESS_DOWN 0x007au
#define SHENG_KB_USAGE_BRIGHTNESS_TOGGLE 0x007cu
#define SHENG_KB_BACKLIGHT_STEP 25u

struct sheng_kb_control {
    uint16_t last_consumer_usage;
};

static inline int sheng_kb_backlight_valid(int value)
{
    return value >= 0 && value <= (int)WN8030_BACKLIGHT_MAX;
}

static inline uint8_t sheng_kb_backlight_clamp(int value)
{
    if (value <= 0) return 0u;
    if (value >= (int)WN8030_BACKLIGHT_MAX) return (uint8_t)WN8030_BACKLIGHT_MAX;
    return (uint8_t)value;
}

static inline int sheng_kb_mic_mute_valid(int value)
{
    return value == 0 || value == 1;
}

static inline uint8_t sheng_kb_caps_led_byte(int input_enabled, int caps_on)
{
    return (input_enabled && caps_on) ? (uint8_t)WN8030_LED_CAPS_ON : (uint8_t)WN8030_LED_CAPS_OFF;
}

static inline uint8_t sheng_kb_mic_led_byte(int input_enabled, int mic_muted)
{
    return (input_enabled && mic_muted) ? (uint8_t)WN8030_LED_MIC_ON : (uint8_t)WN8030_LED_MIC_OFF;
}

static inline uint8_t sheng_kb_backlight_byte(int input_enabled, uint8_t level)
{
    if (!input_enabled) return 0u;
    return level > WN8030_BACKLIGHT_MAX ? (uint8_t)WN8030_BACKLIGHT_MAX : level;
}

/* Observes a 3-byte Consumer input report (0x06, lo, hi). Steps *level_io on fresh key-down of a keyboard
 * brightness usage and returns 1 when the hardware backlight command must be re-applied; unrelated usages
 * (volume, media, display brightness, speaker mute) and held repeats return 0 without modifying *level_io. */
static inline int sheng_kb_consumer_backlight(struct sheng_kb_control *ctl, const uint8_t *report,
                                              uint32_t length, uint8_t *level_io)
{
    if (!ctl || !report || !level_io || length != WN8030_CONSUMER_REPORT || report[0] != WN8030_CONSUMER_ID)
        return 0;
    const uint16_t usage = (uint16_t)report[1] | ((uint16_t)report[2] << 8);
    const uint16_t prev = ctl->last_consumer_usage;
    ctl->last_consumer_usage = usage;
    if (usage == 0u || usage == prev)
        return 0;

    const uint8_t cur = *level_io > WN8030_BACKLIGHT_MAX ? (uint8_t)WN8030_BACKLIGHT_MAX : *level_io;
    uint8_t next = cur;
    if (usage == SHENG_KB_USAGE_BRIGHTNESS_UP) {
        next = (uint8_t)(cur + SHENG_KB_BACKLIGHT_STEP > WN8030_BACKLIGHT_MAX
                             ? WN8030_BACKLIGHT_MAX
                             : cur + SHENG_KB_BACKLIGHT_STEP);
    } else if (usage == SHENG_KB_USAGE_BRIGHTNESS_DOWN) {
        next = cur < SHENG_KB_BACKLIGHT_STEP ? 0u : (uint8_t)(cur - SHENG_KB_BACKLIGHT_STEP);
    } else if (usage == SHENG_KB_USAGE_BRIGHTNESS_TOGGLE) {
        next = cur == 0u ? 33u : (cur < 66u ? 66u : (cur < 100u ? 100u : 0u));
    } else {
        return 0;
    }

    if (next == *level_io)
        return 0;
    *level_io = next;
    return 1;
}

/* True only when a lid state transition actually needs to notify IOPMrootDomain (matching lid_clamshell_step).
 * Prevents 1 Hz hall-sensor polls from calling IOService::getPMRootDomain() during steady-state touchpad movement. */
static inline int sheng_kb_clamshell_needs_pm(const struct lid_clamshell *state, int closed)
{
    if (!state) return 0;
    const int8_t now = closed ? 1 : 0;
    if (state->told == now) return 0;
    if (state->told < 0 && !closed) return 0;
    return 1;
}

#ifdef __cplusplus
}
#endif
#endif
