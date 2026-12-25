// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for Xiaomi Focus Pen 1st-Gen (M80p) pure-integer kernel modules:
//   - TouchPen.h (4-plane 0x1d decoder, tipStrength, M80p tilt LUT, PalmCooldown)
//   - TouchPenStroke.h (hover/contact/lift/edge-hold, hysteresis, capacitive pre-anchor,
//     2-frame fast-lift, pure-integer Q8/Q16 One-Euro filter)
//   - ShengPenHidCore.h (axis/pressure/tilt scaling, barrel isolation, 4-phase hover_move
//     dispatch planner, deterministic FNV-1a UUID v5 matching NativeLegacyDisplay)
//   - ShengPenPower.h (PMIC GLINK 0x53..0x5b encode/decode, double-MAC guard, timeout)

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../ShengPenHidCore.h"
#include "../ShengPenPower.h"
#include "../TouchPen.h"
#include "../TouchPenStroke.h"

static void put_le16(uint8_t *p, int16_t v) {
    uint16_t u = static_cast<uint16_t>(v);
    p[0] = static_cast<uint8_t>(u & 0xffu);
    p[1] = static_cast<uint8_t>((u >> 8) & 0xffu);
}

static void put_plane_short(uint8_t *plane, unsigned node, unsigned line, int16_t val) {
    // Nodes=40, Lines=12, RowMajor=false -> index = node * 12 + line
    put_le16(plane + (node * 12u + line) * 2u, val);
}

static void put_plane_long(uint8_t *plane, unsigned node, unsigned line, int16_t val) {
    // Nodes=60, Lines=8, RowMajor=true -> index = line * 60 + node
    put_le16(plane + (line * 60u + node) * 2u, val);
}

static void test_touch_pen_decode_and_tilt() {
    uint8_t payload[5160];
    memset(payload, 0, sizeof(payload));
    payload[shengPen::kindOffset] = shengPen::kind;

    // Empty planes must not decode.
    shengPen::Point pt = {};
    assert(!shengPen::decode(payload, sizeof(payload), false, pt));
    // Wrong kind must not decode.
    payload[shengPen::kindOffset] = 0x00;
    assert(!shengPen::decode(payload, sizeof(payload), false, pt));
    payload[shengPen::kindOffset] = shengPen::kind;

    uint8_t *p0 = payload + shengPen::planeOffset;
    uint8_t *p1 = p0 + shengPen::planeBytes;
    uint8_t *p2 = p1 + shengPen::planeBytes;
    uint8_t *p3 = p2 + shengPen::planeBytes;

    // Synthesize symmetric tip peak at short node 20 (centre=1056 -> 10560) and long node 30 (centre=1549 -> 15490)
    put_plane_short(p0, 19, 4, 400);
    put_plane_short(p0, 20, 4, 1200);
    put_plane_short(p0, 21, 4, 400);

    put_plane_long(p1, 29, 3, 400);
    put_plane_long(p1, 30, 3, 1200);
    put_plane_long(p1, 31, 3, 400);

    // Without ring signal, tip decodes and tilt stays neutral (0, 0).
    assert(shengPen::decode(payload, sizeof(payload), false, pt));
    assert(pt.x >= 15400 && pt.x <= 15580);
    // y is mirrored: shortMax - shortAxis = 20319 - 10560 = 9759
    assert(pt.y >= 9680 && pt.y <= 9840);
    assert(pt.tiltX == 0 && pt.tiltY == 0);
    // Symmetric 3-tap energy: 400 + 1200 + 400 = 2000 on both axes -> tipStrength == 2000.
    assert(pt.tipStrength == 2000);

    // Add ring shifted +1 long node (+500 in 0.1px -> +15 deg) and -2 short nodes (dy = 10560 - 9560 = +1000 -> ~59 deg)
    put_plane_short(p2, 17, 4, 300);
    put_plane_short(p2, 18, 4, 900);
    put_plane_short(p2, 19, 4, 300);

    put_plane_long(p3, 30, 3, 300);
    put_plane_long(p3, 31, 3, 900);
    put_plane_long(p3, 32, 3, 300);

    assert(shengPen::decode(payload, sizeof(payload), true, pt));
    assert(pt.tiltX >= 12 && pt.tiltX <= 18);
    assert(pt.tiltY >= 55 && pt.tiltY <= 62);

    // Direct M80p tilt LUT boundary verification.
    assert(shengPen::tilt(0) == 0);
    assert(shengPen::tilt(500) == 15);
    assert(shengPen::tilt(650) == 30);
    assert(shengPen::tilt(870) == 45);
    assert(shengPen::tilt(1010) == 60);
    assert(shengPen::tilt(1080) == 70);
    assert(shengPen::tilt(2000) == 70);
    assert(shengPen::tilt(-650) == -30);
    assert(shengPen::tilt(-1500) == -70);

    printf("[PASS] test_touch_pen_decode_and_tilt\n");
}

static void test_palm_cooldown() {
    shengPen::PalmCooldown pc = {};
    constexpr uint64_t ms = 1000000ull;

    // Inactive initially -> passes finger frames.
    assert(!pc.shouldDropFingerFrame(100 * ms, 1, 12));

    // Arm at t = 1000 ms (250 ms cooldown -> until 1250 ms).
    pc.arm(1000 * ms);
    assert(pc.shouldDropFingerFrame(1050 * ms, 1, 12));
    assert(pc.shouldDropFingerFrame(1249 * ms, 2, 12));
    assert(pc.dropped == 2u);

    // At t = 1250 ms cooldown expired, but full-slot burst guard (n == 12) STILL suppresses transition burst.
    assert(pc.shouldDropFingerFrame(1250 * ms, 12, 12));
    assert(pc.dropped == 3u);

    // Normal 1-finger touch after cooldown passes cleanly.
    assert(!pc.shouldDropFingerFrame(1260 * ms, 1, 12));
    // Clean empty frame disarms burst guard.
    assert(!pc.shouldDropFingerFrame(1270 * ms, 0, 12));
    assert(!pc.burstGuard);
    assert(!pc.shouldDropFingerFrame(1280 * ms, 12, 12));

    printf("[PASS] test_palm_cooldown\n");
}

static void test_sheng_pen_hid_core() {
    // Axis scaling 0..30479 -> 0..0x10000
    assert(sheng_pen_scale_axis_fixed(-10, SHENG_PEN_RAW_X_MAX) == 0);
    assert(sheng_pen_scale_axis_fixed(0, SHENG_PEN_RAW_X_MAX) == 0);
    assert(sheng_pen_scale_axis_fixed(SHENG_PEN_RAW_X_MAX, SHENG_PEN_RAW_X_MAX) == 0x10000);
    assert(sheng_pen_scale_axis_fixed(SHENG_PEN_RAW_X_MAX + 50, SHENG_PEN_RAW_X_MAX) == 0x10000);
    int32_t midX = sheng_pen_scale_axis_fixed(SHENG_PEN_RAW_X_MAX / 2, SHENG_PEN_RAW_X_MAX);
    assert(midX >= 0x7ff0 && midX <= 0x8010);

    // Pressure scaling 0..4095 -> 0..0x10000 (fixed) and 0..65535 (u16 integer mode)
    assert(sheng_pen_scale_pressure_fixed(0u, 4095u) == 0);
    assert(sheng_pen_scale_pressure_fixed(4095u, 4095u) == 0x10000);
    assert(sheng_pen_scale_pressure_fixed(6000u, 4095u) == 0x10000);
    int32_t halfP = sheng_pen_scale_pressure_fixed(2048u, 4095u);
    assert(halfP >= 0x7ff0 && halfP <= 0x8020);
    assert(sheng_pen_scale_pressure_u16(0u, 4095u) == 0u);
    assert(sheng_pen_scale_pressure_u16(4095u, 4095u) == 65535u);
    assert(sheng_pen_scale_pressure_u16(6000u, 4095u) == 65535u);
    assert(sheng_pen_scale_pressure_u16(100u, 0u) == 0u);
    uint32_t halfU16 = sheng_pen_scale_pressure_u16(2048u, 4095u);
    assert(halfU16 >= 32768u && halfU16 <= 32784u);
    assert(SHENG_PEN_PRESSURE_SCALE_NORM == 0u && SHENG_PEN_PRESSURE_SCALE_U16 == 1u);
    assert(SHENG_PEN_POINTER_RESOLUTION_FIXED == 26214400u);
    assert(SHENG_HID_USAGE_PAGE_DIGITIZER == 0x0du);
    assert(SHENG_HID_USAGE_DIG_PEN == 0x02u && SHENG_HID_USAGE_DIG_STYLUS == 0x20u);

    // Independent X/Y tilt scaling across all 3 tilt-scale modes
    assert(sheng_pen_scale_tilt_fixed(45, SHENG_PEN_TILT_SCALE_NORM) == 32768);
    assert(sheng_pen_scale_tilt_fixed(-45, SHENG_PEN_TILT_SCALE_NORM) == -32768);
    assert(sheng_pen_scale_tilt_fixed(90, SHENG_PEN_TILT_SCALE_NORM) ==
           sheng_pen_scale_tilt_fixed(70, SHENG_PEN_TILT_SCALE_NORM));
    assert(sheng_pen_scale_tilt_fixed(68, SHENG_PEN_TILT_SCALE_DEG) == (68 * 65536));
    assert(sheng_pen_scale_tilt_fixed(-11, SHENG_PEN_TILT_SCALE_DEG) == (-11 * 65536));
    assert(sheng_pen_scale_tilt_fixed(45, SHENG_PEN_TILT_SCALE_S16) == (16383 * 65536));
    assert(sheng_pen_scale_tilt_s16(0) == 0);
    assert(sheng_pen_scale_tilt_s16(45) == 16383);
    assert(sheng_pen_scale_tilt_s16(-45) == -16383);
    assert(sheng_pen_scale_tilt_s16(70) == 25485);
    assert(sheng_pen_scale_tilt_s16(90) == 25485);

    // Button mask & event mask helpers (including barrel-button isolation)
    assert(sheng_pen_hid_button_mask(0x01u, 0) == 0u);
    assert(sheng_pen_hid_button_mask(0x03u, 1) == 1u);
    assert(sheng_pen_hid_button_mask(0x07u, 1) == 3u);
    assert(sheng_pen_hid_button_mask(0x0du, 0) == 6u);
    assert(sheng_pen_hid_button_mask_ex(0x0fu, 1, 0u) == 1u);
    assert(sheng_pen_hid_button_mask_ex(0x0du, 0, 0u) == 0u);
    assert(sheng_pen_hid_button_mask_ex(0x0fu, 1, 1u) == 7u);
    assert(sheng_pen_scale_pressure_u16(0u, 8191u) == 0u);
    assert(sheng_pen_scale_pressure_u16(8191u, 8191u) == 65535u);
    uint32_t half8191 = sheng_pen_scale_pressure_u16(4096u, 8191u);
    assert(half8191 >= 32768u && half8191 <= 32784u);
    uint32_t em = sheng_pen_hid_event_mask(1, 0, 1, 0, 1, 1);
    assert(em == (SHENG_HID_DIG_EVENT_RANGE | SHENG_HID_DIG_EVENT_TOUCH |
                  SHENG_HID_DIG_EVENT_POSITION | SHENG_HID_DIG_EVENT_ATTRIBUTE));

    // Deterministic UUID v5 formatting matching NativeLegacyDisplay / NativeHidInput / ShengAlsHidCore bit-for-bit
    auto ref_native_uuid = [](uint64_t seed, char out[37]) {
        static const char label[] = "builtin-display-container";
        static const char hex[] = "0123456789ABCDEF";
        uint8_t u[16];
        uint64_t h = 0xcbf29ce484222325ull;
        for (unsigned i = 0; i < 8u; ++i) h = (h ^ ((seed >> (8u * i)) & 0xffu)) * 0x100000001b3ull;
        for (unsigned half = 0; half < 2u; ++half) {
            for (const char *c = label; *c; ++c) h = (h ^ (uint8_t)*c) * 0x100000001b3ull;
            h = (h ^ (uint64_t)half) * 0x100000001b3ull;
            for (unsigned i = 0; i < 8u; ++i) u[half * 8u + i] = (uint8_t)(h >> (8u * i));
        }
        u[6] = (uint8_t)((u[6] & 0x0fu) | 0x50u);
        u[8] = (uint8_t)((u[8] & 0x3fu) | 0x80u);
        unsigned p = 0;
        for (unsigned i = 0; i < 16u; ++i) {
            if (i == 4u || i == 6u || i == 8u || i == 10u) out[p++] = '-';
            out[p++] = hex[(u[i] >> 4) & 0xfu];
            out[p++] = hex[u[i] & 0xfu];
        }
        out[36] = '\0';
    };
    const uint64_t seeds[] = {0ULL, 0x0123456789abcdefULL, 0xdeadbeefcafebabeULL};
    for (uint64_t s : seeds) {
        char u1[37], uref[37];
        sheng_pen_format_container_uuid(s, u1);
        ref_native_uuid(s, uref);
        assert(strlen(u1) == 36u && strcmp(u1, uref) == 0);
        assert(u1[8] == '-' && u1[13] == '-' && u1[14] == '5' && u1[18] == '-' && u1[23] == '-');
        assert(u1[19] == '8' || u1[19] == '9' || u1[19] == 'A' || u1[19] == 'B');
    }
    char golden[37];
    sheng_pen_format_container_uuid(0x0123456789abcdefULL, golden);
    assert(strcmp(golden, "5FD4E93C-DF05-537D-9E08-44E95FB34827") == 0);
    assert(SHENG_HID_TRANSDUCER_TYPE_STYLUS == 0u);
    assert(SHENG_HID_TRANSDUCER_TYPE_FINGER == 2u);
    assert(SHENG_HID_FIELD_DIG_IDENTITY == 0x000b0006u);
    assert(SHENG_HID_FIELD_DIG_DISPLAY_INT == 0x000b0019u);
    assert(SHENG_HID_SUPPORTED_EVENT_MASK_DIG == (1ULL << 11));

    printf("[PASS] test_sheng_pen_hid_core\n");
}

static void test_pen_stroke_state_machine() {
    penStroke::StrokeState st = {};
    penStroke::Config cfg = {};
    cfg.tipStrengthMin = 0u;
    cfg.liftStrengthDropPct = 0u;
    cfg.preAnchorStr = 0u;
    cfg.filtMinMHz = 0u;
    cfg.tapSlopRaw = 60u;
    constexpr uint64_t ms = 1000000ull;

    // 1. Hover entry (pressure = 0)
    auto o = st.onFrame(100 * ms, 10000, 8000, 10, -5, 0, 95 * ms, true, 0, cfg);
    assert(o.action == penStroke::Action::Emit && o.inRange && !o.tipDown && o.pressure == 0);

    // 2. Contact onset with positive BLE pressure
    o = st.onFrame(110 * ms, 10100, 8050, 12, -4, 1500, 108 * ms, true, 0, cfg);
    assert(o.action == penStroke::Action::Emit && o.inRange && o.tipDown && o.pressure == 1500);

    // 3. Fast BLE cadence (< 60 ms x3) tightens maxAge from 500 ms -> 240 ms
    st.onFrame(125 * ms, 10200, 8100, 12, -4, 2200, 122 * ms, true, 0, cfg);
    st.onFrame(140 * ms, 10300, 8150, 12, -4, 2400, 136 * ms, true, 0, cfg);
    st.onFrame(155 * ms, 10400, 8200, 12, -4, 2600, 150 * ms, true, 0, cfg);
    assert(st.cadence.maxAgeNs == penStroke::pressureFastMaxAgeNs);

    // 4. Missed THP frame while BLE pressure is still fresh holds contact (no premature lift).
    o = st.onMissedFrame(170 * ms, 2600, 150 * ms, true, cfg);
    assert(o.action == penStroke::Action::None && st.tipDown && st.inRange);

    // 5. Explicit zero BLE pressure closes stroke cleanly at lastContactX/Y (10400, 8200) without drift!
    o = st.onFrame(180 * ms, 10999, 8999, 0, 0, 0, 178 * ms, true, 0, cfg);
    assert(o.action == penStroke::Action::Emit && o.inRange && !o.tipDown && o.lifting);
    assert(o.x == 10400 && o.y == 8200);

    // 6. Two hover misses release range cleanly.
    o = st.onMissedFrame(190 * ms, 0, 178 * ms, true, cfg);
    assert(o.action == penStroke::Action::None);
    o = st.onMissedFrame(200 * ms, 0, 178 * ms, true, cfg);
    assert(o.action == penStroke::Action::ReleaseRange && !o.inRange && !st.inRange);

    // 7. Edge-hold window: contact started near edge gets 300 ms limit when BLE is fresh.
    st.resetAll();
    st.onFrame(500 * ms, 100, 100, 0, 0, 1800, 498 * ms, true, 0, cfg);
    assert(st.edgeStarted);
    o = st.onTimeoutTick(720 * ms, 1800, 700 * ms, true, cfg);
    assert(o.action == penStroke::Action::None && st.inRange && st.tipDown);
    o = st.onTimeoutTick(810 * ms, 1800, 800 * ms, true, cfg);
    assert(o.action == penStroke::Action::ReleaseRange && !st.inRange);

    printf("[PASS] test_pen_stroke_state_machine\n");
}

static void test_pen_stroke_hysteresis_and_fast_lift() {
    penStroke::StrokeState st = {};
    penStroke::Config cfg = {};
    cfg.tapSlopRaw = 60u;
    cfg.tipStrengthMin = 0u;
    cfg.liftStrengthDropPct = 0u;
    cfg.preAnchorStr = 0u;
    cfg.filtMinMHz = 0u;
    constexpr uint64_t ms = 1000000ull;

    // 1. Default hysteresis (180 down / 80 up) rejects M80p 0g hover noise 1..179.
    auto o = st.onFrame(100 * ms, 10000, 8000, 0, 0, 164, 98 * ms, true, 1200, cfg);
    assert(o.action == penStroke::Action::Emit && o.inRange && !o.tipDown && o.pressure == 0);
    o = st.onFrame(104 * ms, 10010, 8005, 0, 0, 179, 102 * ms, true, 1200, cfg);
    assert(!o.tipDown && o.pressure == 0);
    o = st.onFrame(108 * ms, 10020, 8010, 0, 0, 180, 106 * ms, true, 1800, cfg);
    assert(o.tipDown && o.pressure == 180 && st.dragLatched);
    o = st.onFrame(112 * ms, 10025, 8012, 0, 0, 80, 110 * ms, true, 1800, cfg);
    assert(o.tipDown && o.pressure == 80);
    o = st.onFrame(116 * ms, 10050, 8030, 0, 0, 79, 114 * ms, true, 900, cfg);
    assert(!o.tipDown && o.lifting && o.pressure == 0);
    assert(o.x == 10020 && o.y == 8010);

    // 2. releaseRange(nowNs) stamps liftNs so re-entering hover never resurrects stale positive BLE.
    st.resetAll();
    o = st.onFrame(200 * ms, 12000, 9000, 0, 0, 1200, 198 * ms, true, 2000, cfg);
    assert(o.tipDown && st.inRange);
    auto rel = st.releaseRange(210 * ms);
    assert(rel.action == penStroke::Action::ReleaseRange && rel.lifting && !st.inRange);
    assert(st.liftNs >= 210 * ms);
    o = st.onFrame(230 * ms, 12500, 9500, 0, 0, 1200, 198 * ms, true, 1000, cfg);
    assert(o.inRange && !o.tipDown && o.pressure == 0);
    o = st.onFrame(240 * ms, 12500, 9500, 0, 0, 500, 235 * ms, true, 2000, cfg);
    assert(o.inRange && o.tipDown && o.pressure == 500);

    // 3. 315 ms BLE reporting gap does not split a continuous stroke under default bleStaleMs=360.
    st.resetAll();
    st.onFrame(1000 * ms, 10000, 10000, 0, 0, 1500, 998 * ms, true, 2000, cfg);
    st.onFrame(1020 * ms, 10100, 10000, 0, 0, 1600, 1018 * ms, true, 2000, cfg);
    st.onFrame(1040 * ms, 10200, 10000, 0, 0, 1700, 1038 * ms, true, 2000, cfg);
    st.onFrame(1060 * ms, 10300, 10000, 0, 0, 1800, 1058 * ms, true, 2000, cfg);
    assert(st.cadence.maxAgeNs == penStroke::pressureFastMaxAgeNs);
    o = st.onFrame(1373 * ms, 10800, 10000, 0, 0, 1800, 1058 * ms, true, 2000, cfg);
    assert(o.tipDown && o.pressure == 1800);
    o = st.onFrame(1423 * ms, 10900, 10000, 0, 0, 1800, 1058 * ms, true, 2000, cfg);
    assert(!o.tipDown && o.lifting && o.x == 10800 && o.y == 10000);

    // 4. Click-anchor / tap-slop stabilizer.
    st.resetAll();
    o = st.onFrame(2000 * ms, 15000, 10000, 0, 0, 900, 1998 * ms, true, 2000, cfg);
    assert(o.tipDown && o.x == 15000 && o.y == 10000 && st.dragLatched);
    o = st.onFrame(2010 * ms, 15040, 10040, 0, 0, 950, 2008 * ms, true, 2000, cfg);
    assert(o.tipDown && o.x == 15000 && o.y == 10000 && st.dragLatched);
    o = st.onFrame(2020 * ms, 15060, 10000, 0, 0, 950, 2018 * ms, true, 2000, cfg);
    assert(o.tipDown && o.x == 15060 && o.y == 10000 && !st.dragLatched);
    o = st.onFrame(2030 * ms, 15200, 10200, 0, 0, 0, 2028 * ms, true, 500, cfg);
    assert(!o.tipDown && o.lifting && o.x == 15060 && o.y == 10000);

    // 5. 240 Hz capacitive tipStrengthMin onset gate & 2-frame liftStrengthDropPct fast-lift.
    st.resetAll();
    penStroke::Config capCfg = cfg;
    capCfg.tipStrengthMin = 1500u;
    capCfg.liftStrengthDropPct = 50u;
    o = st.onFrame(3000 * ms, 10000, 10000, 0, 0, 500, 2998 * ms, true, 1100, capCfg);
    assert(!o.tipDown && o.pressure == 0);
    o = st.onFrame(3004 * ms, 10000, 10000, 0, 0, 500, 3002 * ms, true, 2400, capCfg);
    assert(o.tipDown && st.contactPeakStrength == 2400);
    o = st.onFrame(3008 * ms, 10010, 10000, 0, 0, 500, 3002 * ms, true, 1000, capCfg);
    assert(o.tipDown && st.lowStrengthStreak == 1u);
    o = st.onFrame(3012 * ms, 10020, 10000, 0, 0, 500, 3002 * ms, true, 900, capCfg);
    assert(!o.tipDown && o.lifting && o.x == 10000 && o.y == 10000);
    o = st.onFrame(3016 * ms, 10030, 10000, 0, 0, 500, 3002 * ms, true, 2400, capCfg);
    assert(!o.tipDown && o.pressure == 0);

    printf("[PASS] test_pen_stroke_hysteresis_and_fast_lift\n");
}

static void test_pen_stroke_one_euro_and_pre_anchor() {
    constexpr uint64_t ms = 1000000ull;
    constexpr uint64_t dt240 = 4167000ull; // 240 Hz

    // Verify default Config values.
    penStroke::Config defCfg = {};
    assert(defCfg.tipDownThresh == 180u && defCfg.tipUpThresh == 80u);
    assert(defCfg.bleStaleMs == 360u && defCfg.tapSlopRaw == 90u);
    assert(defCfg.tipStrengthMin == 700u && defCfg.liftStrengthDropPct == 55u);
    assert(defCfg.preAnchorStr == 850u && defCfg.filtMinMHz == 2500u && defCfg.filtBeta == 150u);

    // 1. Pure-integer One-Euro filter attenuates stationary +-80 raw jitter to < 10 raw.
    penStroke::StrokeState st = {};
    st.onFrame(100 * ms, 10000, 10000, 0, 0, 0, 95 * ms, true, 400, defCfg);
    int minOutX = 30479, maxOutX = 0;
    for (int i = 1; i <= 60; ++i) {
        const int jitter = (i & 1) ? 80 : -80;
        auto o = st.onFrame(100 * ms + static_cast<uint64_t>(i) * dt240,
                            10000 + jitter, 10000 - jitter, 0, 0, 0, 95 * ms, true, 400, defCfg);
        if (i >= 30) {
            if (o.x < minOutX) minOutX = o.x;
            if (o.x > maxOutX) maxOutX = o.x;
        }
    }
    assert((maxOutX - minOutX) < 10);

    // 2. Fast drawing stroke (400 raw / 4.167 ms) tracks within < 3 ms (< 288 raw).
    st.resetAll();
    int rawPos = 5000;
    st.onFrame(500 * ms, rawPos, 10000, 0, 0, 1200, 498 * ms, true, 1200, defCfg);
    int lastOutX = 5000;
    for (int i = 1; i <= 10; ++i) {
        rawPos += 400;
        auto o = st.onFrame(500 * ms + static_cast<uint64_t>(i) * dt240,
                            rawPos, 10000, 0, 0, 1200, 498 * ms + static_cast<uint64_t>(i) * dt240,
                            true, 1200, defCfg);
        lastOutX = o.x;
    }
    assert(rawPos - lastOutX >= 0 && rawPos - lastOutX < 288);

    // 3. Zero fly-in on fresh range entry.
    auto rel = st.releaseRange(600 * ms);
    assert(rel.action == penStroke::Action::ReleaseRange && !st.filterValid);
    auto reenter = st.onFrame(620 * ms, 25000, 15000, 0, 0, 0, 615 * ms, true, 400, defCfg);
    assert(reenter.x == 25000 && reenter.y == 15000);

    // 4. filtMinMHz == 0 bypasses filter cleanly.
    penStroke::Config noFilt = defCfg;
    noFilt.filtMinMHz = 0u;
    auto rawJump = st.onFrame(624 * ms, 25050, 15040, 0, 0, 0, 615 * ms, true, 400, noFilt);
    assert(rawJump.x == 25050 && rawJump.y == 15040);

    // 5. Capacitive pre-anchor bridges 70 ms BLE lag and rescues fast taps.
    st.resetAll();
    penStroke::Config preCfg = defCfg;
    preCfg.filtMinMHz = 0u;
    auto o = st.onFrame(1000 * ms, 10000, 10000, 0, 0, 0, 990 * ms, true, 400, preCfg);
    assert(!st.preAnchorActive && !o.tipDown);
    o = st.onFrame(1004 * ms, 10000, 10000, 0, 0, 0, 990 * ms, true, 1150, preCfg);
    assert(st.preAnchorActive && st.preAnchorX == 10000 && st.preAnchorY == 10000 && !o.tipDown);
    o = st.onFrame(1040 * ms, 10045, 10030, 0, 0, 0, 990 * ms, true, 1180, preCfg);
    assert(o.x == 10000 && o.y == 10000 && !o.tipDown);
    o = st.onFrame(1074 * ms, 10060, 10040, 0, 0, 900, 1072 * ms, true, 550, preCfg);
    assert(o.tipDown && o.pressure == 900 && o.x == 10000 && o.y == 10000);
    assert(st.lowStrengthStreak == 1u);
    o = st.onFrame(1078 * ms, 10120, 10090, 0, 0, 900, 1072 * ms, true, 400, preCfg);
    assert(!o.tipDown && o.lifting && o.x == 10000 && o.y == 10000);

    // 6. Fast swipe before BLE arrives slides pre-anchor forward.
    st.resetAll();
    st.onFrame(2000 * ms, 10000, 10000, 0, 0, 0, 1990 * ms, true, 1100, preCfg);
    assert(st.preAnchorX == 10000);
    st.onFrame(2012 * ms, 10200, 10000, 0, 0, 0, 1990 * ms, true, 1150, preCfg);
    assert(st.preAnchorX == 10200);
    o = st.onFrame(2020 * ms, 10210, 10000, 0, 0, 1200, 2018 * ms, true, 1150, preCfg);
    assert(o.tipDown && o.x == 10200);

    // 7. preAnchorStr == 0 bypasses pre-anchor cleanly.
    st.resetAll();
    penStroke::Config noPreCfg = preCfg;
    noPreCfg.preAnchorStr = 0u;
    st.onFrame(2500 * ms, 10000, 10000, 0, 0, 0, 2490 * ms, true, 1150, noPreCfg);
    assert(!st.preAnchorActive);
    o = st.onFrame(2520 * ms, 10050, 10000, 0, 0, 900, 2518 * ms, true, 550, noPreCfg);
    assert(!o.tipDown);

    // 8. Simultaneous lift + range-release preserves out.lifting == true.
    st.resetAll();
    st.onFrame(3000 * ms, 12000, 9000, 0, 0, 1500, 2998 * ms, true, 1200, preCfg);
    o = st.onTimeoutTick(3110 * ms, 0, 3108 * ms, true, preCfg);
    assert(o.action == penStroke::Action::ReleaseRange && !o.inRange && !o.tipDown && o.lifting);
    assert(o.x == 12000 && o.y == 9000);

    // 9. tipUpThresh > tipDownThresh clamping & tapSlopRaw == 0 bypass.
    penStroke::Config clampCfg = preCfg;
    clampCfg.tipDownThresh = 150u;
    clampCfg.tipUpThresh = 300u;
    clampCfg.tapSlopRaw = 0u;
    assert(clampCfg.effectiveTipUp() == 150u);
    st.resetAll();
    o = st.onFrame(4000 * ms, 8000, 8000, 0, 0, 200, 3998 * ms, true, 1100, clampCfg);
    assert(o.tipDown && !st.dragLatched);
    o = st.onFrame(4004 * ms, 8005, 8003, 0, 0, 200, 3998 * ms, true, 1100, clampCfg);
    assert(o.tipDown && o.x == 8005 && o.y == 8003);

    // 10. ShengPenHidCore 4-phase hover_move=0 vs hover_move=1 dispatch planner.
    auto pl = sheng_pen_hid_plan_dispatch(0, 1, 0, 0, 0);
    assert(pl.count == 0u);
    pl = sheng_pen_hid_plan_dispatch(0, 1, 1, 0, 0);
    assert(pl.count == 2u && pl.steps[0].in_range == 1u && pl.steps[0].touch == 0u &&
           pl.steps[1].in_range == 1u && pl.steps[1].touch == 1u);
    pl = sheng_pen_hid_plan_dispatch(0, 1, 1, 1, 1);
    assert(pl.count == 1u && pl.steps[0].in_range == 1u && pl.steps[0].touch == 1u);
    pl = sheng_pen_hid_plan_dispatch(0, 1, 0, 1, 1);
    assert(pl.count == 2u && pl.steps[0].in_range == 1u && pl.steps[0].touch == 0u &&
           pl.steps[1].in_range == 0u && pl.steps[1].touch == 0u);
    pl = sheng_pen_hid_plan_dispatch(0, 1, 0, 1, 0);
    assert(pl.count == 1u && pl.steps[0].in_range == 0u && pl.steps[0].touch == 0u);
    pl = sheng_pen_hid_plan_dispatch(1, 1, 0, 0, 0);
    assert(pl.count == 1u && pl.steps[0].in_range == 1u && pl.steps[0].touch == 0u);
    pl = sheng_pen_hid_plan_dispatch(1, 0, 0, 0, 0);
    assert(pl.count == 0u);

    printf("[PASS] test_pen_stroke_one_euro_and_pre_anchor\n");
}

static void make_glink_reply(uint8_t out[24], uint32_t prop, uint32_t val, int32_t result) {
    pen_power_put(out + 0, 32778u);
    pen_power_put(out + 4, 1u);
    pen_power_put(out + 8, 0x50u);
    pen_power_put(out + 12, prop);
    pen_power_put(out + 16, val);
    pen_power_put(out + 20, static_cast<uint32_t>(result));
}

static void test_sheng_pen_power() {
    ShengPenPower pp;
    pen_power_init(&pp);
    pen_power_begin(&pp, 1000u);

    uint32_t expected_vals[PenPowerFields] = {
        0x11223344u, // PenMacLow
        0x00005566u, // PenMacHigh
        120u,        // PenIout
        5000u,       // PenVout
        85u,         // PenSoc
        1u,          // PenHall3
        0u,          // PenHall4
        2u,          // PenTxState
        0u           // PenPlaceError
    };

    uint8_t req[24], rsp[24];
    int rc = 0;
    for (unsigned step = 0; step < PenPowerFields + 2; ++step) {
        assert(pen_power_next(&pp, req) == 24u);
        assert(pen_power_u32(req) == 32778u);
        assert(pen_power_u32(req + 8) == 0x50u);
        uint32_t prop = pen_power_u32(req + 16);
        assert(prop >= 0x53u && prop < 0x53u + PenPowerFields);
        make_glink_reply(rsp, prop, expected_vals[prop - 0x53u], 0);
        rc = pen_power_receive(&pp, rsp, sizeof(rsp), 1000u + step * 10u);
        assert(rc == (step + 1 == PenPowerFields + 2 ? 2 : 1));
    }
    assert(pp.valid == ((1u << PenPowerFields) - 1u));
    assert(pp.value[PenMacLow] == 0x11223344u);
    assert(pp.value[PenMacHigh] == 0x00005566u);
    assert(pp.value[PenSoc] == 85u);
    assert(pp.value[PenHall3] == 1u);

    // Double-MAC mismatch mid-cycle must clear MAC valid bits (bits 0..1).
    pen_power_begin(&pp, 3000u);
    for (unsigned step = 0; step < PenPowerFields + 2; ++step) {
        assert(pen_power_next(&pp, req) == 24u);
        uint32_t prop = pen_power_u32(req + 16);
        uint32_t val = expected_vals[prop - 0x53u];
        if (step == PenPowerFields) val ^= 0xffu;
        make_glink_reply(rsp, prop, val, 0);
        rc = pen_power_receive(&pp, rsp, sizeof(rsp), 3000u + step * 10u);
    }
    assert(rc == 2);
    assert((pp.valid & 3u) == 0u);
    assert((pp.valid & (1u << PenSoc)) != 0u);

    // Timeout advances cursor and increments error count.
    pen_power_begin(&pp, 6000u);
    assert(pen_power_next(&pp, req) == 24u);
    assert(pen_power_timeout(&pp, 6500u) == 1);
    assert(pp.last_result == -60 && pp.errors >= 1u);

    printf("[PASS] test_sheng_pen_power\n");
}

int main() {
    test_touch_pen_decode_and_tilt();
    test_palm_cooldown();
    test_sheng_pen_hid_core();
    test_pen_stroke_state_machine();
    test_pen_stroke_hysteresis_and_fast_lift();
    test_pen_stroke_one_euro_and_pre_anchor();
    test_sheng_pen_power();
    printf("ALL SHENG PEN KERNEL HOST TESTS PASSED (7/7)\n");
    return 0;
}
