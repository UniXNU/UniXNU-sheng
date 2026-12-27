// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of what macOS's power manager is told about the keyboard cover's lid (package/LidClamshell.h).
#include <stdio.h>
#include <stdlib.h>
#include "../LidClamshell.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

static void open_at_start_is_not_told(void)
{
    struct lid_clamshell s = LID_CLAMSHELL_INIT;
    CHECK(lid_clamshell_step(&s, false) == LidClamshellNone);
    CHECK(lid_clamshell_step(&s, false) == LidClamshellNone);
}

static void each_change_is_told_once(void)
{
    struct lid_clamshell s = LID_CLAMSHELL_INIT;
    CHECK(lid_clamshell_step(&s, false) == LidClamshellNone);
    CHECK(lid_clamshell_step(&s, true) == LidClamshellClosed);
    CHECK(lid_clamshell_step(&s, true) == LidClamshellNone);      // the once-a-second poll reads the same state
    CHECK(lid_clamshell_step(&s, false) == LidClamshellOpened);
    CHECK(lid_clamshell_step(&s, false) == LidClamshellNone);
    CHECK(lid_clamshell_step(&s, true) == LidClamshellClosed);    // closed again
}

static void closed_at_start_is_told(void)
{
    struct lid_clamshell s = LID_CLAMSHELL_INIT;
    CHECK(lid_clamshell_step(&s, true) == LidClamshellClosed);
    CHECK(lid_clamshell_step(&s, false) == LidClamshellOpened);
}

static void quick_bounces_alternate(void)
{
    struct lid_clamshell s = LID_CLAMSHELL_INIT;
    for (int i = 0; i < 10; ++i) {
        CHECK(lid_clamshell_step(&s, true) == LidClamshellClosed);
        CHECK(lid_clamshell_step(&s, false) == LidClamshellOpened);
    }
}

static void closed_lid_darkens_the_backlight(void)
{
    CHECK(lid_backlight_level(1500, false) == 1500);
    CHECK(lid_backlight_level(1500, true) == 0);
    CHECK(lid_backlight_level(0, false) == 0);
    CHECK(lid_backlight_level(2047, true) == 0);
}

static void backlight_dark_table(void)
{
    CHECK(!lid_backlight_dark(false, false, false));
    CHECK(lid_backlight_dark(true, false, false));
    CHECK(lid_backlight_dark(false, true, false));
    CHECK(lid_backlight_dark(true, true, false));
    CHECK(lid_backlight_dark(false, false, true));
    CHECK(lid_backlight_dark(true, false, true));
    CHECK(lid_backlight_dark(false, true, true));
    CHECK(lid_backlight_dark(true, true, true));
}

// The system going to sleep darkens the panel with the lid open too (the menu's Sleep), and waking brings the level back.
static void asleep_darkens_even_with_lid_open(void)
{
    CHECK(lid_backlight_level(1500, lid_backlight_dark(false, true, false)) == 0);
    CHECK(lid_backlight_level(1500, lid_backlight_dark(false, false, false)) == 1500);
}

// The display turned off with the lid open and the system awake (idle display sleep: pmset displaysleep without sleep) darkens the
// panel: a black screen with the backlight on still glows, and showed whatever the kernel drew into the boot framebuffer.
static void display_off_darkens_with_lid_open_and_system_awake(void)
{
    CHECK(lid_backlight_level(1390, lid_backlight_dark(false, false, true)) == 0);
    CHECK(lid_backlight_level(1390, lid_backlight_dark(false, false, false)) == 1390);
}

// The display's swaps say whether it is on (GopFramebuffer NativeLegacyDisplay::validateSwap): turning the display off, the compositor
// presents a blank frame (no surface, every layer off over black, accepted with reason 5), and while it is on it presents frames with
// a surface (reason 0). A refused swap or any other reason says nothing.
static void swaps_tell_the_display_state(void)
{
    CHECK(lid_display_from_swap(true, LID_SWAP_BLANK) == LidDisplayOff);
    CHECK(lid_display_from_swap(true, LID_SWAP_SURFACE) == LidDisplayOn);
    CHECK(LID_SWAP_SURFACE == 0u && LID_SWAP_BLANK == 5u);
    CHECK(lid_display_from_swap(false, LID_SWAP_BLANK) == LidDisplaySame);
    CHECK(lid_display_from_swap(false, LID_SWAP_SURFACE) == LidDisplaySame);
    for (unsigned reason = 1; reason < 5; ++reason) {
        CHECK(lid_display_from_swap(true, reason) == LidDisplaySame);
        CHECK(lid_display_from_swap(false, reason) == LidDisplaySame);
    }
    CHECK(lid_display_from_swap(true, 6) == LidDisplaySame);
}

// Woken, the panel stays dark until the compositor has presented frames again: lit at the wake it showed the framebuffer as the
// display pipeline found it (black, then colour bars for under a second) before the desktop.
static void woken_panel_waits_for_frames(void)
{
    CHECK(!lid_backlight_wake_ready(true, 100, 100, 0));
    CHECK(!lid_backlight_wake_ready(true, 100, 101, 50));
    CHECK(lid_backlight_wake_ready(true, 100, 102, 60));
    CHECK(lid_backlight_wake_ready(true, 100, 140, 300));
}

// No frames at all (nothing on the screen changes): lit after the timeout, never left dark.
static void woken_panel_times_out(void)
{
    CHECK(!lid_backlight_wake_ready(true, 7, 7, LID_BACKLIGHT_WAKE_TIMEOUT_MS - 1));
    CHECK(lid_backlight_wake_ready(true, 7, 7, LID_BACKLIGHT_WAKE_TIMEOUT_MS));
    CHECK(lid_backlight_wake_ready(true, 7, 8, 60000));
}

// The display's counters wrap.
static void frame_count_wraps(void)
{
    CHECK(lid_backlight_wake_ready(true, 0xffffffffu, 1u, 10));
    CHECK(!lid_backlight_wake_ready(true, 0xffffffffu, 0u, 10));
}

// Without the display's frame counts (another framebuffer): a fixed wait.
static void without_frame_counts(void)
{
    CHECK(!lid_backlight_wake_ready(false, 0, 50, LID_BACKLIGHT_WAKE_BLIND_MS - 1));
    CHECK(lid_backlight_wake_ready(false, 0, 0, LID_BACKLIGHT_WAKE_BLIND_MS));
}

static void clamshell_wake_policy_gating(void)
{
    // WakeOnClamshell=0 defers open reports while system is sleeping so IOPMrootDomain's
    // bare-open userActivityCount increment cannot promote DarkWake entry to full wake.
    CHECK(lid_clamshell_should_defer_open(false, false, true));
    CHECK(!lid_clamshell_should_defer_open(false, true, true));
    CHECK(!lid_clamshell_should_defer_open(false, false, false));
    CHECK(!lid_clamshell_should_defer_open(true, false, true));
    CHECK(!lid_clamshell_should_defer_open(true, true, true));

    // kIOPMSetValue bit is attached only when WakeOnClamshell is enabled.
    const uint32_t openMsg = 0x10u;
    const uint32_t setValue = 1u << 16;
    CHECK(lid_clamshell_open_notification(openMsg, setValue, true) == (openMsg | setValue));
    CHECK(lid_clamshell_open_notification(openMsg, setValue, false) == openMsg);
}

static void backlight_generation_wake_policy(void)
{
    // display(true) arms only when dark/waiting with lid open and neither PM-asleep nor sleeping.
    CHECK(lid_backlight_should_arm_on_display(true, false, false, false));
    CHECK(!lid_backlight_should_arm_on_display(false, false, false, false));
    CHECK(!lid_backlight_should_arm_on_display(true, true, false, false));
    CHECK(!lid_backlight_should_arm_on_display(true, false, true, false));
    CHECK(!lid_backlight_should_arm_on_display(true, false, false, true));
    CHECK(!lid_backlight_should_arm_on_display(true, true, true, true));

    // Revalidation rejects stale armSeq, mismatched wakeGen, or racing sleep/display-off/lid-close/!mmio_ready.
    CHECK(lid_backlight_can_commit_wake(5u, 5u, 2u, 2u, false, true, false, false, true));
    CHECK(!lid_backlight_can_commit_wake(5u, 6u, 2u, 2u, false, true, false, false, true));
    CHECK(!lid_backlight_can_commit_wake(5u, 5u, 2u, 3u, false, true, false, false, true));
    CHECK(!lid_backlight_can_commit_wake(5u, 5u, 2u, 2u, true, true, false, false, true));
    CHECK(!lid_backlight_can_commit_wake(5u, 5u, 2u, 2u, false, false, false, false, true));
    CHECK(!lid_backlight_can_commit_wake(5u, 5u, 2u, 2u, false, true, true, false, true));
    CHECK(!lid_backlight_can_commit_wake(5u, 5u, 2u, 2u, false, true, false, true, true));
    CHECK(!lid_backlight_can_commit_wake(5u, 5u, 2u, 2u, false, true, false, false, false));

    // Stale timer generation cancels immediately.
    CHECK(lid_backlight_wake_step(false, false, true, false, true, true, true, 2000u) == LidBacklightWakeCancel);

    // 1500 ms timeout keeps waiting while sleeping, !mmio_ready, lid closed, or display off.
    CHECK(lid_backlight_wake_step(true, false, true, true, true, false, true, 1500u) == LidBacklightWakeWait);
    CHECK(lid_backlight_wake_step(true, false, true, false, false, false, true, 1500u) == LidBacklightWakeWait);
    CHECK(lid_backlight_wake_step(true, true, true, false, true, true, true, 1500u) == LidBacklightWakeWait);
    CHECK(lid_backlight_wake_step(true, false, false, false, true, true, true, 1500u) == LidBacklightWakeWait);

    // Cycle-scoped confirmation API active: waits for confirmed presentation or 1500 ms idle fallback.
    CHECK(lid_backlight_wake_step(true, false, true, false, true, false, true, 20u) == LidBacklightWakeWait);
    CHECK(lid_backlight_wake_step(true, false, true, false, true, false, true, LID_BACKLIGHT_WAKE_TIMEOUT_MS - 1u) == LidBacklightWakeWait);
    CHECK(lid_backlight_wake_step(true, false, true, false, true, true, true, 0u) == LidBacklightWakeLight);
    CHECK(lid_backlight_wake_step(true, false, true, false, true, false, true, LID_BACKLIGHT_WAKE_TIMEOUT_MS) == LidBacklightWakeLight);

    // Without cycle-scoped confirmation API: explicit 600 ms blind fallback (never trusts raw swapstat[10], never stalls 1500 ms).
    CHECK(lid_backlight_wake_step(true, false, true, false, true, false, false, LID_BACKLIGHT_WAKE_BLIND_MS - 1u) == LidBacklightWakeWait);
    CHECK(lid_backlight_wake_step(true, false, true, false, true, false, false, LID_BACKLIGHT_WAKE_BLIND_MS) == LidBacklightWakeLight);
    CHECK(lid_backlight_wake_step(true, false, true, false, false, false, false, LID_BACKLIGHT_WAKE_BLIND_MS) == LidBacklightWakeWait);

    // Cycle-mode selection: pre-wake cycle API applies even at liveGen == 0; wake-only API requires liveGen != 0.
    CHECK(lid_backlight_select_cycle_mode(true, true, 0u));
    CHECK(lid_backlight_select_cycle_mode(true, false, 0u));
    CHECK(lid_backlight_select_cycle_mode(true, true, 3u));
    CHECK(!lid_backlight_select_cycle_mode(false, true, 0u));
    CHECK(lid_backlight_select_cycle_mode(false, true, 3u));
    CHECK(!lid_backlight_select_cycle_mode(false, false, 0u));
    CHECK(!lid_backlight_select_cycle_mode(false, false, 3u));
}

int main(void)
{
    open_at_start_is_not_told();
    each_change_is_told_once();
    closed_at_start_is_told();
    quick_bounces_alternate();
    closed_lid_darkens_the_backlight();
    backlight_dark_table();
    asleep_darkens_even_with_lid_open();
    display_off_darkens_with_lid_open_and_system_awake();
    swaps_tell_the_display_state();
    woken_panel_waits_for_frames();
    woken_panel_times_out();
    frame_count_wraps();
    without_frame_counts();
    clamshell_wake_policy_gating();
    backlight_generation_wake_policy();
    printf("checks %u\n", checks);
    return 0;
}
