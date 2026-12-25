// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure integer stroke, contact/lift, edge-hold and adaptive BLE pressure
// state machine for Xiaomi Pad 6S Pro (sheng) N81A THP stylus frames.
#ifndef SHENG_TOUCH_PEN_STROKE_H
#define SHENG_TOUCH_PEN_STROKE_H

#include <stdint.h>

namespace penStroke {

constexpr unsigned panelLongPx = 3048u;
constexpr unsigned panelShortPx = 2032u;
constexpr int rawLongMax = 30479;
constexpr int rawShortMax = 20319;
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
constexpr uint64_t preAnchorWindowNs = 120000000ull;        // 120 ms capacitive landing pre-anchor window
constexpr uint64_t filterResetGapNs = 50000000ull;          // 50 ms gap resets One-Euro filter (zero fly-in)
constexpr unsigned hoverMissLimit = 2u;

static inline int clampCoord(int value, int low, int high) {
    return value < low ? low : (value > high ? high : value);
}

static inline int64_t divQ16Round(int64_t num) {
    return (num >= 0 ? (num + 32768LL) : (num - 32768LL)) / 65536LL;
}

// Pure-integer overflow-proof One-Euro alpha in Q16 (0..65536).
// 2*pi ~= 6283/1000 (0.003% error); safe for fcMHz up to 250000 (250 Hz) and dtUs up to 50000.
static inline uint64_t oneEuroAlphaQ16(uint64_t fcMHz, uint64_t dtUs) {
    if (fcMHz == 0ull || dtUs == 0ull) return 65536ull;
    if (fcMHz > 250000ull) fcMHz = 250000ull;
    const uint64_t w = (6283ull * fcMHz) / 1000ull;         // mrad/s
    const uint64_t x = (w * dtUs) / 1000ull;                // microradians
    const uint64_t den = x + 1000000ull;
    const uint64_t a = ((x << 16) + (den >> 1)) / den;
    return a > 65536ull ? 65536ull : a;
}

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

// Timestamped ring of BLE pressure samples.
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

    // Match the closest positive BLE pressure sample (>= minForce) around onsetNs
    // without borrowing force from before liftNs or across an intermediate sub-threshold report.
    Report forOnset(uint64_t onsetNs, uint64_t liftNs, uint16_t minForce = 1u) const {
        Report closest = {0, 0};
        uint64_t best = pressureStartWaitNs + pressureLeadNs + 1ull;
        uint64_t latestZeroBeforeOnset = liftNs;
        const uint16_t floor = minForce ? minForce : 1u;
        for (unsigned i = 0; i < count; ++i) {
            const Report &r = reports[(next + capacity - 1u - i) % capacity];
            if (r.ns <= liftNs || (r.ns < onsetNs && onsetNs - r.ns > pressureLeadNs)) break;
            if (r.ns > onsetNs && r.ns - onsetNs > pressureStartWaitNs) continue;
            if (r.force < floor) {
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

struct Config {
    uint32_t tipDownThresh = 180u;      // BLE raw onset threshold (filters 1..164 hover noise)
    uint32_t tipUpThresh = 80u;         // BLE raw release hysteresis (clamped <= tipDownThresh)
    uint32_t bleStaleMs = 360u;         // Held-contact BLE stale window ms (covers 3x105ms BLE gaps)
    uint32_t tapSlopRaw = 90u;          // Click-anchor deadzone in 0.1-px units (90 = 9px = 4.5pt; 0=off)
    uint32_t tipStrengthMin = 700u;     // 240 Hz capacitive contact floor (hover 200..585 vs glass 1032..1291)
    uint32_t liftStrengthDropPct = 55u; // 2-frame (8.3ms) fast-lift % of peak contact strength (0=off)
    uint32_t preAnchorStr = 850u;       // Capacitive glass-contact pre-anchor floor (0=off; bridges BLE lag)
    uint32_t filtMinMHz = 2500u;        // Pure-integer One-Euro min cutoff in mHz (2.5 Hz; 0=off)
    uint32_t filtBeta = 150u;           // Pure-integer One-Euro velocity slope (+1.5 Hz per 50 pt/s)

    uint32_t effectiveTipDown() const {
        return tipDownThresh > pressureMax ? pressureMax : tipDownThresh;
    }

    uint32_t effectiveTipUp() const {
        const uint32_t td = effectiveTipDown();
        const uint32_t tu = tipUpThresh > pressureMax ? pressureMax : tipUpThresh;
        return tu > td ? td : tu;
    }

    uint64_t effectiveBleStaleNs() const {
        uint32_t ms = bleStaleMs;
        if (ms < 40u) ms = 40u;
        if (ms > 1000u) ms = 1000u;
        return static_cast<uint64_t>(ms) * 1000000ull;
    }
};

struct StrokeState {
    bool inRange = false;
    bool tipDown = false;
    bool edgeStarted = false;
    bool dragLatched = false;
    bool filterValid = false;
    bool preAnchorActive = false;
    unsigned hoverMisses = 0;
    uint64_t lastCoordNs = 0;
    uint64_t lastFilterNs = 0;
    uint64_t preAnchorNs = 0;
    uint64_t lastBleTsNs = 0;
    uint64_t lastPositiveBleNs = 0;
    uint64_t lastZeroBleNs = 0;
    uint64_t liftNs = 0;
    int lastX = 0, lastY = 0, lastTx = 0, lastTy = 0;
    int lastContactX = 0, lastContactY = 0, lastContactTx = 0, lastContactTy = 0;
    int anchorX = 0, anchorY = 0;
    int preAnchorX = 0, preAnchorY = 0;
    int preAnchorPeakStr = 0;
    int contactPeakStrength = 0;
    unsigned lowStrengthStreak = 0;
    int64_t filtX_q8 = 0, filtY_q8 = 0;
    int64_t dxFilt_q8 = 0, dyFilt_q8 = 0;
    PressureHistory history;
    BleCadence cadence;

    void clearFilter() {
        filterValid = false;
        lastFilterNs = 0;
        filtX_q8 = 0;
        filtY_q8 = 0;
        dxFilt_q8 = 0;
        dyFilt_q8 = 0;
    }

    void clearPreAnchor() {
        preAnchorActive = false;
        preAnchorNs = 0;
        preAnchorX = 0;
        preAnchorY = 0;
        preAnchorPeakStr = 0;
    }

    // Pure-integer Q8/Q16 One-Euro adaptive filter (-mgeneral-regs-only safe).
    void filterCoord(uint64_t nowNs, int rawX, int rawY, const Config &cfg, int &outX, int &outY) {
        const int cx = clampCoord(rawX, 0, rawLongMax);
        const int cy = clampCoord(rawY, 0, rawShortMax);
        const int64_t xq = static_cast<int64_t>(cx) << 8;
        const int64_t yq = static_cast<int64_t>(cy) << 8;

        const bool resetNeeded = !inRange || !filterValid || nowNs <= lastFilterNs ||
                                 (nowNs - lastFilterNs) > filterResetGapNs;
        if (resetNeeded || cfg.filtMinMHz == 0u) {
            filtX_q8 = xq;
            filtY_q8 = yq;
            dxFilt_q8 = 0;
            dyFilt_q8 = 0;
            filterValid = true;
            lastFilterNs = nowNs;
            outX = cx;
            outY = cy;
            return;
        }

        uint64_t dtUs = (nowNs - lastFilterNs) / 1000ull;
        if (dtUs < 1000ull) dtUs = 1000ull;
        if (dtUs > 50000ull) dtUs = 50000ull;
        lastFilterNs = nowNs;

        const int64_t dx_q8 = ((xq - filtX_q8) * 1000000LL) / static_cast<int64_t>(dtUs);
        const int64_t dy_q8 = ((yq - filtY_q8) * 1000000LL) / static_cast<int64_t>(dtUs);

        // Derivative low-pass at dCutoff = 1.0 Hz (1000 mHz)
        const uint64_t ad = oneEuroAlphaQ16(1000ull, dtUs);
        dxFilt_q8 += divQ16Round((dx_q8 - dxFilt_q8) * static_cast<int64_t>(ad));
        dyFilt_q8 += divQ16Round((dy_q8 - dyFilt_q8) * static_cast<int64_t>(ad));

        // Octagonal speed estimate (within 4% of Euclidean, zero sqrt)
        const uint64_t ax = static_cast<uint64_t>(dxFilt_q8 < 0 ? -dxFilt_q8 : dxFilt_q8) >> 8;
        const uint64_t ay = static_cast<uint64_t>(dyFilt_q8 < 0 ? -dyFilt_q8 : dyFilt_q8) >> 8;
        uint64_t speedRawPerSec = ax > ay ? (ax + (ay >> 1)) : (ay + (ax >> 1));
        if (speedRawPerSec > 2000000ull) speedRawPerSec = 2000000ull;

        const uint64_t beta = cfg.filtBeta > 10000u ? 10000ull : static_cast<uint64_t>(cfg.filtBeta);
        const uint64_t minMHz = cfg.filtMinMHz > 50000u ? 50000ull : static_cast<uint64_t>(cfg.filtMinMHz);
        uint64_t fcMHz = minMHz + (speedRawPerSec * beta) / 100ull;
        if (fcMHz > 250000ull) fcMHz = 250000ull;

        const uint64_t a = oneEuroAlphaQ16(fcMHz, dtUs);
        filtX_q8 += divQ16Round((xq - filtX_q8) * static_cast<int64_t>(a));
        filtY_q8 += divQ16Round((yq - filtY_q8) * static_cast<int64_t>(a));

        outX = clampCoord(static_cast<int>((filtX_q8 + 128LL) >> 8), 0, rawLongMax);
        outY = clampCoord(static_cast<int>((filtY_q8 + 128LL) >> 8), 0, rawShortMax);
    }

    void stampLift(uint64_t nowNs) {
        if (nowNs > liftNs) liftNs = nowNs;
        if (lastCoordNs > liftNs) liftNs = lastCoordNs;
        if (lastBleTsNs > liftNs) liftNs = lastBleTsNs;
    }

    void recordBle(uint32_t rawPressure, uint64_t bleTsNs, bool bleConnected,
                   const Config &cfg = Config{}) {
        if (!bleConnected || !bleTsNs) return;
        const uint16_t clamped = static_cast<uint16_t>(rawPressure > pressureMax ? pressureMax : rawPressure);
        const uint32_t tu = cfg.effectiveTipUp();
        const uint32_t holdMin = tu ? tu : 1u;
        if (bleTsNs != lastBleTsNs) {
            const bool belowRelease = (clamped == 0u || clamped < holdMin);
            history.append(bleTsNs, belowRelease ? 0u : clamped);
            cadence.observe(bleTsNs, !belowRelease);
            lastBleTsNs = bleTsNs;
            if (!belowRelease) {
                if (bleTsNs > lastPositiveBleNs) lastPositiveBleNs = bleTsNs;
            } else {
                if (bleTsNs > lastZeroBleNs) lastZeroBleNs = bleTsNs;
            }
        }
    }

    unsigned resolvePressure(uint64_t nowNs, uint32_t rawPressure, uint64_t bleTsNs,
                             bool bleConnected, const Config &cfg = Config{}) const {
        if (!bleConnected || !bleTsNs || nowNs < bleTsNs) return 0;
        const uint32_t clamped = rawPressure > pressureMax ? pressureMax : rawPressure;
        if (!clamped) return 0;
        if (lastZeroBleNs && bleTsNs <= lastZeroBleNs) return 0;
        const uint64_t age = nowNs - bleTsNs;
        const uint64_t staleNs = cfg.effectiveBleStaleNs();
        if (tipDown) {
            const uint32_t tu = cfg.effectiveTipUp();
            const uint32_t holdMin = tu ? tu : 1u;
            if (clamped < holdMin) return 0;
            return age < staleNs ? clamped : 0;
        }
        if (liftNs && bleTsNs <= liftNs) return 0;
        const uint32_t td = cfg.effectiveTipDown();
        const uint32_t onsetMin = td ? td : 1u;
        if (clamped < onsetMin) return 0;
        const uint64_t onsetLimit = staleNs < pressureInputMaxAgeNs
            ? staleNs
            : pressureInputMaxAgeNs;
        return age < onsetLimit ? clamped : 0;
    }

    bool bleContactFresh(uint64_t nowNs) const {
        return lastPositiveBleNs && nowNs >= lastPositiveBleNs &&
               nowNs - lastPositiveBleNs < contactEvidenceAgeNs &&
               (!lastZeroBleNs || lastPositiveBleNs > lastZeroBleNs);
    }

    Output onFrame(uint64_t nowNs, int x, int y, int tx, int ty,
                   uint32_t blePressure, uint64_t bleTsNs, bool bleConnected,
                   int tipStrength = 0, const Config &cfg = Config{}) {
        int fx = 0, fy = 0;
        filterCoord(nowNs, x, y, cfg, fx, fy);

        recordBle(blePressure, bleTsNs, bleConnected, cfg);
        unsigned pressure = resolvePressure(nowNs, blePressure, bleTsNs, bleConnected, cfg);
        const uint32_t td = cfg.effectiveTipDown();
        const uint16_t onsetMin = static_cast<uint16_t>(td ? td : 1u);
        if (!tipDown && !pressure && bleConnected) {
            const auto onset = history.forOnset(nowNs, liftNs, onsetMin);
            if (onset.force >= onsetMin && (!lastZeroBleNs || onset.ns > lastZeroBleNs)) {
                pressure = onset.force;
            }
        }

        // Capacitive glass-contact pre-anchor (bridges 0..105 ms BLE arrival lag).
        if (!tipDown) {
            if (cfg.preAnchorStr == 0u ||
                (preAnchorActive && (nowNs < preAnchorNs || nowNs - preAnchorNs > preAnchorWindowNs))) {
                clearPreAnchor();
            }
            if (cfg.preAnchorStr > 0u && static_cast<int64_t>(tipStrength) >= static_cast<int64_t>(cfg.preAnchorStr)) {
                if (!preAnchorActive) {
                    preAnchorActive = true;
                    preAnchorNs = nowNs;
                    preAnchorX = fx;
                    preAnchorY = fy;
                    preAnchorPeakStr = tipStrength;
                } else {
                    if (tipStrength > preAnchorPeakStr) preAnchorPeakStr = tipStrength;
                    const int64_t pdx = static_cast<int64_t>(fx) - static_cast<int64_t>(preAnchorX);
                    const int64_t pdy = static_cast<int64_t>(fy) - static_cast<int64_t>(preAnchorY);
                    const int64_t plim = static_cast<int64_t>(cfg.tapSlopRaw);
                    if (plim > 0 && pdx * pdx + pdy * pdy >= plim * plim) {
                        // Intentional fast swipe already moving before BLE arrives: slide anchor.
                        preAnchorX = fx;
                        preAnchorY = fy;
                        preAnchorNs = nowNs;
                    }
                }
            }
        }

        // 240 Hz capacitive contact floor at onset (with pre-anchor memory for late-arriving BLE).
        bool lateBleOnset = false;
        if (!tipDown && pressure > 0u && cfg.tipStrengthMin > 0u) {
            const int64_t strMin = static_cast<int64_t>(cfg.tipStrengthMin);
            const bool curOk = static_cast<int64_t>(tipStrength) >= strMin;
            const bool preOk = preAnchorActive && static_cast<int64_t>(preAnchorPeakStr) >= strMin;
            if (!curOk && !preOk) {
                pressure = 0u;
            } else if (!curOk && preOk) {
                lateBleOnset = true;
            }
        }

        // Track contact peak strength & 2-frame fast-lift on capacitive plunge.
        if (tipDown && pressure > 0u) {
            if (tipStrength > contactPeakStrength) contactPeakStrength = tipStrength;
            if (cfg.liftStrengthDropPct > 0u && contactPeakStrength > 0) {
                const int64_t lhs = static_cast<int64_t>(tipStrength) * 100LL;
                const int64_t rhs = static_cast<int64_t>(contactPeakStrength) *
                                    static_cast<int64_t>(cfg.liftStrengthDropPct);
                if (lhs < rhs) {
                    ++lowStrengthStreak;
                } else {
                    lowStrengthStreak = 0u;
                }
                if (lowStrengthStreak >= 2u) {
                    pressure = 0u;
                }
            } else {
                lowStrengthStreak = 0u;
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
            const int liftX = dragLatched ? anchorX : lastContactX;
            const int liftY = dragLatched ? anchorY : lastContactY;
            out.x = liftX;
            out.y = liftY;
            out.tx = lastContactTx;
            out.ty = lastContactTy;
            stampLift(nowNs);
            tipDown = false;
            edgeStarted = false;
            dragLatched = false;
            contactPeakStrength = 0;
            lowStrengthStreak = 0u;
            clearPreAnchor();
            lastX = liftX;
            lastY = liftY;
            lastTx = lastContactTx;
            lastTy = lastContactTy;
        } else if (nextTipDown) {
            if (!tipDown) {
                const int landX = preAnchorActive ? preAnchorX : fx;
                const int landY = preAnchorActive ? preAnchorY : fy;
                const int landPeak = preAnchorActive
                    ? (tipStrength > preAnchorPeakStr ? tipStrength : preAnchorPeakStr)
                    : (tipStrength > 0 ? tipStrength : 0);
                edgeStarted = atRawPanelEdge(landX, landY);
                anchorX = landX;
                anchorY = landY;
                dragLatched = (cfg.tapSlopRaw > 0u);
                contactPeakStrength = landPeak > 0 ? landPeak : 0;
                // If nib is already lifting as late BLE arrived, arm streak=1 so the very
                // next weak frame emits a crisp 0.0 pt lift instead of sticking down.
                lowStrengthStreak = lateBleOnset ? 1u : 0u;
                clearPreAnchor();
            } else if (dragLatched) {
                const int64_t dx = static_cast<int64_t>(fx) - static_cast<int64_t>(anchorX);
                const int64_t dy = static_cast<int64_t>(fy) - static_cast<int64_t>(anchorY);
                const int64_t lim = static_cast<int64_t>(cfg.tapSlopRaw);
                if (lim <= 0 || dx * dx + dy * dy >= lim * lim) {
                    dragLatched = false;
                }
            }
            const int emitX = dragLatched ? anchorX : fx;
            const int emitY = dragLatched ? anchorY : fy;
            tipDown = true;
            lastContactX = emitX;
            lastContactY = emitY;
            lastContactTx = tx;
            lastContactTy = ty;
            out.x = emitX;
            out.y = emitY;
            out.tx = tx;
            out.ty = ty;
            lastX = emitX;
            lastY = emitY;
            lastTx = tx;
            lastTy = ty;
        } else {
            int emitX = fx;
            int emitY = fy;
            if (preAnchorActive && cfg.tapSlopRaw > 0u) {
                const int64_t pdx = static_cast<int64_t>(fx) - static_cast<int64_t>(preAnchorX);
                const int64_t pdy = static_cast<int64_t>(fy) - static_cast<int64_t>(preAnchorY);
                const int64_t plim = static_cast<int64_t>(cfg.tapSlopRaw);
                if (pdx * pdx + pdy * pdy < plim * plim) {
                    emitX = preAnchorX;
                    emitY = preAnchorY;
                }
            }
            out.x = emitX;
            out.y = emitY;
            out.tx = tx;
            out.ty = ty;
            lastX = emitX;
            lastY = emitY;
            lastTx = tx;
            lastTy = ty;
        }
        inRange = true;
        lastCoordNs = nowNs;
        hoverMisses = 0;
        return out;
    }

    Output handleAbsence(uint64_t nowNs, uint32_t blePressure, uint64_t bleTsNs,
                         bool bleConnected, bool countHoverMiss,
                         const Config &cfg = Config{}) {
        if (!inRange) return {};
        recordBle(blePressure, bleTsNs, bleConnected, cfg);
        const uint64_t coordAge = nowNs >= lastCoordNs ? nowNs - lastCoordNs : 0;

        if (!tipDown) {
            if (countHoverMiss) ++hoverMisses;
            if ((countHoverMiss && hoverMisses >= hoverMissLimit) || coordAge >= hoverPositionAgeNs) {
                return releaseRange(nowNs);
            }
            return {};
        }

        const unsigned pressure = resolvePressure(nowNs, blePressure, bleTsNs, bleConnected, cfg);
        if (!pressure) {
            const int liftX = dragLatched ? anchorX : lastContactX;
            const int liftY = dragLatched ? anchorY : lastContactY;
            stampLift(nowNs);
            tipDown = false;
            edgeStarted = false;
            dragLatched = false;
            contactPeakStrength = 0;
            lowStrengthStreak = 0u;
            clearPreAnchor();
            lastX = liftX;
            lastY = liftY;
            lastTx = lastContactTx;
            lastTy = lastContactTy;
            if (countHoverMiss) ++hoverMisses;
            if (coordAge >= hoverPositionAgeNs || (countHoverMiss && hoverMisses >= hoverMissLimit)) {
                Output out = releaseRange(nowNs);
                out.x = liftX;
                out.y = liftY;
                out.lifting = true;
                return out;
            }
            Output out = {};
            out.action = Action::Emit;
            out.x = liftX;
            out.y = liftY;
            out.tx = lastContactTx;
            out.ty = lastContactTy;
            out.pressure = 0;
            out.inRange = true;
            out.tipDown = false;
            out.lifting = true;
            return out;
        }

        const bool atEdge = edgeStarted || atRawPanelEdge(lastContactX, lastContactY);
        const uint64_t limit = positionAgeLimit(true, bleContactFresh(nowNs), atEdge);
        if (coordAge >= limit) return releaseRange(nowNs);
        return {};
    }

    Output onMissedFrame(uint64_t nowNs, uint32_t blePressure, uint64_t bleTsNs,
                         bool bleConnected, const Config &cfg = Config{}) {
        return handleAbsence(nowNs, blePressure, bleTsNs, bleConnected, true, cfg);
    }

    Output onTimeoutTick(uint64_t nowNs, uint32_t blePressure, uint64_t bleTsNs,
                         bool bleConnected, const Config &cfg = Config{}) {
        return handleAbsence(nowNs, blePressure, bleTsNs, bleConnected, false, cfg);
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

    Output releaseRange(uint64_t nowNs = 0ull) {
        if (!inRange) return {};
        Output out = {};
        out.action = Action::ReleaseRange;
        out.x = tipDown ? (dragLatched ? anchorX : lastContactX) : lastX;
        out.y = tipDown ? (dragLatched ? anchorY : lastContactY) : lastY;
        out.tx = 0;
        out.ty = 0;
        out.pressure = 0;
        out.inRange = false;
        out.tipDown = false;
        out.lifting = tipDown;
        stampLift(nowNs);
        inRange = false;
        tipDown = false;
        edgeStarted = false;
        dragLatched = false;
        contactPeakStrength = 0;
        lowStrengthStreak = 0u;
        hoverMisses = 0;
        clearFilter();
        clearPreAnchor();
        return out;
    }

    void resetAll() {
        inRange = false;
        tipDown = false;
        edgeStarted = false;
        dragLatched = false;
        hoverMisses = 0;
        lastCoordNs = 0;
        lastBleTsNs = 0;
        lastPositiveBleNs = 0;
        lastZeroBleNs = 0;
        liftNs = 0;
        anchorX = 0;
        anchorY = 0;
        contactPeakStrength = 0;
        lowStrengthStreak = 0u;
        clearFilter();
        clearPreAnchor();
        history.reset();
        cadence.reset();
    }
};

} // namespace penStroke

#endif
