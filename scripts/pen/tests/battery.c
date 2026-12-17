// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include "../PenBatteryPolicy.h"

int main(void) {
    // PMIC charging inference from TxIout (bit 2) and TxState (bit 7).
    assert(pen_battery_pmic_charging(0, 0x1ffu, 120u, 1u) == 0);
    assert(pen_battery_pmic_charging(1, 1u << 2, 85u, 0u) == 1);
    assert(pen_battery_pmic_charging(1, 1u << 2, 0u, 1u) == 0);
    assert(pen_battery_pmic_charging(1, 1u << 7, 0u, 2u) == 1);
    assert(pen_battery_pmic_charging(1, 1u << 7, 0u, 0u) == 0);
    assert(pen_battery_pmic_charging(1, 0u, 85u, 2u) == -1);

    // Docked: PMIC Soc preferred over BLE; charging preserved.
    PenBatteryState s = pen_battery_resolve(1, 1, 74u, 1, 1, 70);
    assert(s.has_percent == 1 && s.percent == 74u && s.charging == 1 && s.from_ble == 0);

    // Docked without PMIC Soc yet: falls back to BLE 180F/2A19 while keeping dock charging state.
    s = pen_battery_resolve(1, 0, 0u, 1, 1, 68);
    assert(s.has_percent == 1 && s.percent == 68u && s.charging == 1 && s.from_ble == 1);

    // Docked with invalid PMIC Soc (> 100): rejected, falls back to BLE.
    s = pen_battery_resolve(1, 1, 255u, 1, 1, 65);
    assert(s.has_percent == 1 && s.percent == 65u && s.charging == 1 && s.from_ble == 1);

    // Undocked + BLE connected: live BLE battery, never charging.
    s = pen_battery_resolve(0, 1, 90u, 1, 1, 82);
    assert(s.has_percent == 1 && s.percent == 82u && s.charging == 0 && s.from_ble == 1);

    // Undocked + BLE disconnected or invalid BLE value: unknown.
    s = pen_battery_resolve(0, 1, 90u, 1, 0, 82);
    assert(!s.has_percent && s.charging == 0);
    s = pen_battery_resolve(0, 0, 0u, 0, 1, -1);
    assert(!s.has_percent);
    s = pen_battery_resolve(0, 0, 0u, 0, 1, 101);
    assert(!s.has_percent);

    // Slow BLE connection parameters check (matches NativeFocusPenPro >30 ms or latency >0).
    assert(!pen_ble_connection_slow(7.5, 0));
    assert(!pen_ble_connection_slow(15.0, 0));
    assert(!pen_ble_connection_slow(30.0, 0));
    assert(pen_ble_connection_slow(30.01, 0));
    assert(pen_ble_connection_slow(15.0, 1));
    assert(pen_ble_connection_slow(45.0, 4));

    puts("PASS battery policy: unified PMIC/BLE arbitration, charging inference, bounds, slow-BLE check");
    return 0;
}
