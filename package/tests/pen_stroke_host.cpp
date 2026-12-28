// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan/UBSan test for sheng TouchPenStroke.h state machine.
// Mirrors NativeFocusPenPro/Test/uke_pen_stroke_host.cpp and verifies
// hover vs pressed/edge timeouts, mid-stroke THP miss bridging, immediate
// BLE zero-pressure lift, lift-point freeze, onset history & adaptive cadence.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include "../TouchPenStroke.h"

int main() {
    using namespace penStroke;
    constexpr uint64_t ms = 1000000ull;

    // 1. Separated hover / pressed / fresh-BLE / edge coordinate-loss limits.
    assert(positionAgeLimit(false, false, false) == 100 * ms);
    assert(positionAgeLimit(false, true, true) == 100 * ms);
    assert(positionAgeLimit(true, false, false) == 150 * ms);
    assert(positionAgeLimit(true, true, false) == 200 * ms);
    assert(positionAgeLimit(true, true, true) == 300 * ms);

    // 2. Edge region detection (48 panel px = 480 raw units of 3048x2032).
    assert(atRawPanelEdge(100, 10000));
    assert(atRawPanelEdge(30200, 10000));
    assert(atRawPanelEdge(15000, 300));
    assert(atRawPanelEdge(15000, 20000));
    assert(!atRawPanelEdge(15000, 10000));
    assert(atHidPanelEdge(300, 16384));
    assert(atHidPanelEdge(32500, 16384));
    assert(!atHidPanelEdge(16384, 16384));

    // 3. PressureHistory onset matching, zero barrier, and ring wrap.
    {
        PressureHistory h;
        h.append(594 * ms, 819);
        h.append(603 * ms, 1326);
        h.append(611 * ms, 0);
        assert(h.forOnset(600 * ms, 580 * ms).force == 1326);
        assert(h.forOnset(614 * ms, 580 * ms).force == 0);
        assert(h.forOnset(600 * ms, 605 * ms).force == 0);
        uint64_t liftNs = 0;
        assert(!h.confirmedLift(626 * ms, &liftNs));
        assert(h.confirmedLift(627 * ms, &liftNs) && liftNs == 611 * ms);

        h.reset();
        h.append(619 * ms, 1777);
        assert(h.forOnset(600 * ms, 580 * ms).force == 0);
        for (unsigned i = 0; i <= PressureHistory::capacity; ++i)
            h.append((700 + i) * ms, static_cast<uint16_t>(1000 + i));
        assert(h.count == PressureHistory::capacity);
        assert(h.forOnset(728 * ms, 710 * ms).force == 1028);
    }

    // 4. Adaptive BLE cadence: starts at 500 ms slow fallback, tightens to 240 ms
    //    after 3 fast (< 60 ms) positive intervals, reverts to 500 ms if slow returns.
    {
        BleCadence c;
        assert(c.maxAgeNs == pressureSlowMaxAgeNs);
        c.observe(100 * ms, true);
        c.observe(115 * ms, true);
        c.observe(130 * ms, true);
        assert(c.maxAgeNs == pressureSlowMaxAgeNs); // only 2 fast gaps so far
        c.observe(145 * ms, true);
        assert(c.maxAgeNs == pressureFastMaxAgeNs); // 3rd fast gap -> 240 ms
        c.observe(350 * ms, true);                  // 205 ms slow gap -> back to 500 ms
        assert(c.maxAgeNs == pressureSlowMaxAgeNs);
    }

    // 5. Stroke lifecycle: hover -> contact -> mid-stroke THP miss bridging -> clean lift freeze.
    {
        StrokeState st;
        // Hover entry at (10000, 10000) with zero pressure.
        auto out = st.onFrame(100 * ms, 10000, 10000, 10, -10, 0, 98 * ms, true);
        assert(out.action == Action::Emit && out.inRange && !out.tipDown && out.pressure == 0);
        assert(st.nextWaitNs(100 * ms) == 100 * ms);

        // Hover exits cleanly after 2 consecutive missed frames.
        assert(st.onMissedFrame(108 * ms, 0, 98 * ms, true).action == Action::None);
        out = st.onMissedFrame(116 * ms, 0, 98 * ms, true);
        assert(out.action == Action::ReleaseRange && !out.inRange);

        // Touchdown at (15000, 10000) with fresh BLE pressure 2000.
        out = st.onFrame(200 * ms, 15000, 10000, 15, -5, 2000, 196 * ms, true);
        assert(out.action == Action::Emit && out.inRange && out.tipDown && out.pressure == 2000);
        assert(st.nextWaitNs(200 * ms) == pressedWakePollNs);

        // 5 consecutive THP decode misses (40 ms!) while BLE stays positive MUST NOT snap the stroke!
        for (unsigned k = 1; k <= 5; ++k) {
            out = st.onMissedFrame((200 + k * 8) * ms, 2100, (198 + k * 8) * ms, true);
            assert(out.action == Action::None && st.tipDown && st.inRange);
        }

        // THP recovers at (15400, 10200) -> unbroken continuous stroke!
        out = st.onFrame(248 * ms, 15400, 10200, 15, -5, 2200, 246 * ms, true);
        assert(out.action == Action::Emit && out.tipDown && out.x == 15400 && out.y == 10200);

        // Lift off glass: THP reports drifted hover point (15850, 9750) while BLE reports 0.
        // Lift frame MUST freeze at exact final contact point (15400, 10200)!
        out = st.onFrame(256 * ms, 15850, 9750, 25, -15, 0, 254 * ms, true);
        assert(out.action == Action::Emit && out.inRange && !out.tipDown && out.lifting && out.pressure == 0);
        assert(out.x == 15400 && out.y == 10200 && out.tx == 15 && out.ty == -5);

        // Next hover frame moves freely to the new hover coordinate.
        out = st.onFrame(264 * ms, 16000, 9600, 25, -15, 0, 254 * ms, true);
        assert(out.action == Action::Emit && out.inRange && !out.tipDown && !out.lifting);
        assert(out.x == 16000 && out.y == 9600);

        // Stale positive BLE sample from BEFORE the lift (246 ms <= liftNs 256 ms) MUST NOT re-trigger click!
        out = st.onFrame(272 * ms, 16050, 9550, 25, -15, 2200, 246 * ms, true);
        assert(out.action == Action::Emit && !out.tipDown && out.pressure == 0);
    }

    // 6. Immediate lift during THP dropout / silent wake when BLE sends zero.
    {
        StrokeState st;
        auto out = st.onFrame(500 * ms, 12000, 8000, 0, 0, 1500, 498 * ms, true);
        assert(out.tipDown);
        // Silent 25 ms wake while BLE still positive -> hold!
        out = st.onTimeoutTick(525 * ms, 1500, 520 * ms, true);
        assert(out.action == Action::None && st.tipDown);
        // Silent 50 ms wake when BLE reports 0 -> immediate clean tip-up at (12000, 8000)!
        out = st.onTimeoutTick(550 * ms, 0, 548 * ms, true);
        assert(out.action == Action::Emit && out.inRange && !out.tipDown && out.lifting);
        assert(out.x == 12000 && out.y == 8000 && out.pressure == 0);
        // 100 ms after last coordinate while hovering -> releases range cleanly.
        out = st.onTimeoutTick(600 * ms, 0, 548 * ms, true);
        assert(out.action == Action::ReleaseRange && !out.inRange);
    }

    // 7. Edge contact extends coordinate-loss hold to 300 ms while BLE force is fresh.
    {
        StrokeState st;
        auto out = st.onFrame(1000 * ms, 200, 100, 0, 0, 3000, 998 * ms, true); // top-left corner edge
        assert(out.tipDown && st.edgeStarted);
        // At +250 ms with fresh BLE (1240 ms) -> still held (< 300 ms edge limit)!
        out = st.onTimeoutTick(1250 * ms, 3000, 1240 * ms, true);
        assert(out.action == Action::None && st.tipDown);
        // At +300 ms -> expires cleanly at exact edge contact point (200, 100).
        out = st.onTimeoutTick(1300 * ms, 3000, 1290 * ms, true);
        assert(out.action == Action::ReleaseRange && !out.inRange && out.x == 200 && out.y == 100);
    }

    // 8. Stale desk-bump pressure (> 120 ms old) must not trigger false click on hover entry.
    {
        StrokeState st;
        auto out = st.onFrame(2000 * ms, 15000, 10000, 0, 0, 900, 1800 * ms, true);
        assert(out.action == Action::Emit && out.inRange && !out.tipDown && out.pressure == 0);
    }

    std::puts("PASS pen stroke state machine: hover/pressed/edge timeouts, miss bridging, lift freeze, onset history, adaptive BLE cadence");
    return 0;
}
