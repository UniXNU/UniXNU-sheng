// SPDX-License-Identifier: BSD-2-Clause-Patent
// sheng's wake sources for platform sleep (boot-arg platform-sleep=1; drivers/ArmCpu/ArmCpuSleep.h), the logic ShengSleep.cpp and
// ButtonProbe.cpp apply while the boot core waits alone with interrupts masked:
// - the lid: the hall sensor on TLMM GPIO 171 (active low: 0 closed), on the TLMM summary interrupt, SPI 208 (INTID 240). Asleep, every
//   other pin that interrupts the application processor has its INTR_CFG enable off, so that only the lid can raise the summary. When
//   the lid was closed as the sleep began (or is closed when the wait is prepared), the lid pin is level high while asleep: a lid opened
//   before the wait started keeps the interrupt pending, so the wait ends at once.
// - the power key: PMK8550 PON interrupt bit 7, on the SPMI arbiter's interrupt (PDC pin 1, SPI 481, INTID 513). Pressed in its
//   real-time status or in its latched status (a short press may be over before the check runs).
// The press that woke the system and its release are not reported to macOS. Host-tested by tests/sheng_sleep_host.c.
#ifndef SHENG_SLEEP_H
#define SHENG_SLEEP_H
#include <stdint.h>

#define SHENG_SLEEP_GPIO_COUNT 210u
#define SHENG_SLEEP_LID_GPIO 171u
// gpio-reserved-ranges = <36 4> (sm8550-xiaomi-sheng.dts): secure pins, where any access aborts.
#define SHENG_SLEEP_RESERVED_FIRST 36u
#define SHENG_SLEEP_RESERVED_COUNT 4u
#define SHENG_SLEEP_LID_INTID (32u + 208u)
#define SHENG_SLEEP_POWER_INTID (32u + 481u)
// INTR_CFG: bit 0 enable, 1 polarity, 3:2 detection (0 level, 1 rising, 2 falling, 3 both); bit 4 raw status and 7:5 target untouched.
#define SHENG_SLEEP_INTR_ENABLE 1u
#define SHENG_SLEEP_INTR_POLARITY (1u << 1)
#define SHENG_SLEEP_INTR_DETECTION (3u << 2)
// INTR_CFG bits 7:5, the processor the pin interrupts: 3 the application processor (KeyboardProbe.cpp sets it so).
#define SHENG_SLEEP_INTR_TARGET(cfg) (((cfg) >> 5) & 7u)
#define SHENG_SLEEP_TARGET_AP 3u
#define SHENG_SLEEP_POWER_BIT 0x80u
// armcpu_sleep_stats.last_reason (ArmCpuSleep.h: ArmcpuWakeSource, ArmcpuWakeTimer, ArmcpuWakeStorm).
#define SHENG_SLEEP_ARMCPU_SOURCE 1u
#define SHENG_SLEEP_ARMCPU_TIMER 2u
#define SHENG_SLEEP_ARMCPU_STORM 3u

enum sheng_wake_source {ShengWakeNone, ShengWakeLid, ShengWakePower};

static inline int sheng_sleep_pin_usable(uint32_t gpio)
{
    return gpio < SHENG_SLEEP_GPIO_COUNT &&
           !(gpio >= SHENG_SLEEP_RESERVED_FIRST && gpio < SHENG_SLEEP_RESERVED_FIRST + SHENG_SLEEP_RESERVED_COUNT);
}

// The INTR_CFG values while asleep: the enable off on every pin that interrupts the application processor, except the lid's, which is
// left as it is (sheng_sleep_lid_cfg sets it). Pins routed to another processor are that processor's and stay as they are.
static inline void sheng_sleep_tlmm_keep(const uint32_t cfg[SHENG_SLEEP_GPIO_COUNT], uint32_t out[SHENG_SLEEP_GPIO_COUNT])
{
    for (uint32_t i = 0; i < SHENG_SLEEP_GPIO_COUNT; ++i) {
        const int ours = i != SHENG_SLEEP_LID_GPIO && SHENG_SLEEP_INTR_TARGET(cfg[i]) == SHENG_SLEEP_TARGET_AP;
        out[i] = ours ? cfg[i] & ~SHENG_SLEEP_INTR_ENABLE : cfg[i];
    }
}

// Clear the lid pin's latched status before every sleep wait.
static inline int sheng_sleep_clear_lid_status(int closed) {(void)closed; return 1;}

// The lid pin's INTR_CFG while asleep: level high and enabled when the lid was closed as the sleep began, else unchanged.
static inline uint32_t sheng_sleep_lid_cfg(uint32_t cfg, int closed_when_sleep_began)
{
    if (!closed_when_sleep_began) return cfg;
    return (cfg & ~SHENG_SLEEP_INTR_DETECTION) | SHENG_SLEEP_INTR_POLARITY | SHENG_SLEEP_INTR_ENABLE;
}

// The lid pin's IO register: bit 0 the level, high when open.
static inline int sheng_sleep_lid_wakes(uint32_t lid_io) {return (lid_io & 1u) != 0;}

static inline int sheng_sleep_power_wakes(uint8_t rt_sts, uint32_t latched)
{
    return ((rt_sts | latched) & SHENG_SLEEP_POWER_BIT) != 0;
}

// The power state the buttons thread reports. While *pending (the press woke the system), the press and its release are dropped; the
// first look at a released key ends it.
static inline int sheng_sleep_swallow(int *pending, int pressed)
{
    if (!*pending) return pressed;
    if (!pressed) *pending = 0;
    return 0;
}

// For the wake log line: a source the board accepted, else the wake-after timer, a storm (a line kept firing and nothing was left to
// wake the system), or nothing (a sleep that did not wait).
static inline const char *sheng_sleep_woke_by(uint32_t armcpu_reason, int source)
{
    if (source == ShengWakeLid) return "lid";
    if (source == ShengWakePower) return "power";
    if (armcpu_reason == SHENG_SLEEP_ARMCPU_TIMER) return "timer";
    return armcpu_reason == SHENG_SLEEP_ARMCPU_STORM ? "storm" : "nothing";
}

// Generation-scoped pending lid-open wake intent recorded while sheng_system_sleeping stays 1 (PM-owned).
static inline uint32_t sheng_sleep_gen_next(uint32_t current)
{
    const uint32_t next = current + 1u;
    return next == 0u ? 1u : next;
}

static inline uint32_t sheng_sleep_lid_intent_next(
    uint32_t active_sleep_gen,
    uint32_t current_intent_gen,
    int lid_closed,
    int wake_on_clamshell)
{
    if (lid_closed) return 0u;
    if (active_sleep_gen == 0u || !wake_on_clamshell) return current_intent_gen;
    return active_sleep_gen;
}

// Packed 64-bit sleep-generation state so (active_sleep_gen, pending_intent_gen) update atomically:
// upper 32 bits hold active_sleep_gen (0 while awake), lower 32 bits hold pending_intent_gen.
static inline uint64_t sheng_sleep_state_pack(uint32_t active_sleep_gen, uint32_t pending_intent_gen)
{
    return ((uint64_t)active_sleep_gen << 32) | (uint64_t)pending_intent_gen;
}

static inline uint32_t sheng_sleep_state_active(uint64_t state)
{
    return (uint32_t)(state >> 32);
}

static inline uint32_t sheng_sleep_state_intent(uint64_t state)
{
    return (uint32_t)(state & 0xffffffffu);
}

static inline uint64_t sheng_sleep_state_after_lid(uint64_t state, int lid_closed, int wake_on_clamshell)
{
    const uint32_t active = sheng_sleep_state_active(state);
    const uint32_t intent = sheng_sleep_lid_intent_next(
        active, sheng_sleep_state_intent(state), lid_closed, wake_on_clamshell);
    return sheng_sleep_state_pack(active, intent);
}

// Reconcile pending wake intent when WillNotSleep or HasPoweredOn arrives.
// Returns 1 if this wake transition matches a live pending lid-open intent with the lid still open,
// discarding stale intents from superseded sleep generations.
static inline int sheng_sleep_reconcile_wake_intent(
    uint32_t active_sleep_gen,
    uint32_t pending_intent_gen,
    int lid_closed)
{
    if (lid_closed) return 0;
    return (active_sleep_gen != 0u && pending_intent_gen == active_sleep_gen) ? 1 : 0;
}

// Revalidate live lid state and WakeOnClamshell policy before requesting user activity on wake.
static inline int sheng_sleep_should_request_user_active(
    int wake_source,
    int matched_intent,
    int lid_closed,
    int wake_on_clamshell)
{
    if (wake_source == ShengWakePower) return 1;
    if (wake_source == ShengWakeLid || matched_intent) {
        return (!lid_closed && wake_on_clamshell) ? 1 : 0;
    }
    return 0;
}

// Constants matching ShengBattmgr.h (verified by static_assert in ShengBattery.cpp).
#define SHENG_SLEEP_PWR_SAME         0
#define SHENG_SLEEP_PWR_CONNECTED    1
#define SHENG_SLEEP_PWR_DISCONNECTED 2

// Suppress spurious empty-port USB/UCSI power-change wake requests during system sleep
// (clean-room SM8550 analog of empty Type-C DRP role toggling).
// - Awake: never suppress; clear any deferred attach marker.
// - Sleeping + BmPowerConnected (1) with empty UCSI port (ucsi_disconnected=1): suppress
//   immediately and record *suppressed_attach_io = 1 so a subsequent UCSI attach confirmation
//   (handling battmgr-before-UCSI lag) can still replay VBUS/AC/wake if a real cable attached.
// - Sleeping + BmPowerDisconnected (2): suppress if closing a previously suppressed empty-port
//   attach glitch (*suppressed_attach_io != 0) or if !wake_on_ac; preserve a genuine physical
//   unplug wake when wake_on_ac=1 (where UCSI naturally reads disconnected).
static inline int sheng_sleep_should_suppress_usb_wake(
    int power_change,
    int system_sleeping,
    int ucsi_disconnected,
    int wake_on_ac,
    int *suppressed_attach_io)
{
    if (!system_sleeping) {
        if (suppressed_attach_io) *suppressed_attach_io = 0;
        return 0;
    }
    if (power_change == SHENG_SLEEP_PWR_CONNECTED) {
        if (ucsi_disconnected) {
            // Always record glitch/pending attach even if wake_on_ac==0 now, so a matching
            // phantom DISCONNECTED edge is still suppressed if wake_on_ac flips mid-sleep.
            if (suppressed_attach_io) *suppressed_attach_io = 1;
            return 1;
        }
        if (suppressed_attach_io) *suppressed_attach_io = 0;
        return !wake_on_ac ? 1 : 0;
    }
    if (power_change == SHENG_SLEEP_PWR_DISCONNECTED) {
        const int was_glitch = (suppressed_attach_io && *suppressed_attach_io) ? 1 : 0;
        if (suppressed_attach_io) *suppressed_attach_io = 0;
        if (was_glitch || !wake_on_ac) return 1;
        return 0;
    }
    return 0;
}

// Recover a genuine physical plug-in whose battmgr notification arrived ahead of UCSI:
// returns 1 once when UCSI confirms bit 19 == 1 while still sleeping and battmgr sees external power.
// Caller replays AC/VBUS/thermal state unconditionally on return 1, and gates requestUserActive on wake_on_ac.
static inline int sheng_sleep_ucsi_confirm_deferred_attach(
    int *suppressed_attach_io,
    int system_sleeping,
    int last_external,
    int ucsi_connected)
{
    if (!suppressed_attach_io || !*suppressed_attach_io) return 0;
    if (!system_sleeping || last_external != 1) {
        *suppressed_attach_io = 0;
        return 0;
    }
    if (!ucsi_connected) return 0;
    *suppressed_attach_io = 0;
    return 1;
}

static inline int sheng_sleep_ucsi_confirm_deferred_wake(
    int *suppressed_attach_io,
    int system_sleeping,
    int last_external,
    int ucsi_connected,
    int wake_on_ac)
{
    return sheng_sleep_ucsi_confirm_deferred_attach(
               suppressed_attach_io, system_sleeping, last_external, ucsi_connected) &&
           wake_on_ac ? 1 : 0;
}

// SM8550 VideoProbe MM1 BCM TCS command encoding (mainline Linux bcm-voter.c / tcs.h):
// Active enable: commit=1 (bit 30), valid=1 (bit 29), enable_mask=1 -> 0x60000001u.
// Sleep zero-vote: commit=1 (bit 30), valid=0 (bit 29 MUST be 0), vote=0 -> 0x40000000u.
static inline uint32_t sheng_video_mm1_bcm_cmd(int enable)
{
    return enable ? ((1u << 30) | (1u << 29) | 1u) : (1u << 30);
}

// Quiesce bitmask recorded into sheng_sleep_quiesce_mask on kIOMessageSystemWillSleep.
// SHENG_SLEEP_Q_VIDEO, SHENG_SLEEP_Q_ALS, and SHENG_SLEEP_Q_USB reflect confirmed quiesce
// return > 0; legacy void board hooks (AUDIO..DISPLAY) record that the hook was invoked.
#define SHENG_SLEEP_Q_AUDIO   (1u << 0)
#define SHENG_SLEEP_Q_BT      (1u << 1)
#define SHENG_SLEEP_Q_GPU     (1u << 2)
#define SHENG_SLEEP_Q_CPUFREQ (1u << 3)
#define SHENG_SLEEP_Q_AWDL    (1u << 4)
#define SHENG_SLEEP_Q_WIFI    (1u << 5)
#define SHENG_SLEEP_Q_DP      (1u << 6)
#define SHENG_SLEEP_Q_DISPLAY (1u << 7)
#define SHENG_SLEEP_Q_VIDEO   (1u << 8)
#define SHENG_SLEEP_Q_ALS     (1u << 9)
#define SHENG_SLEEP_Q_USB     (1u << 10)

// Decide whether prepare() must keep the lid armed level-high and preserve pending lid status.
static inline int sheng_sleep_pending_open_wake(
    uint32_t active_sleep_gen,
    uint32_t pending_intent_gen,
    int lid_closed,
    int wake_on_clamshell)
{
    return (wake_on_clamshell && active_sleep_gen != 0u &&
            pending_intent_gen == active_sleep_gen && !lid_closed) ? 1 : 0;
}

#endif
