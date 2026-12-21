// SPDX-License-Identifier: BSD-2-Clause-Patent
// The battery as iOS reads it (boot argument battery=1, started by BatteryProbe.cpp; needs adsp=2): an IOPMPowerSource whose
// values come from the battery manager in the audio DSP over the PMIC GLINK channel (ShengBattmgr.c). powerd finds every IOPMPowerSource,
// reads CurrentCapacity/MaxCapacity, IsCharging, ExternalConnected, voltage, amperage and AdapterDetails and listens for the status change
// message updateStatus sends; the status bar, the lock screen's charging state and Settings > Battery follow from that.
//
// Design: everything runs on the service's work loop. The DSP thread's callbacks only copy a message into a small ring and signal an
// IOInterruptEventSource (no provider: a software event), so the DSP thread never waits for this driver. One request is in flight at a
// time. A 2 s timer gives up on an unanswered request. Notifications refresh at once and a timer refreshes
// every 60 s, or every 10 s on iPadOS 27 while on external power or identifying the property layout
// (the fields that hardly change, every tenth time). Charging itself is the DSP firmware's; writes synchronize keyboard attachment and the input current
// limit on a computer's USB port (ShengBattmgr.c; boot argument usb-sdp-ma, 0 leaves the firmware's limit).
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
#include <IOKit/pwr_mgt/RootDomain.h>
#endif
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include <libkern/crypto/sha2.h>
#include <sys/random.h>
extern "C" {
#include "ShengAdsp.h"
#include "ShengBattmgr.h"
#include "ShengChargeAuth.h"
#include "ShengPowerPolicy.h"
#include "ThermalProbe.h"
#include "ThermalPolicy.h"
}

extern "C" bool sheng_thermal_boost_snapshot(ShengThermalBoostSnapshot *out) __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
extern "C" {volatile int32_t sheng_battery_ac_connected = -1;}

extern "C" void sheng_touch_charger_changed(int) __attribute__((weak_import));
extern "C" void qcom_dwc3_vbus(int) __attribute__((weak_import));
// The USB-C owner (32779) shares this channel: QcomDwc3 asks what is on the cable over UCSI.
extern "C" uint32_t qcom_ucsi_start(uint8_t *) __attribute__((weak_import));
extern "C" uint32_t qcom_ucsi_receive(const uint8_t *, uint32_t, uint8_t *) __attribute__((weak_import));
extern "C" uint32_t qcom_ucsi_tick(uint8_t *) __attribute__((weak_import));
extern "C" bool qcom_ucsi_polling(void) __attribute__((weak_import));
extern "C" uint32_t qcom_ucsi_request_data_host(uint8_t *) __attribute__((weak_import));
extern "C" int qcom_ucsi_data_host(void) __attribute__((weak_import));
extern "C" bool qcom_ucsi_connection(uint32_t *, uint32_t *) __attribute__((weak_import));
// The Type-C Alt-Mode owner (32780) shares PMIC_RTR_ADSP_APPS when DisplayPort bring-up is enabled (dp=1).
extern "C" uint32_t sheng_dp_altmode_start(uint8_t *) __attribute__((weak_import));
extern "C" uint32_t sheng_dp_altmode_receive(const uint8_t *, uint32_t, uint8_t *) __attribute__((weak_import));
extern "C" bool sheng_dp_is_active(void) __attribute__((weak_import));
extern "C" ShengAdspChannel *sheng_adsp_channel(const char *, uint32_t, uint32_t, int, const ShengAdspClient *, void *) __attribute__((weak_import));
extern "C" int sheng_adsp_send(ShengAdspChannel *, const void *, uint32_t) __attribute__((weak_import));
// [0] stage (1 class up, 2 channel registered, 3 channel up, 4 published; negative: the step that failed), [1] percent, [2] mV,
// [3] mA, [4] temperature (raw), [5] flags (bit 0 present, 1 external, 2 charging, 3 full, 4 notifications enabled), [6] refresh
// cycles, [7] answers, [8] timeouts | errors << 16, [9] notifications, [10] USB type (raw), [11] full mAh, [12] design mAh,
// [13] cycles, [14] messages dropped (ring full) | ignored << 16, [15] send refusals
extern "C" {extern volatile int32_t native_battery_stats[16];}
// The raw readings behind the values: [0] capacity property (hundredths of a percent), [1] gauge 1 remaining, [2] gauge 1 full, [3] gauge 2
// remaining, [4] gauge 2 full, [5] temperature property, [6] current property (uA, discharge positive), [7] valid field bits, [8] the field
// the last timeout skipped (-1 none)
extern "C" {volatile int32_t native_battery_raw[10];}
// The charger as the firmware reports it (-1 no reading): [0] USB online, [1] USB type, [2] adapter type, [3] the board's adapter type,
// [4] input current limit mA, [5] the most the port offers mA, [6] USB mV, [7] USB mA, [8] battery status, [9] charge type, [10] thermal
// level, [11] charge current mA, [12] adapter watts, [13] flags: bits 0..4 (cell1 auth, cell2 auth, PD auth, input suspend, smart_chg != 0)
// with valid bits 8..12, bits 16..23 charge_limit_pct, bit 24 smart_chg active, bit 25 faulted, bits 26..27 smart_chg_mode, bits 28..31
// BmSmartChg read-back low nibble; [14] limit sets | tries << 8 | port type << 16, [15] last limit result
extern "C" {volatile int32_t native_charger_stats[16];}
extern "C" {volatile int32_t native_charger_auth_stats[32];}

#define SHENG_BAT_DC __attribute__((section("__DATA_CONST,__const")))

namespace {
// The keyboard thread only writes atomics. This service and its event source live for the platform lifetime.
volatile int gKeyboardAttached = -1;
IOInterruptEventSource *volatile gKeyboardInbox;
constexpr uint32_t kRequestMs = 2000, kRefreshMs = 60000, kSlowEvery = 10, kRing = 16, kMessage = 560;
uint64_t chargeNowMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;}
void chargeRandom(void *bytes, uint32_t count) {read_random(bytes, count);}
void chargeHmac(const uint8_t *key, uint32_t keyBytes, const uint8_t *message, uint32_t bytes, uint8_t digest[32]) {
    uint8_t pad[64], inner[32];
    SHA256_CTX sha;
    for (unsigned i = 0; i < sizeof pad; ++i) pad[i] = (i < keyBytes ? key[i] : 0) ^ 0x36;
    SHA256_Init(&sha); SHA256_Update(&sha, pad, sizeof pad); SHA256_Update(&sha, message, bytes); SHA256_Final(inner, &sha);
    for (unsigned i = 0; i < sizeof pad; ++i) pad[i] ^= 0x36 ^ 0x5c;
    SHA256_Init(&sha); SHA256_Update(&sha, pad, sizeof pad); SHA256_Update(&sha, inner, sizeof inner); SHA256_Final(digest, &sha);
    bzero(pad, sizeof pad); bzero(inner, sizeof inner); bzero(&sha, sizeof sha);
}
const ShengChargeCrypto kChargeCrypto = {chargeRandom, chargeHmac};
}

class ShengBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(ShengBattery)
    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *request = nullptr, *refresh = nullptr;
    IOInterruptEventSource *inbox = nullptr;
    IOSimpleLock *ringLock = nullptr;
    struct {uint32_t length; uint8_t data[kMessage];} ring[kRing];
    uint32_t ringHead = 0, ringCount = 0;
    volatile uint32_t channelUp = 0, channelChanged = 0, channelLost = 0;
    bool wasUp = false, published = false;
    int lastExternal = -1;  // the external power last published, -1 before a first reading
    uint32_t refreshes = 0;
    ShengBattmgr bm;
    ShengAcDebounce acDebounce;
    IOTimerEventSource *acDebounceTimer = nullptr;
    bool acDebounceArmed = false;
    bool serialPublished = false, lastChargeFaulted = false, thermalBypassEnabled = true;
    uint8_t lastSmartChgMode = 0, lastSmartChgPct = 0;
    ShengBatteryThermalBypass thermalBypassState = {};
    ShengChargeAuth auth;
    bool chargeAuthEnabled = true;
    bool cableKnown = false, usbDisconnected = false;
    uint32_t cableGeneration = 0;
    IOTimerEventSource *authTimer = nullptr;
    uint32_t sdpLimit = 0;
    ShengAdspChannel *channel = nullptr;
    IOTimerEventSource *ucsiTimer = nullptr;
    uint8_t ucsiOut[kMessage];
    // Diagnosis (boot argument ucsi-delay, seconds): the first UCSI command (PPM_RESET) waits this long after the channel came up, so the
    // charger rows before it show what the port was doing without the reset.
    uint32_t ucsiDelayMs = 0;
    bool ucsiPending = false;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    int rootAcSent = -1;    // the AC state last sent to IOPMrootDomain, -1 until first known reading
    IONotifier *sleepNotifier = nullptr;
    volatile uint32_t wakePending = 0;

    static IOReturn sleepWake(void *target, void *, natural_t message, IOService *, void *, vm_size_t) {
        ShengBattery *self = static_cast<ShengBattery *>(target);
        if (!self || !self->inbox) return kIOReturnSuccess;
        if (message == kIOMessageSystemHasPoweredOn) {
            __atomic_store_n(&self->wakePending, 1u, __ATOMIC_RELEASE);
            self->inbox->interruptOccurred(nullptr, nullptr, 0);
        }
        return kIOReturnSuccess;
    }
    void ensureSleepInterest() {
        if (!sleepNotifier && IOService::getPMRootDomain())
            sleepNotifier = registerSleepWakeInterest(&ShengBattery::sleepWake, this, nullptr);
    }
#endif

#if SHENG_IPADOS_CHARGE
    bool ucsiExplicitDelay = false;
    uint64_t channelUpMs = 0;
    uint32_t attachment = 0;
    int lastOnline = -1;
    ShengChargeMonitor monitor = {};
    ShengChargeHistory history = {};

    void retireAttachment() {
        ++attachment;
        lastOnline = -1;
        sheng_charge_reset_progress(&monitor);
        sheng_charge_auth_reconnect(&auth, chargeNowMs());
        authTimer->cancelTimeout();
    }

    void updateCharge(ShengBatterySnapshot &s) {
        const uint64_t now = chargeNowMs();
        const int online = reading(BmUsbOnline) ? bm.value[BmUsbOnline] : -1;
        if (online == 0 || online == 1) {
            if (lastOnline >= 0 && online != lastOnline) retireAttachment();
            lastOnline = online;
        }
        // The DSP owns the contract. Gate only our serialized host requests.
        const bool pd = reading(BmPdVerified) && bm.value[BmPdVerified] == 1;
        const int type = sheng_battmgr_charge_cycle(&bm, &s, &monitor, pd || auth.mark_confirmed, now);
        auth.abi = bm.abi;
        sheng_charge_auth_observe(&auth, type != 0, type, now);
        if (!type) authTimer->cancelTimeout();
        if (online == 1 && lastExternal != 1) refresh->setTimeoutMS(10000);
    }

    bool reading(unsigned field) const {return ((bm.valid >> field) & 1u) != 0;}

    void reportCharge(const ShengBatterySnapshot &s) {
        const auto read = [&](unsigned field, int divisor) {
            return reading(field) ? bm.value[field] / divisor : INT32_MIN;
        };
        const int online = reading(BmUsbOnline) || sheng_battmgr_input_absent(&bm) ? s.external : -1;
        const int port = s.external ? sheng_battmgr_port(&bm) : 0;
        const int mah = s.gauges_valid || (reading(BmCharge) && bm.value[BmCharge] >= 0) ? s.raw_mah : INT32_MIN;
        ShengChargeRow row = {0, 0, (int32_t)attachment, online, port, bm.abi, s.charge_known ? s.percent : INT32_MIN,
            mah, read(BmCurrent, -1000), read(BmUsbVoltage, 1000), read(BmUsbCurrent, 1000),
            s.temperature_valid ? s.temperature : INT32_MIN, read(BmInputSuspend, 1), read(BmPdVerified, 1),
            (int32_t)auth.state, auth.mark_confirmed, (int32_t)sheng_charge_guard(&monitor), s.gauges_valid};
        static_assert(sizeof(ShengChargeRow) == 72, "ShengChargeHistoryV1 record size");
        if (sheng_charge_record(&history, &row, chargeNowMs())) {
            OSData *data = OSData::withBytes(history.rows, sizeof history.rows);
            if (data) {setProperty("ShengChargeHistoryV1", data); data->release();}
        }
        number("ShengChargeCycle", bm.cycles_done);
        number("ShengChargeAttachment", attachment);
        number("ShengPortType", port);
        number("ShengChargeABI", bm.abi);
        number("ShengChargeGuard", row.guard);
        number("ShengChargeStalls", monitor.stalls);
        number("ShengChargeThermalTrips", monitor.thermal_trips);
        number("ShengChargeBlockedUSB", bm.blocked_limits);
        number("ShengNoGainSamples", bm.no_gain);
        number("ShengGaugeValid", row.gauges);
        number("ShengChargeRawMAH", mah);
        number("ShengBatteryStatus", read(BmStatus, 1));
        number("ShengBatteryCurrentMA", row.net_ma);
        number("ShengBatteryTemp", row.temp);
        number("ShengUSBInputMV", row.input_mv);
        number("ShengUSBInputMA", row.input_ma);
        number("ShengUSBLimitMA", read(BmUsbLimit, 1000));
        number("ShengInputSuspend", row.suspended);
        number("ShengPDVerified", row.pd);
        number("ShengAdvertisedWatts", read(BmPowerMax, 1));
        number("ShengMiPPSState", row.auth_state);
        number("ShengMiPPSVerified", row.verified);
        number("ShengMiPPSResult", auth.result);
        number("ShengMiPPSGaugeMask", auth.gauge_verified);
        number("ShengMiPPSMode", chargeAuthEnabled ? 1 : 0);
        number("ShengMiPPSTimeouts", auth.timeouts);
        number("ShengMiPPSErrors", auth.errors);
        const auto diagnostic = [&](unsigned field) {
            return ((auth.diagnostic_valid >> field) & 1u) ? auth.diagnostic[field] : INT32_MIN;
        };
        number("ShengMiPPSHostReady", auth.host_ready);
        number("ShengMiPPSDiscoverySVID", diagnostic(ChargeAdapterSvid));
        const int pdo2 = diagnostic(ChargePdo2);
        number("ShengMiPPSHasPDO2", pdo2 == INT32_MIN ? INT32_MIN : pdo2 != 0);
        number("ShengPump1OK", diagnostic(ChargePump1Ok));
        number("ShengPump2OK", diagnostic(ChargePump2Ok));
        number("ShengPump1MA", diagnostic(ChargePump1Current));
        number("ShengPump2MA", diagnostic(ChargePump2Current));
        number("ShengPumpMV", diagnostic(ChargePumpVoltage));
        number("ShengFastMode", diagnostic(ChargeFastMode));
    }
#endif
    bool observeCable() {
#if SHENG_IPADOS_CHARGE
        if (ucsiPending) return false; // Status from before a DSP restart is stale.
#endif
        uint32_t generation = 0, status = 0;
        if (!qcom_ucsi_connection || !qcom_ucsi_connection(&generation, &status)) return false;
#if SHENG_IPADOS_CHARGE
        if (sheng_battmgr_connector(&bm, status, !cableKnown, generation != cableGeneration,
                                    !usbDisconnected && auth.online))
            retireAttachment();
        cableKnown = true;
        cableGeneration = generation;
#else
        const uint64_t now = chargeNowMs();
        if (!cableKnown || generation != cableGeneration) {
            cableKnown = true; cableGeneration = generation; usbDisconnected = false;
            sheng_charge_auth_reconnect(&auth, now);
            authTimer->cancelTimeout();
            sheng_battmgr_refresh(&bm, 1);
        }
        const int connected = ((status >> 19) & 1) && !usbDisconnected;
        const int pd_sink = ((status >> 16) & 7) == 3 && !((status >> 20) & 1);
        /* Match SharkyWoA bm_auth_should_start_mipps(): accept either UCSI PD sink OR firmware RealType PD/DRP/PPS. */
        const int real_type = ((bm.valid >> BmRealType) & 1u) ? bm.value[BmRealType] : 0;
        const int xm_pd = ((bm.valid >> BmUsbOnline) & 1u) && bm.value[BmUsbOnline] != 0 &&
                          real_type >= 6 && real_type <= 8;
        sheng_charge_auth_observe(&auth, connected, (pd_sink || xm_pd) ? 6 : 5, now);
#endif
        return true;
    }

    void ucsiSend(uint32_t n) {
        if (n) sheng_adsp_send(channel, ucsiOut, n);
        if ((!SHENG_IPADOS_CHARGE || !ucsiPending) && qcom_ucsi_polling && qcom_ucsi_polling()) ucsiTimer->setTimeoutMS(20);
    }
#if SHENG_IPADOS_CHARGE
    void settleUcsi() {
        if (!ucsiPending) return;
        const uint32_t left = sheng_ucsi_remaining_ms(ucsiDelayMs, ucsiExplicitDelay, bm.cycles_done != 0,
                                                       chargeNowMs() - channelUpMs);
        if (left) {ucsiTimer->setTimeoutMS(left); return;}
        ucsiPending = false;
        ucsiTimer->cancelTimeout();
        ucsiSend(qcom_ucsi_start(ucsiOut));
    }
#endif
    static void ucsiTick(OSObject *owner, IOTimerEventSource *) {
        ShengBattery *self = OSDynamicCast(ShengBattery, owner);
        if (self && self->wasUp && self->ucsiPending) {
#if SHENG_IPADOS_CHARGE
            self->settleUcsi();
            if (!self->ucsiPending) self->pump();
#else
            self->ucsiPending = false;
            if (qcom_ucsi_start) self->ucsiSend(qcom_ucsi_start(self->ucsiOut));
#endif
            return;
        }
        if (self && self->wasUp && qcom_ucsi_tick) self->ucsiSend(qcom_ucsi_tick(self->ucsiOut));
    }

    static void dspState(void *context, int up) {
        ShengBattery *self = static_cast<ShengBattery *>(context);
        if (!up) __atomic_store_n(&self->channelLost, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&self->channelUp, up ? 1u : 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&self->channelChanged, 1u, __ATOMIC_RELEASE);
        self->inbox->interruptOccurred(nullptr, nullptr, 0);
    }
    static void dspReceive(void *context, const uint8_t *data, uint32_t length) {
        ShengBattery *self = static_cast<ShengBattery *>(context);
        IOSimpleLockLock(self->ringLock);
        if (self->ringCount < kRing && length <= kMessage) {
            auto &slot = self->ring[(self->ringHead + self->ringCount) % kRing];
            memcpy(slot.data, data, length);
            slot.length = length;
            self->ringCount++;
        } else {
            native_battery_stats[14] = native_battery_stats[14] + 1;
        }
        IOSimpleLockUnlock(self->ringLock);
        self->inbox->interruptOccurred(nullptr, nullptr, 0);
    }

    bool ucsiExplicitlyDisconnected() {
#if SHENG_IPADOS_CHARGE
        // AC debounce must not hold a stale charging indication when we supply VBUS.
        return sheng_battmgr_input_absent(&bm);
#else
        uint32_t generation = 0, status = 0;
        if (!qcom_ucsi_connection || !qcom_ucsi_connection(&generation, &status)) return false;
        return ((status >> 19) & 1u) == 0;
#endif
    }

    static void acDebounceAction(OSObject *owner, IOTimerEventSource *) {
        ShengBattery *self = OSDynamicCast(ShengBattery, owner);
        if (!self) return;
        self->acDebounceArmed = false;
        if (self->wasUp && self->acDebounce.drop_pending) {
            sheng_battmgr_refresh(&self->bm, 0);
            self->pump();
        }
    }

    void syncChargeLimit() {
#if SHENG_IPADOS_CHARGE
        // Never evaluate an automatic smart_chg transition on a partial refresh.
        if (bm.abi != ShengAbi734 || bm.mixed_cycle || bm.in_flight) return;
#endif
        static const char kModeOff[] SHENG_BAT_DC = "off";
        static const char kModeNav[] SHENG_BAT_DC = "nav";
        static const char kModeGlobal[] SHENG_BAT_DC = "global";
        const uint32_t userLimit = sheng_power_read_charge_limit();
        uint32_t limit = userLimit;
        if (userLimit == 0u) {
            ShengBatterySnapshot s;
            sheng_battmgr_snapshot(&bm, &s);
            int32_t maxSocMc = THERMAL_NONE;
            ShengThermalBoostSnapshot tsnap;
            if (&sheng_thermal_boost_snapshot && sheng_thermal_boost_snapshot(&tsnap)) {
                for (unsigned d = 0; d < 3; ++d) {
                    if (tsnap.cpu_mc[d] != THERMAL_NONE && (maxSocMc == THERMAL_NONE || tsnap.cpu_mc[d] > maxSocMc))
                        maxSocMc = tsnap.cpu_mc[d];
                }
                if (tsnap.gpu_mc != THERMAL_NONE && (maxSocMc == THERMAL_NONE || tsnap.gpu_mc > maxSocMc))
                    maxSocMc = tsnap.gpu_mc;
            }
            const int32_t battTempMc = s.temperature_valid ? (int32_t)s.temperature * 10 : THERMAL_NONE;
            limit = sheng_battery_thermal_bypass_step(
                &thermalBypassState, thermalBypassEnabled ? 1 : 0, userLimit,
                (s.external_known && s.external) ? 1 : 0, s.present ? s.percent : -1,
                maxSocMc, battTempMc, chargeNowMs());
        } else {
            thermalBypassState = {};
        }
        sheng_battmgr_set_charge_limit(&bm, limit);
        const uint8_t activeMode = bm.charge_suspended_by_us ? (bm.smart_chg_mode ? bm.smart_chg_mode : 1u) : 0u;
        const uint8_t activePct = bm.charge_suspended_by_us ? bm.smart_chg_applied_pct : 0u;
        const uint32_t rb = ((bm.valid >> BmSmartChg) & 1u) ? (uint32_t)bm.value[BmSmartChg] : 0xffffffffu;
        if (activeMode != lastSmartChgMode || activePct != lastSmartChgPct) {
            lastSmartChgMode = activeMode;
            lastSmartChgPct = activePct;
            const char *mode = activeMode == 2 ? kModeGlobal : activeMode == 1 ? kModeNav : kModeOff;
            IOLog("sheng battery: smart_chg %s %u%% rb=0x%x\n", mode, (unsigned)activePct, rb);
        }
        const bool faulted = bm.charge_limit_faulted != 0;
        if (faulted && !lastChargeFaulted) {
            IOLog("sheng battery: smart_chg %u%% fault res=%d rb=0x%x\n",
                  (unsigned)bm.charge_limit_pct, (int)bm.suspend_result, rb);
        }
        lastChargeFaulted = faulted;
    }

    void pump() {
        if (!wasUp) return;
        if (auth.pending || bm.in_flight || bm.limit_in_flight || bm.keyboard_in_flight >= 0 || bm.suspend_in_flight >= 0) return;
        uint8_t out[SHENG_CHARGE_REQUEST_BYTES];
        uint32_t n = sheng_battmgr_next(&bm, out);
        if (!n) {
#if SHENG_IPADOS_CHARGE
            if (auth.state == ChargeHostRole && ucsiPending) return;
#endif
            if (auth.state == ChargeHostRole) {
                // While DP Alt-Mode is active (e.g. PD pass-through charging on a C-to-DP hub),
                // skip MiPPS DR_Swap so ADSP does not disrupt the active DisplayPort Alt-Mode session.
                if (&sheng_dp_is_active && sheng_dp_is_active()) {
                    auth.host_ready = -16;
                } else {
                    auth.host_ready = qcom_ucsi_data_host ? qcom_ucsi_data_host() : -95;
                    if (!auth.host_ready && qcom_ucsi_request_data_host) ucsiSend(qcom_ucsi_request_data_host(ucsiOut));
                }
            }
            n = sheng_charge_auth_next(&auth, chargeNowMs(), out);
        }
        if (!n) {
            const uint32_t delay = sheng_charge_auth_wait_ms(&auth, chargeNowMs());
            if (delay) authTimer->setTimeoutMS(delay);
        }
        if (!n) return;
        if (sheng_adsp_send(channel, out, n)) native_battery_stats[15] = native_battery_stats[15] + 1;  // the timer skips the field
        request->setTimeoutMS(kRequestMs);
    }
    void number(const char *key, int64_t value) {
        const OSSymbol *symbol = OSSymbol::withCString(key);
        OSNumber *n = OSNumber::withNumber((unsigned long long)value, 32);
        if (symbol && n) setPSProperty(symbol, n);
        OSSafeReleaseNULL(n); OSSafeReleaseNULL(symbol);
    }
    void flag(const char *key, bool value) {
        const OSSymbol *symbol = OSSymbol::withCString(key);
        if (symbol) setPSProperty(symbol, value ? kOSBooleanTrue : kOSBooleanFalse);
        OSSafeReleaseNULL(symbol);
    }
    void string(const char *key, const char *value) {
        const OSSymbol *symbol = OSSymbol::withCString(key);
        OSString *str = OSString::withCString(value);
        if (symbol && str) setPSProperty(symbol, str);
        OSSafeReleaseNULL(str); OSSafeReleaseNULL(symbol);
    }
    void recordRaw() {
        static const int fields[8] = {BmCapacity, BmGauge1Remaining, BmGauge1Full, BmGauge2Remaining, BmGauge2Full, BmTemperature, BmCurrent, -1};
        for (unsigned i = 0; i < 7; ++i) native_battery_raw[i] = (bm.valid >> fields[i]) & 1u ? bm.value[fields[i]] : -999999;
        native_battery_raw[7] = (int32_t)(bm.valid & 0xffffffffu);
        native_battery_raw[8] = bm.last_timeout;
        native_battery_raw[9] = (int32_t)(bm.valid >> 32);
        static const int charger[13] = {BmUsbOnline, BmUsbType, BmUsbAdapter, BmRealType, BmUsbLimit, BmUsbMax, BmUsbVoltage, BmUsbCurrent,
                                        BmStatus, BmChargeType, BmThermalLevel, BmChargeCurrent, BmPowerMax};
        static const int milli[13] = {0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 1, 0};
        if ((bm.valid >> BmUsbOnline) & 1u) {
            if (qcom_dwc3_vbus) qcom_dwc3_vbus(bm.value[BmUsbOnline]);
            if (sheng_touch_charger_changed) sheng_touch_charger_changed(bm.value[BmUsbOnline]);
        }
        for (unsigned i = 0; i < 13; ++i)
            native_charger_stats[i] = (bm.valid >> charger[i]) & 1u ? (milli[i] ? bm.value[charger[i]] / 1000 : bm.value[charger[i]]) : -1;
        static const int bits[5] = {BmAuthentic, BmSlaveAuthentic, BmPdVerified, BmInputSuspend, BmSmartChg};
        uint32_t flags = 0;
        for (unsigned i = 0; i < 5; ++i)
            if ((bm.valid >> bits[i]) & 1u)
                flags |= ((bm.value[bits[i]] != 0) ? (1u << i) : 0u) | (1u << (i + 8));
        flags |= ((uint32_t)bm.charge_limit_pct & 0xffu) << 16;
        if (bm.charge_suspended_by_us) flags |= 1u << 24;
        if (bm.charge_limit_faulted) flags |= 1u << 25;
        flags |= ((uint32_t)bm.smart_chg_mode & 0x3u) << 26;
        if ((bm.valid >> BmSmartChg) & 1u) flags |= ((uint32_t)bm.value[BmSmartChg] & 0xfu) << 28;
        native_charger_stats[13] = (int32_t)flags;
        native_charger_stats[14] = (int32_t)(bm.limit_sets | bm.limit_tries << 8 | (uint32_t)(bm.limit_port & 0xff) << 16);
        native_charger_stats[15] = bm.limit_result;
    }
    void publish() {
        syncChargeLimit();
        ShengBatterySnapshot s;
        sheng_battmgr_snapshot(&bm, &s);
#if SHENG_IPADOS_CHARGE
        updateCharge(s);
        reportCharge(s);
#endif
        int debouncedExternal = s.external;
        const int debounceState = sheng_battmgr_ac_debounce(
            &acDebounce, s.external_known, s.external,
            ucsiExplicitlyDisconnected() ? 1 : 0, chargeNowMs(), &debouncedExternal);
        const bool acPendingDrop = debounceState == BmAcDebouncePending;
        if (acPendingDrop) {
            if (!acDebounceArmed && acDebounceTimer) {
                acDebounceArmed = true;
                acDebounceTimer->setTimeoutMS(SHENG_AC_DEBOUNCE_STEP_MS);
            }
            s.external = debouncedExternal;
            if (s.external) {
                s.warn = 0;
                s.critical = 0;
            }
        } else if (acDebounceArmed && acDebounceTimer) {
            acDebounceArmed = false;
            acDebounceTimer->cancelTimeout();
        }
        setBatteryInstalled(s.present);
        if (s.external_known) {
            setExternalConnected(s.external);
            if (!acPendingDrop) setExternalChargeCapable(s.external && !s.charge_inhibited);
            // macOS powerd reads AppleRawExternalConnected to decide whether displayed capacity may rise while charging.
            flag("AppleRawExternalConnected", s.external);
            __atomic_store_n(&sheng_battery_ac_connected, s.external ? 1 : 0, __ATOMIC_RELEASE);
            if (sheng_power_policy_set_ac) {
                sheng_power_policy_set_ac(s.external ? 1 : 0);
            } else if (&sheng_pm_settings_mask) {
                if (s.external)
                    __atomic_fetch_or(&sheng_pm_settings_mask, (uint32_t)SHENG_PM_BIT_AC_CONNECTED, __ATOMIC_RELEASE);
                else
                    __atomic_fetch_and(&sheng_pm_settings_mask, ~(uint32_t)SHENG_PM_BIT_AC_CONNECTED, __ATOMIC_RELEASE);
            }
        }
        if (s.external_known && !acPendingDrop) {
#if SHENG_IPADOS_CHARGE
            setIsCharging(s.charging);
#else
            const bool isCharging = s.status_known ? s.charging : (s.external && s.percent < 100);
            setIsCharging(isCharging);
#endif
            if (SHENG_IPADOS_CHARGE || s.status_known) flag("FullyCharged", s.fully_charged);
        }
        setAtWarnLevel(s.warn);
        setAtCriticalLevel(s.critical);
#if SHENG_IPADOS_CHARGE
        if (s.charge_known) setCurrentCapacity((unsigned)s.percent);
#else
        setCurrentCapacity((unsigned)s.percent);
#endif
        setMaxCapacity(100);
        setVoltage((unsigned)(s.voltage_mv > 0 ? s.voltage_mv : 0));
        setAmperage(s.current_ma);
        if (s.cycles > 0) setCycleCount((unsigned)s.cycles);
        if (!acPendingDrop) {
            setTimeRemaining(s.charging ? (s.time_to_full_min >= 0 ? s.time_to_full_min : 0xffff)
                                        : (s.time_to_empty_min >= 0 ? s.time_to_empty_min : 0xffff));
            setAdapterInfo(s.external ? (s.adapter_watts > 0 ? s.adapter_watts : 1) : 0);
        }
        if (!serialPublished) {
            if (const OSSymbol *ser = OSSymbol::withCString("SHENG-BAT-0001")) {
                setSerial(const_cast<OSSymbol *>(ser));
                ser->release();
                serialPublished = true;
            }
        }
        string(kIOPMPSBatteryHealthKey, s.health_good ? "Good" : "Check Battery");
        number("PermanentFailureStatus", 0);
        if (s.max_capacity_percent > 0) number("MaximumCapacityPercent", s.max_capacity_percent);
        number("InstantAmperage", s.current_ma);
        if (s.temperature_valid) number("Temperature", s.temperature);
        if (s.raw_mah > 0) number("AppleRawCurrentCapacity", s.raw_mah);
        if (s.full_mah > 0) {number("AppleRawMaxCapacity", s.full_mah); number("NominalChargeCapacity", s.full_mah);}
        if (s.design_mah > 0) number("DesignCapacity", s.design_mah);
        if (OSDictionary *bdata = OSDictionary::withCapacity(8)) {
            const auto putNum = [&](const char *k, int64_t v) {
                OSNumber *n = OSNumber::withNumber((unsigned long long)v, 32);
                if (n) {bdata->setObject(k, n); n->release();}
            };
            if (s.design_mah > 0) putNum("DesignCapacity", s.design_mah);
            if (s.full_mah > 0) {
                putNum("NominalChargeCapacity", s.full_mah);
                putNum("FullChargeCapacity", s.full_mah);
            }
            putNum("CycleCount", s.cycles > 0 ? s.cycles : 0);
            putNum("PermanentFailureStatus", 0);
            if (!SHENG_IPADOS_CHARGE || s.charge_known) putNum("StateOfCharge", s.percent);
            const OSSymbol *key = OSSymbol::withCString("BatteryData");
            if (key) setPSProperty(key, bdata);
            OSSafeReleaseNULL(key);
            bdata->release();
        }
        if (!acPendingDrop) {
            static const char kChargerData[] SHENG_BAT_DC = "ChargerData";
            static const char kIsCharging[] SHENG_BAT_DC = "IsCharging";
            static const char kNotChargingReason[] SHENG_BAT_DC = "NotChargingReason";
            static const char kSlowChargingReason[] SHENG_BAT_DC = "SlowChargingReason";
            if (OSDictionary *cdata = OSDictionary::withCapacity(4)) {
                const auto putNum = [&](const char *k, uint32_t v) {
                    OSNumber *n = OSNumber::withNumber((unsigned long long)v, 32);
                    if (n) {cdata->setObject(k, n); n->release();}
                };
                const uint32_t notChargingReason = (!s.external || s.charging) ? 0u : (s.charge_inhibited ? 0x400000u : 0x1u);
                putNum(kIsCharging, s.charging ? 1u : 0u);
                putNum(kNotChargingReason, notChargingReason);
                putNum(kSlowChargingReason, 0u);
                const OSSymbol *key = OSSymbol::withCString(kChargerData);
                if (key) setPSProperty(key, cdata);
                OSSafeReleaseNULL(key);
                cdata->release();
            }
        }
        if (!acPendingDrop) {
            OSDictionary *adapter = OSDictionary::withCapacity(5);
            if (adapter) {
                OSNumber *family = OSNumber::withNumber(s.adapter_family, 32);
                if (family) {adapter->setObject(kIOPMPSAdapterDetailsFamilyKey, family); family->release();}
                if (s.external) {
                    OSNumber *w = OSNumber::withNumber((unsigned long long)s.adapter_watts, 32), *mv = OSNumber::withNumber((unsigned long long)s.adapter_mv, 32),
                             *ma = OSNumber::withNumber((unsigned long long)s.adapter_ma, 32);
                    if (w) {adapter->setObject(kIOPMPSAdapterDetailsWattsKey, w); w->release();}
                    if (mv) {adapter->setObject(kIOPMPSAdapterDetailsVoltage, mv); mv->release();}
                    if (ma) {adapter->setObject(kIOPMPSAdapterDetailsAmperageKey, ma); ma->release();}
                }
                const OSSymbol *key = OSSymbol::withCString(kIOPMPSAdapterDetailsKey);
                if (key) setPSProperty(key, adapter);
                OSSafeReleaseNULL(key);
                adapter->release();
            }
        }
        native_battery_stats[1] = s.percent; native_battery_stats[2] = s.voltage_mv; native_battery_stats[3] = s.current_ma;
        native_battery_stats[4] = s.temperature;
        native_battery_stats[5] = s.present | s.external << 1 | s.charging << 2 | s.fully_charged << 3 | bm.enabled << 4;
        native_battery_stats[10] = (bm.valid >> BmUsbType) & 1u ? bm.value[BmUsbType] : -1;
        native_battery_stats[11] = s.full_mah; native_battery_stats[12] = s.design_mah; native_battery_stats[13] = s.cycles;
        recordRaw();
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        // Synchronize IOPMrootDomain::acAdaptorConnected on the very first known reading (even when booting on battery!)
        // and on every confirmed AC edge; otherwise XNU leaves acAdaptorConnected stuck true from boot.
        if (IOPMrootDomain *root = IOService::getPMRootDomain()) {
            if (sheng_battmgr_root_ac_sync(&rootAcSent, s.external_known, s.external, 1)) {
                constexpr UInt32 kAcNotify = kIOPMSetACAdaptorConnected;
                constexpr UInt32 kSetValue = kIOPMSetValue;
                root->receivePowerNotification(s.external ? (kAcNotify | kSetValue) : kAcNotify);
                IOLog("sheng battery: root domain AC state synced to %d\n", rootAcSent);
            }
        }
#endif
        const int change = sheng_battmgr_power_change(&lastExternal, s.external_known, s.external);
        (void)change;
        if (!published && !s.charge_known) return;  // no charge reading yet: 0 % would read as an empty battery
        if (!published) {
            // The properties are in place before anyone finds the service.
            published = true;
            registerService();
            native_battery_stats[0] = 4;
        }
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        // Plugging or unplugging power counts as a user action (ShengBattmgr.h). powerd gets the request before the source change,
        // so the battery's shorter display sleep does not dim a display whose cable the user just moved.
        if (change != BmPowerSame) {
            const int wakeOnAc = sheng_power_bit_enabled(SHENG_PM_BIT_WAKE_ON_AC) ? 1 : 0;
            const int panelOff = (&native_legacy_panel_off &&
                                  __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) != 0) ? 1 : 0;
            if (sheng_battmgr_should_request_user_active(change, wakeOnAc, panelOff)) {
                if (IOPMrootDomain *root = IOService::getPMRootDomain())
                    root->requestUserActive(this, change == BmPowerConnected ? "sheng power connected" : "sheng power disconnected");
                IOLog("sheng battery: power %s, user activity requested\n", change == BmPowerConnected ? "connected" : "disconnected");
            } else {
                IOLog("sheng battery: power %s, wake-on-ac disabled while panel off\n", change == BmPowerConnected ? "connected" : "disconnected");
            }
        }
#endif
        updateStatus();
    }
    void counters() {
        native_battery_stats[6] = (int32_t)bm.cycles_done;
        native_battery_stats[7] = (int32_t)bm.responses;
        native_battery_stats[8] = (int32_t)(bm.timeouts | bm.errors << 16);
        native_battery_stats[9] = (int32_t)bm.notifications;
        native_battery_stats[14] = (native_battery_stats[14] & 0xffff) | (int32_t)(bm.ignored << 16);
        native_charger_auth_stats[0] = (int32_t)auth.state;
        native_charger_auth_stats[1] = (int32_t)auth.generation;
        native_charger_auth_stats[2] = auth.result; native_charger_auth_stats[3] = auth.last_result;
        native_charger_auth_stats[4] = (int32_t)auth.gauge_verified; native_charger_auth_stats[5] = (int32_t)auth.adapter_verified;
        native_charger_auth_stats[6] = auth.pending ? (int32_t)(auth.opcode | auth.property << 8) : 0;
        native_charger_auth_stats[7] = (int32_t)auth.reads; native_charger_auth_stats[8] = (int32_t)auth.writes;
        native_charger_auth_stats[9] = (int32_t)auth.errors; native_charger_auth_stats[10] = (int32_t)auth.timeouts;
        native_charger_auth_stats[11] = (int32_t)auth.retries; native_charger_auth_stats[12] = auth.host_ready;
        native_charger_auth_stats[13] = (int32_t)auth.diagnostic_valid;
        for (unsigned i = 0; i < ChargeDiagnosticCount; ++i)
            native_charger_auth_stats[14+i] = (auth.diagnostic_valid >> i) & 1 ? auth.diagnostic[i] : -1;
    }
    void handle(int result) {
        if (result == BmCycleDone) {
            publish();
#if SHENG_IPADOS_CHARGE
            settleUcsi();
#else
            if (!observeCable() && (bm.valid >> BmUsbOnline) & 1) {
                int type = (bm.valid >> BmUsbAdapter) & 1 ? bm.value[BmUsbAdapter] : 0;
                if (!type && (bm.valid >> BmUsbType) & 1) type = bm.value[BmUsbType];
                if (type < 6 && (bm.valid >> BmRealType) & 1 && bm.value[BmRealType] >= 6 && bm.value[BmRealType] <= 8)
                    type = bm.value[BmRealType];
                sheng_charge_auth_observe(&auth, bm.value[BmUsbOnline], type, chargeNowMs());
            }
#endif
        }
        pump();
        counters();
    }

    static void inboxAction(OSObject *owner, IOInterruptEventSource *, int) {
        ShengBattery *self = OSDynamicCast(ShengBattery, owner);
        if (!self || !self->channel) return;
        if (__atomic_exchange_n(&self->channelChanged, 0u, __ATOMIC_ACQ_REL)) {
            const bool up = __atomic_load_n(&self->channelUp, __ATOMIC_ACQUIRE) != 0;
            // A down/up pair may coalesce into one event. Remember the loss so the latest cover state is always replayed.
            if (__atomic_exchange_n(&self->channelLost, 0u, __ATOMIC_ACQ_REL)) {
                self->request->cancelTimeout();
                self->authTimer->cancelTimeout();
                if (self->acDebounceTimer) self->acDebounceTimer->cancelTimeout();
                self->acDebounceArmed = false;
                self->acDebounce.drop_pending = 0; self->acDebounce.confirms = 0;
                self->lastSmartChgMode = self->lastSmartChgPct = 0;
                self->lastChargeFaulted = false;
#if SHENG_IPADOS_CHARGE
                self->ucsiTimer->cancelTimeout();
                self->refresh->cancelTimeout();
                self->ucsiPending = false;
                self->retireAttachment();
                IOSimpleLockLock(self->ringLock);
                self->ringHead = self->ringCount = 0;
                IOSimpleLockUnlock(self->ringLock);
#endif
                sheng_battmgr_init(&self->bm);
                sheng_charge_auth_init(&self->auth, self->chargeAuthEnabled ? &kChargeCrypto : nullptr);
                self->cableKnown = self->usbDisconnected = false;
                self->bm.sdp_limit_ua = self->sdpLimit;
                self->wasUp = false;
            }
            const bool before = self->wasUp;
            self->wasUp = up;
            if (up && !before) {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
                self->ensureSleepInterest();
#endif
                const int attached = __atomic_load_n(&gKeyboardAttached, __ATOMIC_ACQUIRE);
                if (attached >= 0) sheng_battmgr_keyboard(&self->bm, attached);
                self->syncChargeLimit();
                native_battery_stats[0] = self->published ? 4 : 3;
                uint8_t enable[SHENG_BATTMGR_ENABLE_BYTES];
                sheng_adsp_send(self->channel, enable, sheng_battmgr_enable_request(enable));
#if SHENG_IPADOS_CHARGE
                self->channelUpMs = chargeNowMs();
                self->bm.awaiting_ucsi = qcom_ucsi_start != nullptr;
#endif
                if (qcom_ucsi_start && self->ucsiDelayMs) {self->ucsiPending = true; self->ucsiTimer->setTimeoutMS(self->ucsiDelayMs);}
                else if (qcom_ucsi_start) self->ucsiSend(qcom_ucsi_start(self->ucsiOut));
                if (sheng_dp_altmode_start) {
                    const uint32_t n = sheng_dp_altmode_start(self->ucsiOut);
                    if (n && n <= kMessage) sheng_adsp_send(self->channel, self->ucsiOut, n);
                }
                sheng_battmgr_refresh(&self->bm, 1);
                self->pump();
                self->refresh->setTimeoutMS(SHENG_IPADOS_CHARGE ? 10000 : kRefreshMs);
            }
            if (!up && before) {
                self->request->cancelTimeout(); self->authTimer->cancelTimeout();
                if (self->acDebounceTimer) self->acDebounceTimer->cancelTimeout();
                self->acDebounceArmed = false;
                self->acDebounce.drop_pending = 0; self->acDebounce.confirms = 0;
                self->lastSmartChgMode = self->lastSmartChgPct = 0;
                self->lastChargeFaulted = false;
                sheng_battmgr_init(&self->bm); self->bm.sdp_limit_ua = self->sdpLimit;
                sheng_charge_auth_init(&self->auth, self->chargeAuthEnabled ? &kChargeCrypto : nullptr);
                self->cableKnown = self->usbDisconnected = false;
            }
        }
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        if (__atomic_exchange_n(&self->wakePending, 0u, __ATOMIC_ACQ_REL)) {
            if (self->wasUp) {
                if (self->auth.state == ChargeDone || self->auth.state == ChargeFailed)
                    self->auth.due_ms = chargeNowMs();
                self->syncChargeLimit();
                sheng_battmgr_refresh(&self->bm, 1);
                self->observeCable();
                self->pump();
                self->refresh->setTimeoutMS(kRefreshMs);
            }
        }
#endif
        const int attached = __atomic_load_n(&gKeyboardAttached, __ATOMIC_ACQUIRE);
        if (self->wasUp) {
            if (attached >= 0) sheng_battmgr_keyboard(&self->bm, attached);
            self->syncChargeLimit();
            self->pump();
        }
        for (;;) {
            uint8_t data[kMessage];
            uint32_t length = 0;
            IOSimpleLockLock(self->ringLock);
            if (self->ringCount) {
                auto &slot = self->ring[self->ringHead];
                length = slot.length;
                memcpy(data, slot.data, length);
                self->ringHead = (self->ringHead + 1) % kRing;
                self->ringCount--;
            }
            IOSimpleLockUnlock(self->ringLock);
            if (!length) break;
            if (qcom_ucsi_receive && length >= 4 &&
                ((uint32_t)data[0] | ((uint32_t)data[1] << 8) | ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24)) == 32779u) {
                self->ucsiSend(qcom_ucsi_receive(data, length, self->ucsiOut));
                self->observeCable();
                self->pump();
                continue;
            }
            if (sheng_dp_altmode_receive && length >= 4 &&
                ((uint32_t)data[0] | ((uint32_t)data[1] << 8) | ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24)) == 32780u) {
                const uint32_t reply = sheng_dp_altmode_receive(data, length, self->ucsiOut);
                if (reply && reply <= kMessage && self->channel)
                    sheng_adsp_send(self->channel, self->ucsiOut, reply);
                continue;
            }
            if (sheng_charge_auth_receive(&self->auth, data, length, chargeNowMs())) {
                self->request->cancelTimeout();
                if (self->auth.state == ChargeDiagnostics && !self->auth.diagnostic_cursor)
                    sheng_battmgr_refresh(&self->bm, 1);
                self->handle(BmAnswer);
                continue;
            }
            const bool onlineReply = self->bm.in_flight && self->bm.cursor == BmUsbOnline;
            const int result = sheng_battmgr_receive(&self->bm, data, length);
            if (onlineReply && (result == BmAnswer || result == BmCycleDone) && (self->bm.valid >> BmUsbOnline) & 1) {
                self->usbDisconnected = self->bm.value[BmUsbOnline] == 0;
                if (self->usbDisconnected) {
                    sheng_charge_auth_observe(&self->auth, 0, 0, chargeNowMs());
                    self->authTimer->cancelTimeout();
                }
            }
            if (result == BmAnswer || result == BmCycleDone) self->request->cancelTimeout();
            self->handle(result);
        }
    }
    static void requestAction(OSObject *owner, IOTimerEventSource *) {
        ShengBattery *self = OSDynamicCast(ShengBattery, owner);
        if (!self || !self->wasUp) return;
        if (self->auth.pending) {
            sheng_charge_auth_timeout(&self->auth, chargeNowMs()); self->handle(BmAnswer); return;
        }
        const uint32_t before = self->bm.cycles_done;
        sheng_battmgr_timeout(&self->bm);
        self->handle(self->bm.cycles_done != before ? BmCycleDone : BmAnswer);
    }
    static void refreshAction(OSObject *owner, IOTimerEventSource *sender) {
        ShengBattery *self = OSDynamicCast(ShengBattery, owner);
        if (!self || !self->wasUp) return;
        self->syncChargeLimit();
        sheng_battmgr_refresh(&self->bm, ++self->refreshes % kSlowEvery == 0);
        self->handle(BmAnswer);
#if SHENG_IPADOS_CHARGE
        sender->setTimeoutMS(self->lastExternal == 1 || !self->bm.abi ? 10000 : kRefreshMs);
#else
        sender->setTimeoutMS(kRefreshMs);
#endif
    }
    static void authAction(OSObject *owner, IOTimerEventSource *) {
        ShengBattery *self = OSDynamicCast(ShengBattery, owner);
        if (self && self->wasUp) self->handle(BmAnswer);
    }

public:
    bool startBattery() {
        sheng_battmgr_init(&bm);
        sheng_battmgr_ac_debounce_init(&acDebounce);
        uint32_t authentication = 1;
        PE_parse_boot_argn("charge-auth", &authentication, sizeof authentication);
        chargeAuthEnabled = authentication != 0;
        static const char kArgThermalBypass[] SHENG_BAT_DC = "battery-thermal-bypass";
        uint32_t thermalBypass = 1;
        PE_parse_boot_argn(kArgThermalBypass, &thermalBypass, sizeof thermalBypass);
        thermalBypassEnabled = thermalBypass != 0;
        sheng_charge_auth_init(&auth, chargeAuthEnabled ? &kChargeCrypto : nullptr);
        uint32_t ma = 0;
        if (PE_parse_boot_argn("usb-sdp-ma", &ma, sizeof ma)) bm.sdp_limit_ua = ma > 3000 ? 3000000u : ma * 1000u;
        sdpLimit = bm.sdp_limit_ua;
        uint32_t delay = 0;
#if SHENG_IPADOS_CHARGE
        ucsiExplicitDelay = PE_parse_boot_argn("ucsi-delay", &delay, sizeof delay);
        ucsiDelayMs = ucsiExplicitDelay ? (delay > 600 ? 600000u : delay * 1000u) : 1500u;
#else
        if (PE_parse_boot_argn("ucsi-delay", &delay, sizeof delay)) ucsiDelayMs = delay > 600 ? 600000u : delay * 1000u;
#endif
        loop = IOWorkLoop::workLoop();
        ringLock = IOSimpleLockAlloc();
        inbox = IOInterruptEventSource::interruptEventSource(this, &ShengBattery::inboxAction);
        request = IOTimerEventSource::timerEventSource(this, &ShengBattery::requestAction);
        refresh = IOTimerEventSource::timerEventSource(this, &ShengBattery::refreshAction);
        ucsiTimer = IOTimerEventSource::timerEventSource(this, &ShengBattery::ucsiTick);
        authTimer = IOTimerEventSource::timerEventSource(this, &ShengBattery::authAction);
        acDebounceTimer = IOTimerEventSource::timerEventSource(this, &ShengBattery::acDebounceAction);
        if (!loop || !ringLock || !inbox || !request || !refresh || !ucsiTimer || !authTimer || !acDebounceTimer ||
            loop->addEventSource(inbox) != kIOReturnSuccess ||
            loop->addEventSource(request) != kIOReturnSuccess || loop->addEventSource(refresh) != kIOReturnSuccess ||
            loop->addEventSource(ucsiTimer) != kIOReturnSuccess || loop->addEventSource(authTimer) != kIOReturnSuccess ||
            loop->addEventSource(acDebounceTimer) != kIOReturnSuccess)
            return false;
        native_battery_stats[0] = 1;
        const ShengAdspClient client = {&ShengBattery::dspState, &ShengBattery::dspReceive};
        channel = sheng_adsp_channel ? sheng_adsp_channel("PMIC_RTR_ADSP_APPS", 1024, 4, 0, &client, this) : nullptr;
        if (!channel) return false;
        native_battery_stats[0] = 2;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        ensureSleepInterest();
#endif
        __atomic_store_n(&gKeyboardInbox, inbox, __ATOMIC_RELEASE);
        inbox->interruptOccurred(nullptr, nullptr, 0);  // replay a cover state received before this service started
        return true;
    }
};
OSDefineMetaClassAndStructors(ShengBattery, IOPMPowerSource)

// Called by BatteryProbe.cpp once this file's classes are registered.
extern "C" void sheng_battery_start(void) {
    ShengBattery *battery = OSTypeAlloc(ShengBattery);
    if (!battery || !battery->init() || !battery->attach(IOService::getPlatform())) {
        if (battery) battery->release();
        native_battery_stats[0] = -1;
        return;
    }
    if (!battery->startBattery()) {
        native_battery_stats[0] = native_battery_stats[0] > 0 ? -native_battery_stats[0] - 1 : -1;
        battery->detach(IOService::getPlatform());
        battery->release();
        return;
    }
    battery->release();  // the platform's attachment keeps it
}

// Nonblocking handoff; PMIC requests stay on the battery work loop and share its one-request queue.
extern "C" void sheng_battery_keyboard_attached(int attached) {
    __atomic_store_n(&gKeyboardAttached, attached ? 1 : 0, __ATOMIC_RELEASE);
    IOInterruptEventSource *event = __atomic_load_n(&gKeyboardInbox, __ATOMIC_ACQUIRE);
    if (event) event->interruptOccurred(nullptr, nullptr, 0);
}

// Nonblocking poke when kern.unixnu_charge_limit changes at runtime so the work loop evaluates immediately.
extern "C" void sheng_battery_charge_limit_refresh(void) {
    IOInterruptEventSource *event = __atomic_load_n(&gKeyboardInbox, __ATOMIC_ACQUIRE);
    if (event) event->interruptOccurred(nullptr, nullptr, 0);
}
