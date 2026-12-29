// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS's power manager follows the keyboard cover's lid (KeyboardProbe.cpp publishLid). Told that the clamshell closed, the root
// domain notifies its interest clients, and WindowServer turns the built-in display off. It also sleeps the system when sleep is allowed:
// the board's device tree sets /defaults sleep-disabled, which only platform sleep (boot-arg platform-sleep=1, ShengSleep.cpp) lifts.
// Told that it opened (as user input, which turns a dark wake full), the display comes back. Only changes are told: the hall sensor is
// also polled once a second, and the root domain takes the lid as open until told otherwise, so an open lid at start is not told.
// Host-tested by tests/lid_clamshell_host.c.
#ifndef SHENG_LID_CLAMSHELL_H
#define SHENG_LID_CLAMSHELL_H
#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

enum lid_clamshell_message {LidClamshellNone, LidClamshellClosed, LidClamshellOpened};
struct lid_clamshell {int8_t told;};   // what the power manager was last told: -1 nothing, 0 open, 1 closed
#define LID_CLAMSHELL_INIT {-1}

// The message for the lid as read now, if any.
static inline enum lid_clamshell_message lid_clamshell_step(struct lid_clamshell *s, bool closed)
{
    const int8_t now = closed ? 1 : 0;
    if (s->told == now) return LidClamshellNone;
    if (s->told < 0 && !closed) {s->told = 0; return LidClamshellNone;}
    s->told = now;
    return closed ? LidClamshellClosed : LidClamshellOpened;
}

// While the system is sleeping or entering DarkWake with WakeOnClamshell disabled, defer sending
// even bare kIOPMClamshellOpened: IOPMrootDomain::receivePowerNotification() still increments
// userActivityCount for clamshell/idle/maintenance sleeps on bare kIOPMClamshellOpened, causing
// DarkWake entry's activitySinceSleep() to promote the transition to a full wake.
static inline bool lid_clamshell_should_defer_open(bool closed, bool wake_on_clamshell, bool system_sleeping)
{
    return !closed && !wake_on_clamshell && system_sleeping;
}

// Gate kIOPMSetValue on WakeOnClamshell so state-only open notices never request a HID tickle.
static inline uint32_t lid_clamshell_open_notification(uint32_t open_msg, uint32_t set_value_bit, bool wake_on_clamshell)
{
    return wake_on_clamshell ? (open_msg | set_value_bit) : open_msg;
}

// The backlight level written to the panel (AppleARMBacklight.cpp sheng_backlight_lid): none while the lid is closed. Told the clamshell
// closed, macOS's WindowServer passes it to the framebuffer (logged "clamshell state:2 sent to IOMFB") and leaves the panel to the
// system sleep that follows on a Mac; the panel has no power switch of its own, so the backlight driver darkens it itself, with or
// without that sleep. The level the system asked for is kept and published, and comes back when the lid opens.
static inline uint32_t lid_backlight_level(uint32_t level, bool closed)
{
    return closed ? 0 : level;
}

// Whether the panel is dark: the lid closed, the system asleep (platform sleep: the panel has no power switch of its own, so its
// backlight is what goes off while the system sleeps, and stays off after the wake until lid_backlight_wake_ready), or the display
// off (WindowServer turned it off, as after the idle time of pmset displaysleep, which without a system sleep left a black screen
// lit; it stays dark after the display comes on until lid_backlight_wake_ready too).
static inline bool lid_backlight_dark(bool lid_closed, bool asleep, bool display_off) {return lid_closed || asleep || display_off;}

// Whether the display is on, as its swaps tell (LegacyDisplayProbe.cpp native_legacy_swap_validation_observed). The display's power
// state does not change when WindowServer turns it off (its IOPowerManagement CurrentPowerState stayed 1), but the compositor first
// presents a blank frame: no surface, every layer off over black, which GopFramebuffer's NativeLegacyDisplay::validateSwap accepts
// with reason 5 and fills black. While the display is on it presents frames with a surface, accepted with reason 0.
#define LID_SWAP_SURFACE 0u
#define LID_SWAP_BLANK 5u
enum lid_display_state {LidDisplaySame, LidDisplayOff, LidDisplayOn};
static inline enum lid_display_state lid_display_from_swap(bool accepted, unsigned reason)
{
    if (!accepted) return LidDisplaySame;
    return reason == LID_SWAP_BLANK ? LidDisplayOff : reason == LID_SWAP_SURFACE ? LidDisplayOn : LidDisplaySame;
}

// Woken from platform sleep, the panel stays dark until the compositor presents again. The system's has-powered-on notification comes
// before WindowServer turns the display on (about 25 ms) and before its first frames (about 0.25 s): lit then, the panel showed the
// framebuffer as the display pipeline found it, black and then colour bars for under a second. The frames are those the display shows
// (NativeLegacyDisplay native_legacy_swapstat: copies, flips and latches); LID_BACKLIGHT_WAKE_FRAMES new ones light it, and so does
// LID_BACKLIGHT_WAKE_TIMEOUT_MS without any, so that a screen with nothing to redraw is never left dark. Without those counts
// (counted false), a fixed LID_BACKLIGHT_WAKE_BLIND_MS.
#define LID_BACKLIGHT_WAKE_FRAMES 2u
#define LID_BACKLIGHT_WAKE_TIMEOUT_MS 1500u
#define LID_BACKLIGHT_WAKE_BLIND_MS 600u
static inline bool lid_backlight_wake_ready(bool counted, uint32_t frames_at_wake, uint32_t frames_now, uint64_t ms_since_wake)
{
    if (!counted) return ms_since_wake >= LID_BACKLIGHT_WAKE_BLIND_MS;
    return (uint32_t)(frames_now - frames_at_wake) >= LID_BACKLIGHT_WAKE_FRAMES || ms_since_wake >= LID_BACKLIGHT_WAKE_TIMEOUT_MS;
}

// Display-on swap intents arm the wake timer whenever dark/waiting while neither PM-asleep nor sleeping.
static inline bool lid_backlight_should_arm_on_display(bool display_off_or_waiting, bool lid_closed,
                                                       bool system_asleep, bool system_sleeping)
{
    return display_off_or_waiting && !lid_closed && !system_asleep && !system_sleeping;
}

// When the pre-wake-capable cycle API (native_legacy_display_has_confirmed_cycle_frame) is linked,
// use it unconditionally — including live_wake_gen == 0u (pre-first-system-wake). When neither
// cycle-aware confirmation symbol applies to this wake, select the conservative timed blind fallback
// rather than trusting unscoped/timeout-incremented swapstat[10] counters.
static inline bool lid_backlight_select_cycle_mode(bool has_prewake_cycle_api, bool has_wake_only_api,
                                                   uint32_t live_wake_gen)
{
    return has_prewake_cycle_api || (has_wake_only_api && live_wake_gen != 0u);
}

// Revalidate snapshot immediately before clearing gWaitingForFrame/gDisplayOff and lighting the panel,
// so a newer sleep, display-off, lid-close, or re-armed wake timer cancels any stale wakeFired().
static inline bool lid_backlight_can_commit_wake(
    uint64_t snap_arm_seq,
    uint64_t live_arm_seq,
    uint32_t armed_wake_gen,
    uint32_t live_wake_gen,
    bool lid_closed,
    bool display_on,
    bool system_asleep,
    bool system_sleeping,
    bool mmio_ready)
{
    return snap_arm_seq == live_arm_seq &&
           armed_wake_gen == live_wake_gen &&
           !lid_closed && display_on &&
           !system_asleep && !system_sleeping &&
           mmio_ready;
}

enum lid_backlight_wake_action {
    LidBacklightWakeWait = 0,
    LidBacklightWakeLight = 1,
    LidBacklightWakeCancel = 2,
};

// Generation-bound wake evaluation: requires matching wake generation, open lid, display on,
// !system_sleeping, and MMIO readiness before either a cycle-confirmed frame (with 1500 ms idle
// timeout when confirmation_api_available is true) or the conservative 600 ms blind fallback
// (when no reliable cycle-scoped confirmation API is linked) may illuminate the panel.
static inline enum lid_backlight_wake_action lid_backlight_wake_step(
    bool wake_gen_matches,
    bool lid_closed,
    bool display_on,
    bool system_sleeping,
    bool mmio_ready,
    bool has_confirmed_wake_frame,
    bool confirmation_api_available,
    uint64_t ms_since_wake)
{
    if (!wake_gen_matches) return LidBacklightWakeCancel;
    if (lid_closed || !display_on || system_sleeping || !mmio_ready) return LidBacklightWakeWait;
    if (confirmation_api_available) {
        if (has_confirmed_wake_frame) return LidBacklightWakeLight;
        return ms_since_wake >= LID_BACKLIGHT_WAKE_TIMEOUT_MS ? LidBacklightWakeLight : LidBacklightWakeWait;
    }
    return ms_since_wake >= LID_BACKLIGHT_WAKE_BLIND_MS ? LidBacklightWakeLight : LidBacklightWakeWait;
}

#endif
