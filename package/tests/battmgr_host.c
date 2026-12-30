// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of the battery manager codec, refresh cycle and power source mapping (package/ShengBattmgr.c) against a scripted firmware.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ShengBattmgr.h"
#include "../ShengPowerPolicy.h"

_Static_assert(SHENG_BATTMGR_CHARGE_LIMIT_MIN == SHENG_CHARGE_LIMIT_MIN, "charge limit min mismatch");
_Static_assert(SHENG_BATTMGR_CHARGE_LIMIT_MAX == SHENG_CHARGE_LIMIT_MAX, "charge limit max mismatch");
_Static_assert(SHENG_BATTMGR_CHARGE_LIMIT_HYST == SHENG_CHARGE_LIMIT_HYST, "charge limit hyst mismatch");
_Static_assert(BmFields <= 64, "ShengBattmgr valid mask width exceeded");

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)
static uint32_t le32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static void put32(uint8_t *p, uint32_t v) {p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);}

/* The scripted firmware: battery and USB property tables; a property marked failing answers with result 1. */
static int32_t battery[24], usb[8], board[256];
static uint32_t usb_set[8], usb_set_count, usb_set_result;
static uint32_t keyboard_set_count, keyboard_set_value, keyboard_set_result, keyboard_set_prop;
static uint32_t smart_chg_set_count, smart_chg_set_value, smart_chg_set_result;
static int smart_chg_nav_ok = 1, smart_chg_global_ok = 1;
static int smart_chg_mode_disable_clears = 1, smart_chg_zero_clears = 1;
static int32_t smart_chg_readback_val = 2;  /* Xiaomi SM8550 ADSP returns normalized status (e.g. 2), not raw written value */
static uint32_t failing_usb = 0xffffffffu;
static int board_answers;  /* 0: the firmware refuses the board properties */
static uint32_t failing_battery = 0xffffffffu;
static unsigned asked_battery[24], asked_usb[8];
static uint32_t answer(const uint8_t *request, uint8_t *out)
{
    CHECK(le32(request) == SHENG_BATTMGR_OWNER && le32(request + 4) == SHENG_BATTMGR_TYPE_REQUEST && le32(request + 12) == 0);
    const uint32_t opcode = le32(request + 8), property = le32(request + 16);
    put32(out, SHENG_BATTMGR_OWNER); put32(out + 4, SHENG_BATTMGR_TYPE_REQUEST); put32(out + 8, opcode);
    put32(out + 12, property);
    if (opcode == SHENG_BATTMGR_OP_BATTERY_GET) {
        CHECK(property < 24);
        asked_battery[property]++;
        put32(out + 16, (uint32_t)battery[property]); put32(out + 20, property == failing_battery);
    } else if (opcode == SHENG_BATTMGR_OP_BOARD_GET) {
        CHECK(property < 256);
        put32(out + 16, (uint32_t)board[property]); put32(out + 20, !board_answers);
    } else if (opcode == SHENG_BATTMGR_OP_BOARD_SET) {
        if (property == SHENG_BATTMGR_KEYBOARD_PLUGIN ||
            property == SHENG_BATTMGR_KEYBOARD_PLUGIN_OS4040 ||
            property == SHENG_BATTMGR_KEYBOARD_PLUGIN_OS1) {
            keyboard_set_prop = property;
            keyboard_set_value = le32(request + 20);
            keyboard_set_count++;
            put32(out + 16, keyboard_set_value); put32(out + 20, keyboard_set_result);
        } else {
            CHECK(property == SHENG_BATTMGR_SMART_CHG);  /* 0x2a (BmInputSuspend) must NEVER be written */
            smart_chg_set_value = le32(request + 20);
            smart_chg_set_count++;
            if (!smart_chg_set_result) {
                const uint32_t low = smart_chg_set_value & 0xffu;
                if (low == SHENG_SMART_CHG_NAV_ENABLE) {
                    if (smart_chg_nav_ok) board[SHENG_BATTMGR_SMART_CHG] = smart_chg_readback_val;
                } else if (low == SHENG_SMART_CHG_GLOBAL_ENABLE) {
                    if (smart_chg_global_ok) board[SHENG_BATTMGR_SMART_CHG] = smart_chg_readback_val;
                } else if (smart_chg_set_value == SHENG_SMART_CHG_NAV_DISABLE ||
                           smart_chg_set_value == SHENG_SMART_CHG_GLOBAL_DISABLE) {
                    if (smart_chg_mode_disable_clears) board[SHENG_BATTMGR_SMART_CHG] = 0;
                } else if (smart_chg_set_value == 0u) {
                    if (smart_chg_zero_clears) board[SHENG_BATTMGR_SMART_CHG] = 0;
                }
            }
            put32(out + 16, smart_chg_set_value); put32(out + 20, smart_chg_set_result);
        }
    } else if (opcode == SHENG_BATTMGR_OP_USB_SET) {
        CHECK(property < 8);
        usb_set[property] = le32(request + 20);
        usb_set_count++;
        if (!usb_set_result) usb[property] = (int32_t)usb_set[property];
        put32(out + 16, usb_set[property]); put32(out + 20, usb_set_result);
    } else {
        CHECK(opcode == SHENG_BATTMGR_OP_USB_GET && property < 8);
        asked_usb[property]++;
        put32(out + 16, (uint32_t)usb[property]); put32(out + 20, property == failing_usb);
    }
    return 24;
}
/* Runs a cycle to its end; returns the number of requests. */
static unsigned run_cycle(ShengBattmgr *b)
{
    uint8_t request[SHENG_BATTMGR_REQUEST_BYTES], reply[24], spare[24];
    unsigned n = 0;
    for (;;) {
        const uint32_t length = sheng_battmgr_next(b, request);
        if (!length) break;
        CHECK(length == 24);
        CHECK(sheng_battmgr_next(b, spare) == 0);  /* one in flight */
        answer(request, reply);
        const int r = sheng_battmgr_receive(b, reply, 24);
        ++n;
        if (r == BmCycleDone) break;
        CHECK(r == BmAnswer);
    }
    return n;
}

int main(void)
{
    ShengBattmgr b;
    ShengBatterySnapshot s;
    uint8_t enable[SHENG_BATTMGR_ENABLE_BYTES], reply[24], request[24];
    CHECK(sheng_battmgr_enable_request(enable) == 28);
    CHECK(le32(enable) == 32778 && le32(enable + 4) == 1 && le32(enable + 8) == 4 && le32(enable + 20) == 1 && le32(enable + 24) == 100);

    /* On battery: 87.5 %, 3.95 V, -812 mA, 29.5 C, 3200 of 8600 mAh, design 8800, 37 cycles, 6 h left, health Good, SOH 96 %. */
    battery[0] = 2; battery[1] = 1; battery[2] = 1; battery[4] = 8750; battery[5] = 96; battery[7] = 3950000; battery[9] = 812000; battery[13] = 2950;
    battery[15] = 3200000; battery[18] = 8600000; battery[17] = 8800000; battery[16] = 37; battery[21] = 6 * 3600; battery[20] = -1;
    usb[0] = 0;
    sheng_battmgr_init(&b);
    CHECK(sheng_battmgr_next(&b, request) == 0);  /* no cycle yet */
    sheng_battmgr_refresh(&b, 0);                  /* the first cycle reads the slow fields anyway */
    CHECK(run_cycle(&b) == BmFields && b.cycles_done == 1);
    CHECK((b.valid & (UINT64_C(1) << BmHealth)) && (b.valid & (UINT64_C(1) << BmSoh)));
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.present && !s.external && !s.charging && !s.fully_charged && !s.warn && !s.critical);
    CHECK(s.percent == 88 && s.charge_known && s.voltage_mv == 3950 && s.current_ma == -812 && s.temperature == 2950 && s.temperature_valid);
    CHECK(s.raw_mah == 3200 && s.full_mah == 8600 && s.design_mah == 8800 && s.cycles == 37);
    CHECK(s.time_to_empty_min == 360 && s.time_to_full_min == -1 && s.adapter_family == 0 && s.adapter_watts == 0);
    CHECK(s.health_valid && s.health == 1 && s.soh == 96 && s.max_capacity_percent == 96 && s.health_good);

    /* A plain refresh skips full, design, cycles, both cell authentications, health, SOH and thermal_level_max (8 slow fields). */
    memset(asked_battery, 0, sizeof asked_battery);
    sheng_battmgr_refresh(&b, 0);
    CHECK(run_cycle(&b) == BmFields - 8 && !asked_battery[1] && !asked_battery[5] && !asked_battery[11] && !asked_battery[16] && !asked_battery[17] && !asked_battery[18]);
    CHECK(asked_battery[13] && asked_battery[15] && asked_battery[20] && asked_battery[21] && !asked_battery[19] && !asked_battery[14]);
    sheng_battmgr_refresh(&b, 1);
    CHECK(run_cycle(&b) == BmFields && asked_battery[1] && asked_battery[5] && asked_battery[11]);

    /* On a PD charger, charging: 9 V at 2.6 A in, 23 W; then full. */
    battery[0] = 1; usb[0] = 1; usb[6] = 6; usb[1] = 9000000; usb[3] = -2600000; battery[9] = -2400000; battery[20] = 1800;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.external && s.charging && !s.fully_charged && s.current_ma == 2400 && s.time_to_full_min == 30);
    CHECK(s.adapter_family == 0xe000400au && s.adapter_mv == 9000 && s.adapter_ma == 2600 && s.adapter_watts == 23);
    battery[0] = 4; battery[4] = 10000;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.fully_charged && !s.charging && s.percent == 100);
    usb[6] = 2;  /* a dedicated charging port */
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.adapter_family == 0xe0004004u);

    /* Critical on battery at 2 %. */
    usb[0] = 0; battery[0] = 2; battery[4] = 180;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.percent == 2 && s.critical);

    /* A failing property is an error and stays invalid; the cycle goes on. */
    failing_battery = 13;
    const uint32_t errors_before = b.errors;  /* the nine fast board properties this firmware refuses count too */
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(b.errors == errors_before + 10 && s.temperature == 0 && !((b.valid >> BmTemperature) & 1));
    failing_battery = 0xffffffffu;

    /* The fixed out-of-range temperature the firmware answers without a reading is no temperature. */
    battery[13] = 2000000;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(!s.temperature_valid && s.temperature == 0);
    battery[13] = -4500;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(!s.temperature_valid);
    battery[13] = 2950;

    /* With the fuel gauges answering, the charge is their remaining over full: (1000 + 1000) / (5000 + 4800) = 20 %, whatever the
     * capacity property says; a gauge that stops answering falls back to the property. */
    board_answers = 1;
    board[0x8a] = 1000; board[0x8b] = 5000; board[0xa6] = 1000; board[0xa7] = 4800;
    battery[4] = 100;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.percent == 20 && s.charge_known && !s.critical);
    board[0xa6] = 4800;  /* rounds: 5800 * 100 / 9800 = 59.18 */
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.percent == 59);
    board[0x8a] = 5000; board[0xa6] = 4900;  /* more than full reads 100 */
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.percent == 100);
    board_answers = 0;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.percent == 1 && s.charge_known && s.critical);
    battery[4] = 180;

    /* A timeout skips the field in flight. */
    sheng_battmgr_refresh(&b, 0);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 16) == 0);
    sheng_battmgr_timeout(&b);
    CHECK(b.timeouts == 1 && !((b.valid >> BmStatus) & 1));
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 16) == 2);
    /* An answer to something else, a short one and another owner's are ignored and leave the request in flight. */
    const uint32_t ignored = b.ignored;
    answer(request, reply);
    put32(reply + 12, 9);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmIgnored);
    CHECK(sheng_battmgr_receive(&b, reply, 11) == BmIgnored);
    put32(reply, 32779);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmIgnored && b.ignored == ignored + 3);
    answer(request, reply);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
    /* A notification during the cycle runs another cycle right after it. */
    uint8_t note[16];
    put32(note, SHENG_BATTMGR_OWNER); put32(note + 4, SHENG_BATTMGR_TYPE_NOTIFY); put32(note + 8, SHENG_BATTMGR_OP_NOTIFICATION);
    put32(note + 12, 0x80);
    CHECK(sheng_battmgr_receive(&b, note, 16) == BmNotified && b.refresh_wanted);
    const uint32_t done = b.cycles_done;
    run_cycle(&b);
    CHECK(b.cycles_done == done + 1 && !b.refresh_wanted && b.cursor == 0 && !b.in_flight);
    run_cycle(&b);
    CHECK(b.cycles_done == done + 2 && sheng_battmgr_next(&b, request) == 0);
    /* With no cycle running, a notification starts one at once; the enable answer is recognized. */
    CHECK(sheng_battmgr_receive(&b, note, 16) == BmNotified && sheng_battmgr_next(&b, request) == 24);
    uint8_t enabled[24];
    memcpy(enabled, enable, 12);
    CHECK(sheng_battmgr_receive(&b, enabled, 24) == BmEnabled && b.enabled);
    /* A timeout on the last field ends the cycle. */
    sheng_battmgr_init(&b);
    sheng_battmgr_refresh(&b, 1);
    for (unsigned i = 0; i < BmFields; ++i) {CHECK(sheng_battmgr_next(&b, request) == 24); sheng_battmgr_timeout(&b);}
    CHECK(b.cycles_done == 1 && b.timeouts == BmFields && sheng_battmgr_next(&b, request) == 0);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(!s.present && !s.external && s.percent == 0 && s.time_to_empty_min == -1);

    /* Keyboard attachment precedes reads, coalesces changes and survives an in-flight older state. */
    sheng_battmgr_init(&b);
    CHECK(b.keyboard_wanted == -1 && b.keyboard_acked == -1 && b.keyboard_in_flight == -1);
    sheng_battmgr_keyboard(&b, 1);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == 0x51 && le32(request + 16) == 0xe4 && le32(request + 20) == 1);
    CHECK(sheng_battmgr_next(&b, reply) == 0);
    sheng_battmgr_keyboard(&b, 0);  /* detach before the attach reply */
    answer(request, reply);
    put32(reply + 12, 0xe3);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmIgnored && b.keyboard_in_flight == 1);
    put32(reply + 12, 0xe4);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.keyboard_acked == 1);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == 0);
    answer(request, reply);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.keyboard_acked == 0);
    run_cycle(&b); run_cycle(&b);
    CHECK(b.keyboard_sets == 2 && keyboard_set_count == 2 && !keyboard_set_value);
    sheng_battmgr_keyboard(&b, 1); sheng_battmgr_keyboard(&b, 0);  /* latest state already acknowledged */
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) != 0x51);
    sheng_battmgr_timeout(&b); run_cycle(&b); run_cycle(&b);

    /* A timed-out write may have taken effect: reverting to the previous state still needs an explicit write. */
    sheng_battmgr_init(&b); sheng_battmgr_keyboard(&b, 0);
    CHECK(sheng_battmgr_next(&b, request) == 24); answer(request, reply);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
    run_cycle(&b); run_cycle(&b);
    sheng_battmgr_keyboard(&b, 1); CHECK(sheng_battmgr_next(&b, request) == 24);
    sheng_battmgr_keyboard(&b, 0); sheng_battmgr_timeout(&b);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == 0x51 && !le32(request + 20));
    answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
    run_cycle(&b); run_cycle(&b);

    /* Timeout/error retries are bounded; reads continue and the periodic refresh retries later. */
    sheng_battmgr_init(&b); sheng_battmgr_keyboard(&b, 1);
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == 0x51);
        sheng_battmgr_timeout(&b);
    }
    CHECK(b.keyboard_tries == 3 && b.keyboard_result == -60);
    CHECK(run_cycle(&b) == BmFields && b.keyboard_acked == -1);
    keyboard_set_result = 1;
    sheng_battmgr_refresh(&b, 0);
    CHECK(run_cycle(&b) == BmFields - 8 + 3 && b.keyboard_tries == 3 && b.keyboard_result == 1);
    keyboard_set_result = 0;
    sheng_battmgr_refresh(&b, 0); run_cycle(&b); run_cycle(&b);
    CHECK(b.keyboard_acked == 1 && b.keyboard_sets == 1);
    /* Reconnection creates a fresh queue and replays the last observed physical state. */
    sheng_battmgr_init(&b); sheng_battmgr_keyboard(&b, 1);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == 0x51);
    answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
    run_cycle(&b); run_cycle(&b);

    /* Missing readings stay unknown; a transient failure preserves the last confirmed charger state. */
    sheng_battmgr_init(&b); sheng_battmgr_snapshot(&b, &s);
    CHECK(!s.external_known && !s.status_known && !s.charging);
    usb[0] = 1; usb[6] = 6; usb[7] = 6; battery[0] = 1;
    sheng_battmgr_refresh(&b, 0); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s); CHECK(s.external_known && s.status_known && s.external && s.charging);
    failing_battery = 0; failing_usb = 0;
    sheng_battmgr_refresh(&b, 0); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(!(b.valid & (1u << BmStatus)) && !(b.valid & (1u << BmUsbOnline)));
    CHECK(s.external_known && s.status_known && s.external && s.charging);
    failing_battery = failing_usb = 0xffffffffu;
    usb[0] = 0; battery[0] = 2;
    sheng_battmgr_refresh(&b, 0); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s); CHECK(s.external_known && !s.external && !s.charging);
    usb[0] = 1; battery[0] = 1;
    sheng_battmgr_refresh(&b, 0); run_cycle(&b);
    sheng_battmgr_refresh(&b, 0);
    CHECK(sheng_battmgr_next(&b, request) == 24); sheng_battmgr_timeout(&b);
    while (b.cursor != BmUsbOnline) {
        CHECK(sheng_battmgr_next(&b, request) == 24); answer(request, reply);
        CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
    }
    CHECK(sheng_battmgr_next(&b, request) == 24); sheng_battmgr_timeout(&b); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s); CHECK(s.external && s.charging);

    /* A computer's standard port (SDP) at 100 mA: after the cycle the limit goes up to 900 mA, once; the next cycle reads it back. */
    sheng_battmgr_init(&b);
    usb[0] = 1; usb[6] = 1; usb[7] = 1; usb[5] = 100000; usb_set_count = 0; usb_set_result = 0;
    sheng_battmgr_refresh(&b, 1);
    CHECK(run_cycle(&b) == BmFields && b.limit_due == 900000);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_USB_SET && le32(request + 16) == 5);
    CHECK(le32(request + 20) == 900000 && sheng_battmgr_next(&b, reply) == 0);  /* one in flight */
    answer(request, reply);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.limit_sets == 1 && !b.limit_result && b.cursor == 0);
    run_cycle(&b);
    CHECK(usb_set_count == 1 && b.value[BmUsbLimit] == 900000 && !b.limit_due);
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    CHECK(usb_set_count == 1);
    /* A firmware that keeps a lower limit (its own current limiting) is asked three times per port type, no more. */
    usb[5] = 500000; usb_set_result = 0;
    for (unsigned i = 0; i < 6; ++i) {
        sheng_battmgr_refresh(&b, 0);
        run_cycle(&b);
        usb[5] = 500000;
        if (b.limit_due) {CHECK(sheng_battmgr_next(&b, request) == 24); answer(request, reply); usb[5] = 500000; sheng_battmgr_receive(&b, reply, 24);}
    }
    CHECK(usb_set_count == 3 && b.limit_tries == 3);
    /* A charging downstream port (CDP) asks for 1.5 A, tries counted afresh; a dedicated charger and an unset value ask for nothing. */
    usb[7] = 3; usb[6] = 3;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    CHECK(b.limit_due == 1500000 && b.limit_tries == 0);
    /* a refused set and a timed-out one count as tries */
    usb_set_result = 7;
    CHECK(sheng_battmgr_next(&b, request) == 24); answer(request, reply);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.limit_result == 7 && b.limit_sets == 3);
    run_cycle(&b);
    CHECK(b.limit_due == 1500000 && sheng_battmgr_next(&b, request) == 24);
    sheng_battmgr_timeout(&b);
    CHECK(b.limit_result == -60 && !b.limit_in_flight && b.limit_tries == 2);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmIgnored);  /* an answer to a set nobody waits for */
    usb[7] = 2; usb[6] = 2;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    CHECK(!b.limit_due);
    sheng_battmgr_init(&b);
    b.sdp_limit_ua = 0;
    usb[7] = 1; usb[6] = 1; usb[5] = 100000;
    sheng_battmgr_refresh(&b, 1);
    run_cycle(&b);
    CHECK(!b.limit_due && sheng_battmgr_next(&b, request) == 0);

    /* Stale/default BmPowerMax (33 W) on CDP or unverified DCP does not override measured V*I; verified PD uses BmPowerMax. */
    board_answers = 1;
    board[0x8a] = 3100000; board[0x8b] = 4600000; board[0xa6] = 3139000; board[0xa7] = 4487000;
    board[0x33] = 33; board[0x18] = 0; board[0x07] = 0;
    usb[0] = 1; usb[6] = 3; usb[7] = 3; usb[1] = 4572000; usb[4] = 900000; usb[3] = 900000;
    sheng_battmgr_init(&b);
    sheng_battmgr_refresh(&b, 1);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.raw_mah == 6239 && s.adapter_family == 0xe0004005u && s.adapter_watts == 4);
    usb[6] = 2; usb[7] = 2; usb[1] = 8824000; usb[4] = 3000000;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.adapter_family == 0xe0004004u && s.adapter_watts == 26);
    board[0x07] = 8; board[0x18] = 1; board[0x33] = 120;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.adapter_family == 0xe000400au && s.adapter_watts == 120);
    board_answers = 0;

    /* Plugging or unplugging external power, once a first reading is in, counts as a user action. An unknown reading (no answer
     * yet, or the channel restarted) changes nothing and is not compared. */
    {
        int last = -1;
        CHECK(sheng_battmgr_power_change(&last, 0, 1) == BmPowerSame && last == -1);
        CHECK(sheng_battmgr_power_change(&last, 1, 1) == BmPowerSame && last == 1);
        CHECK(sheng_battmgr_power_change(&last, 1, 1) == BmPowerSame && last == 1);
        CHECK(sheng_battmgr_power_change(&last, 1, 0) == BmPowerDisconnected && last == 0);
        CHECK(sheng_battmgr_power_change(&last, 0, 1) == BmPowerSame && last == 0);
        CHECK(sheng_battmgr_power_change(&last, 1, 0) == BmPowerSame && last == 0);
        CHECK(sheng_battmgr_power_change(&last, 1, 1) == BmPowerConnected && last == 1);
        last = -1;
        CHECK(sheng_battmgr_power_change(&last, 1, 0) == BmPowerSame && last == 0);
    }

    /* IOPMrootDomain AC sync must fire on the VERY FIRST known reading (including booting on battery!) once root exists. */
    {
        int root_ac = -1;
        CHECK(sheng_battmgr_root_ac_sync(&root_ac, 0, 0, 1) == 0 && root_ac == -1);
        CHECK(sheng_battmgr_root_ac_sync(&root_ac, 1, 0, 0) == 0 && root_ac == -1);  /* root not up yet: retry later */
        CHECK(sheng_battmgr_root_ac_sync(&root_ac, 1, 0, 1) == 1 && root_ac == 0);   /* first battery reading syncs false */
        CHECK(sheng_battmgr_root_ac_sync(&root_ac, 1, 0, 1) == 0 && root_ac == 0);
        CHECK(sheng_battmgr_root_ac_sync(&root_ac, 1, 1, 1) == 1 && root_ac == 1);   /* plug in syncs true */
        CHECK(sheng_battmgr_root_ac_sync(&root_ac, 1, 1, 1) == 0 && root_ac == 1);
        CHECK(sheng_battmgr_root_ac_sync(&root_ac, 0, 0, 1) == 0 && root_ac == 1);   /* unknown preserves */
        CHECK(sheng_battmgr_root_ac_sync(&root_ac, 1, 0, 1) == 1 && root_ac == 0);   /* unplug syncs false */
        root_ac = -1;
        CHECK(sheng_battmgr_root_ac_sync(&root_ac, 1, 1, 1) == 1 && root_ac == 1);   /* first AC reading syncs true */
    }

    /* WakeOnACChange gating: suppress requestUserActive when wake_on_ac==0 and panel_off==1. */
    CHECK(sheng_battmgr_should_request_user_active(BmPowerSame, 1, 0) == 0);
    CHECK(sheng_battmgr_should_request_user_active(BmPowerConnected, 1, 1) == 1);
    CHECK(sheng_battmgr_should_request_user_active(BmPowerDisconnected, 1, 1) == 1);
    CHECK(sheng_battmgr_should_request_user_active(BmPowerConnected, 0, 1) == 0);
    CHECK(sheng_battmgr_should_request_user_active(BmPowerDisconnected, 0, 1) == 0);
    CHECK(sheng_battmgr_should_request_user_active(BmPowerConnected, 0, 0) == 1);
    CHECK(sheng_battmgr_should_request_user_active(BmPowerDisconnected, 0, 0) == 1);

    /* AC dropout debounce: 0->1 immediate, PD renegotiation 1->0 blip filtered, sustained 1->0 confirms after 2x500ms, UCSI immediate. */
    {
        ShengAcDebounce d;
        int eff = -1;
        sheng_battmgr_ac_debounce_init(&d);
        /* Booting on battery takes effect immediately. */
        CHECK(sheng_battmgr_ac_debounce(&d, 1, 0, 0, 100, &eff) == BmAcDebounceStable && eff == 0);
        /* Plugging in (0 -> 1) takes effect immediately. */
        CHECK(sheng_battmgr_ac_debounce(&d, 1, 1, 0, 200, &eff) == BmAcDebounceStable && eff == 1);
        /* PD renegotiation blip: rapid 0 notifications over 300 ms must NOT flip AC off, and recovery cancels cleanly. */
        CHECK(sheng_battmgr_ac_debounce(&d, 1, 0, 0, 1000, &eff) == BmAcDebouncePending && eff == 1 && d.confirms == 0);
        CHECK(sheng_battmgr_ac_debounce(&d, 1, 0, 0, 1050, &eff) == BmAcDebouncePending && eff == 1 && d.confirms == 0);
        CHECK(sheng_battmgr_ac_debounce(&d, 1, 0, 0, 1200, &eff) == BmAcDebouncePending && eff == 1 && d.confirms == 0);
        CHECK(sheng_battmgr_ac_debounce(&d, 0, 0, 0, 1250, &eff) == BmAcDebouncePending && eff == 1);  /* unknown keeps pending */
        CHECK(sheng_battmgr_ac_debounce(&d, 1, 1, 0, 1300, &eff) == BmAcDebounceStable && eff == 1 && !d.drop_pending);
        /* Recovery after 1 confirmation still cancels pending drop. */
        CHECK(sheng_battmgr_ac_debounce(&d, 1, 0, 0, 2000, &eff) == BmAcDebouncePending && eff == 1 && d.confirms == 0);
        CHECK(sheng_battmgr_ac_debounce(&d, 1, 0, 0, 2500, &eff) == BmAcDebouncePending && eff == 1 && d.confirms == 1);
        CHECK(sheng_battmgr_ac_debounce(&d, 1, 1, 0, 2700, &eff) == BmAcDebounceStable && eff == 1 && !d.drop_pending);
        /* Sustained 1 -> 0 without UCSI flips after 2 spaced confirmations (~1000 ms). */
        CHECK(sheng_battmgr_ac_debounce(&d, 1, 0, 0, 3000, &eff) == BmAcDebouncePending && eff == 1 && d.confirms == 0);
        CHECK(sheng_battmgr_ac_debounce(&d, 1, 0, 0, 3500, &eff) == BmAcDebouncePending && eff == 1 && d.confirms == 1);
        CHECK(sheng_battmgr_ac_debounce(&d, 1, 0, 0, 3600, &eff) == BmAcDebouncePending && eff == 1 && d.confirms == 1);
        CHECK(sheng_battmgr_ac_debounce(&d, 1, 0, 0, 4000, &eff) == BmAcDebounceStable && eff == 0 && !d.drop_pending);
        /* Explicit UCSI disconnect bypasses debounce immediately. */
        CHECK(sheng_battmgr_ac_debounce(&d, 1, 1, 0, 5000, &eff) == BmAcDebounceStable && eff == 1);
        CHECK(sheng_battmgr_ac_debounce(&d, 1, 0, 1, 5010, &eff) == BmAcDebounceStable && eff == 0 && !d.drop_pending);
    }

    /* Weak 500 mA SDP net-discharge sets charging=0 while preserving external=1; PD and net-charging SDP keep charging=1. */
    board_answers = 0;
    usb_set_result = 0;
    sheng_battmgr_init(&b);
    battery[0] = 1; battery[1] = 1; battery[2] = 1; battery[4] = 5000; battery[5] = 95;
    usb[0] = 1; usb[5] = 900000; usb[6] = 1; usb[7] = 1;
    battery[9] = 250000;  /* discharge-positive -> current_ma = -250 < -50 */
    sheng_battmgr_refresh(&b, 1); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.external && !s.charging && s.current_ma == -250);
    battery[9] = 40000;   /* current_ma = -40 >= -50: still counts as charging */
    sheng_battmgr_refresh(&b, 0); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.external && s.charging && s.current_ma == -40);
    battery[9] = -300000; /* net charging +300 mA */
    sheng_battmgr_refresh(&b, 0); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.external && s.charging && s.current_ma == 300);
    usb[6] = 1; usb[7] = 6; battery[9] = 250000;  /* PD charger with momentary -250 mA spike stays charging */
    sheng_battmgr_refresh(&b, 0); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.external && s.charging);

    /* AtWarnLevel (<= 10 % on battery only) and BatteryHealth / SOH / MaximumCapacityPercent mapping. */
    usb[0] = 0; battery[0] = 2; battery[2] = 1; battery[4] = 1100;
    sheng_battmgr_refresh(&b, 0); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.percent == 11 && !s.warn && !s.critical);
    battery[4] = 1000;
    sheng_battmgr_refresh(&b, 0); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.percent == 10 && s.warn && !s.critical);
    battery[4] = 200;
    sheng_battmgr_refresh(&b, 0); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.percent == 2 && s.warn && s.critical);
    usb[0] = 1; battery[0] = 1; battery[9] = -500000;
    sheng_battmgr_refresh(&b, 0); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(!s.warn && !s.critical);
    /* SOH clamping (104 -> 100), fallback when BmSoh invalid, degraded < 80 %, and bad BmHealth codes. */
    battery[1] = 11; battery[5] = 104; battery[18] = 8600000; battery[17] = 8800000;  /* WARM + >100 SOH */
    sheng_battmgr_refresh(&b, 1); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.soh == 100 && s.max_capacity_percent == 100 && s.health_good);
    battery[1] = 0; battery[5] = 0;  /* unknown health + invalid SOH -> fallback full/design = 98% */
    sheng_battmgr_refresh(&b, 1); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.soh == 0 && s.max_capacity_percent == 98 && s.health_good);
    battery[1] = 1; battery[5] = 76;  /* degraded SOH < 80% -> Check Battery */
    sheng_battmgr_refresh(&b, 1); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.soh == 76 && s.max_capacity_percent == 76 && !s.health_good);
    battery[1] = 3; battery[5] = 95;  /* POWER_SUPPLY_HEALTH_DEAD -> Check Battery even with good SOH */
    sheng_battmgr_refresh(&b, 1); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.health == 3 && !s.health_good);
    battery[1] = 1; battery[5] = 96;

    /* Opt-in hardware bypass charge limit via OP_BOARD_SET 0x70 (XM_PROP_SMART_CHG):
     * default off, NAV 0x03 enable with normalized readback 2, bypass_holding semantics, honest charging > 150 mA,
     * unplug/replug zero oscillation & zero writes, ADSP reset re-apply on replug, threshold change 80 -> 70 (and in-flight change),
     * mid-cycle disable, two-stage clean disable (0x02 -> 0x00 and 0x10 -> 0x00), NAV ignored -> GLOBAL 0x11 auto-fallback,
     * double-mode failure, write errors (never-active & previously-active), timeout fallback, and disable-stuck bounded fault. */
    {
        board_answers = 1;
        board[0x8a] = 0; board[0x8b] = 0; board[0xa6] = 0; board[0xa7] = 0;
        board[SHENG_BATTMGR_INPUT_SUSPEND] = 0;
        board[SHENG_BATTMGR_SMART_CHG] = 0;
        smart_chg_set_count = 0; smart_chg_set_value = 99; smart_chg_set_result = 0;
        smart_chg_nav_ok = 1; smart_chg_global_ok = 1;
        smart_chg_mode_disable_clears = 1; smart_chg_zero_clears = 1;
        smart_chg_readback_val = 2;
        usb[0] = 1; usb[6] = 6; usb[7] = 6; battery[0] = 1; battery[4] = 9500; battery[9] = -2000000;
        sheng_battmgr_init(&b);

        /* 1. Default limit == 0 never touches XM_PROP_SMART_CHG (0x70) even at 95 %. */
        sheng_battmgr_refresh(&b, 1); run_cycle(&b);
        sheng_battmgr_snapshot(&b, &s);
        CHECK(smart_chg_set_count == 0 && !b.charge_suspended_by_us && !b.charge_limit_faulted);
        CHECK(s.external && s.charging && !s.charge_inhibited);
        /* Out-of-range limits (1, 59, 96, 100) are rejected to disabled (0). */
        sheng_battmgr_set_charge_limit(&b, 1); CHECK(b.charge_limit_pct == 0);
        sheng_battmgr_set_charge_limit(&b, 59); CHECK(b.charge_limit_pct == 0);
        sheng_battmgr_set_charge_limit(&b, 96); CHECK(b.charge_limit_pct == 0);
        sheng_battmgr_set_charge_limit(&b, 100); CHECK(b.charge_limit_pct == 0);
        CHECK(sheng_battmgr_next(&b, request) == 0 && smart_chg_set_count == 0);

        /* 2. Enable 80 % while below threshold (75 %): writes NAV (80<<16)|0x03, normalized readback 2 verifies active,
         * and snapshot below limit continues normal charging (charging=1, charge_inhibited=0). */
        battery[4] = 7500; battery[9] = -2000000;
        sheng_battmgr_refresh(&b, 0); run_cycle(&b);
        sheng_battmgr_set_charge_limit(&b, 80);
        CHECK(b.charge_limit_pct == 80 && b.smart_chg_mode == 1 && b.suspend_wanted == 1);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_SET &&
              le32(request + 16) == SHENG_BATTMGR_SMART_CHG && le32(request + 20) == ((80u << 16) | SHENG_SMART_CHG_NAV_ENABLE));
        answer(request, reply);
        CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.suspend_acked == 1 &&
              b.suspend_verify_pending == 1 && b.charge_suspended_by_us == 0);
        run_cycle(&b);  /* read-back verification cycle: board[0x70] == 2 (normalized != 0) */
        CHECK(smart_chg_set_count == 1 && board[SHENG_BATTMGR_SMART_CHG] == 2 && b.value[BmSmartChg] == 2);
        CHECK(b.charge_suspended_by_us == 1 && b.smart_chg_mode == 1 && b.smart_chg_applied_pct == 80 &&
              b.suspend_wanted == -1 && b.suspend_tries == 0 && !b.charge_limit_faulted);
        sheng_battmgr_snapshot(&b, &s);
        CHECK(s.external && s.percent == 75 && s.charging && !s.charge_inhibited);

        /* 3. Bypass holding at >= 80 % with ~0 mA (and <= 150 mA): charging=0, charge_inhibited=1, ZERO extra writes.
         * Stays honest (charging=1, charge_inhibited=0) if battery is truly charging > 150 mA! */
        battery[4] = 8000; battery[9] = 0;  /* 0 mA hardware bypass */
        sheng_battmgr_refresh(&b, 0); run_cycle(&b);
        sheng_battmgr_snapshot(&b, &s);
        CHECK(smart_chg_set_count == 1 && sheng_battmgr_next(&b, request) == 0);
        CHECK(s.external && s.percent == 80 && s.current_ma == 0 && !s.charging && s.charge_inhibited && !s.fully_charged);
        battery[9] = -150000;  /* +150 mA boundary still counts as bypass holding */
        sheng_battmgr_refresh(&b, 0); run_cycle(&b);
        sheng_battmgr_snapshot(&b, &s);
        CHECK(s.current_ma == 150 && !s.charging && s.charge_inhibited);
        battery[9] = -151000;  /* +151 mA: truly charging -> honest charging=1, charge_inhibited=0 */
        sheng_battmgr_refresh(&b, 0); run_cycle(&b);
        sheng_battmgr_snapshot(&b, &s);
        CHECK(s.current_ma == 151 && s.charging && !s.charge_inhibited);
        battery[9] = -1200000; /* +1200 mA: honest charging=1 */
        sheng_battmgr_refresh(&b, 0); run_cycle(&b);
        sheng_battmgr_snapshot(&b, &s);
        CHECK(s.current_ma == 1200 && s.charging && !s.charge_inhibited);
        failing_battery = 9;   /* missing BmCurrent at >= limit -> bypass_holding still true */
        sheng_battmgr_refresh(&b, 0); run_cycle(&b);
        sheng_battmgr_snapshot(&b, &s);
        CHECK(!((b.valid >> BmCurrent) & 1u) && !s.charging && s.charge_inhibited);
        failing_battery = 0xffffffffu;
        battery[9] = 0;

        /* 4. Unplug / replug: MUST NOT clear 0x70, ZERO writes and ZERO oscillation across plug cycles! */
        usb[0] = 0; battery[0] = 2; battery[9] = 800000;
        for (unsigned i = 0; i < 3; ++i) {
            sheng_battmgr_refresh(&b, 0); run_cycle(&b);
            CHECK(sheng_battmgr_next(&b, request) == 0);
        }
        sheng_battmgr_snapshot(&b, &s);
        CHECK(smart_chg_set_count == 1 && board[SHENG_BATTMGR_SMART_CHG] == 2 && b.charge_suspended_by_us == 1);
        CHECK(!s.external && !s.charging && !s.charge_inhibited);
        /* Replug with ADSP still holding smart_chg == 2: ZERO writes, resumes bypass_holding immediately. */
        usb[0] = 1; battery[0] = 1; battery[9] = 0;
        for (unsigned i = 0; i < 3; ++i) {
            sheng_battmgr_refresh(&b, 0); run_cycle(&b);
            CHECK(sheng_battmgr_next(&b, request) == 0);
        }
        sheng_battmgr_snapshot(&b, &s);
        CHECK(smart_chg_set_count == 1 && s.external && !s.charging && s.charge_inhibited);
        /* ADSP resets BmSmartChg to 0 across unplug/replug: zero writes while unplugged, re-applies ONCE on replug. */
        usb[0] = 0; battery[0] = 2; board[SHENG_BATTMGR_SMART_CHG] = 0;
        sheng_battmgr_refresh(&b, 0); run_cycle(&b);
        CHECK(sheng_battmgr_next(&b, request) == 0 && smart_chg_set_count == 1);
        usb[0] = 1; battery[0] = 1; battery[9] = 0;
        sheng_battmgr_refresh(&b, 0); run_cycle(&b);
        CHECK(b.suspend_wanted == 1);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 16) == SHENG_BATTMGR_SMART_CHG &&
              le32(request + 20) == ((80u << 16) | SHENG_SMART_CHG_NAV_ENABLE));
        answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
        run_cycle(&b);
        CHECK(smart_chg_set_count == 2 && board[SHENG_BATTMGR_SMART_CHG] == 2 && b.charge_suspended_by_us == 1 &&
              b.suspend_wanted == -1);
        sheng_battmgr_refresh(&b, 0); run_cycle(&b);
        CHECK(sheng_battmgr_next(&b, request) == 0 && smart_chg_set_count == 2);

        /* 5. Threshold change 80 -> 70 sends single write with current mode; in-flight change 70 -> 65 supersedes cleanly. */
        sheng_battmgr_set_charge_limit(&b, 70);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 16) == SHENG_BATTMGR_SMART_CHG &&
              le32(request + 20) == ((70u << 16) | SHENG_SMART_CHG_NAV_ENABLE));
        answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
        run_cycle(&b);
        CHECK(smart_chg_set_count == 3 && b.smart_chg_applied_pct == 70 && b.charge_suspended_by_us == 1 && b.suspend_wanted == -1);
        battery[4] = 7200; battery[9] = 0;
        sheng_battmgr_refresh(&b, 0); run_cycle(&b);
        sheng_battmgr_snapshot(&b, &s);
        CHECK(s.percent == 72 && !s.charging && s.charge_inhibited);
        /* In-flight supersede: change 70 -> 68, then while 68 is in flight change to 65 -> must send 65 next. */
        sheng_battmgr_set_charge_limit(&b, 68);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == ((68u << 16) | SHENG_SMART_CHG_NAV_ENABLE));
        sheng_battmgr_set_charge_limit(&b, 65);
        answer(request, reply);
        CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.suspend_acked == -1 && b.suspend_verify_pending == 0);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == ((65u << 16) | SHENG_SMART_CHG_NAV_ENABLE));
        answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
        run_cycle(&b);
        CHECK(b.smart_chg_applied_pct == 65 && b.charge_suspended_by_us == 1 && b.suspend_wanted == -1);

        /* 6. Mid-cycle disable AFTER BmSmartChg was already read as 2: must wait for fresh cycle without false stage-2/fault. */
        sheng_battmgr_refresh(&b, 1);  /* slow cycle includes BmHealth/BmSoh AFTER BmSmartChg */
        while (b.cursor <= BmSmartChg) {
            CHECK(sheng_battmgr_next(&b, request) == 24); answer(request, reply);
            CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
        }
        CHECK(b.cursor == BmHealth && b.value[BmSmartChg] == 2);
        sheng_battmgr_set_charge_limit(&b, 0);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_SET &&
              le32(request + 16) == SHENG_BATTMGR_SMART_CHG && le32(request + 20) == SHENG_SMART_CHG_NAV_DISABLE);
        answer(request, reply);
        CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.suspend_verify_pending == 2);
        run_cycle(&b);  /* finishes BmHealth/BmSoh of old cycle -> decrements suspend_verify_pending to 1, starts fresh cycle */
        CHECK(!b.charge_limit_faulted && b.suspend_verify_pending == 1 && b.smart_chg_clear_stage == 1);
        run_cycle(&b);  /* fresh cycle reads BmSmartChg == 0 and confirms clean disable */
        CHECK(!b.charge_limit_faulted && b.charge_suspended_by_us == 0 && b.smart_chg_applied_pct == 0 &&
              b.smart_chg_mode == 0 && b.smart_chg_clear_stage == 0 && b.suspend_wanted == -1);

        /* 7. Two-stage clean disable (QUIRK 2): 0x02 leaves readback != 0 -> auto-follows up with 0x00 and verifies == 0. */
        smart_chg_mode_disable_clears = 0; smart_chg_zero_clears = 1;
        sheng_battmgr_set_charge_limit(&b, 80);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == ((80u << 16) | SHENG_SMART_CHG_NAV_ENABLE));
        answer(request, reply); sheng_battmgr_receive(&b, reply, 24); run_cycle(&b);
        CHECK(b.charge_suspended_by_us == 1 && board[SHENG_BATTMGR_SMART_CHG] == 2);
        sheng_battmgr_set_charge_limit(&b, 0);
        /* Stage 1: 0x02 acked, readback still 2 -> escalates to stage 2 (0x00). */
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == SHENG_SMART_CHG_NAV_DISABLE);
        answer(request, reply); sheng_battmgr_receive(&b, reply, 24); run_cycle(&b);
        CHECK(board[SHENG_BATTMGR_SMART_CHG] == 2 && b.smart_chg_clear_stage == 2 && b.suspend_wanted == 0 && !b.charge_limit_faulted);
        /* Stage 2: 0x00 acked, readback 0 -> cleanly off! */
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == 0u);
        answer(request, reply); sheng_battmgr_receive(&b, reply, 24); run_cycle(&b);
        CHECK(board[SHENG_BATTMGR_SMART_CHG] == 0 && b.charge_suspended_by_us == 0 && b.smart_chg_mode == 0 &&
              b.smart_chg_clear_stage == 0 && b.suspend_wanted == -1 && !b.charge_limit_faulted);
        CHECK(sheng_battmgr_next(&b, request) == 0);

        /* 8. NAV ignored (readback 0) -> automatic GLOBAL (0x11) fallback, threshold change stays GLOBAL, GLOBAL 0x10 -> 0x00 disable. */
        smart_chg_nav_ok = 0; smart_chg_global_ok = 1;
        smart_chg_mode_disable_clears = 0; smart_chg_zero_clears = 1;
        sheng_battmgr_set_charge_limit(&b, 80);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == ((80u << 16) | SHENG_SMART_CHG_NAV_ENABLE));
        answer(request, reply); sheng_battmgr_receive(&b, reply, 24); run_cycle(&b);
        CHECK(board[SHENG_BATTMGR_SMART_CHG] == 0 && b.smart_chg_mode == 2 && b.suspend_wanted == 1 &&
              b.suspend_tries == 0 && !b.charge_limit_faulted);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == ((80u << 16) | SHENG_SMART_CHG_GLOBAL_ENABLE));
        answer(request, reply); sheng_battmgr_receive(&b, reply, 24); run_cycle(&b);
        CHECK(board[SHENG_BATTMGR_SMART_CHG] == 2 && b.charge_suspended_by_us == 1 && b.smart_chg_mode == 2 &&
              b.smart_chg_applied_pct == 80 && b.suspend_wanted == -1 && !b.charge_limit_faulted);
        /* Threshold change 80 -> 75 stays in working GLOBAL mode without failing NAV again. */
        sheng_battmgr_set_charge_limit(&b, 75);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == ((75u << 16) | SHENG_SMART_CHG_GLOBAL_ENABLE));
        answer(request, reply); sheng_battmgr_receive(&b, reply, 24); run_cycle(&b);
        CHECK(b.smart_chg_mode == 2 && b.smart_chg_applied_pct == 75 && b.charge_suspended_by_us == 1);
        /* Disable GLOBAL: Stage 1 sends 0x10 (still != 0), Stage 2 sends 0x00 (clears to 0). */
        sheng_battmgr_set_charge_limit(&b, 0);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == SHENG_SMART_CHG_GLOBAL_DISABLE);
        answer(request, reply); sheng_battmgr_receive(&b, reply, 24); run_cycle(&b);
        CHECK(b.smart_chg_clear_stage == 2 && b.suspend_wanted == 0);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == 0u);
        answer(request, reply); sheng_battmgr_receive(&b, reply, 24); run_cycle(&b);
        CHECK(board[SHENG_BATTMGR_SMART_CHG] == 0 && b.charge_suspended_by_us == 0 && b.smart_chg_mode == 0 && !b.charge_limit_faulted);

        /* 9. Double-mode failure (NAV & GLOBAL both ignored): 1 NAV + 3 GLOBAL -> fault + clean disable (0x10). */
        smart_chg_nav_ok = 0; smart_chg_global_ok = 0; smart_chg_mode_disable_clears = 1;
        sheng_battmgr_set_charge_limit(&b, 80);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == ((80u << 16) | SHENG_SMART_CHG_NAV_ENABLE));
        answer(request, reply); sheng_battmgr_receive(&b, reply, 24); run_cycle(&b);
        CHECK(b.smart_chg_mode == 2 && !b.charge_limit_faulted);
        for (unsigned i = 0; i < 3; ++i) {
            CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == ((80u << 16) | SHENG_SMART_CHG_GLOBAL_ENABLE));
            answer(request, reply); sheng_battmgr_receive(&b, reply, 24); run_cycle(&b);
        }
        CHECK(b.suspend_result == -5 && b.charge_limit_faulted == 1 && b.suspend_wanted == 0 && b.smart_chg_clear_stage == 1);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == SHENG_SMART_CHG_GLOBAL_DISABLE);
        answer(request, reply); sheng_battmgr_receive(&b, reply, 24); run_cycle(&b);
        CHECK(b.charge_limit_faulted == 1 && b.charge_suspended_by_us == 0 && b.suspend_wanted == -1);
        sheng_battmgr_refresh(&b, 0); run_cycle(&b);
        CHECK(sheng_battmgr_next(&b, request) == 0);  /* stays faulted, does not retry */

        /* 10a. Write error (result != 0) when never active: bounded 3 retries -> fault, no disable write needed. */
        smart_chg_nav_ok = 1; smart_chg_global_ok = 1;
        sheng_battmgr_set_charge_limit(&b, 0);
        smart_chg_set_count = 0; smart_chg_set_result = 5;
        sheng_battmgr_set_charge_limit(&b, 80);
        for (unsigned i = 0; i < 3; ++i) {
            CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == ((80u << 16) | SHENG_SMART_CHG_NAV_ENABLE));
            answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
        }
        CHECK(smart_chg_set_count == 3 && b.suspend_result == 5 && b.charge_limit_faulted == 1 && b.suspend_wanted == -1);
        CHECK(sheng_battmgr_next(&b, request) == 0);
        sheng_battmgr_refresh(&b, 0); run_cycle(&b);
        CHECK(sheng_battmgr_next(&b, request) == 0);

        /* 10b. Write error when previously active (80 -> 70 errors 3 times): faults AND queues clean disable! */
        smart_chg_set_result = 0;
        sheng_battmgr_set_charge_limit(&b, 0);
        sheng_battmgr_set_charge_limit(&b, 80);
        CHECK(sheng_battmgr_next(&b, request) == 24); answer(request, reply); sheng_battmgr_receive(&b, reply, 24); run_cycle(&b);
        CHECK(b.charge_suspended_by_us == 1 && board[SHENG_BATTMGR_SMART_CHG] == 2);
        smart_chg_set_result = 5;
        sheng_battmgr_set_charge_limit(&b, 70);
        for (unsigned i = 0; i < 3; ++i) {
            CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == ((70u << 16) | SHENG_SMART_CHG_NAV_ENABLE));
            answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
        }
        CHECK(b.charge_limit_faulted == 1 && b.suspend_wanted == 0 && b.smart_chg_clear_stage == 1);
        smart_chg_set_result = 0;
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == SHENG_SMART_CHG_NAV_DISABLE);
        answer(request, reply); sheng_battmgr_receive(&b, reply, 24); run_cycle(&b);
        CHECK(board[SHENG_BATTMGR_SMART_CHG] == 0 && b.charge_suspended_by_us == 0 && b.charge_limit_faulted == 1);

        /* 11. Timeout (-60) on enable: bounded 3 retries, then auto-fallback sends clean disable so charging cannot wedge. */
        board[SHENG_BATTMGR_SMART_CHG] = 2;  /* simulate firmware silently applying smart_chg before timeout */
        sheng_battmgr_set_charge_limit(&b, 0);
        CHECK(sheng_battmgr_next(&b, request) == 0);  /* already not active/applied; clean reset */
        sheng_battmgr_set_charge_limit(&b, 80);
        for (unsigned i = 0; i < 3; ++i) {
            CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == ((80u << 16) | SHENG_SMART_CHG_NAV_ENABLE));
            sheng_battmgr_timeout(&b);
        }
        CHECK(b.suspend_result == -60 && b.charge_limit_faulted == 1 && b.suspend_wanted == 0 && b.smart_chg_clear_stage == 1);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == SHENG_SMART_CHG_NAV_DISABLE);
        answer(request, reply); sheng_battmgr_receive(&b, reply, 24); run_cycle(&b);
        CHECK(board[SHENG_BATTMGR_SMART_CHG] == 0 && b.charge_suspended_by_us == 0 && b.charge_limit_faulted == 1);

        /* 12. Stuck disable (neither 0x02 nor 0x00 clears readback): bounded 1x 0x02 + 3x 0x00 -> faults cleanly, no loop. */
        sheng_battmgr_set_charge_limit(&b, 0);
        sheng_battmgr_set_charge_limit(&b, 80);
        CHECK(sheng_battmgr_next(&b, request) == 24); answer(request, reply); sheng_battmgr_receive(&b, reply, 24); run_cycle(&b);
        CHECK(b.charge_suspended_by_us == 1 && board[SHENG_BATTMGR_SMART_CHG] == 2);
        smart_chg_mode_disable_clears = 0; smart_chg_zero_clears = 0;
        sheng_battmgr_set_charge_limit(&b, 0);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == SHENG_SMART_CHG_NAV_DISABLE);
        answer(request, reply); sheng_battmgr_receive(&b, reply, 24); run_cycle(&b);
        CHECK(b.smart_chg_clear_stage == 2 && b.suspend_wanted == 0);
        for (unsigned i = 0; i < 3; ++i) {
            CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == 0u);
            answer(request, reply); sheng_battmgr_receive(&b, reply, 24); run_cycle(&b);
        }
        CHECK(b.charge_limit_faulted == 1 && b.charge_suspended_by_us == 0 && b.suspend_wanted == -1);
        CHECK(sheng_battmgr_next(&b, request) == 0);

        smart_chg_mode_disable_clears = 1; smart_chg_zero_clears = 1;
        board[SHENG_BATTMGR_SMART_CHG] = 0;
        board_answers = 0;
    }

    /* SDP/CDP ICL evaluation rules:
     * 1) BmUsbAdapter=6/7/8 (PD/DRP/PPS) never sends OP_USB_SET(5) even when BmRealType=1 (SDP) and ICL is low.
     * 2) BmRealType=3 (CDP) beats BmUsbAdapter=1 (SDP) and sets 1500 mA.
     * 3) BmRealType=6 (PD) beats BmUsbAdapter=1 (SDP) and never sends OP_USB_SET(5). */
    {
        board_answers = 1;
        usb_set_count = 0;
        usb_set_result = 0;
        usb[0] = 1; usb[4] = 500000; usb[5] = 500000;
        usb[6] = 1; usb[7] = 6; board[0x07] = 1; /* adap=PD, real_type=SDP */
        sheng_battmgr_init(&b);
        b.sdp_limit_ua = 900000u;
        sheng_battmgr_refresh(&b, 0);
        run_cycle(&b);
        CHECK(sheng_battmgr_next(&b, request) == 0 && usb_set_count == 0);

        usb[6] = 1; usb[7] = 1; board[0x07] = 3; /* adap=SDP, real_type=CDP -> 1500 mA */
        sheng_battmgr_refresh(&b, 0);
        run_cycle(&b);
        CHECK(sheng_battmgr_next(&b, request) == 24);
        answer(request, reply);
        CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
        CHECK(usb_set_count == 1 && usb_set[5] == 1500000u);
        run_cycle(&b); /* read back after OP_USB_SET(5) */

        usb_set_count = 0;
        usb[5] = 500000;
        usb[6] = 1; usb[7] = 1; board[0x07] = 6; /* adap=SDP, real_type=PD -> skip */
        sheng_battmgr_refresh(&b, 0);
        run_cycle(&b);
        CHECK(sheng_battmgr_next(&b, request) == 0 && usb_set_count == 0);
        board[0x07] = 0;
        board_answers = 0;
    }

    /* Issue #259 multi-firmware variant matrix: OS4.0.24 (default), OS4.0.4.0, OS1.0.1.0.
     * Verifies per-variant property tables (NO blind global +1, thermal limits untouched),
     * 10-property valid_mask classifier (including cold negative temp, degraded 1950 mAh cell,
     * uAh readings, 0% flat battery, timeout/error guards, bounded retry), and UnknownFallback write refusal. */
    {
        enum { P86 = 0, P87 = 1, P8A = 2, P8B = 3, P9D = 4, P9E = 5, P9F = 6, PA6 = 7, PA7 = 8, PA8 = 9 };
        const uint16_t ALL10 = (uint16_t)((1u << SHENG_BATTMGR_FW_PROBE_COUNT) - 1u);

        /* 1. Pure read-only classifier across all 3 physical firmware captures and adversarial counterexamples */
        const int32_t v_os4024[10] = {0, 0, 3900, 4850, 0, 0, 0, 3850, 4850, 290};
        const int32_t v_os4040[10] = {0, 0, 3900, 4850, 0, 0, 0, 1, 3850, 4850};
        const int32_t v_os1[10]    = {3900, 4850, 120, 1, 1, 3850, 4850, 290, 295, 0};
        CHECK(sheng_battmgr_detect_fw_variant(v_os4024, ALL10) == ShengBattFwOs4024);
        CHECK(sheng_battmgr_detect_fw_variant(v_os4040, ALL10) == ShengBattFwOs4040);
        CHECK(sheng_battmgr_detect_fw_variant(v_os1,    ALL10) == ShengBattFwOs1);

        /* Cold/sub-zero FG2 temperature (-5.0 C -> -50, -0.1 C -> -1) on OS4.0.24 MUST still classify as OS4.0.24 */
        const int32_t v_cold[10]   = {0, 0, 3900, 4850, 0, 0, 0, 3850, 4850, -50};
        const int32_t v_m1[10]     = {0, 0, 3900, 4850, 0, 0, 0, 3850, 4850, -1};
        CHECK(sheng_battmgr_detect_fw_variant(v_cold, ALL10) == ShengBattFwOs4024);
        CHECK(sheng_battmgr_detect_fw_variant(v_m1,   ALL10) == ShengBattFwOs4024);

        /* Timed-out/failed 0xa8 (bit PA8 clear in valid_mask) MUST NOT misclassify OS4.0.4.0 as OS4.0.24 */
        const int32_t v_pa8_to[10] = {0, 0, 3900, 4850, 0, 0, 0, 1, 3500, 0};
        CHECK(sheng_battmgr_detect_fw_variant(v_pa8_to, (uint16_t)(ALL10 & ~(1u << PA8))) == -1);
        /* Timed-out 0x8b MUST NOT misclassify as OS1 */
        CHECK(sheng_battmgr_detect_fw_variant(v_os1, (uint16_t)(ALL10 & ~(1u << P8B))) == -1);

        /* Degraded cell (FCC=1950 mAh) on OS4.0.4.0 with voltage-like 0x86/0x87 MUST classify as OS4.0.4.0 (NOT OS1!) */
        const int32_t v_deg[10]    = {3800, 4200, 1500, 1950, 0, 0, 0, 1, 1500, 1950};
        CHECK(sheng_battmgr_detect_fw_variant(v_deg, ALL10) == ShengBattFwOs4040);
        /* Severely degraded (<1000 mAh) OS4 unit with voltage-like 0x86/0x87 and no OS1 FG2 MUST return -1 (NOT OS1!) */
        const int32_t v_sdeg[10]   = {3800, 4200, 500, 900, 0, 0, 0, 1, 500, 900};
        CHECK(sheng_battmgr_detect_fw_variant(v_sdeg, ALL10) == -1);
        /* Missing OS1 FG2 (0x9d/0x9e/0x9f zero) MUST NOT match OS1 even if 0x86/0x87 look plausible */
        const int32_t v_no_os1_fg2[10] = {3800, 4850, 10, 0, 0, 0, 0, 0, 0, 0};
        CHECK(sheng_battmgr_detect_fw_variant(v_no_os1_fg2, ALL10) == -1);

        /* uAh fuel-gauge readings (e.g. 3100000/4600000) and 0% flat battery (rm=0) both classify cleanly */
        const int32_t v_uah[10]    = {0, 0, 3100000, 4600000, 0, 0, 0, 1, 3139000, 4487000};
        const int32_t v_flat24[10] = {0, 0, 0, 4500, 0, 0, 0, 0, 4500, 280};
        const int32_t v_flat40[10] = {0, 0, 0, 4500, 0, 0, 0, 1, 0, 4500};
        const int32_t v_flat1[10]  = {0, 4500, 50, 0, 1, 0, 4500, 280, 280, 0};
        CHECK(sheng_battmgr_detect_fw_variant(v_uah,    ALL10) == ShengBattFwOs4040);
        CHECK(sheng_battmgr_detect_fw_variant(v_flat24, ALL10) == ShengBattFwOs4024);
        CHECK(sheng_battmgr_detect_fw_variant(v_flat40, ALL10) == ShengBattFwOs4040);
        CHECK(sheng_battmgr_detect_fw_variant(v_flat1,  ALL10) == ShengBattFwOs1);

        /* Zeroed / empty / NULL / ambiguous inputs return -1 */
        const int32_t v_zero[10] = {0};
        CHECK(sheng_battmgr_detect_fw_variant(v_zero, ALL10) == -1);
        CHECK(sheng_battmgr_detect_fw_variant(v_os4040, 0u) == -1);
        CHECK(sheng_battmgr_detect_fw_variant(NULL, ALL10) == -1);
        /* Out-of-range variant clamps cleanly to ShengBattFwOs4024 */
        sheng_battmgr_init(&b);
        sheng_battmgr_set_fw_variant(&b, 99u);
        CHECK(b.fw_variant == ShengBattFwOs4024 && b.fw_state == ShengBattFwStatePinned && sheng_battmgr_fw_writes_allowed(&b));

        /* 1b. Runtime 10-step read-only BOARD_GET probe runs BEFORE any BOARD_SET writes */
        board_answers = 1;
        /* Case A: OS4.0.4.0 auto-detected at runtime (with mid-probe OP_NOTIFICATION!) -> keyboard write goes to 0xe5 */
        memset(board, 0, sizeof board);
        board[0x8a] = 3500; board[0x8b] = 5000; board[0xa6] = 1; board[0xa7] = 3500; board[0xa8] = 5000;
        sheng_battmgr_init(&b);
        sheng_battmgr_enable_fw_probe(&b);
        CHECK(!sheng_battmgr_fw_writes_allowed(&b));
        sheng_battmgr_keyboard(&b, 1);
        keyboard_set_count = 0; keyboard_set_prop = 0; smart_chg_set_count = 0;
        for (unsigned step = 0; step < SHENG_BATTMGR_FW_PROBE_COUNT; ++step) {
            CHECK(sheng_battmgr_fw_probing(&b) && !sheng_battmgr_fw_writes_allowed(&b));
            CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_GET);
            CHECK(sheng_battmgr_busy(&b) && keyboard_set_count == 0 && smart_chg_set_count == 0);
            if (step == 3) {
                uint8_t notif[16] = {0};
                put32(notif, SHENG_BATTMGR_OWNER); put32(notif + 4, SHENG_BATTMGR_TYPE_NOTIFY);
                put32(notif + 8, SHENG_BATTMGR_OP_NOTIFICATION);
                CHECK(sheng_battmgr_receive(&b, notif, 16) == BmNotified);
                CHECK(b.fw_probe_in_flight == 1 && b.fw_probe_cursor == 3);
            }
            answer(request, reply);
            CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
        }
        CHECK(!sheng_battmgr_fw_probing(&b) && sheng_battmgr_fw_writes_allowed(&b));
        CHECK(b.fw_state == ShengBattFwStateDetected && b.fw_variant == ShengBattFwOs4040);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_SET && le32(request + 16) == 0xe5u);
        answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
        CHECK(keyboard_set_count == 1 && keyboard_set_prop == 0xe5u);

        /* Case B: OS1.0.1.0 auto-detected at runtime (with full FG1 0x86/0x87 + FG2 0x9d/0x9e/0x9f) -> kb=0xdc */
        memset(board, 0, sizeof board);
        board[0x86] = 4000; board[0x87] = 5000; board[0x8a] = 55; board[0x8b] = 0;
        board[0x9d] = 1; board[0x9e] = 4000; board[0x9f] = 5000;
        sheng_battmgr_init(&b);
        sheng_battmgr_enable_fw_probe(&b);
        sheng_battmgr_keyboard(&b, 1);
        keyboard_set_count = 0; keyboard_set_prop = 0;
        for (unsigned step = 0; step < SHENG_BATTMGR_FW_PROBE_COUNT; ++step) {
            CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_GET);
            answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
        }
        CHECK(b.fw_state == ShengBattFwStateDetected && b.fw_variant == ShengBattFwOs1 && sheng_battmgr_fw_writes_allowed(&b));
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_SET && le32(request + 16) == 0xdcu);
        answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
        CHECK(keyboard_set_count == 1 && keyboard_set_prop == 0xdcu);

        /* Case C1: Unknown firmware (all 10 probes cleanly answer 0, no error) -> UnknownFallback:
         * refuses BOTH keyboard AND SMART_CHG (0x70) BOARD_SET writes, falls back to BmCapacity, does NOT spam retries */
        memset(board, 0, sizeof board);
        battery[0] = 1; battery[2] = 1; battery[4] = 9000;
        usb[0] = 1; usb[6] = 6; usb[7] = 6;
        sheng_battmgr_init(&b);
        sheng_battmgr_enable_fw_probe(&b);
        sheng_battmgr_keyboard(&b, 1);
        sheng_battmgr_set_charge_limit(&b, 80);
        keyboard_set_count = 0; smart_chg_set_count = 0;
        for (unsigned step = 0; step < SHENG_BATTMGR_FW_PROBE_COUNT; ++step) {
            CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_GET);
            answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
        }
        CHECK(!sheng_battmgr_fw_probing(&b) && !sheng_battmgr_fw_writes_allowed(&b));
        CHECK(b.fw_state == ShengBattFwStateUnknownFallback && b.fw_variant == ShengBattFwOs4024 && !b.fw_probe_had_error);
        sheng_battmgr_refresh(&b, 0);
        CHECK(!sheng_battmgr_fw_probing(&b) && b.fw_probe_retries == 0); /* no retry when firmware cleanly answered 0 */
        run_cycle(&b);
        sheng_battmgr_refresh(&b, 0);
        run_cycle(&b);
        CHECK(keyboard_set_count == 0 && smart_chg_set_count == 0); /* ZERO blind BOARD_SET (kb or 0x70) on unknown fw */
        sheng_battmgr_snapshot(&b, &s);
        CHECK(s.percent == 90);

        /* Case C2: Transient boot timeout on probe 0xa8 on a REAL OS4.0.4.0 board -> UnknownFallback:
         * - MUST NOT trust OS4.0.24 gauges (0x8a/0x8b/0xa6/0xa7 = 3500/5000/1/3500 would give wrong 41%!)
         * - MUST NOT trust unverified BmRealType (0x07=6 forcing SDP->PD in snapshot, or 0x07=1 forcing OP_USB_SET on DCP)
         * - MUST emit ZERO keyboard/0x70 writes during fallback cycle
         * - On retry #1 -> Detected (OS4.0.4.0), MUST clear stale OS4.0.24-indexed board valid bits immediately
         *   (before run_cycle) and force slow_due=1 so BmSlaveAuthentic is re-read from 0xa6 even on slow=0 refresh! */
        memset(board, 0, sizeof board);
        battery[0] = 1; battery[2] = 1; battery[4] = 7000; battery[18] = 9800000;
        usb[0] = 1; usb[6] = 1; usb[7] = 0; usb[1] = 5000000; usb[4] = 2000000; usb[5] = 500000;
        board[0x07] = 6; /* would falsely override SDP->PD if snapshot trusted BmRealType in UnknownFallback */
        board[0x8a] = 3500; board[0x8b] = 5000; board[0xa5] = 0;
        board[0xa6] = 1; board[0xa7] = 3500; board[0xa8] = 5000;
        board[0x18] = 1; board[0x33] = 120;
        sheng_battmgr_init(&b);
        sheng_battmgr_enable_fw_probe(&b);
        sheng_battmgr_keyboard(&b, 1);
        sheng_battmgr_set_charge_limit(&b, 80);
        keyboard_set_count = 0; smart_chg_set_count = 0; usb_set_count = 0;
        for (unsigned step = 0; step < SHENG_BATTMGR_FW_PROBE_COUNT; ++step) {
            CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_GET);
            if (step == PA8) {
                sheng_battmgr_timeout(&b); /* transient timeout on 0xa8 */
            } else {
                answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
            }
        }
        CHECK(b.fw_state == ShengBattFwStateUnknownFallback && b.fw_probe_had_error == 1 && !sheng_battmgr_fw_writes_allowed(&b));
        /* Complete the queued slow=1 refresh cycle while still in UnknownFallback (caches stale OS4.0.24 0xa5=0, 0xa6=1, 0xa7=3500) */
        run_cycle(&b);
        CHECK(keyboard_set_count == 0 && smart_chg_set_count == 0);
        sheng_battmgr_snapshot(&b, &s);
        CHECK(s.percent == 70 && s.adapter_watts == 10 && s.adapter_family == 0xe0004000u); /* SDP, NOT forced PD, NOT 41%, NOT 120W */
        /* Verify check_limit() ALSO ignores unverified BmRealType (0x07=1) on DCP (usb[7]=2) in UnknownFallback */
        usb[6] = 2; usb[7] = 2; usb[5] = 500000; board[0x07] = 1;
        usb_set_count = 0;
        sheng_battmgr_init(&b);
        sheng_battmgr_enable_fw_probe(&b);
        for (unsigned step = 0; step < SHENG_BATTMGR_FW_PROBE_COUNT; ++step) {
            CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_GET);
            sheng_battmgr_timeout(&b);
        }
        sheng_battmgr_refresh(&b, 1); /* note: retries=1 starts probing again; complete probe with timeout so UnknownFallback runs cycle */
        for (unsigned step = 0; step < SHENG_BATTMGR_FW_PROBE_COUNT; ++step) {
            CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_GET);
            sheng_battmgr_timeout(&b);
        }
        run_cycle(&b);
        CHECK(b.limit_due == 0 && sheng_battmgr_next(&b, request) == 0 && usb_set_count == 0); /* check_limit MUST NOT issue OP_USB_SET(5) from unverified BmRealType=1 on DCP */

        /* Now verify UnknownFallback -> Detected retry clears stale OS4.0.24 board bits & refreshes slow BmSlaveAuthentic */
        usb[6] = 6; usb[7] = 6; board[0x07] = 6;
        sheng_battmgr_init(&b);
        sheng_battmgr_enable_fw_probe(&b);
        sheng_battmgr_keyboard(&b, 1);
        keyboard_set_count = 0; keyboard_set_prop = 0;
        for (unsigned step = 0; step < SHENG_BATTMGR_FW_PROBE_COUNT; ++step) {
            CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_GET);
            if (step == PA8) sheng_battmgr_timeout(&b);
            else { answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer); }
        }
        run_cycle(&b); /* slow=1 cycle caches OS4.0.24 BmFull, BmSlaveAuthentic(0xa5=0), BmGauge2(0xa6=1,0xa7=3500) */
        CHECK(((b.valid >> BmFull) & 1u) && ((b.valid >> BmSlaveAuthentic) & 1u) && b.value[BmSlaveAuthentic] == 0);
        /* Next slow=0 idle refresh triggers bounded retry #1 */
        sheng_battmgr_refresh(&b, 0);
        CHECK(sheng_battmgr_fw_probing(&b) && b.fw_probe_retries == 1);
        for (unsigned step = 0; step < SHENG_BATTMGR_FW_PROBE_COUNT; ++step) {
            CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_GET);
            answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
        }
        CHECK(b.fw_state == ShengBattFwStateDetected && b.fw_variant == ShengBattFwOs4040 && sheng_battmgr_fw_writes_allowed(&b));
        CHECK(sheng_battmgr_smart_chg_allowed(&b));
        /* Immediately after retry #1 finishes probing (BEFORE run_cycle), stale OS4.0.24 board bits MUST be cleared! */
        CHECK(!((b.valid >> BmGauge2Remaining) & 1u) && !((b.valid >> BmGauge2Full) & 1u) && !((b.valid >> BmSlaveAuthentic) & 1u));
        sheng_battmgr_snapshot(&b, &s);
        CHECK(s.percent == 70); /* clean BmCapacity=70% before new cycle completes, NOT stale 41%! */
        /* Keyboard write goes to 0xe5, and the already-queued slow=0 cycle MUST refresh BmSlaveAuthentic from 0xa6=1 */
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_SET && le32(request + 16) == 0xe5u);
        answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
        CHECK(keyboard_set_count == 1 && keyboard_set_prop == 0xe5u);
        run_cycle(&b);
        CHECK(((b.valid >> BmSlaveAuthentic) & 1u) && b.value[BmSlaveAuthentic] == 1);
        sheng_battmgr_snapshot(&b, &s);
        CHECK(s.percent == 70 && s.raw_mah == 7000 && s.adapter_watts == 120);

        /* Case C3: Non-zero BOARD_GET error reply (result=1) during probe sets fw_probe_had_error and blocks writes;
         * bounded retry stops after SHENG_BATTMGR_FW_PROBE_MAX_RETRIES (driven naturally via run_cycle). */
        board_answers = 0; /* all BOARD_GET return result=1 */
        sheng_battmgr_init(&b);
        sheng_battmgr_enable_fw_probe(&b);
        sheng_battmgr_keyboard(&b, 1);
        keyboard_set_count = 0; smart_chg_set_count = 0;
        for (unsigned pass = 0; pass <= SHENG_BATTMGR_FW_PROBE_MAX_RETRIES; ++pass) {
            for (unsigned step = 0; step < SHENG_BATTMGR_FW_PROBE_COUNT; ++step) {
                CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_GET);
                answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
            }
            CHECK(b.fw_state == ShengBattFwStateUnknownFallback && b.fw_probe_had_error == 1 && !sheng_battmgr_fw_writes_allowed(&b));
            run_cycle(&b);
            sheng_battmgr_refresh(&b, 0);
        }
        CHECK(!sheng_battmgr_fw_probing(&b) && b.fw_probe_retries == SHENG_BATTMGR_FW_PROBE_MAX_RETRIES);
        CHECK(keyboard_set_count == 0 && smart_chg_set_count == 0);

        /* 2. Exact property ID assertions (OS4.0.4.0 shifts ONLY FG2/SlaveAuth/keyboard; NOT 0x18/0x2a/0x33/0x8a/0x8b) */
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs4024, BmGauge1Remaining) == 0x8au);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs4024, BmGauge2Remaining) == 0xa6u);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs4024, BmSlaveAuthentic) == 0xa5u);
        CHECK(sheng_battmgr_keyboard_prop(ShengBattFwOs4024) == 0xe4u);

        CHECK(sheng_battmgr_field_prop(ShengBattFwOs4040, BmGauge1Remaining) == 0x8au);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs4040, BmGauge1Full) == 0x8bu);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs4040, BmSlaveAuthentic) == 0xa6u);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs4040, BmGauge2Remaining) == 0xa7u);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs4040, BmGauge2Full) == 0xa8u);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs4040, BmPdVerified) == 0x18u);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs4040, BmInputSuspend) == 0x2au);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs4040, BmPowerMax) == 0x33u);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs4040, BmRealType) == 0x07u);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs4040, BmSmartChg) == 0x70u);
        CHECK(sheng_battmgr_keyboard_prop(ShengBattFwOs4040) == 0xe5u);

        CHECK(sheng_battmgr_field_prop(ShengBattFwOs1, BmGauge1Remaining) == 0x86u);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs1, BmGauge1Full) == 0x87u);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs1, BmSlaveAuthentic) == 0x9du);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs1, BmGauge2Remaining) == 0x9eu);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs1, BmGauge2Full) == 0x9fu);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs1, BmPdVerified) == 0x14u);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs1, BmInputSuspend) == 0x26u);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs1, BmPowerMax) == 0x2du);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs1, BmRealType) == 0x07u);
        CHECK(sheng_battmgr_field_prop(ShengBattFwOs1, BmSmartChg) == 0x70u);
        CHECK(sheng_battmgr_keyboard_prop(ShengBattFwOs1) == 0xdcu);

        /* 3. End-to-end refresh + keyboard write + 0% flat battery + zero-full guard + thermal preservation */
        board_answers = 1;
        memset(board, 0, sizeof board);
        battery[0] = 1; battery[2] = 1; battery[4] = 6300; battery[11] = 15;
        usb[0] = 1; usb[6] = 6; usb[7] = 6;

        /* OS4.0.4.0: FG1 at 0x8a/0x8b, SlaveAuth=1 at 0xa6, FG2 at 0xa7/0xa8, PowerMax=120 at 0x33, kb=0xe5 */
        board[0x03] = 1; board[0x18] = 1; board[0x33] = 120;
        board[0x8a] = 3500; board[0x8b] = 5000;
        board[0xa6] = 1; board[0xa7] = 3500; board[0xa8] = 5000;
        sheng_battmgr_init(&b);
        sheng_battmgr_set_fw_variant(&b, ShengBattFwOs4040);
        keyboard_set_count = 0; keyboard_set_prop = 0;
        sheng_battmgr_keyboard(&b, 1);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 16) == 0xe5u);
        answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
        CHECK(keyboard_set_count == 1 && keyboard_set_prop == 0xe5u);
        sheng_battmgr_refresh(&b, 1);
        run_cycle(&b);
        sheng_battmgr_snapshot(&b, &s);
        CHECK(s.percent == 70 && s.raw_mah == 7000 && b.value[BmGauge1Full] == 5000 && b.value[BmGauge2Full] == 5000);
        CHECK(b.value[BmSlaveAuthentic] == 1 && b.value[BmPdVerified] == 1 && s.adapter_watts == 120);
        CHECK(sheng_battmgr_thermal_level_max(&b) == SHENG_BATTMGR_THERMAL_MAX_DEFAULT);

        /* Genuine 0% flat battery (rm=0, fcc=5000 on both cells) MUST report 0% and raw_mah=0 (not discard valid gauges!) */
        board[0x8a] = 0; board[0x8b] = 5000; board[0xa7] = 0; board[0xa8] = 5000;
        battery[4] = 500; /* 5% stale BmCapacity should be overridden by valid 0/10000 gauges */
        sheng_battmgr_refresh(&b, 0);
        run_cycle(&b);
        sheng_battmgr_snapshot(&b, &s);
        CHECK(s.percent == 0 && s.raw_mah == 0 && s.charge_known && !s.fully_charged);

        /* Zero-full broken gauge (PR #198 regression guard: fcc=0) MUST fall back to BmCapacity (63%), NOT false 100% */
        board[0x8a] = 42; board[0x8b] = 0; board[0xa7] = 23; board[0xa8] = 26;
        battery[4] = 6300;
        sheng_battmgr_refresh(&b, 0);
        run_cycle(&b);
        sheng_battmgr_snapshot(&b, &s);
        CHECK(s.percent == 63 && s.charge_known && !s.fully_charged);

        /* OS1.0.1.0: FG1 at 0x86/0x87, SlaveAuth=1 at 0x9d, FG2 at 0x9e/0x9f, PdVerified=1 at 0x14, PowerMax=67 at 0x2d, kb=0xdc.
         * SMART_CHG (0x70) is unverified on OS1.0.1.0 so OP_BOARD_SET 0x70 MUST remain disabled even when charge_limit_pct=80. */
        memset(board, 0, sizeof board);
        battery[0] = 1; battery[2] = 1; battery[4] = 9000; battery[11] = 15;
        board[0x03] = 1; board[0x14] = 1; board[0x26] = 1; board[0x2d] = 67;
        board[0x86] = 4500; board[0x87] = 5000;
        board[0x9d] = 1; board[0x9e] = 4500; board[0x9f] = 5000;
        sheng_battmgr_init(&b);
        sheng_battmgr_set_fw_variant(&b, ShengBattFwOs1);
        CHECK(sheng_battmgr_fw_writes_allowed(&b) && !sheng_battmgr_smart_chg_allowed(&b));
        keyboard_set_count = 0; keyboard_set_prop = 0; smart_chg_set_count = 0;
        sheng_battmgr_keyboard(&b, 1);
        sheng_battmgr_set_charge_limit(&b, 80);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 16) == 0xdcu);
        answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
        CHECK(keyboard_set_count == 1 && keyboard_set_prop == 0xdcu);
        sheng_battmgr_refresh(&b, 1);
        run_cycle(&b);
        sheng_battmgr_refresh(&b, 0);
        run_cycle(&b);
        CHECK(smart_chg_set_count == 0); /* NEVER blindly write unverified 0x70 on OS1.0.1.0 */
        sheng_battmgr_snapshot(&b, &s);
        CHECK(s.percent == 90 && s.raw_mah == 9000 && b.value[BmGauge1Full] == 5000 && b.value[BmGauge2Full] == 5000);
        CHECK(b.value[BmSlaveAuthentic] == 1 && b.value[BmPdVerified] == 1 && b.value[BmInputSuspend] == 1 && s.adapter_watts == 67);
        CHECK(sheng_battmgr_thermal_level_max(&b) == SHENG_BATTMGR_THERMAL_MAX_DEFAULT);

        /* uAh low-SoC (~1%) raw_mah scaling uses full > 100000 (not remaining > 100000): 90000 uAh -> 90 mAh */
        board[0x86] = 45000; board[0x87] = 4500000; board[0x9e] = 45000; board[0x9f] = 4500000;
        sheng_battmgr_refresh(&b, 0);
        run_cycle(&b);
        sheng_battmgr_snapshot(&b, &s);
        CHECK(s.percent == 1 && s.raw_mah == 90);

        memset(board, 0, sizeof board);
        board_answers = 0;
    }

    printf("PASS battery manager: %u checks\n", checks);
    return 0;
}
