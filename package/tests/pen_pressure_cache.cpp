// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "../TouchPen.h"

int main()
{
    constexpr uint64_t ms = 1000000ull;
    constexpr uint64_t received = 1000 * ms;
    const uint64_t limit = shengPen::pressureTimeoutNs;
    // Replay measured gaps between nonzero BLE samples during held contact.
    constexpr uint64_t gaps[] = {0, 100, 103, 109, 166, 311};
    for (const uint64_t gap : gaps)
        assert(shengPen::currentPressure(4200, received, received + gap * ms, limit) == 4200);
    // Explicit release wins immediately; lost BLE input still expires.
    assert(shengPen::currentPressure(0, received, received, limit) == 0);
    assert(shengPen::currentPressure(4200, received, received + limit - 1, limit) == 4200);
    assert(shengPen::currentPressure(4200, received, received + limit, limit) == 0);
    assert(shengPen::currentPressure(4200, received, received + limit + ms, limit) == 0);
    assert(shengPen::currentPressure(4200, 0, received, limit) == 0);
    assert(shengPen::currentPressure(4200, received, received - 1, limit) == 0);
    // The production caller passes converted Mach ticks, not assumed nanoseconds.
    constexpr uint64_t ticksPerMs = 24000;
    assert(shengPen::currentPressure(7, 1000 * ticksPerMs, 1311 * ticksPerMs, 500 * ticksPerMs) == 7);
    assert(shengPen::currentPressure(7, 1000 * ticksPerMs, 1500 * ticksPerMs, 500 * ticksPerMs) == 0);
    puts("PASS pressure cache: observed batching, immediate release, expiry, time order and tick units");
}
