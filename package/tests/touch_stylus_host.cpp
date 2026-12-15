// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../TouchStylusHid.cpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

static unsigned checks;
#define CHECK(x) do {if (!(x)) {std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1);} ++checks;} while (0)

static void putLe16(uint8_t *dst, int16_t v) {
    const uint16_t u = static_cast<uint16_t>(v);
    dst[0] = static_cast<uint8_t>(u & 0xffu);
    dst[1] = static_cast<uint8_t>(u >> 8);
}

static void putLe32(uint8_t *dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xffu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xffu);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xffu);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xffu);
}

static void writePlanePeak(uint8_t *plane, unsigned nodes, unsigned lines, bool rowMajor,
                           unsigned peakNode, unsigned peakLine, int16_t centre, int16_t left, int16_t right,
                           int16_t background = 20) {
    for (unsigned n = 0; n < nodes; ++n) {
        for (unsigned l = 0; l < lines; ++l) {
            const unsigned idx = rowMajor ? (l * nodes + n) : (n * lines + l);
            putLe16(plane + idx * 2, background);
        }
    }
    auto set = [&](int node, unsigned line, int16_t delta) {
        if (node < 0 || static_cast<unsigned>(node) >= nodes || line >= lines) return;
        const unsigned idx = rowMajor ? (line * nodes + static_cast<unsigned>(node))
                                      : (static_cast<unsigned>(node) * lines + line);
        putLe16(plane + idx * 2, static_cast<int16_t>(background + delta));
    };
    set(static_cast<int>(peakNode) - 1, peakLine, left);
    set(static_cast<int>(peakNode), peakLine, centre);
    set(static_cast<int>(peakNode) + 1, peakLine, right);
}

// Parse the HID Digitizer Stylus descriptor globals & items to verify exact 12-byte report layout and physical units.
static void checkStylusDescriptor() {
    size_t descLen = 0;
    const uint8_t *desc = sheng_stylus_hid_descriptor(&descLen);
    CHECK(desc && descLen > 32);

    struct Globals {int32_t v[16] = {};};
    Globals g;
    std::vector<Globals> stack;
    std::vector<uint32_t> usages;
    unsigned totalReportBits = 0;
    bool sawX = false, sawY = false, sawPressure = false, sawTiltX = false, sawTiltY = false, sawTwist = false;

    for (size_t i = 0; i < descLen;) {
        const uint8_t tag = desc[i++];
        const unsigned size = (tag & 3) == 3 ? 4 : (tag & 3);
        const unsigned type = (tag >> 2) & 3;
        const unsigned key = tag >> 4;
        CHECK(i + size <= descLen);
        uint32_t value = 0;
        for (unsigned j = 0; j < size; ++j) value |= uint32_t(desc[i++]) << (8 * j);

        if (type == 1) {
            if (key == 10) stack.push_back(g);
            else if (key == 11) {CHECK(!stack.empty()); g = stack.back(); stack.pop_back();}
            else {
                if ((key == 1 || key == 3) && size && size < 4 && (value & (1u << (size * 8 - 1))))
                    value |= ~((1u << (size * 8)) - 1);
                g.v[key] = static_cast<int32_t>(value);
            }
        } else if (type == 2) {
            if (key == 0) usages.push_back(value);
        } else if (type == 0) {
            if (key == 8) { // Input item
                CHECK(g.v[8] == SHENG_STYLUS_HID_REPORT_ID);
                const unsigned bits = static_cast<unsigned>(g.v[7] * g.v[9]);
                totalReportBits += bits;
                for (size_t uIdx = 0; uIdx < usages.size(); ++uIdx) {
                    const uint32_t u = usages[uIdx];
                    if (g.v[0] == 0x01 && u == 0x30) {
                        // X axis: 0..32767 logical, 25.38 cm physical (unit 0x11, exp -2 -> 14)
                        CHECK(g.v[1] == 0 && g.v[2] == 32767 && g.v[3] == 0 && g.v[4] == 2538);
                        CHECK(g.v[6] == 0x11 && (g.v[5] & 0x0f) == 0x0e && g.v[7] == 16);
                        sawX = true;
                    } else if (g.v[0] == 0x01 && u == 0x31) {
                        // Y axis: 0..32767 logical, 16.92 cm physical
                        CHECK(g.v[1] == 0 && g.v[2] == 32767 && g.v[3] == 0 && g.v[4] == 1692);
                        CHECK(g.v[6] == 0x11 && (g.v[5] & 0x0f) == 0x0e && g.v[7] == 16);
                        sawY = true;
                    } else if (g.v[0] == 0x0d && u == 0x30) {
                        // Tip Pressure: 0..16383 (14-bit range in 16-bit field), unit cleared
                        CHECK(g.v[1] == 0 && g.v[2] == 16383 && g.v[6] == 0 && g.v[5] == 0 && g.v[7] == 16);
                        sawPressure = true;
                    } else if (g.v[0] == 0x0d && u == 0x3d) {
                        CHECK(g.v[1] == -90 && g.v[2] == 90 && g.v[6] == 0x14 && g.v[7] == 8);
                        sawTiltX = true;
                    } else if (g.v[0] == 0x0d && u == 0x3e) {
                        CHECK(g.v[1] == -90 && g.v[2] == 90 && g.v[6] == 0x14 && g.v[7] == 8);
                        sawTiltY = true;
                    } else if (g.v[0] == 0x0d && u == 0x41) {
                        CHECK(g.v[1] == 0 && g.v[2] == 359 && g.v[6] == 0x14 && g.v[7] == 16);
                        sawTwist = true;
                    }
                }
            }
            usages.clear();
        }
    }
    CHECK(stack.empty());
    CHECK(sawX && sawY && sawPressure && sawTiltX && sawTiltY && sawTwist);
    // 1 byte report ID + 88 payload bits (11 bytes) == 12 bytes total.
    CHECK(totalReportBits == (SHENG_STYLUS_HID_REPORT_BYTES - 1) * 8);
}

static void checkProfilesAndThpDecode() {
    // 1. BLE model identification & NT36532E host command 0x7b payloads.
    CHECK(sheng_stylus_identify_ble(SHENG_STYLUS_BLE_BUS, 0x0022, 0x4d80) == ShengStylusM80p);
    CHECK(sheng_stylus_identify_ble(SHENG_STYLUS_BLE_BUS, 0x0022, 0x5081) == ShengStylusP81c);
    CHECK(sheng_stylus_identify_ble(SHENG_STYLUS_BLE_BUS, 0x0022, 0x1234) == ShengStylusNone);
    CHECK(sheng_stylus_identify_ble(0x0003, 0x0022, 0x4d80) == ShengStylusNone);

    uint8_t cmd[2] = {};
    sheng_stylus_host_switch_cmd(ShengStylusNone, cmd);
    CHECK(cmd[0] == 0x7b && cmd[1] == 0);
    sheng_stylus_host_switch_cmd(ShengStylusM80p, cmd);
    CHECK(cmd[0] == 0x7b && cmd[1] == 1);
    sheng_stylus_host_switch_cmd(ShengStylusP81c, cmd);
    CHECK(cmd[0] == 0x7b && cmd[1] == 3);

    // 2. THP format validation & tip/ring coordinate + per-model tilt decoding.
    std::vector<uint8_t> payload(SHENG_STYLUS_THP_PAYLOAD_LEN, 0);
    putLe32(payload.data() + SHENG_STYLUS_THP_FORMAT_OFFSET, SHENG_STYLUS_THP_FORMAT_A);
    CHECK(sheng_stylus_thp_format_valid(payload.data(), payload.size()) == 1);
    putLe32(payload.data() + SHENG_STYLUS_THP_FORMAT_OFFSET, SHENG_STYLUS_THP_FORMAT_B);
    CHECK(sheng_stylus_thp_format_valid(payload.data(), payload.size()) == 1);
    putLe32(payload.data() + SHENG_STYLUS_THP_FORMAT_OFFSET, 0x12345678u);
    CHECK(sheng_stylus_thp_format_valid(payload.data(), payload.size()) == 0);
    putLe32(payload.data() + SHENG_STYLUS_THP_FORMAT_OFFSET, SHENG_STYLUS_THP_FORMAT_A);

    payload[SHENG_STYLUS_KIND_OFFSET] = SHENG_STYLUS_KIND_BYTE;
    payload[SHENG_STYLUS_MUTUAL_IDX_OFFSET] = 2u;
    payload[SHENG_STYLUS_SPECIAL_STATE_OFFSET] = 1u;

    uint8_t *planes = payload.data() + SHENG_STYLUS_PLANE_OFFSET;
    // Tip at short node 20 (centre 1056 -> 10560) and long node 30 (centre 1549 -> 15490).
    // Ring shifted by +1 long node (+500 in 0.1-pitch units, i.e. node 31 = 1599 -> 15990, dx = +500).
    // On M80p (distances {0, 500, ...} -> {0, 15, ...}), dx = +500 => tilt_x = +15 deg.
    // On P81c (distances {0, 290, 370, 490, 600, 640} -> {0, 15, 30, 45, 60, 70}), dx = +500 => 46 deg!
    writePlanePeak(planes + 0 * SHENG_STYLUS_PLANE_BYTES, 40, 12, false, 20, 4, 900, 300, 300);
    writePlanePeak(planes + 1 * SHENG_STYLUS_PLANE_BYTES, 60, 8, true, 30, 3, 950, 320, 320);
    writePlanePeak(planes + 2 * SHENG_STYLUS_PLANE_BYTES, 40, 12, false, 20, 4, 600, 200, 200);
    writePlanePeak(planes + 3 * SHENG_STYLUS_PLANE_BYTES, 60, 8, true, 31, 3, 620, 210, 210);

    sheng_stylus_point ptM80p = {}, ptP81c = {};
    CHECK(sheng_stylus_decode_thp(ShengStylusM80p, payload.data(), payload.size(), 0, &ptM80p) == 1);
    CHECK(sheng_stylus_decode_thp(ShengStylusP81c, payload.data(), payload.size(), 0, &ptP81c) == 1);
    CHECK(ptM80p.x == 15490 && ptM80p.y == SHENG_STYLUS_Y_MAX - 10560);
    CHECK(ptM80p.ring_valid == 1 && ptM80p.mutual_block == 2 && ptM80p.special_state == 1);
    CHECK(ptM80p.tilt_x == 15 && ptM80p.tilt_y == 0);
    CHECK(ptP81c.tilt_x == 46 && ptP81c.tilt_y == 0);

    // 3. Stray palm interference on ring plane far from tip (>= 3 nodes away) is rejected cleanly (neutral tilt, tip preserved).
    writePlanePeak(planes + 3 * SHENG_STYLUS_PLANE_BYTES, 60, 8, true, 5, 6, 1400, 400, 400);
    sheng_stylus_point ptPalm = {};
    CHECK(sheng_stylus_decode_thp(ShengStylusP81c, payload.data(), payload.size(), 1, &ptPalm) == 1);
    CHECK(ptPalm.x == 15490 && ptPalm.ring_valid == 0 && ptPalm.tilt_x == 0 && ptPalm.tilt_y == 0);

    // 4. Hysteresis: weak tip energy 230 fails acquisition (threshold 260) but succeeds while tracking (threshold 200).
    writePlanePeak(planes + 0 * SHENG_STYLUS_PLANE_BYTES, 40, 12, false, 20, 4, 150, 40, 40);
    CHECK(sheng_stylus_decode_thp(ShengStylusM80p, payload.data(), payload.size(), 0, &ptM80p) == 0);
    CHECK(sheng_stylus_decode_thp(ShengStylusM80p, payload.data(), payload.size(), 1, &ptM80p) == 1);
}

static void checkMutualAssemblerAndBle() {
    // 1. 4-frame mutual-capacitance block assembly & out-of-sequence recovery.
    sheng_stylus_mutual mutual = {};
    std::vector<uint8_t> payload(SHENG_STYLUS_THP_PAYLOAD_LEN, 0);
    payload[SHENG_STYLUS_KIND_OFFSET] = SHENG_STYLUS_KIND_BYTE;

    auto feedBlock = [&](uint8_t block, int16_t base) {
        payload[SHENG_STYLUS_MUTUAL_IDX_OFFSET] = block;
        for (unsigned i = 0; i < SHENG_STYLUS_MUTUAL_BLOCK_NODES; ++i)
            putLe16(payload.data() + SHENG_STYLUS_MUTUAL_OFFSET + i * 2, static_cast<int16_t>(base + int16_t(i)));
        return sheng_stylus_mutual_feed(&mutual, payload.data(), payload.size());
    };

    CHECK(feedBlock(0, 100) == 0);
    CHECK(feedBlock(2, 300) == 0); // skipped block 1 -> resets cleanly
    CHECK(mutual.mask == 0 && mutual.expected == 0);
    CHECK(feedBlock(0, 1000) == 0);
    CHECK(feedBlock(1, 2000) == 0);
    CHECK(feedBlock(2, 3000) == 0);
    CHECK(feedBlock(3, 4000) == 1); // completes 2400-node matrix
    CHECK(mutual.nodes[0] == 1000 && mutual.nodes[600] == 2000 && mutual.nodes[1200] == 3000 && mutual.nodes[2399] == 4599);

    // 2. BLE Report 5 pressure scaling, FIFO overflow bound, and 500 ms freshness expiry.
    CHECK(sheng_stylus_scale_pressure_hid14(ShengStylusM80p, 0) == 0);
    CHECK(sheng_stylus_scale_pressure_hid14(ShengStylusM80p, 8191) == 16383);
    CHECK(sheng_stylus_scale_pressure_hid14(ShengStylusP81c, 16383) == 16383);
    CHECK(sheng_stylus_scale_pressure_hid14(ShengStylusP81c, 20000) == 16383);

    sheng_stylus_pressure_fifo fifo = {};
    for (unsigned i = 1; i <= 12; ++i) {
        const uint16_t p = static_cast<uint16_t>(i * 1000);
        const uint8_t rep[3] = {0x05, static_cast<uint8_t>(p & 0xff), static_cast<uint8_t>(p >> 8)};
        CHECK(sheng_stylus_pressure_push(&fifo, ShengStylusP81c, rep, sizeof rep, 1000000000ull) == 1);
    }
    CHECK(fifo.count == SHENG_STYLUS_PRESSURE_FIFO_CAP);
    // Oldest two (1000, 2000) evicted; next consumed is 3000.
    CHECK(sheng_stylus_pressure_consume_hid14(&fifo, ShengStylusP81c, 1100000000ull, SHENG_STYLUS_PRESSURE_TIMEOUT_NS) == 3000);
    // Expired timestamp (>= 500 ms old) drops pressure to 0 so tip never sticks on BLE dropout.
    CHECK(sheng_stylus_pressure_consume_hid14(&fifo, ShengStylusP81c, 1600000000ull, SHENG_STYLUS_PRESSURE_TIMEOUT_NS) == 0);

    // 3. M80p 3-key and P81c 4-gesture + haptic edge counters & GATT 0xfe11 commands.
    sheng_stylus_key_state keys = {};
    const uint8_t m80pKeys[3] = {0x4e, 0x4b, 0x6e};
    CHECK(sheng_stylus_decode_ble_keys(ShengStylusM80p, &keys, m80pKeys, 3) == 1);
    CHECK(keys.flags == (ShengStylusFlagBarrel | ShengStylusFlagSecondary | ShengStylusFlagFocus));
    CHECK(sheng_stylus_decode_ble_keys(ShengStylusM80p, &keys, nullptr, 0) == 1 && keys.flags == 0);

    sheng_stylus_keys_reset(&keys);
    const uint8_t p81cTap[2] = {0x6e, 0x58}; // Pinch + Double-Tap
    CHECK(sheng_stylus_decode_ble_keys(ShengStylusP81c, &keys, p81cTap, 2) == 1);
    CHECK(keys.flags == (ShengStylusFlagBarrel | ShengStylusFlagSecondary) && keys.double_tap_events == 1);
    CHECK(sheng_stylus_decode_ble_keys(ShengStylusP81c, &keys, p81cTap, 2) == 0 && keys.double_tap_events == 1);
    const uint8_t p81cSlide[1] = {0x61};
    CHECK(sheng_stylus_decode_ble_keys(ShengStylusP81c, &keys, p81cSlide, 1) == 1 && keys.slide_events == 1);

    // 4. Hardware-captured 0005:0022:4D80 Xiaomi Focus Pen wire frames:
    //    - Report ID 0x02: 2-byte compact array [0x02, keycode] (85 02 05 07 19 4b 29 6e 15 4b 25 6e 75 08 95 01 81 00)
    //    - Report ID 0x05: 15-byte pressure/sensor packet [0x05, 4 x le16 (0..0x4000), 6 x u8]
    sheng_stylus_keys_reset(&keys);
    int keyChanged = 0;
    const uint8_t hwKeyDownA[2] = {0x02, 0x4e};
    const uint8_t hwKeyDownFocus[2] = {0x02, 0x6e};
    const uint8_t hwKeyUp[2] = {0x02, 0x00};
    const uint8_t hwBootKeyB[9] = {0x02, 0x00, 0x00, 0x4b, 0x00, 0x00, 0x00, 0x00, 0x00};
    CHECK(sheng_stylus_decode_ble_key_report(ShengStylusM80p, &keys, hwKeyDownA, 1, &keyChanged) == 0);
    CHECK(sheng_stylus_decode_ble_key_report(ShengStylusM80p, &keys, hwKeyDownA, 2, &keyChanged) == 1 && keyChanged == 1);
    CHECK(keys.flags == ShengStylusFlagBarrel);
    CHECK(sheng_stylus_decode_ble_key_report(ShengStylusM80p, &keys, hwKeyDownFocus, 2, &keyChanged) == 1 && keyChanged == 1);
    CHECK(keys.flags == ShengStylusFlagFocus);
    CHECK(sheng_stylus_decode_ble_key_report(ShengStylusM80p, &keys, hwBootKeyB, sizeof hwBootKeyB, &keyChanged) == 1 && keyChanged == 1);
    CHECK(keys.flags == ShengStylusFlagSecondary);
    CHECK(sheng_stylus_decode_ble_key_report(ShengStylusM80p, &keys, hwKeyUp, 2, &keyChanged) == 1 && keyChanged == 1 && keys.flags == 0);

    uint8_t hwRep5[SHENG_STYLUS_BLE_PRESSURE_REPORT_BYTES] = {0x05};
    putLe16(hwRep5 + 1, 4096); // 50% of 8191 on M80p
    uint16_t hwRaw = 0, hwHid14 = 0;
    CHECK(sheng_stylus_decode_ble_pressure(ShengStylusM80p, hwRep5, sizeof hwRep5, &hwRaw, &hwHid14) == 1);
    CHECK(hwRaw == 4096 && hwHid14 == 8193);

    uint8_t initCmds[5][6] = {};
    uint8_t initLens[5] = {};
    CHECK(sheng_stylus_p81c_init_commands(1, initCmds, initLens) == 5);
    CHECK(initLens[0] == 3 && initCmds[0][0] == 0x5f && initLens[2] == 6 && initCmds[2][5] == 0x87);
    CHECK(initLens[3] == 3 && initCmds[3][0] == 0x61 && initCmds[3][2] == 1);
    CHECK(initLens[4] == 3 && initCmds[4][0] == 0x5b && initCmds[4][2] == 1);
    uint8_t hap[4] = {};
    CHECK(sheng_stylus_p81c_haptic_command(2, 0x40, hap) == 4 && hap[0] == 0x5e && hap[2] == 2 && hap[3] == 0x40);
}

int main() {
    checkStylusDescriptor();
    checkProfilesAndThpDecode();
    checkMutualAssemblerAndBle();

    // Exercise ShengStylusDigitizer IOHIDDevice startup rollback, single-buffer gate serialization, reentrancy, and release.
    IOService provider;
    const unsigned baseline = liveObjects;
    for (unsigned failure = 0; failure < 3; ++failure) {
        failCapacity = failure == 0; failGateAdd = failure == 1; failSuperStart = failure == 2;
        IOService *s = sheng_touch_stylus_hid_allocate();
        CHECK(s != nullptr);
        auto *d = static_cast<ShengStylusDigitizer *>(s);
        CHECK(!d->start(&provider));
        d->release();
        CHECK(liveObjects == baseline);
    }
    failCapacity = failGateAdd = failSuperStart = false;
    reports.clear(); descriptors.clear();

    auto *digitizer = static_cast<ShengStylusDigitizer *>(sheng_touch_stylus_hid_allocate());
    CHECK(digitizer->start(&provider));
    const unsigned allocated = allocations;

    sheng_stylus_hid_sample sample = {
        SHENG_STYLUS_X_MAX, SHENG_STYLUS_Y_MAX, 12345,
        ShengStylusFlagInRange | ShengStylusFlagTip | ShengStylusFlagBarrel,
        -35, 42, 270
    };
    sheng_touch_stylus_hid_submit(digitizer, &sample);
    CHECK(reports.size() == 1 && allocations == allocated);
    CHECK(reports[0].size() == SHENG_STYLUS_HID_REPORT_BYTES);
    CHECK(reports[0][0] == SHENG_STYLUS_HID_REPORT_ID && reports[0][1] == 0x07);
    CHECK((reports[0][2] | (reports[0][3] << 8)) == 32767);
    CHECK((reports[0][4] | (reports[0][5] << 8)) == 32767);
    CHECK((reports[0][6] | (reports[0][7] << 8)) == 12345);
    CHECK(static_cast<int8_t>(reports[0][8]) == -35 && static_cast<int8_t>(reports[0][9]) == 42);
    CHECK((reports[0][10] | (reports[0][11] << 8)) == 270);

    // Reentrant callback during handleReport is rejected without corrupting the active report buffer.
    reportCallback = [&] {sheng_touch_stylus_hid_release(digitizer, 0, 0);};
    sheng_touch_stylus_hid_submit(digitizer, &sample);
    reportCallback = nullptr;
    CHECK(reports.size() == 2 && native_stylus_hid_stats[2] == 0);

    // Concurrent producer threads share the single preallocated descriptor safely through IOCommandGate.
    std::thread t1([&] {for (unsigned i = 0; i < 300; ++i) sheng_touch_stylus_hid_submit(digitizer, &sample);});
    std::thread t2([&] {for (unsigned i = 0; i < 300; ++i) sheng_touch_stylus_hid_release(digitizer, 15240, 10160);});
    t1.join(); t2.join();
    CHECK(reports.size() == 602 && allocations == allocated);
    for (const auto &r : reports) CHECK(r.size() == SHENG_STYLUS_HID_REPORT_BYTES && r[0] == SHENG_STYLUS_HID_REPORT_ID);

    digitizer->stop(&provider);
    sheng_touch_stylus_hid_submit(digitizer, &sample);
    CHECK(reports.size() == 602);
    digitizer->release();
    CHECK(liveObjects == baseline);

    std::printf("PASS stylus protocol & HID (%s): %u checks\n",
                (defined_macos ? "macOS" : "iPadOS"), checks);
}
