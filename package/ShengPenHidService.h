// SPDX-License-Identifier: BSD-2-Clause-Patent
// C interface for ShengPenHidService (direct kernel IOHIDEventService for
// Xiaomi Focus Stylus M80p on macOS 27.3, bypassing AppleUserHIDEventDriver).
#ifndef SHENG_PEN_HID_SERVICE_H
#define SHENG_PEN_HID_SERVICE_H

#include <stdint.h>

#ifdef __cplusplus
class IOService;
extern "C" {
#else
struct IOService;
typedef struct IOService IOService;
#endif

IOService *sheng_pen_hid_allocate(unsigned mode, unsigned pmax, unsigned tilt_scale, unsigned pressure_scale);
int sheng_pen_hid_active(void);
uint32_t sheng_pen_hid_event_count(void);
int sheng_pen_hid_report(int x, int y, unsigned pressure, unsigned flags, int tx, int ty);

#ifdef __cplusplus
}
#endif

#endif
