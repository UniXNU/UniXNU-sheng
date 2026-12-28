// SPDX-License-Identifier: Apache-2.0
// Adapted from ianchb/xiaomi-sheng-thp, nvt_focus_pen_pressure.hpp
// 34046210932d654a4c0df0121ecc31c008f8148c. See licenses/Apache-2.0.txt.
// macOS IOHID can deliver the report ID separately from its two-byte body.
// Modified 2026-11-28: C/IOHID interface; retain upstream's allowance for trailing report bytes.
#ifndef SHENG_FOCUS_PEN_PRESSURE_H
#define SHENG_FOCUS_PEN_PRESSURE_H
#include <stddef.h>
#include <stdint.h>
static inline int focus_pen_pressure(uint32_t report_id, const uint8_t *data, size_t size, uint32_t *out) {
    if (report_id != 5 || !data || !out) return 0;
    if (size >= 3 && data[0] == 5) { ++data; --size; }
    else if (size != 2) return 0;
    const uint32_t value = data[0] | ((uint32_t)data[1] << 8);
    *out = value > 8191 ? 8191 : value; return 1;
}
#endif
