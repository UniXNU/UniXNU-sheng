// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure integer stroke, contact/lift, edge-hold and adaptive BLE pressure
// state machine for Xiaomi Pad 6S Pro (sheng) N81A THP stylus frames.
// Design and timing windows adapted from Allenwdk/NativeFocusPenPro
// (UkePenStroke.h and UkePenHover.cpp, BSD-2-Clause-Patent) for sheng's
// 3048x2032 panel (0.1 px coordinates) and BLE-pressure tip contact model.
#ifndef SHENG_TOUCH_PEN_STROKE_H
#define SHENG_TOUCH_PEN_STROKE_H

#include <stdint.h>

namespace penStroke {

constexpr unsigned panelLongPx = 3048u;
constexpr unsigned panelShortPx = 2032u;
constexpr int rawLongMax = 30479;
constexpr int rawShortMax = 20319;
// Outer 48 panel pixels (480 raw 0.1-px units), matching ShengHidInput's
// FromEdgeTip region and NativeFocusPenPro's atPanelEdge().
constexpr int rawEdgeZone = 480;
constexpr unsigned hidAxisMax = 32767u;
constexpr unsigned pressureMax = 8191u;

// Coordinate-loss windows: hover exits quickly; active contact bridges brief
// THP decode dropouts while BLE tip force remains positive.
constexpr uint64_t hoverPositionAgeNs = 100000000ull;       // 100 ms
constexpr uint64_t pressedPositionAgeNs = 150000000ull;     // 150 ms
constexpr uint64_t freshPressedAgeNs = 200000000ull;        // 200 ms
constexpr uint64_t edgePressedAgeNs = 300000000ull;         // 300 ms
constexpr uint64_t contactEvidenceAgeNs = 50000000ull;      // 50 ms
constexpr uint64_t pressedWakePollNs = 25000000ull;         // 25 ms

// BLE pressure windows: tighten from 500 ms slow-batch fallback to 240 ms once
// low-latency BLE updates (< 60 ms spacing) are observed.
constexpr uint64_t pressureFastMaxAgeNs = 240000000ull;     // 240 ms
constexpr uint64_t pressureSlowMaxAgeNs = 500000000ull;     // 500 ms
constexpr uint64_t pressureInputMaxAgeNs = 120000000ull;    // 120 ms onset freshness
constexpr uint64_t pressureFastGapNs = 60000000ull;         // 60 ms
constexpr uint64_t pressureSlowGapNs = 120000000ull;        // 120 ms
constexpr uint64_t pressureLeadNs = 8000000ull;             // 8 ms
constexpr uint64_t pressureStartWaitNs = 16000000ull;       // 16 ms
constexpr uint64_t liftConfirmNs = 16000000ull;             // 16 ms
constexpr unsigned hoverMissLimit = 2u;

static inline bool atRawPanelEdge(int rawX, int rawY) {
    return rawX <= rawEdgeZone || rawX >= rawLongMax - rawEdgeZone ||
           rawY <= rawEdgeZone || rawY >= rawShortMax - rawEdgeZone;
}

static inline bool atHidPanelEdge(unsigned hidX, unsigned hidY) {
    constexpr unsigned edgeX = 48u * hidAxisMax / panelLongPx;
    constexpr unsigned edgeY = 48u * hidAxisMax / panelShortPx;
    return hidX <= edgeX || hidX >= hidAxisMax - edgeX ||
           hidY <= edgeY || hidY >= hidAxisMax - edgeY;
}

static inline uint64_t positionAgeLimit(bool tipDown, bool bleFresh, bool atEdge) {
    if (!tipDown) return hoverPositionAgeNs;
    if (!bleFresh) return pressedPositionAgeNs;
    return atEdge ? edgePressedAgeNs : freshPressedAgeNs;
}

// Timestamped ring of BLE pressure samples (adapted from UkePenStroke.h).
struct PressureHistory {
    struct Report {
        uint64_t ns;
        uint16_t force;
    };
    static constexpr unsigned capacity = 32u;
    Report reports[capacity] = {};
    unsigned next = 0;
    unsigned count = 0;

    void reset() {
        next = 0;
        count = 0;
    }

    void append(uint64_t ns, uint16_t force) {
        if (!ns) return;
        if (count > 0) {
            const Report &prev = reports[(next + capacity - 1u) % capacity];
            if (prev.ns == ns && prev.force == force) return;
        }
        reports[next] = {ns, force};
        next = (next + 1u) % capacity;
        if (count < capacity) ++count;
    }

    // Match the closest positive BLE pressure sample around onsetNs without
    // borrowing force from before liftNs or across an intermediate zero report.
    Report forOnset(uint64_t onsetNs, uint64_t liftNs) const {
        Report closest = {0, 0};
        uint64_t best = pressureStartWaitNs + pressureLeadNs + 1ull;
        uint64_t latestZeroBeforeOnset = liftNs;
        for (unsigned i = 0; i < count; ++i) {
            const Report &r = reports[(next + capacity - 1u - i) % capacity];
            if (r.ns <= liftNs || (r.ns < onsetNs && onsetNs - r.ns > pressureLeadNs)) break;
            if (r.ns > onsetNs && r.ns - onsetNs > pressureStartWaitNs) continue;
            if (!r.force) {
                if (r.ns <= onsetNs && r.ns > latestZeroBeforeOnset) latestZeroBeforeOnset = r.ns;
                continue;
            }
            if (r.ns <= latestZeroBeforeOnset) break;
            const uint64_t distance = r.ns >= onsetNs ? r.ns - onsetNs : onsetNs - r.ns;
            if (distance < best) {
                closest = r;
                best = distance;
            }
        }
        return closest;
    }

    bool confirmedLift(uint64_t nowNs, uint64_t *liftNsOut = nullptr) const {
        if (!count) return false;
        const Report &latest = reports[(next + capacity - 1u) % capacity];
        if (latest.force || !latest.ns || nowNs < latest.ns || nowNs - latest.ns < liftConfirmNs) return false;
        if (liftNsOut) *liftNsOut = latest.ns;
        return true;
    }
};

// Adapts held-contact BLE expiry between 240 ms (low-latency BLE active) and
// 500 ms (slow-batch fallback) based on observed positive inter-report spacing.
struct BleCadence {
    uint64_t lastSampleNs = 0;
    unsigned fastStreak = 0;
    uint64_t maxAgeNs = pressureSlowMaxAgeNs;

    void reset() {
        lastSampleNs = 0;
        fastStreak = 0;
        maxAgeNs = pressureSlowMaxAgeNs;
    }

    void observe(uint64_t sampleNs, bool positive) {
        if (!sampleNs || sampleNs == lastSampleNs) return;
        if (positive && lastSampleNs && sampleNs > lastSampleNs) {
            const uint64_t gap = sampleNs - lastSampleNs;
            if (gap < pressureFastGapNs) {
                if (fastStreak < 8u) ++fastStreak;
                if (fastStreak >= 3u) maxAgeNs = pressureFastMaxAgeNs;
            } else if (gap >= pressureSlowGapNs) {
                fastStreak = 0;
                maxAgeNs = pressureSlowMaxAgeNs;
            }
        }
        lastSampleNs = sampleNs;
    }
};

enum class Action : uint8_t {
    None = 0,
    Emit = 1,
    ReleaseRange = 2,
};

struct Output {
    Action action = Action::None;
    int x = 0;
    int y = 0;
    int tx = 0;
    int ty = 0;
    unsigned pressure = 0;
    bool inRange = false;
    bool tipDown = false;
    bool lifting = false;
};

struct StrokeState {
    bool inRange = false;
    bool tipDown = false;
    bool edgeStarted = false;
    unsigned hoverMisses = 0;
    uint64_t lastCoordNs = 0;
    uint64_t lastBleTsNs = 0;
    uint64_t lastPositiveBleNs = 0;
    uint64_t lastZeroBleNs = 0;
    uint64_t liftNs = 0;
    int lastX = 0, lastY = 0, lastTx = 0, lastTy = 0;
    int lastContactX = 0, lastContactY = 0, lastContactTx = 0, lastContactTy = 0;
    PressureHistory history;
    BleCadence cadence;

    void recordBle(uint32_t rawPressure, uint64_t bleTsNs, bool bleConnected) {
        if (!bleConnected || !bleTsNs) return;
        const uint16_t clamped = static_cast<uint16_t>(rawPressure > pressureMax ? pressureMax : rawPressure);
        if (bleTsNs != lastBleTsNs) {
            history.append(bleTsNs, clamped);
            cadence.observe(bleTsNs, clamped > 0);
            lastBleTsNs = bleTsNs;
            if (clamped > 0) {
                if (bleTsNs > lastPositiveBleNs) lastPositiveBleNs = bleTsNs;
            } else {
                if (bleTsNs > lastZeroBleNs) lastZeroBleNs = bleTsNs;
            }
        }
    }

    unsigned resolvePressure(uint64_t nowNs, uint32_t rawPressure, uint64_t bleTsNs, bool bleConnected) const {
        if (!bleConnected || !bleTsNs || nowNs < bleTsNs) return 0;
        const uint32_t clamped = rawPressure > pressureMax ? pressureMax : rawPressure;
        if (!clamped) return 0;
        // Reject stale positive force from at or before an explicit zero lift.
        if (lastZeroBleNs && bleTsNs <= lastZeroBleNs) return 0;
        const uint64_t age = nowNs - bleTsNs;
        if (tipDown) {
            return age < cadence.maxAgeNs ? clamped : 0;
        }
        // New contact onset: also prevent stale pre-lift or old desk-bump
        // samples from firing a mid-air click on hover entry.
        if (liftNs && bleTsNs <= liftNs) return 0;
        const uint64_t onsetLimit = cadence.maxAgeNs < pressureInputMaxAgeNs
            ? cadence.maxAgeNs
            : pressureInputMaxAgeNs;
        return age < onsetLimit ? clamped : 0;
    }

    bool bleContactFresh(uint64_t nowNs) const {
        return lastPositiveBleNs && nowNs >= lastPositiveBleNs &&
               nowNs - lastPositiveBleNs < contactEvidenceAgeNs &&
               (!lastZeroBleNs || lastPositiveBleNs > lastZeroBleNs);
    }

    Output onFrame(uint64_t nowNs, int x, int y, int tx, int ty,
                   uint32_t blePressure, uint64_t bleTsNs, bool bleConnected) {
        recordBle(blePressure, bleTsNs, bleConnected);
        unsigned pressure = resolvePressure(nowNs, blePressure, bleTsNs, bleConnected);
        if (!tipDown && !pressure && bleConnected) {
            const auto onset = history.forOnset(nowNs, liftNs);
            if (onset.force && (!lastZeroBleNs || onset.ns > lastZeroBleNs)) {
                pressure = onset.force;
            }
        }

        const bool nextTipDown = pressure > 0;
        const bool lifting = tipDown && !nextTipDown;
        Output out = {};
        out.action = Action::Emit;
        out.inRange = true;
        out.tipDown = nextTipDown;
        out.lifting = lifting;
        out.pressure = pressure;

        if (lifting) {
            // Close the stroke / click cleanly at the final contact position so
            // post-lift hand drift never creates a trailing hook or micro-drag.
            out.x = lastContactX;
            out.y = lastContactY;
            out.tx = lastContactTx;
            out.ty = lastContactTy;
            liftNs = nowNs;
            tipDown = false;
            edgeStarted = false;
            lastX = lastContactX;
            lastY = lastContactY;
            lastTx = lastContactTx;
            lastTy = lastContactTy;
        } else if (nextTipDown) {
            if (!tipDown) edgeStarted = atRawPanelEdge(x, y);
            tipDown = true;
            lastContactX = x;
            lastContactY = y;
            lastContactTx = tx;
            lastContactTy = ty;
            out.x = x;
            out.y = y;
            out.tx = tx;
            out.ty = ty;
            lastX = x;
            lastY = y;
            lastTx = tx;
            lastTy = ty;
        } else {
            out.x = x;
            out.y = y;
            out.tx = tx;
            out.ty = ty;
            lastX = x;
            lastY = y;
            lastTx = tx;
            lastTy = ty;
        }
        inRange = true;
        lastCoordNs = nowNs;
        hoverMisses = 0;
        return out;
    }

    Output handleAbsence(uint64_t nowNs, uint32_t blePressure, uint64_t bleTsNs,
                         bool bleConnected, bool countHoverMiss) {
        if (!inRange) return {};
        recordBle(blePressure, bleTsNs, bleConnected);
        const uint64_t coordAge = nowNs >= lastCoordNs ? nowNs - lastCoordNs : 0;

        if (!tipDown) {
            if (countHoverMiss) ++hoverMisses;
            if ((countHoverMiss && hoverMisses >= hoverMissLimit) || coordAge >= hoverPositionAgeNs) {
                return releaseRange();
            }
            return {};
        }

        // Active contact: check BLE immediately. An explicit zero or expired
        // BLE force releases tip contact cleanly without waiting for timeout.
        const unsigned pressure = resolvePressure(nowNs, blePressure, bleTsNs, bleConnected);
        if (!pressure) {
            liftNs = nowNs;
            tipDown = false;
            edgeStarted = false;
            lastX = lastContactX;
            lastY = lastContactY;
            lastTx = lastContactTx;
            lastTy = lastContactTy;
            if (countHoverMiss) ++hoverMisses;
            if (coordAge >= hoverPositionAgeNs || (countHoverMiss && hoverMisses >= hoverMissLimit)) {
                return releaseRange();
            }
            Output out = {};
            out.action = Action::Emit;
            out.x = lastContactX;
            out.y = lastContactY;
            out.tx = lastContactTx;
            out.ty = lastContactTy;
            out.pressure = 0;
            out.inRange = true;
            out.tipDown = false;
            out.lifting = true;
            return out;
        }

        // BLE tip force is still positive: hold the active stroke across
        // transient THP decode misses up to the pressed/edge position limit.
        const bool atEdge = edgeStarted || atRawPanelEdge(lastContactX, lastContactY);
        const uint64_t limit = positionAgeLimit(true, bleContactFresh(nowNs), atEdge);
        if (coordAge >= limit) return releaseRange();
        return {};
    }

    Output onMissedFrame(uint64_t nowNs, uint32_t blePressure, uint64_t bleTsNs, bool bleConnected) {
        return handleAbsence(nowNs, blePressure, bleTsNs, bleConnected, true);
    }

    Output onTimeoutTick(uint64_t nowNs, uint32_t blePressure, uint64_t bleTsNs, bool bleConnected) {
        return handleAbsence(nowNs, blePressure, bleTsNs, bleConnected, false);
    }

    uint64_t nextWaitNs(uint64_t nowNs) const {
        if (!inRange) return 0;
        const bool atEdge = edgeStarted || atRawPanelEdge(lastContactX, lastContactY);
        const uint64_t limit = positionAgeLimit(tipDown, bleContactFresh(nowNs), atEdge);
        const uint64_t elapsed = nowNs >= lastCoordNs ? nowNs - lastCoordNs : 0;
        const uint64_t remaining = elapsed >= limit ? 1000000ull : (limit - elapsed);
        if (!tipDown) return remaining;
        return remaining < pressedWakePollNs ? remaining : pressedWakePollNs;
    }

    Output releaseRange() {
        if (!inRange) return {};
        Output out = {};
        out.action = Action::ReleaseRange;
        out.x = tipDown ? lastContactX : lastX;
        out.y = tipDown ? lastContactY : lastY;
        out.tx = 0;
        out.ty = 0;
        out.pressure = 0;
        out.inRange = false;
        out.tipDown = false;
        out.lifting = tipDown;
        inRange = false;
        tipDown = false;
        edgeStarted = false;
        hoverMisses = 0;
        return out;
    }

    void resetAll() {
        inRange = false;
        tipDown = false;
        edgeStarted = false;
        hoverMisses = 0;
        lastCoordNs = 0;
        lastBleTsNs = 0;
        lastPositiveBleNs = 0;
        lastZeroBleNs = 0;
        liftNs = 0;
        history.reset();
        cadence.reset();
    }
};

} // namespace penStroke

#endif
