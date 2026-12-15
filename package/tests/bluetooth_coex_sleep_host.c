// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of the 2.4 GHz Wi-Fi/AWDL Bluetooth coexistence & platform sleep/wake state machines (package/BluetoothCoexSleep.h).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../BluetoothCoexSleep.h"

static unsigned checks;
#define CHECK(x) do { \
    if (!(x)) { \
        fprintf(stderr, "%s:%d: FAIL %s\n", __FILE__, __LINE__, #x); \
        exit(1); \
    } \
    ++checks; \
} while (0)

int main(void)
{
    /* 1. Mode and 2.4 GHz ISM band boundary classification (2412..2484 MHz ch 1..14 vs 5/6 GHz). */
    CHECK(sheng_bt_valid_coex_mode(SHENG_BT_COEX_AUTO));
    CHECK(sheng_bt_valid_coex_mode(SHENG_BT_COEX_OFF));
    CHECK(sheng_bt_valid_coex_mode(SHENG_BT_COEX_ON));
    CHECK(!sheng_bt_valid_coex_mode(-2) && !sheng_bt_valid_coex_mode(2));

    CHECK(!sheng_bt_is_wifi_2g_mhz(0u) && !sheng_bt_is_wifi_2g_mhz(2411u));
    CHECK(sheng_bt_is_wifi_2g_mhz(2412u) && sheng_bt_is_wifi_2g_mhz(2437u) && sheng_bt_is_wifi_2g_mhz(2472u) && sheng_bt_is_wifi_2g_mhz(2484u));
    CHECK(!sheng_bt_is_wifi_2g_mhz(2485u) && !sheng_bt_is_wifi_2g_mhz(5180u) && !sheng_bt_is_wifi_2g_mhz(5745u) && !sheng_bt_is_wifi_2g_mhz(5955u));

    /* 2. Automatic coexistence activation, 5 GHz immunity, AWDL ch 6 instant trigger, and 3 s hold-off release hysteresis. */
    ShengBtCoexPolicy p;
    sheng_bt_coex_init(&p, SHENG_BT_COEX_AUTO, SHENG_BT_COEX_HOLD_NS);
    int changed = -1;

    /* Unassociated or scanning on 2.4 GHz (state < 4) must NOT clamp BLE scan. */
    CHECK(sheng_bt_coex_evaluate(&p, 0, 2u /* NW_STA_SCANNING */, 2437u, 1000000000ULL, &changed) == 0);
    CHECK(changed == 0 && p.wifi_freq_mhz == 0u && sheng_bt_coex_next_deadline(&p) == UINT64_MAX);

    /* Associated on 5 GHz (5180 MHz, NW_STA_UP = 6) without AWDL must stay unclamped. */
    CHECK(sheng_bt_coex_evaluate(&p, 0, 6u, 5180u, 2000000000ULL, &changed) == 0);
    CHECK(changed == 0 && p.wifi_freq_mhz == 5180u && p.wifi_2g_active == 0u);

    /* AirDrop / awdl0 activates social channel 6 while Wi-Fi is on 5 GHz -> instantaneous coexistence clamp! */
    CHECK(sheng_bt_coex_evaluate(&p, 1, 6u, 5180u, 3000000000ULL, &changed) == 1);
    CHECK(changed == 1 && p.activations == 1u && p.awdl_triggers == 1u && p.wifi_2g_triggers == 0u);
    /* While AWDL demand is still live, no release timer is needed yet. */
    CHECK(sheng_bt_coex_next_deadline(&p) == UINT64_MAX);

    /* Rapid AWDL channel-hop burst: ch 6 drops at t = 3.2 s, re-enters at 4.5 s, drops at 5.0 s -> ZERO thrashing! */
    CHECK(sheng_bt_coex_evaluate(&p, 0, 6u, 5180u, 3200000000ULL, &changed) == 1);
    CHECK(changed == 0 && sheng_bt_coex_next_deadline(&p) == 6000000000ULL);
    CHECK(sheng_bt_coex_evaluate(&p, 1, 6u, 5180u, 4500000000ULL, &changed) == 1);
    CHECK(changed == 0 && p.activations == 1u);   /* renewed hold_until to 7.5 s without toggling HCI 0x2041 */
    CHECK(sheng_bt_coex_evaluate(&p, 0, 6u, 5180u, 5000000000ULL, &changed) == 1);
    CHECK(changed == 0 && sheng_bt_coex_next_deadline(&p) == 7500000000ULL);

    /* At t = 7.499 s still held; at t = 7.500 s cleanly releases! */
    CHECK(sheng_bt_coex_evaluate(&p, 0, 6u, 5180u, 7499999999ULL, &changed) == 1 && changed == 0);
    CHECK(sheng_bt_coex_evaluate(&p, 0, 6u, 5180u, 7500000000ULL, &changed) == 0 && changed == 1);
    CHECK(p.deactivations == 1u && sheng_bt_coex_next_deadline(&p) == UINT64_MAX);

    /* Infrastructure Wi-Fi roams to 2.4 GHz channel 11 (2462 MHz, NW_STA_AUTH = 4) -> immediate activation. */
    CHECK(sheng_bt_coex_evaluate(&p, 0, 4u, 2462u, 10000000000ULL, &changed) == 1);
    CHECK(changed == 1 && p.activations == 2u && p.wifi_2g_triggers == 1u && p.wifi_2g_active == 1u);

    /* Manual runtime sysctl overrides: force off (0), force on (1), back to auto (-1), and invalid rejection. */
    CHECK(sheng_bt_coex_set_mode(&p, 99) == -1 && p.mode == SHENG_BT_COEX_AUTO);
    CHECK(sheng_bt_coex_set_mode(&p, SHENG_BT_COEX_OFF) == 0);
    CHECK(sheng_bt_coex_evaluate(&p, 1, 6u, 2437u, 11000000000ULL, &changed) == 0 && changed == 1);
    CHECK(sheng_bt_coex_set_mode(&p, SHENG_BT_COEX_ON) == 0);
    CHECK(sheng_bt_coex_evaluate(&p, 0, 1u, 0u, 12000000000ULL, &changed) == 1 && changed == 1);
    CHECK(sheng_bt_coex_set_mode(&p, SHENG_BT_COEX_AUTO) == 0);
    CHECK(sheng_bt_coex_evaluate(&p, 0, 1u, 0u, 13000000000ULL, &changed) == 0 && changed == 1);

    /* 3. Platform sleep quiesce, missed GPIO 79 wake recovery, and post-wake closeAt grace extension. */
    ShengBtSleepPolicy sp;
    sheng_bt_sleep_init(&sp);

    /* Powered and active (not yet gated): enter_worker asks worker to quiesce UART14 via clockVote(false). */
    CHECK(sheng_bt_sleep_enter_worker(&sp, 1, 0, 0) == 1);
    CHECK(sp.asleep == 1u && sp.sleeps == 1u);
    /* Duplicate sleep notification while asleep is idempotent. */
    CHECK(sheng_bt_sleep_enter_worker(&sp, 1, 0, 1) == 0 && sp.sleeps == 1u);
    sheng_bt_sleep_record_quiesce(&sp, 0);
    CHECK(sp.quiesced == 2u && sp.quiesce_busy == 0u);

    /* Wake when closeAt was armed at t = 10.2 s and system wakes at t = 50.0 s:
     * without grace extension, 50.0 s >= 10.2 s would accidentally powerOff() WCN7850! */
    uint64_t close_at = 10200000000ULL, health_at = 0;
    CHECK(sheng_bt_sleep_exit_worker(&sp, 1, 1 /* gated */, 50000000000ULL, &close_at, &health_at) == 1);
    CHECK(sp.asleep == 0u && sp.wakes == 1u && sp.wake_resumes == 1u && sp.close_grace_extensions == 1u);
    CHECK(close_at == 50000000000ULL + SHENG_BT_WAKE_CLOSE_GRACE_NS);
    CHECK(health_at == 51000000000ULL);

    /* Busy quiesce accounting & unpowered sleep/wake safety. */
    CHECK(sheng_bt_sleep_enter_worker(&sp, 1, 0, 0) == 1);
    sheng_bt_sleep_record_quiesce(&sp, -16 /* -EBUSY */);
    CHECK(sp.quiesce_busy == 1u);
    close_at = 0;
    CHECK(sheng_bt_sleep_exit_worker(&sp, 0 /* unpowered */, 0, 60000000000ULL, &close_at, &health_at) == 0);
    CHECK(close_at == 0u && sp.close_grace_extensions == 1u && sp.wakes == 2u);

    /* 4. Diagnostic snapshot formatting and strict buffer truncation bounds. */
    ShengBtCoexSleepSnapshot snap = {
        .mode = SHENG_BT_COEX_AUTO, .active = 1, .awdl_active = 1, .wifi_2g_active = 0, .wifi_freq_mhz = 5180,
        .activations = 3, .deactivations = 2, .coex_clamps = 9, .coex_restores = 8,
        .asleep = 0, .sleeps = 2, .wakes = 2, .quiesced = 2, .quiesce_busy = 1, .wake_resumes = 1, .close_grace_extensions = 1
    };
    char text[SHENG_BT_DIAG_TEXT];
    const size_t len = sheng_bt_coex_sleep_diag_text(&snap, text, sizeof text);
    CHECK(len > 80u && len == strlen(text));
    CHECK(strstr(text, "coex=1 mode=auto awdl=1 wifi2g=0 freq=5180 ") == text);
    CHECK(strstr(text, "clamps=9 restores=8 asleep=0 sleeps=2 wakes=2 quiesced=2 busy=1 resumes=1 grace=1") != NULL);

    for (size_t cap = 1; cap <= 48; ++cap) {
        char tiny[49];
        memset(tiny, 0xa5, sizeof tiny);
        const size_t n = sheng_bt_coex_sleep_diag_text(&snap, tiny, cap);
        CHECK(n < cap && tiny[n] == '\0' && (unsigned char)tiny[cap] == 0xa5u);
    }
    CHECK(sheng_bt_coex_sleep_diag_text(&snap, NULL, 16u) == 0u);
    CHECK(sheng_bt_coex_sleep_diag_text(&snap, text, 0u) == 0u);

    printf("PASS bluetooth_coex_sleep: %u checks\n", checks);
    return 0;
}
