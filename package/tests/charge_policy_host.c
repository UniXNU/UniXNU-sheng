/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host unit & multi-threaded seqlock stress suite for ShengChargePolicy.h. */
#include "../ShengChargePolicy.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned g_checks;
#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, __LINE__, (msg)); \
        exit(1); \
    } \
    ++g_checks; \
} while (0)

static void test_modes_and_ucsi_settle(void) {
    CHECK(sheng_charge_mode_valid(0) && sheng_charge_mode_valid(1) && sheng_charge_mode_valid(2), "valid modes 0..2");
    CHECK(!sheng_charge_mode_valid(-1) && !sheng_charge_mode_valid(3), "invalid modes rejected");
    CHECK(sheng_charge_clamp_mode(-4) == SHENG_CHARGE_AUTH_OFF, "negative clamps to off");
    CHECK(sheng_charge_clamp_mode(0) == SHENG_CHARGE_AUTH_OFF, "0 clamps to off");
    CHECK(sheng_charge_clamp_mode(1) == SHENG_CHARGE_AUTH_AUTO, "1 clamps to auto");
    CHECK(sheng_charge_clamp_mode(2) == SHENG_CHARGE_AUTH_STRICT_DRP, "2 clamps to strict");
    CHECK(sheng_charge_clamp_mode(9) == SHENG_CHARGE_AUTH_AUTO, ">2 clamps to auto");
    CHECK(strcmp(sheng_charge_mode_name(0), "off") == 0, "mode name off");
    CHECK(strcmp(sheng_charge_mode_name(1), "auto") == 0, "mode name auto");
    CHECK(strcmp(sheng_charge_mode_name(2), "strict") == 0, "mode name strict");
    CHECK(strcmp(sheng_charge_state_name(0), "idle") == 0, "state 0 idle");
    CHECK(strcmp(sheng_charge_state_name(16), "done") == 0, "state 16 done");
    CHECK(strcmp(sheng_charge_state_name(17), "failed") == 0, "state 17 failed");
    CHECK(strcmp(sheng_charge_state_name(99), "unknown") == 0, "state OOB unknown");

    /* Default boot UCSI settle plan (no explicit ucsi-delay). */
    ShengChargeUcsiPlan plan;
    sheng_charge_ucsi_plan_init(&plan, 0, 0);
    CHECK(plan.timer_ms == SHENG_CHARGE_UCSI_DEFAULT_SETTLE_MS && plan.release_on_cycle == 1 && !plan.explicit_arg,
          "default UCSI plan 1500 ms + release_on_cycle");
    CHECK(sheng_charge_ucsi_remaining_ms(&plan, 0, 1000, 1090) == 1410u, "before cycle done waits up to 1500 ms");
    CHECK(sheng_charge_ucsi_remaining_ms(&plan, 1, 1000, 1090) == 160u, "cycle done at 90 ms waits remaining 160 ms to 250 ms floor");
    CHECK(sheng_charge_ucsi_remaining_ms(&plan, 1, 1000, 1250) == 0u, "cycle done at 250 ms releases UCSI immediately");
    CHECK(sheng_charge_ucsi_remaining_ms(&plan, 0, 1000, 2500) == 0u, "1500 ms fallback releases UCSI without cycle done");
    CHECK(sheng_charge_ucsi_remaining_ms(&plan, 0, 1000, 900) == 1500u, "clock skew safe without underflow");

    /* Explicit ucsi-delay=0 immediate start. */
    sheng_charge_ucsi_plan_init(&plan, 1, 0);
    CHECK(plan.timer_ms == 0u && plan.release_on_cycle == 0 && plan.explicit_arg == 1, "explicit ucsi-delay=0");
    CHECK(sheng_charge_ucsi_remaining_ms(&plan, 0, 1000, 1000) == 0u, "explicit 0 immediate");

    /* Explicit ucsi-delay=5 diagnostic hold ignores early cycle done. */
    sheng_charge_ucsi_plan_init(&plan, 1, 5);
    CHECK(plan.timer_ms == 5000u && plan.release_on_cycle == 0, "explicit ucsi-delay=5");
    CHECK(sheng_charge_ucsi_remaining_ms(&plan, 1, 1000, 1300) == 4700u, "explicit delay holds despite cycle done");
    CHECK(sheng_charge_ucsi_remaining_ms(&plan, 1, 1000, 6000) == 0u, "explicit delay expires at 5000 ms");

    /* Explicit >600s clamps cleanly. */
    sheng_charge_ucsi_plan_init(&plan, 1, 9999);
    CHECK(plan.timer_ms == 600000u, "explicit >600s clamps to 600s");
}

static void test_boot_handoff_and_source_fusion(void) {
    const uint32_t kConnSinkPd = (1u << 19) | (3u << 16);
    const uint32_t kConnSinkDefault = (1u << 19) | (1u << 16);
    const uint32_t kConnOtgSource = (1u << 19) | (1u << 20) | (1u << 16);

    /* Boot handoff: !cable_known -> true preserves already-active boot-cable auth. */
    CHECK(sheng_charge_ucsi_should_reconnect(0, 0, 1, kConnSinkPd, 1) == 0,
          "first UCSI read preserves active boot-cable PD auth");
    CHECK(sheng_charge_ucsi_should_reconnect(0, 0, 1, kConnSinkDefault, 1) == 0,
          "first UCSI read preserves active Xiaomi 6A A-to-C auth");
    CHECK(sheng_charge_ucsi_should_reconnect(0, 0, 1, kConnOtgSource, 1) == 1,
          "first UCSI read reconnects on OTG VBUS source");
    CHECK(sheng_charge_ucsi_should_reconnect(0, 0, 1, 0, 1) == 1,
          "first UCSI read reconnects when disconnected");
    CHECK(sheng_charge_ucsi_should_reconnect(0, 0, 1, kConnSinkPd, 0) == 1,
          "first UCSI read initializes when auth was idle");
    CHECK(sheng_charge_ucsi_should_reconnect(1, 1, 1, kConnSinkPd, 1) == 0,
          "same generation does not reconnect");
    CHECK(sheng_charge_ucsi_should_reconnect(1, 1, 2, kConnSinkPd, 1) == 1,
          "new generation reconnects for PD-to-PD swap");

    ShengChargeSourceDecision d;

    /* 1. Xiaomi 120W 6A USB-A-to-C cable: UCSI non-PD opmode, ADSP BmRealType=8 (PD_PPS). */
    sheng_charge_resolve_source(1, kConnSinkDefault, 0, 1, 1, 1, 2, 1, 2, 1, 8, 0, &d);
    CHECK(d.online == 1 && d.usb_type == 8 && d.bm_pd_type == 8,
          "Xiaomi 6A A-to-C cable preserves PD_PPS (8)");

    /* 2. C-to-C PD charger transient UCSI PWR_OPMODE dip while auth is already running and battmgr knows PD. */
    sheng_charge_resolve_source(1, kConnSinkDefault, 0, 1, 1, 1, 8, 1, 1, 1, 8, 1, &d);
    CHECK(d.online == 1 && d.usb_type == 8, "transient UCSI opmode dip preserves BmUsbAdapter=8");

    /* 3. C-to-C PD charger transient UCSI dip before battmgr finishes first type read. */
    sheng_charge_resolve_source(1, kConnSinkDefault, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, &d);
    CHECK(d.online == 1 && d.usb_type == 6, "transient UCSI dip before battmgr type holds PD=6");

    /* 4. Standard C-to-C PD charger discovered by UCSI before battmgr cycle finishes. */
    sheng_charge_resolve_source(1, kConnSinkPd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, &d);
    CHECK(d.online == 1 && d.usb_type == 6 && d.ucsi_pd_sink == 1, "UCSI PD sink starts as type 6");

    /* 5. Genuine PC USB SDP connection (UCSI non-PD + battmgr SDP=1). */
    sheng_charge_resolve_source(1, kConnSinkDefault, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, &d);
    CHECK(d.online == 1 && d.usb_type == 1, "PC SDP port resolves to non-PD type 1");

    /* 6. OTG VBUS source (tablet powering thumb drive) never triggers charger auth. */
    sheng_charge_resolve_source(1, kConnOtgSource, 0, 1, 1, 1, 8, 1, 8, 1, 8, 1, &d);
    CHECK(d.online == 0 && d.usb_type == 0 && d.ucsi_otg_source == 1, "OTG source suppresses charger auth");

    /* 7. Confirmed BmUsbOnline==0 disconnect overrides stale UCSI connected bit. */
    sheng_charge_resolve_source(1, kConnSinkPd, 1, 1, 0, 1, 8, 1, 8, 1, 8, 1, &d);
    CHECK(d.online == 0 && d.usb_type == 0, "usb_disconnected forces offline");

    /* 8. During ucsi-settle / usb=0 (ucsi_valid == 0): battmgr drives PD_PPS directly. */
    sheng_charge_resolve_source(0, 0, 0, 1, 1, 1, 5, 1, 1, 1, 8, 0, &d);
    CHECK(d.online == 1 && d.usb_type == 8, "pre-UCSI battmgr drives PD_PPS=8");
    sheng_charge_resolve_source(0, 0, 0, 1, 0, 1, 8, 1, 8, 1, 8, 0, &d);
    CHECK(d.online == 0 && d.usb_type == 0, "pre-UCSI offline stays 0");
}

static void test_diag_format_bounds(void) {
    ShengChargeDiagSnapshot s;
    memset(&s, 0, sizeof s);
    s.mode = SHENG_CHARGE_AUTH_AUTO;
    s.auth_state = 16;
    s.generation = 3;
    s.effective_online = 1;
    s.effective_type = 8;
    s.gauge_verified = 3;
    s.adapter_verified = 1;
    s.host_ready = -95;
    s.host_fallbacks = 1;
    s.discovery_waits = 4;
    s.vdm_retries = 1;
    s.ucsi_started = 1;
    s.ucsi_settle_ms = 1500;
    s.ucsi_deferrals = 1;
    s.svid = 0x2717;
    s.pdo2 = 0xc0dc213cu;
    s.adapter_id = 0x12345678;
    s.apdo_max_w = 120;
    s.power_max_w = 120;
    s.pump1_ok = 1;
    s.pump2_ok = 1;
    s.bus_mv = 17650;
    s.bus_ma_total = 6100;
    s.reads = 28;
    s.writes = 11;
    s.errors = 0;
    s.timeouts = 0;
    s.result = 0;
    s.last_result = 0;

    char full[SHENG_CHARGE_DIAG_CAP];
    const size_t flen = sheng_charge_format_diag(&s, full, sizeof full);
    CHECK(flen > 80 && flen < sizeof full && full[flen] == '\0' && strlen(full) == flen,
          "full diagnostic string formatted cleanly");
    CHECK(strstr(full, "mode=auto(1)") != NULL, "contains mode=auto(1)");
    CHECK(strstr(full, "state=done") != NULL, "contains state=done");
    CHECK(strstr(full, "src=1/8") != NULL, "contains src=1/8");
    CHECK(strstr(full, "auth=3/1") != NULL, "contains auth=3/1");
    CHECK(strstr(full, "host=-95(fb=1)") != NULL, "contains host=-95(fb=1)");
    CHECK(strstr(full, "pd=0x2717/0x12345678(pdo2=0xc0dc213c)") != NULL, "contains SVID, adapter ID, and PDO2");
    CHECK(strstr(full, "w=120/120") != NULL, "contains wattage");
    CHECK(strstr(full, "pump=1/1@17650mV/6100mA") != NULL, "contains dual charge-pump telemetry");
    /* Confirm none of the static gauge/adapter HMAC key prefixes ever appear. */
    CHECK(strstr(full, "45f0f5a0") == NULL && strstr(full, "5c4d4179") == NULL && strstr(full, "d6e97705") == NULL,
          "zero cryptographic key/seed material in diagnostic output");

    /* Exhaustive truncation guard check for every capacity 0..SHENG_CHARGE_DIAG_CAP. */
    char guard[SHENG_CHARGE_DIAG_CAP + 16];
    CHECK(sheng_charge_format_diag(&s, NULL, 16) == 0, "NULL buffer safe");
    CHECK(sheng_charge_format_diag(&s, guard, 0) == 0, "zero capacity safe");
    for (size_t cap = 1; cap <= SHENG_CHARGE_DIAG_CAP; ++cap) {
        memset(guard, 0xa5, sizeof guard);
        const size_t n = sheng_charge_format_diag(&s, guard, cap);
        CHECK(n < cap && guard[n] == '\0' && strlen(guard) == n, "NUL-terminated within capacity");
        for (size_t k = cap; k < sizeof guard; ++k) {
            CHECK((uint8_t)guard[k] == 0xa5u, "no buffer write past cap");
        }
    }
}

typedef struct {
    ShengChargeDiagSeqlock *lock;
    volatile int *done;
} ReaderCtx;

static void *seqlock_reader(void *arg) {
    ReaderCtx *ctx = (ReaderCtx *)arg;
    ShengChargeDiagSnapshot snap;
    while (!__atomic_load_n(ctx->done, __ATOMIC_ACQUIRE)) {
        const int rc = sheng_charge_seqlock_read(ctx->lock, &snap);
        if (rc > 0) {
            const uint32_t g = snap.generation;
            if (snap.reads != g * 3u ||
                snap.writes != g * 2u ||
                snap.bus_mv != (int32_t)(5000u + (g % 15000u)) ||
                snap.adapter_id != (0x27170000u ^ g) ||
                snap.mode != (g % 3u)) {
                fprintf(stderr, "FAIL: torn seqlock read gen=%u reads=%u writes=%u mv=%d id=%x mode=%u\n",
                        g, snap.reads, snap.writes, snap.bus_mv, snap.adapter_id, snap.mode);
                exit(1);
            }
        }
    }
    return NULL;
}

static void test_seqlock_concurrency(void) {
    ShengChargeDiagSeqlock lock;
    memset(&lock, 0, sizeof lock);
    ShengChargeDiagSnapshot out;
    CHECK(sheng_charge_seqlock_read(&lock, &out) == 0, "empty seqlock returns 0");

    volatile int done = 0;
    ReaderCtx ctx = {&lock, &done};
    pthread_t threads[4];
    for (unsigned i = 0; i < 4u; ++i) {
        CHECK(pthread_create(&threads[i], NULL, seqlock_reader, &ctx) == 0, "spawn reader");
    }
    for (uint32_t g = 1; g <= 8000u; ++g) {
        ShengChargeDiagSnapshot s;
        memset(&s, 0, sizeof s);
        s.generation = g;
        s.mode = g % 3u;
        s.reads = g * 3u;
        s.writes = g * 2u;
        s.bus_mv = (int32_t)(5000u + (g % 15000u));
        s.adapter_id = 0x27170000u ^ g;
        sheng_charge_seqlock_write(&lock, &s);
    }
    __atomic_store_n(&done, 1, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < 4u; ++i) {
        CHECK(pthread_join(threads[i], NULL) == 0, "join reader");
    }
    CHECK(sheng_charge_seqlock_read(&lock, &out) == 1 && out.generation == 8000u && out.reads == 24000u,
          "final seqlock snapshot intact");
}

int main(void) {
    test_modes_and_ucsi_settle();
    test_boot_handoff_and_source_fusion();
    test_diag_format_bounds();
    test_seqlock_concurrency();
    printf("PASS charge policy & seqlock: %u checks\n", g_checks);
    return 0;
}
