// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef SHENG_TOUCH_PEN_H
#define SHENG_TOUCH_PEN_H

#include <stddef.h>
#include <stdint.h>

// N81A packet layout cross-checked against ianchb/xiaomi-sheng-thp
// 34046210932d654a4c0df0121ecc31c008f8148c and the factory panel profile.
// Offsets are relative to the THP payload (after the 257-byte SPI prefix).
namespace shengPen {
constexpr size_t kindOffset = 0x38;
constexpr unsigned kind = 0x1d;
constexpr unsigned planeOffset = 0x40 + 36;
constexpr unsigned planeBytes = 480 * 2;
constexpr int shortMax = 20319;
constexpr int longMax = 30479;
constexpr int pressureMax = 8191;
constexpr unsigned inRange = 1, tip = 2, barrel = 4, secondBarrel = 8;
// BLE HID reports can arrive in batches more than 300 ms apart on 26C5035r.
// Keep this bound independent of the 100 ms SPI coordinate-loss release.
constexpr uint64_t pressureTimeoutNs = 500000000ull;

static inline unsigned currentPressure(unsigned value, uint64_t timestamp,
                                       uint64_t now, uint64_t maxAge)
{
    return timestamp && now >= timestamp && now - timestamp < maxAge ? value : 0;
}

struct Point {
    int x, y, tiltX, tiltY;
};

static inline int sample(const uint8_t *plane, unsigned index)
{
    const unsigned value = plane[index * 2] | (unsigned(plane[index * 2 + 1]) << 8);
    return value < 0x8000 ? int(value) : int(value) - 0x10000;
}

static inline int clamp(int value, int low, int high)
{
    return value < low ? low : (value > high ? high : value);
}

template<unsigned Nodes, unsigned Lines, bool RowMajor>
static bool axis(const uint8_t *plane, const uint16_t (&centres)[Nodes], int threshold, int &coordinate)
{
    const auto value = [&](unsigned node, unsigned line) {
        return sample(plane, RowMajor ? line * Nodes + node : node * Lines + line);
    };
    unsigned peak = 0, line = 0;
    int rawPeak = 0;
    for (unsigned n = 0; n < Nodes; ++n) {
        for (unsigned l = 0; l < Lines; ++l) {
            const int signal = value(n, l);
            if (signal > rawPeak) {
                peak = n;
                line = l;
                rawPeak = signal;
            }
        }
    }
    if (!rawPeak) return false;

    unsigned adjacent = line == 0 ? 1 : line - 1;
    if (line + 1 < Lines && value(peak, line + 1) > value(peak, adjacent)) adjacent = line + 1;
    const bool blend = value(peak, adjacent) > rawPeak / 6;
    const auto response = [&](unsigned node) {
        const int selected = value(node, line);
        return blend ? selected + value(node, adjacent) - selected / 6 : selected;
    };

    int background = 0;
    unsigned count = 0;
    for (unsigned n = 0; n < Nodes; ++n) {
        if (n + 3 < peak || n > peak + 3) {
            background += response(n);
            ++count;
        }
    }
    background /= int(count);
    const int centre = response(peak) - background;
    const int left = peak ? clamp(response(peak - 1) - background, 0, centre > 0 ? centre : 0) : 0;
    const int right = peak + 1 < Nodes ?
        clamp(response(peak + 1) - background, 0, centre > 0 ? centre : 0) : 0;
    if (centre <= 0 || centre + left + right < threshold) return false;
    if ((peak == 0 || peak + 1 == Nodes) && centre < 650 && left + right < centre / 4) return false;

    int offset = 0;
    if (peak && peak + 1 < Nodes) {
        const int strong = left > right ? left : right;
        const int weak = left > right ? right : left;
        const int farIndex = int(peak) + (left > right ? -2 : 2);
        const int far = farIndex >= 0 && farIndex < int(Nodes) ?
            response(unsigned(farIndex)) - background : int(int64_t(strong) * weak / centre);
        const int denominator = (5 * (weak - centre) + 11 * (far - strong)) / 8;
        if (denominator) offset = clamp((left - right) * 500 / denominator, -250, 250);
    } else {
        const int neighbour = left + right > 0 ? left + right : 1;
        const int adjustment = clamp((centre - neighbour) * 40 / neighbour, 0, 500);
        offset = peak == 0 ? 250 - adjustment : adjustment - 250;
    }
    coordinate = int(centres[peak]) * 10 + offset;
    return true;
}

// M80p angle table. A low-energy ring leaves tilt neutral.
static inline int tilt(int delta)
{
    constexpr int distances[] = {0, 500, 650, 870, 1010, 1080};
    constexpr int angles[] = {0, 15, 30, 45, 60, 70};
    const int magnitude = clamp(delta < 0 ? -delta : delta, 0, 1080);
    unsigned i = 0;
    while (i < 4 && magnitude >= distances[i + 1]) ++i;
    const int angle = angles[i] + (magnitude - distances[i]) * (angles[i + 1] - angles[i]) /
        (distances[i + 1] - distances[i]);
    return delta < 0 ? -angle : angle;
}

static inline bool decode(const uint8_t *payload, size_t length, bool tracking, Point &point)
{
    if (length < planeOffset + 4 * planeBytes || payload[kindOffset] != kind) return false;
    constexpr uint16_t shortCentres[] = {
        26,78,130,182,234,286,338,390,442,494,546,598,650,702,754,806,
        856,906,956,1006,1056,1106,1156,1206,1256,1306,1356,1406,1456,1506,
        1556,1606,1656,1706,1756,1806,1856,1906,1956,2006
    };
    constexpr uint16_t longCentres[] = {
        25,75,125,175,225,275,325,375,425,476,528,580,632,684,736,788,
        840,892,944,996,1048,1099,1149,1199,1249,1299,1349,1399,1449,1499,
        1549,1599,1649,1699,1749,1799,1849,1899,1949,2000,2052,2104,2156,
        2208,2260,2312,2364,2416,2468,2520,2572,2623,2673,2723,2773,2823,
        2873,2923,2973,3023
    };
    const uint8_t *planes = payload + planeOffset;
    int shortAxis, longAxis;
    const int signalThreshold = tracking ? 200 : 260;
    if (!axis<40,12,false>(planes, shortCentres, signalThreshold, shortAxis) ||
        !axis<60,8,true>(planes + planeBytes, longCentres, signalThreshold, longAxis)) return false;

    point = {clamp(longAxis, 0, longMax), shortMax - clamp(shortAxis, 0, shortMax), 0, 0};
    int ringShort, ringLong;
    if (axis<40,12,false>(planes + 2 * planeBytes, shortCentres, 200, ringShort) &&
        axis<60,8,true>(planes + 3 * planeBytes, longCentres, 200, ringLong)) {
        const int dx = ringLong - longAxis, dy = shortAxis - ringShort;
        if (dx >= -1500 && dx <= 1500 && dy >= -1500 && dy <= 1500) {
            point.tiltX = tilt(dx);
            point.tiltY = tilt(dy);
        }
    }
    return true;
}
}
#endif
