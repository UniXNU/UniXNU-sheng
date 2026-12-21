/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Scripted PMIC GLINK peer. Exercise the iPadOS paths with the real codec. */
#include "../ShengBattmgr.h"
#include "../ShengChargeAuth.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

_Static_assert(SHENG_IPADOS_CHARGE && BmFields <= 64, "mobile policy and validity mask");
_Static_assert(sizeof(ShengChargeRow) == 72, "history v1");

static int32_t battery[24], usb[8], board[256];
static uint32_t board_reads[256], board_sets[256], limit_sets;
static int fail_field;

static uint32_t word(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(value >> (8 * i));
}

static int transact(ShengBattmgr *b)
{
    uint8_t out[24], reply[24], spare[24];
    assert(sheng_battmgr_next(b, out) == 24 && !sheng_battmgr_next(b, spare));
    assert(word(out) == SHENG_BATTMGR_OWNER && word(out + 4) == 1 && !word(out + 12));
    const uint32_t op = word(out + 8), id = word(out + 16);
    uint32_t value = word(out + 20);
    assert(id < 256);
    switch (op) {
    case SHENG_BATTMGR_OP_BATTERY_GET: assert(id < 24); value = (uint32_t)battery[id]; break;
    case SHENG_BATTMGR_OP_USB_GET: assert(id < 8); value = (uint32_t)usb[id]; break;
    case SHENG_BATTMGR_OP_BOARD_GET: ++board_reads[id]; value = (uint32_t)board[id]; break;
    case SHENG_BATTMGR_OP_BOARD_SET:
        assert(id == 0xdc || id == 0xe4 || id == 0x70);
        ++board_sets[id];
        break;
    case SHENG_BATTMGR_OP_USB_SET:
        assert(id == 5 && value && value <= (uint32_t)usb[4]);
        assert(usb[7] == 1 ? value <= 900000 : (usb[7] == 3 && value <= 1500000));
        ++limit_sets;
        usb[5] = (int32_t)value;
        break;
    default: assert(0);
    }
    memcpy(reply, out, 12);
    put(reply + 12, id);
    put(reply + 16, value);
    put(reply + 20, b->cursor == fail_field);
    return sheng_battmgr_receive(b, reply, sizeof reply);
}

static void cycle(ShengBattmgr *b)
{
    if (b->cursor >= BmFields) sheng_battmgr_refresh(b, 0);
    for (unsigned n = 0; n < 3 * BmFields; ++n) {
        int rc = transact(b);
        if (rc == BmCycleDone) return;
        assert(rc == BmAnswer);
    }
    assert(0 && "refresh failed to complete");
}

static void gauges(unsigned abi, int32_t remaining, int32_t full)
{
    unsigned a = abi == ShengAbi734 ? 0x8a : 0x86;
    unsigned b = abi == ShengAbi734 ? 0xa6 : 0x9e;
    board[a] = board[b] = remaining;
    board[a + 1] = board[b + 1] = full;
}

static void init(ShengBattmgr *b)
{
    sheng_battmgr_init(b);
    memset(board, 0, sizeof board);
    memset(board_reads, 0, sizeof board_reads);
    memset(board_sets, 0, sizeof board_sets);
    memset(usb, 0, sizeof usb);
    memset(battery, 0, sizeof battery);
    battery[0] = battery[2] = usb[0] = 1;
    battery[4] = 2500;
    battery[9] = -900000;
    battery[13] = 3200;
    battery[15] = 2150000;
    usb[4] = 1500000;
    usb[5] = 500000;
    usb[6] = usb[7] = board[7] = 8;
    limit_sets = 0;
    fail_field = -1;
}

static void identify(ShengBattmgr *b, unsigned abi)
{
    init(b);
    gauges(abi, 1100, 4400);
    sheng_battmgr_keyboard(b, 1);
    cycle(b);
    assert(!b->abi && b->candidate == abi && !b->keyboard_sets);
    cycle(b);
    assert(b->abi == abi && !b->keyboard_sets && !b->limit_due);
    cycle(b);
    assert(b->keyboard_sets == 1 && board_sets[abi == ShengAbi734 ? 0xe4 : 0xdc] == 1);
    assert(board_reads[abi == ShengAbi734 ? 0x2a : 0x26] == 1);
    assert(board_reads[abi == ShengAbi734 ? 0x18 : 0x14] == 1);
    assert(board_reads[abi == ShengAbi734 ? 0x33 : 0x2d] == 1);
}

static void layouts(void)
{
    ShengBattmgr b;
    ShengBatterySnapshot s;
    init(&b);
    sheng_battmgr_keyboard(&b, 1);
    sheng_battmgr_set_charge_limit(&b, 80);
    battery[4] = 100;
    board[0x8a] = 42; board[0x8b] = 0; board[0xa6] = 23; board[0xa7] = 26;
    cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    assert(!s.gauges_valid && s.percent == 1 && !s.fully_charged);
    battery[4] = 2500;
    gauges(ShengAbiOS1, 1100, 4400);
    gauges(ShengAbi734, 1100, 4400);
    for (int i = 0; i < 3; ++i) cycle(&b);
    assert(!b.abi && !b.candidate && !b.keyboard_sets && !b.suspend_sets && !b.limit_due);
    fail_field = BmGauge1Full; /* missing alternative table must not break a tie */
    cycle(&b); cycle(&b);
    assert(!b.abi && !b.candidate && !b.keyboard_sets);
    fail_field = -1;
    gauges(ShengAbi734, 0, 0);
    cycle(&b);
    assert(!b.abi && b.candidate == ShengAbiOS1);
    fail_field = BmOS1Full2;
    cycle(&b);
    assert(!b.abi && !b.candidate);
    fail_field = -1;
    cycle(&b); cycle(&b); cycle(&b);
    assert(b.abi == ShengAbiOS1 && board_sets[0xdc] == 1 && !board_sets[0xe4]);
    assert(!board_reads[0x70] && !board_sets[0x70] && !b.suspend_sets);
    identify(&b, ShengAbi734);
    sheng_battmgr_set_charge_limit(&b, 80);
    cycle(&b);
    assert(board_sets[0x70] == 1 && !board_sets[0xdc]);
    identify(&b, ShengAbiOS1);
    battery[4] = 100;
    gauges(ShengAbiOS1, 44000, 4400000);
    cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    assert(s.gauges_valid && s.raw_mah == 88 && s.percent == 1);
    board[0x9e] = -1;
    battery[9] = INT32_MIN;
    cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    assert(!s.gauges_valid && s.raw_mah == 2150 && s.percent == 1);
    assert(!s.current_ma && !s.charging);
    usb[0] = 0;
    battery[4] = INT32_MAX;
    cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    assert(!s.charge_known && !s.fully_charged && !s.critical && !s.warn);
}

static void ports(void)
{
    ShengBattmgr b;
    identify(&b, ShengAbi734);
    usb[6] = usb[7] = board[7] = 1;
    cycle(&b);
    assert(b.limit_due == 900000);
    b.ucsi_pd = 1;
    uint8_t request[24];
    assert(!sheng_battmgr_next(&b, request) && !b.limit_due && b.blocked_limits == 1);
    b.ucsi_pd = 0;
    for (int pd = 6; pd <= 8; ++pd) {
        int32_t *sources[] = {&usb[6], &usb[7], &board[7]};
        for (int i = 0; i < 3; ++i) {
            *sources[i] = pd;
            cycle(&b);
            assert(!b.limit_due && sheng_battmgr_port(&b) == pd);
            *sources[i] = 1;
        }
    }
    b.sourcing = 1;
    cycle(&b);
    assert(!b.limit_due);
    b.sourcing = 0; b.detached = 1;
    cycle(&b);
    assert(!b.limit_due);
    b.detached = 0;
    board[0x2a] = 1;
    cycle(&b);
    assert(!b.limit_due);
    board[0x2a] = 0;
    board[0x18] = 1;
    cycle(&b);
    assert(!b.limit_due);
    board[0x18] = 0;
    int invalid[] = {BmUsbMax, BmUsbOnline, BmUsbType, BmUsbLimit, BmUsbAdapter, BmRealType,
                     BmInputSuspend, BmPdVerified, BmTemperature, BmPresent};
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        fail_field = invalid[i];
        cycle(&b);
        assert(!b.limit_due);
    }
    fail_field = -1;
    for (int type = 0; type <= 5; ++type) {
        usb[6] = board[7] = type;
        usb[7] = type == 1 ? 3 : type;
        if (type == 3) usb[6] = 1;
        cycle(&b);
        assert(!b.limit_due);
    }
    usb[6] = usb[7] = board[7] = 1;
    battery[13] = 4400;
    cycle(&b);
    assert(!b.limit_due);
    battery[13] = 3200;
    b.awaiting_ucsi = 1;
    cycle(&b);
    assert(!b.limit_due);
    b.awaiting_ucsi = 0;
    b.sdp_limit_ua = 0;
    cycle(&b);
    assert(!b.limit_due);
    b.sdp_limit_ua = 900000;
    usb[4] = 500000;
    cycle(&b);
    assert(!b.limit_due && !limit_sets);
    usb[4] = 1500000; b.sdp_limit_ua = 3000000;
    cycle(&b);
    assert(b.limit_due == 900000);
    assert(transact(&b) == BmAnswer && limit_sets == 1 && usb[5] == 900000);
    usb[6] = usb[7] = board[7] = 3;
    cycle(&b);
    assert(b.limit_due == 1500000);
    assert(transact(&b) == BmAnswer && limit_sets == 2 && usb[5] == 1500000);
    usb[5] = 500000;
    usb[4] = 1200000;
    cycle(&b);
    assert(b.limit_due == 1200000);
    sheng_battmgr_cable_changed(&b);
    assert(!b.limit_due && !b.limit_tries);
    /* A cable replacement halfway through a cycle drains the previous
     * response without publishing, then restarts from the first field. */
    const unsigned count = b.cycles_done;
    while (b.cursor != BmUsbOnline) assert(transact(&b) == BmAnswer);
    assert(sheng_battmgr_next(&b, request) == 24);
    sheng_battmgr_cable_changed(&b);
    assert(b.mixed_cycle && !sheng_battmgr_next(&b, request));
    sheng_battmgr_timeout(&b);
    assert(b.cursor == BmStatus && !b.valid && !b.charge_known && !b.mixed_cycle);
    usb[6] = usb[7] = board[7] = 8;
    cycle(&b);
    assert(b.cycles_done == count + 1 && !b.mixed_cycle && !b.limit_due && limit_sets == 2);
}

static void connector(void)
{
    const uint32_t sink = 1u << 19, source = sink | (1u << 20), pd = sink | (3u << 16);
    ShengBattmgr b;
    identify(&b, ShengAbi734);
    b.awaiting_ucsi = 1;
    assert(!sheng_battmgr_connector(&b, pd, 1, 1, 1)); /* late first report, same boot cable */
    assert(b.ucsi_pd && !b.awaiting_ucsi && b.valid);
    assert(!sheng_battmgr_connector(&b, sink, 0, 0, 0) && !b.ucsi_pd);
    assert(sheng_battmgr_port(&b) == 8); /* ADSP PPS survives a UCSI mode dip */
    assert(sheng_battmgr_connector(&b, sink, 0, 1, 1) && !b.valid);
    assert(sheng_battmgr_connector(&b, source, 0, 0, 0) && b.sourcing);
    ShengBatterySnapshot snapshot;
    sheng_battmgr_snapshot(&b, &snapshot); /* no fresh USB_ONLINE yet */
    assert(snapshot.external_known && !snapshot.external && !snapshot.charging);
    ShengAcDebounce ac = {0};
    ac.effective = 1;
    int effective = 1;
    assert(sheng_battmgr_ac_debounce(&ac, snapshot.external_known, snapshot.external,
                                     sheng_battmgr_input_absent(&b), 500, &effective) == BmAcDebounceStable);
    assert(!effective && !ac.drop_pending);
    assert(!sheng_battmgr_connector(&b, source, 0, 0, 1));
    assert(sheng_battmgr_connector(&b, 0, 0, 1, 0) && b.detached && !b.sourcing);
    assert(sheng_battmgr_connector(&b, pd, 1, 0, 0) && b.ucsi_pd && !b.detached);
    uint8_t q[24], reply[24] = {0};
    assert(sheng_battmgr_next(&b, q) == 24);
    memcpy(reply, q, 12);
    put(reply + 12, word(q + 16));
    put(reply + 16, 1);
    assert(sheng_battmgr_connector(&b, 0, 0, 1, 0) && b.mixed_cycle);
    const uint32_t cycles = b.cycles_done;
    assert(sheng_battmgr_receive(&b, reply, sizeof reply) == BmAnswer);
    assert(b.cursor == BmStatus && b.cycles_done == cycles && !b.valid && !b.charge_known);
    assert(!b.in_flight && !b.mixed_cycle && b.slow_due);
}

static void publication(void)
{
    ShengBattmgr b;
    ShengBatterySnapshot s;
    ShengChargeMonitor m = {0};
    identify(&b, ShengAbi734);
    sheng_battmgr_snapshot(&b, &s);
    assert(s.charging && s.external && sheng_battmgr_charge_cycle(&b, &s, &m, 0, 0) == 8);
    battery[9] = 1000000;
    for (int i = 1; i <= 3; ++i) {
        cycle(&b);
        sheng_battmgr_snapshot(&b, &s);
        assert(s.external && s.current_ma == -1000 && s.charging == (i < 3));
    }
    fail_field = BmCurrent;
    cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    assert(!s.charging && b.no_gain == 3);
    fail_field = -1;
    battery[9] = -1200000;
    cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    assert(s.charging && !b.no_gain && s.current_ma == 1200);
    board[0x2a] = 1;
    cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    assert(!s.charging && s.charge_inhibited && !sheng_battmgr_charge_cycle(&b, &s, &m, 0, 10000));
    board[0x2a] = 0;
    fail_field = BmStatus;
    cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    assert(!s.status_known && s.external && !s.charging);
    fail_field = BmUsbOnline;
    cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    assert(s.external && !s.charging && !sheng_battmgr_charge_cycle(&b, &s, &m, 0, 18000));
    fail_field = BmTemperature;
    cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    assert(!s.temperature_valid && !sheng_battmgr_charge_cycle(&b, &s, &m, 0, 20000));
    fail_field = -1;
    b.sourcing = 1;
    cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    assert(!s.external && !s.charging && !sheng_battmgr_charge_cycle(&b, &s, &m, 0, 30000));
}

static void plateau(void)
{
    ShengBattmgr b;
    ShengBatterySnapshot s;
    ShengChargeMonitor m = {0};
    identify(&b, ShengAbi734);
    battery[9] = -200000;
    for (unsigned t = 0; t <= 180; t += 30) {
        cycle(&b);
        sheng_battmgr_snapshot(&b, &s);
        assert(sheng_battmgr_charge_cycle(&b, &s, &m, 1, t * 1000) == 8);
        assert(s.charging == (t < 180) && !b.limit_due && !b.suspend_sets);
    }
    gauges(ShengAbi734, 1108, 4400);
    cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    assert(sheng_battmgr_charge_cycle(&b, &s, &m, 1, 190000) == 8 && s.charging && !m.stalled);
    usb[6] = usb[7] = board[7] = 6;
    cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    assert(sheng_battmgr_charge_cycle(&b, &s, &m, 1, 195000) == 6 && m.start_ms == 195000);
    usb[6] = usb[7] = board[7] = 8;
    battery[4] = 9600;
    gauges(ShengAbi734, 4224, 4400);
    cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    assert(sheng_battmgr_charge_cycle(&b, &s, &m, 1, 200000) == 8 && !m.anchored);
}

static void monitor(void)
{
    ShengChargeMonitor m = {0};
    assert(sheng_charge_temperature_ok(&m, 0, 1, 4399));
    assert(!sheng_charge_temperature_ok(&m, 0, 1, 4400) && m.hot == ShengGuardHotEntry);
    sheng_charge_reset_progress(&m);
    assert(!sheng_charge_temperature_ok(&m, 0, 0, 0));
    assert(!sheng_charge_temperature_ok(&m, 0, 1, 4101));
    assert(sheng_charge_temperature_ok(&m, 0, 1, 4100));
    assert(sheng_charge_temperature_ok(&m, 1, 1, 4549));
    assert(!sheng_charge_temperature_ok(&m, 1, 1, 4550) && m.hot == ShengGuardHotActive);
    assert(!sheng_charge_temperature_ok(&m, 0, 1, 4300) && m.thermal_trips == 2);
    assert(sheng_charge_temperature_ok(&m, 0, 1, 3000));

    /* Shapes of two iPadOS captures: a weak host drains the pack and
     * a subsequent wall supply shows sustained progress. */
    for (unsigned t = 0; t <= 708; t += 12) {
        sheng_charge_progress(&m, t * 1000, 1, 0, 2008 - (int)(185 * t / 708), 2400 - (int)(300 * t / 708), 1);
        assert(m.stalled == (t >= 180));
    }
    assert(m.stalls == 1);
    /* Recover on the same cable from 1823 mAh, well below the initial 2008. */
    sheng_charge_progress(&m, 720000, 1, 0, 1838, 2100, 0);
    assert(!m.stalled && m.start_ms == 720000);
    sheng_charge_reset_progress(&m);
    for (unsigned t = 0; t <= 166; t += 2) {
        sheng_charge_progress(&m, (t + 750) * 1000, 1, 1, 1802 + (int)(639 * t / 166), 2100 + (int)(800 * t / 166), 0);
        assert(!m.stalled);
    }
    sheng_charge_reset_progress(&m);
    for (unsigned t = 0; t <= 360; t += 60) {
        sheng_charge_progress(&m, t * 1000, 1, 1, 1700, 1800, 0);
        assert(m.stalled == (t >= 360));
    }
    sheng_charge_progress(&m, 361000, 1, 1, 1715, 1800, 1);
    assert(!m.stalled);
    sheng_charge_progress(&m, 720000, 1, 1, 1715, 1800, 1); /* gap */
    assert(!m.stalled && m.start_ms == 720000);
    sheng_charge_progress(&m, 770000, 1, 1, -1, 1800, 1); /* gauge unavailable */
    assert(m.start_ms == 770000);
    sheng_charge_progress(&m, 800000, 1, 1, -1, -1, 1);
    assert(!m.anchored);
    sheng_charge_progress(&m, 810000, 0, 1, 8500, 9700, 1);
    assert(!m.anchored);
    /* A single dip at 180 s is not a sustained low-current interval. */
    for (unsigned t = 0; t <= 300; t += 60) {
        sheng_charge_progress(&m, t * 1000, 1, 0, 1750, 1800, t == 180);
        assert(!m.stalled);
    }
    sheng_charge_progress(&m, 360000, 1, 0, 1750, 1820, 0);
    assert(!m.stalled && m.start_ms == 360000);
}

static void protocol(void)
{
    ShengChargeAuth a;
    uint8_t req[SHENG_CHARGE_REQUEST_BYTES], reply[24] = {0};
    sheng_charge_auth_init(&a, NULL);
    a.enabled = a.online = 1;
    a.state = ChargeAdapterCheck;
    assert(!sheng_charge_auth_next(&a, 0, req)); /* no layout, no exchange */
    a.abi = ShengAbiOS1;
    assert(sheng_charge_auth_next(&a, 0, req) == 24 && word(req + 16) == 0x15);
    memcpy(reply, req, 12);
    put(reply + 12, 0x19);
    assert(!sheng_charge_auth_receive(&a, reply, sizeof reply, 1) && a.pending);
    put(reply + 12, 0x15);
    put(reply + 16, 1);
    assert(sheng_charge_auth_receive(&a, reply, sizeof reply, 2) && a.state == ChargeHostRole);
    a.host_ready = 1;
    assert(!sheng_charge_auth_next(&a, 2, req));
    assert(sheng_charge_auth_next(&a, a.due_ms, req) == 24 && word(req + 16) == 0x13);
    sheng_charge_auth_reconnect(&a, 300);
    assert(a.pending && a.cancelled && a.abi == ShengAbiOS1);
    put(reply + 12, 0x13);
    assert(sheng_charge_auth_receive(&a, reply, sizeof reply, 301) && !a.pending && !a.online);
    const uint8_t diag[] = {0x13, 0x15, 0x12, 0x2c, 0x2d, 0x27, 0x2b, 0xe7,
                            0x17, 0x18, 0x19, 0x1a, 0x1c, 0x1f, 0x8b, 9, 10, 11};
    assert(sizeof diag == ChargeDiagnosticCount);
    a.online = a.enabled = 1;
    a.state = ChargeDiagnostics;
    for (unsigned i = 0; i < sizeof diag; ++i) {
        assert(sheng_charge_auth_next(&a, 400, req) == 24 && word(req + 16) == diag[i]);
        put(reply + 12, diag[i]);
        assert(sheng_charge_auth_receive(&a, reply, i == 1 ? 16 : sizeof reply, 400));
        assert(a.diagnostic_cursor == i + 1);
    }
    assert(!(a.diagnostic_valid & (1u << 1)) && !a.mark_confirmed);
    assert(!sheng_charge_auth_next(&a, 400, req) && a.state == ChargeDone);
    a.state = ChargeHostRole;
    a.host_ready = -16;
    a.due_ms = 500;
    assert(sheng_charge_auth_next(&a, 500, req) == 24);
    assert(a.state == ChargeDiagnostics && a.result == -16);
    sheng_charge_auth_timeout(&a, 501);
    a.state = ChargeReverse;
    a.adapter_verified = 1;
    a.result = 0;
    assert(sheng_charge_auth_next(&a, 502, req) == 32);
    sheng_charge_auth_timeout(&a, 2502);
    assert(!a.adapter_verified && !a.mark_confirmed && a.result && a.state == ChargeCompensation);
    assert(sheng_charge_auth_next(&a, 2502, req) == 24 && word(req + 20) == 0);
}

static void pd_confirmation(void)
{
    for (unsigned abi = ShengAbiOS1; abi <= ShengAbi734; ++abi) {
        const unsigned verified_id = abi == ShengAbiOS1 ? 0x14 : 0x18;
        for (unsigned n = 0; n < 3; ++n) {
            ShengChargeAuth a;
            uint8_t request[SHENG_CHARGE_REQUEST_BYTES], reply[32] = {0};
            sheng_charge_auth_init(&a, NULL);
            a.abi = (uint8_t)abi;
            a.enabled = a.online = 1;
            a.state = ChargePdMark;
            a.adapter_verified = 1; /* simulate only the final acknowledgement */
            assert(sheng_charge_auth_next(&a, 0, request) == 24 && word(request + 16) == verified_id);
            assert(!a.mark_confirmed);
            memcpy(reply, request, 12);
            put(reply + 12, verified_id);
            put(reply + 20, n == 1 ? 1 : 0);
            assert(sheng_charge_auth_receive(&a, reply, n == 2 ? 32 : 24, 1));
            assert(a.mark_confirmed == (n == 0));
            sheng_charge_auth_reconnect(&a, 2);
            assert(!a.mark_confirmed && !a.online);
        }
    }
}

static void timing_and_history(void)
{
    assert(sheng_ucsi_remaining_ms(1500, 0, 0, 249) == 1251);
    assert(sheng_ucsi_remaining_ms(1500, 0, 1, 249) == 1);
    assert(!sheng_ucsi_remaining_ms(1500, 0, 1, 250));
    assert(!sheng_ucsi_remaining_ms(1500, 0, 0, 1500));
    assert(!sheng_ucsi_remaining_ms(0, 1, 0, 0));
    assert(sheng_ucsi_remaining_ms(3000, 1, 1, 1500) == 1500);
    ShengChargeHistory h = {0};
    ShengChargeRow row = {0};
    assert(sheng_charge_record(&h, &row, 0));
    assert(!sheng_charge_record(&h, &row, 1000));
    row.attachment = 1;
    assert(sheng_charge_record(&h, &row, 1001));
    for (unsigned i = 1; i <= 100; ++i) assert(sheng_charge_record(&h, &row, 1001 + 20000 * i));
    for (unsigned i = h.sequence - 64; i < h.sequence; ++i) {
        assert(h.rows[i % 64].sequence == (int)i + 1 && h.rows[i % 64].attachment == 1);
    }
}

int main(void)
{
    layouts();
    ports();
    connector();
    publication();
    plateau();
    monitor();
    protocol();
    pd_confirmation();
    timing_and_history();
    puts("PASS iPadOS charging: layouts, source roles, GLINK limits, net charge, thermal holds, PD, history");
    return 0;
}
