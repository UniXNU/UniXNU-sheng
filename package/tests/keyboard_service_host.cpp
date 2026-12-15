// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../KeyboardService.h"
#include "../KeyboardControl.h"
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <initializer_list>

static unsigned checks;
#define CHECK(x) do {if (!(x)) {std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1);} ++checks;} while (0)
struct Mock {
    uint64_t clock = 1;
    uint32_t edges = 0, reads = 0, powers = 0, applies = 0, wakes = 0, releases = 0, reloads = 0, consumedCount = 0;
    uint32_t suspends = 0, resumes = 0;
    bool on = true, readOK = true, powerOK = true, applyOK = true, recoverOK = true, resumeOK = true, flood = false;
    KeyboardService *service = nullptr;
    uint64_t now() const {return clock;}
    uint32_t irqs() const {return edges;}
    bool attached() const {return on;}
    bool read() {++reads; ++clock; if (flood) ++edges; return readOK;}
    void consumed(uint32_t seen) {consumedCount = seen;}
    bool power() {++powers; ++clock; return powerOK;}
    bool apply() {++applies; ++clock; return applyOK;}
    void wake() {++wakes; clock += 35;}
    void release() {++releases;}
    void suspend() {++suspends; ++clock;}
    bool resume() {++resumes; clock += 25; return resumeOK;}
    bool recover() {++reloads; clock += 600; if (recoverOK) service->seen = edges; return recoverOK;}
};

static void checkControlHelpers() {
    CHECK(sheng_kb_backlight_valid(0) && sheng_kb_backlight_valid(100));
    CHECK(!sheng_kb_backlight_valid(-1) && !sheng_kb_backlight_valid(101));
    CHECK(sheng_kb_backlight_clamp(-5) == 0 && sheng_kb_backlight_clamp(120) == 100 && sheng_kb_backlight_clamp(45) == 45);
    CHECK(sheng_kb_mic_mute_valid(0) && sheng_kb_mic_mute_valid(1) && !sheng_kb_mic_mute_valid(2) && !sheng_kb_mic_mute_valid(-1));

    // LED & backlight hardware command bytes respect input gating (folded/closed cover turns LEDs and backlight off).
    CHECK(sheng_kb_caps_led_byte(1, 1) == WN8030_LED_CAPS_ON);
    CHECK(sheng_kb_caps_led_byte(1, 0) == WN8030_LED_CAPS_OFF);
    CHECK(sheng_kb_caps_led_byte(0, 1) == WN8030_LED_CAPS_OFF);
    CHECK(sheng_kb_mic_led_byte(1, 1) == WN8030_LED_MIC_ON);
    CHECK(sheng_kb_mic_led_byte(1, 0) == WN8030_LED_MIC_OFF);
    CHECK(sheng_kb_mic_led_byte(0, 1) == WN8030_LED_MIC_OFF);
    CHECK(sheng_kb_backlight_byte(1, 75) == 75 && sheng_kb_backlight_byte(1, 150) == 100 && sheng_kb_backlight_byte(0, 75) == 0);

    // Consumer keyboard brightness usages (0x0079 up, 0x007a down, 0x007c cycle) step cleanly without held-repeat double-firing.
    sheng_kb_control ctl = {};
    uint8_t level = 0;
    const uint8_t up[3] = {WN8030_CONSUMER_ID, 0x79, 0x00};
    const uint8_t down[3] = {WN8030_CONSUMER_ID, 0x7a, 0x00};
    const uint8_t toggle[3] = {WN8030_CONSUMER_ID, 0x7c, 0x00};
    const uint8_t rel[3] = {WN8030_CONSUMER_ID, 0x00, 0x00};
    const uint8_t volUp[3] = {WN8030_CONSUMER_ID, 0xe9, 0x00};
    const uint8_t speakerMute[3] = {WN8030_CONSUMER_ID, 0xe2, 0x00};

    CHECK(!sheng_kb_consumer_backlight(&ctl, volUp, sizeof volUp, &level) && level == 0);
    CHECK(!sheng_kb_consumer_backlight(&ctl, speakerMute, sizeof speakerMute, &level) && level == 0);
    CHECK(!sheng_kb_consumer_backlight(&ctl, rel, sizeof rel, &level));

    for (unsigned expected : {25u, 50u, 75u, 100u}) {
        CHECK(sheng_kb_consumer_backlight(&ctl, up, sizeof up, &level) == 1 && level == expected);
        CHECK(sheng_kb_consumer_backlight(&ctl, up, sizeof up, &level) == 0 && level == expected); // held repeat suppressed
        CHECK(sheng_kb_consumer_backlight(&ctl, rel, sizeof rel, &level) == 0);
    }
    CHECK(sheng_kb_consumer_backlight(&ctl, up, sizeof up, &level) == 0 && level == 100); // saturates at 100
    CHECK(sheng_kb_consumer_backlight(&ctl, rel, sizeof rel, &level) == 0);

    CHECK(sheng_kb_consumer_backlight(&ctl, down, sizeof down, &level) == 1 && level == 75);
    CHECK(sheng_kb_consumer_backlight(&ctl, rel, sizeof rel, &level) == 0);
    level = 0;
    CHECK(sheng_kb_consumer_backlight(&ctl, down, sizeof down, &level) == 0 && level == 0); // saturates at 0
    CHECK(sheng_kb_consumer_backlight(&ctl, rel, sizeof rel, &level) == 0);

    for (unsigned expected : {33u, 66u, 100u, 0u}) {
        CHECK(sheng_kb_consumer_backlight(&ctl, toggle, sizeof toggle, &level) == 1 && level == expected);
        CHECK(sheng_kb_consumer_backlight(&ctl, rel, sizeof rel, &level) == 0);
    }

    // Clamshell root-domain lookup guard: skips 1 Hz getPMRootDomain() when open at boot or unchanged, notifies on transitions.
    lid_clamshell cs = LID_CLAMSHELL_INIT;
    CHECK(sheng_kb_clamshell_needs_pm(&cs, 0) == 0); // open at boot: root domain already assumes open
    CHECK(sheng_kb_clamshell_needs_pm(&cs, 1) == 1); // lid closes: must notify PM
    CHECK(lid_clamshell_step(&cs, true) == LidClamshellClosed);
    CHECK(sheng_kb_clamshell_needs_pm(&cs, 1) == 0); // steady closed: skip 1 Hz getPMRootDomain()
    CHECK(sheng_kb_clamshell_needs_pm(&cs, 0) == 1); // lid reopens: must notify PM
    CHECK(lid_clamshell_step(&cs, false) == LidClamshellOpened);
    CHECK(sheng_kb_clamshell_needs_pm(&cs, 0) == 0); // steady open: skip 1 Hz getPMRootDomain()
}

int main() {
    checkControlHelpers();

    KeyboardService s;
    Mock io; io.service = &s;
    s.keepalive = 12000;
    // A failed read does not consume its only edge; retry without any new interrupt succeeds.
    io.edges = 1; io.readOK = false;
    s.step(io);
    CHECK(!s.seen && io.reads == 1 && s.retryDue > io.clock && !s.recovering);
    CHECK(s.deadline(io.clock, io.edges) == s.retryDue);
    s.step(io); CHECK(io.reads == 1);
    io.clock = s.retryDue; io.readOK = true; s.step(io);
    CHECK(s.seen == 1 && io.reads == 2 && !s.retryDue && !s.readFailures);
    CHECK(s.deadline(io.clock, io.edges) > io.clock); // no expired retry deadline spinning the worker

    // An input flood yields after a bounded batch, and the due power command still runs.
    io.flood = true; ++io.edges; io.clock = s.keepalive;
    const unsigned before = io.reads; s.step(io);
    CHECK(io.reads == before + KeyboardService::drainBudget && io.powers == 1);
    CHECK(s.deadline(io.clock, io.edges) == io.clock);
    io.flood = false; s.step(io); CHECK(s.seen == io.edges);

    // A quiet but healthy controller is never reset, even across many idle intervals.
    for (unsigned i = 0; i < 100; ++i) {io.clock = s.keepalive; s.step(io); CHECK(!s.recovering && !io.reloads);}
    CHECK(io.powers == 101 && io.reads >= 100);

    // Failed keepalive: GPIO wake, bounded retries, then one reload after a delay.
    io.powerOK = false; io.clock = s.keepalive;
    s.step(io); CHECK(io.wakes == 1 && s.controlFailures == 1 && !s.recovering);
    io.clock = s.retryDue; s.step(io); CHECK(s.controlFailures == 2);
    io.clock = s.retryDue; s.step(io); CHECK(s.recovering && io.reloads == 0);
    const uint64_t firstRecovery = s.recoveryDue;
    s.step(io); CHECK(!io.reloads);
    io.clock = firstRecovery; io.recoverOK = false; s.step(io);
    CHECK(io.reloads == 1 && s.recoveryDue == io.clock + 2000 && s.recovering);
    for (unsigned i = 0; i < 6; ++i) {io.clock = s.recoveryDue; s.step(io);}
    CHECK(s.recoveryDue == io.clock + 32000); // bounded retry frequency during a persistent failure
    io.clock = s.recoveryDue; io.recoverOK = io.powerOK = true; s.step(io);
    CHECK(!s.recovering && !s.retryDue && !s.controlFailures && !s.readFailures && io.applies == 1);

    // Repeated read errors also reload, and do not pretend that the pending frame was read.
    io.readOK = false; ++io.edges;
    const uint32_t seen = s.seen;
    s.step(io); io.clock = s.retryDue; s.step(io); io.clock = s.retryDue; s.step(io);
    CHECK(s.recovering && s.seen == seen && s.readFailures == 3);
    io.readOK = true; io.clock = s.recoveryDue; s.step(io);
    CHECK(!s.recovering && s.seen == io.edges);

    // A failed state update remains due and recovers rather than silently dropping touchpad/LED configuration.
    s.statePending = true; io.applyOK = false;
    s.step(io); CHECK(s.statePending && s.controlFailures == 1);
    io.clock = s.retryDue; s.step(io); io.clock = s.retryDue; s.step(io);
    CHECK(s.recovering && s.statePending);
    io.applyOK = true; io.clock = s.recoveryDue; s.step(io); CHECK(!s.statePending && !s.recovering);

    // Controller suspend & resume: releases active input once, powers down controller, and performs zero I2C while asleep.
    io.on = true;
    const uint32_t relBefore = io.releases, readsBefore = io.reads, powersBefore = io.powers, appliesBefore = io.applies;
    s.setSuspended(true, io);
    CHECK(s.suspended && io.suspends == 1 && io.releases == relBefore + 1);
    s.setSuspended(true, io); // idempotent
    CHECK(io.suspends == 1 && io.releases == relBefore + 1);
    ++io.edges;
    io.clock += 60000;
    CHECK(s.deadline(io.clock, io.edges) == ~uint64_t(0));
    s.step(io);
    CHECK(io.reads == readsBefore && io.powers == powersBefore && io.applies == appliesBefore && !s.recovering);

    // Healthy resume: wakes controller, drains pending edge latched across sleep, polls keepalive, and re-applies LED/backlight/touchpad state.
    s.setSuspended(false, io);
    CHECK(!s.suspended && io.resumes == 1 && s.statePending && s.keepalive == io.clock);
    s.step(io);
    CHECK(s.seen == io.edges && !s.statePending && io.applies == appliesBefore + 1 && !s.recovering);

    // Resume when SRAM firmware was lost during deep sleep: schedules immediate firmware reload without waiting 36 s.
    const uint32_t reloadsBefore = io.reloads;
    s.setSuspended(true, io);
    io.resumeOK = false;
    s.setSuspended(false, io);
    CHECK(!s.suspended && s.recovering && s.recoveryDue == io.clock);
    s.step(io);
    CHECK(!s.recovering && io.reloads == reloadsBefore + 1 && !s.statePending);
    io.resumeOK = true;

    // Detached covers still get a periodic frame poll, allowing a lost attach edge to be observed without power writes.
    io.on = false; const uint32_t power = io.powers, reads = io.reads;
    io.clock = s.keepalive; s.step(io);
    CHECK(io.powers == power && io.reads == reads + 1);

    // Counter wrap remains a single pending event.
    s.seen = UINT32_MAX; io.edges = 0; s.step(io); CHECK(!s.seen && !io.consumedCount);
    std::printf("PASS keyboard service: %u checks\n", checks);
}
