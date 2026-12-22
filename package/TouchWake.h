// SPDX-License-Identifier: BSD-2-Clause-Patent
// Whether the touch controller still scans after a display wake (TouchProbe.cpp). The panel cuts the controller's supply in standby, so its
// event buffer can hold a valid header of a scan that no longer runs. Only a frame counter that moves between two peeks shows a running scan.
// The thread's last processed counter is no evidence: the panel-on notification rebuilds the reference first and clears it. A controller that
// is judged stopped gets its firmware again, which is safe for one that was only idle. Host-tested by tests/touch_wake_host.c.
#ifndef SHENG_TOUCH_WAKE_H
#define SHENG_TOUCH_WAKE_H
#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif
// A scan takes 8.3 ms at 120 Hz: two gaps of 10 ms cover at least two of them.
#define TOUCH_WAKE_PEEKS 3u
#define TOUCH_WAKE_PEEK_MS 10u
struct touch_wake_peek {bool valid; unsigned counter;};
static inline bool touch_wake_scan_live(bool firmware_ok, const struct touch_wake_peek *peeks, unsigned count)
{
    if (!firmware_ok) return false;
    const struct touch_wake_peek *first = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (!peeks[i].valid) continue;
        if (!first) first = &peeks[i];
        else if (peeks[i].counter != first->counter) return true;
    }
    return false;
}
#endif
