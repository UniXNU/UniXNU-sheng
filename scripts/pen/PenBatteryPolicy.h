// SPDX-License-Identifier: BSD-2-Clause-Patent
// Unified stylus battery and BLE connection latency policy for sheng macOS.
// Unified dock + BLE 180F/2A19 battery arbitration and slow-interval check
// adapted from Allenwdk/NativeFocusPenPro (UkePenRadio.m, BSD-2-Clause-Patent).
#ifndef SHENG_PEN_BATTERY_POLICY_H
#define SHENG_PEN_BATTERY_POLICY_H

#include <stdint.h>

typedef struct {
    int has_percent;
    unsigned percent;
    int charging;   // -1 unknown, 0 battery, 1 charging
    int from_ble;   // 0 PMIC dock, 1 BLE 180F/2A19
} PenBatteryState;

// Determine wireless dock charging from ShengPenState fields.
// Bit 2 = TxIout (mA), bit 7 = TxState.
static inline int pen_battery_pmic_charging(int docked, uint32_t valid_mask,
                                            uint32_t tx_iout, uint32_t tx_state) {
    if (!docked) return 0;
    if (valid_mask & (1u << 2)) return tx_iout > 0u ? 1 : 0;
    if (valid_mask & (1u << 7)) return tx_state != 0u ? 1 : 0;
    return -1;
}

// Resolve one live battery percentage from PMIC dock and BLE Battery Service.
// While docked, PMIC Soc is preferred (falling back to BLE if PMIC Soc is not
// ready yet). While undocked, BLE 180F/2A19 supplies live battery.
static inline PenBatteryState pen_battery_resolve(int docked, int pmic_soc_valid,
                                                  unsigned pmic_soc, int pmic_charging,
                                                  int ble_connected, int ble_percent) {
    PenBatteryState out = {0, 0, docked ? pmic_charging : 0, 0};
    const int pmic_ok = pmic_soc_valid && pmic_soc <= 100u;
    const int ble_ok = ble_connected && ble_percent >= 0 && ble_percent <= 100;
    if (docked) {
        if (pmic_ok) {
            out.has_percent = 1;
            out.percent = pmic_soc;
            out.from_ble = 0;
        } else if (ble_ok) {
            out.has_percent = 1;
            out.percent = (unsigned)ble_percent;
            out.from_ble = 1;
        }
    } else if (ble_ok) {
        out.has_percent = 1;
        out.percent = (unsigned)ble_percent;
        out.charging = 0;
        out.from_ble = 1;
    }
    return out;
}

// Matches NativeFocusPenPro/UkePenRadio.m slow-link criterion: any BLE interval
// above 30 ms or nonzero slave latency introduces visible pressure/stroke lag.
static inline int pen_ble_connection_slow(double interval_ms, int latency) {
    return (interval_ms > 30.0 || latency > 0) ? 1 : 0;
}

#endif
