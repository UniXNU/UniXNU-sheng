// SPDX-License-Identifier: BSD-2-Clause-Patent
// Native macOS IOHIDEventService for the SM8550 ADSP QSH Ambient Light Sensor.
// Publishes a built-in AppleVendor ALS service (UsagePage 0xFF00 / Usage 0x04, Built-In = true,
// kUSBContainerID matching the built-in display) so CoreBrightness exposes the native
// System Settings "Automatically adjust brightness" switch and consumes live hardware lux events.
// When the front CCT sensor reports a color temperature, events also carry CIE XYZ color
// components, illuminance and color temperature so native CoreBrightness True Tone can use them.
#include <IOKit/hid/IOHIDEventService.h>
#include <IOKit/hid/IOHIDEvent.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <string.h>
#include "ShengAlsHidCore.h"

// [0] stage (0=off, 1=started, <0=err), [1] lux reports in, [2] events dispatched, [3] copy_events,
// [4] report_interval_sets, [5] last_lux, [6] report_interval_us, [7] last_kelvin,
// [8] cct reports in, [9] colored events dispatched, [10..15] reserved
extern "C" {
volatile int32_t native_als_hid_stats[16];
// Assembly bridge in scripts/build-gop-legacy-display-27.py maps integer bit patterns into
// the FP argument registers required by the public IOHIDEvent ABI (-mgeneral-regs-only).
IOHIDEvent *sheng_als_ambient_event_color(uint64_t time_stamp, uint32_t level,
                                          uint32_t color_space, uint64_t x_bits,
                                          uint64_t y_bits, uint64_t z_bits, uint32_t options);
void sheng_als_event_set_double(IOHIDEvent *event, uint32_t field, uint64_t bits,
                                uint32_t options);
}

class ShengAlsHidService;
static ShengAlsHidService *volatile gAlsHidService = nullptr;

class ShengAlsHidService : public IOHIDEventService {
    OSDeclareDefaultStructors(ShengAlsHidService)

    IOWorkLoop *workLoop = nullptr;
    IOTimerEventSource *dispatchTimer = nullptr;
    IOLock *stateLock = nullptr;
    OSString *transportStr = nullptr;
    OSString *manufacturerStr = nullptr;
    OSString *productStr = nullptr;

    ShengAlsHidFilter filter{};
    uint32_t pendingMlux = 0u;
    uint32_t pendingKelvin = 0u;
    bool pendingMluxValid = false;
    bool pendingKelvinValid = false;
    uint32_t lastMlux = 0u;
    uint32_t lastLux = 0u;
    uint32_t lastKelvin = 0u;
    bool hasSample = false;

    static uint64_t nowMs() {
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
        return ns / NSEC_PER_MSEC;
    }

    void publishContainerID() {
        uint64_t seed = 0;
        if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
            OSData *id = OSDynamicCast(OSData, chosen->getProperty("unique-chip-id"));
            if (id && id->getLength() >= sizeof(seed)) {
                memcpy(&seed, id->getBytesNoCopy(), sizeof(seed));
            }
            chosen->release();
        }
        char uuid[37];
        sheng_als_format_container_uuid(seed, uuid);
        setProperty("kUSBContainerID", uuid);
    }

    static void dispatchTimerFired(OSObject *owner, IOTimerEventSource *) {
        ShengAlsHidService *self = OSDynamicCast(ShengAlsHidService, owner);
        if (self) self->flushPending();
    }

    IOHIDEvent *makeEvent(uint64_t timestamp, uint32_t lux, uint32_t mlux, uint32_t kelvin,
                          bool *colored) {
        if (colored) *colored = false;
        uint64_t xyz[3];
        if (kelvin > 0u && mlux > 0u &&
            sheng_als_kelvin_mlux_to_xyz_bits(kelvin, mlux, xyz)) {
            IOHIDEvent *event = sheng_als_ambient_event_color(
                timestamp, lux, SHENG_ALS_HID_COLOR_SPACE_XYZ,
                xyz[0], xyz[1], xyz[2], 0u);
            if (event) {
                sheng_als_event_set_double(
                    event, SHENG_ALS_HID_FIELD_AMBIENT_ILLUMINANCE, xyz[1], 0u);
                sheng_als_event_set_double(
                    event, SHENG_ALS_HID_FIELD_AMBIENT_COLOR_TEMPERATURE,
                    sheng_als_kelvin_to_double_bits(kelvin), 0u);
                if (colored) *colored = true;
                return event;
            }
        }
        return IOHIDEvent::ambientLightSensorEvent(
            timestamp, lux, 0u, 0u, 0u, 0u, 0u);
    }

    void flushPending() {
        if (!stateLock) return;
        uint32_t mlux = 0u;
        uint32_t kelvin = 0u;
        bool mlux_valid = false;
        bool kelvin_valid = false;
        IOLockLock(stateLock);
        if (pendingMluxValid) {
            mlux = pendingMlux;
            pendingMluxValid = false;
            mlux_valid = true;
        }
        if (pendingKelvinValid) {
            kelvin = pendingKelvin;
            pendingKelvinValid = false;
            kelvin_valid = true;
        }
        IOLockUnlock(stateLock);
        if (!mlux_valid && !kelvin_valid) return;

        const uint64_t ms = nowMs();
        bool emit = false;
        bool haveSample = false;
        uint32_t lux = 0u;
        uint32_t curMlux = 0u;
        uint32_t curKelvin = 0u;
        IOLockLock(stateLock);
        if (mlux_valid) {
            lastMlux = mlux;
            lastLux = sheng_als_mlux_to_lux(mlux);
            hasSample = true;
        }
        if (kelvin_valid && kelvin > 0u) {
            lastKelvin = kelvin;
        }
        if (hasSample) {
            lux = lastLux;
            curMlux = lastMlux;
            curKelvin = lastKelvin;
            haveSample = true;
            emit = sheng_als_hid_filter_accept_color(&filter, lux, curKelvin, ms) != 0;
        }
        IOLockUnlock(stateLock);
        if (!haveSample) return;

        native_als_hid_stats[5] = static_cast<int32_t>(lux);
        native_als_hid_stats[7] = static_cast<int32_t>(curKelvin);
        if (!emit) return;

        setProperty("CurrentLux", static_cast<unsigned long long>(lux), 32);
        setProperty("CurrentLuxValue", static_cast<unsigned long long>(lux), 32);
        if (curKelvin > 0u) {
            setProperty("CurrentCCT", static_cast<unsigned long long>(curKelvin), 32);
        }
        bool colored = false;
        IOHIDEvent *event = makeEvent(mach_absolute_time(), lux, curMlux, curKelvin, &colored);
        if (event) {
            dispatchEvent(event, 0u);
            event->release();
            native_als_hid_stats[2] = native_als_hid_stats[2] + 1;
            if (colored) native_als_hid_stats[9] = native_als_hid_stats[9] + 1;
        }
    }

public:
    IOWorkLoop *getWorkLoop() const override {
        return workLoop;
    }

    bool handleStart(IOService *provider) override {
        if (!IOHIDEventService::handleStart(provider)) return false;

        stateLock = IOLockAlloc();
        workLoop = IOWorkLoop::workLoop();
        if (!stateLock || !workLoop) return false;

        dispatchTimer = IOTimerEventSource::timerEventSource(this, &ShengAlsHidService::dispatchTimerFired);
        if (!dispatchTimer || workLoop->addEventSource(dispatchTimer) != kIOReturnSuccess) {
            OSSafeReleaseNULL(dispatchTimer);
            return false;
        }

        transportStr = OSString::withCString("ADSP");
        manufacturerStr = OSString::withCString("Xiaomi");
        productStr = OSString::withCString("als");
        if (!transportStr || !manufacturerStr || !productStr) return false;

        sheng_als_hid_filter_init(&filter, SHENG_ALS_HID_DEFAULT_INTERVAL_US);

        setProperty("Built-In", true);
        setProperty("HIDServiceSupport", true);
        setProperty("Orientation", 1ULL, 32);
        setProperty("Placement", 1ULL, 32);
        setProperty("ALSSensorType", 0ULL, 32);
        // Color capability: CoreBrightness reads ColorSupport/crgb before consuming XYZ ALS events.
        setProperty("crgb", 1ULL, 32);
        setProperty("ColorSupport", 1ULL, 32);
        publishContainerID();

        native_als_hid_stats[6] = static_cast<int32_t>(filter.report_interval_us);
        __atomic_store_n(&gAlsHidService, this, __ATOMIC_RELEASE);
        native_als_hid_stats[0] = 1;
        return true;
    }

    void handleStop(IOService *provider) override {
        ShengAlsHidService *expected = this;
        (void)__atomic_compare_exchange_n(&gAlsHidService, &expected, nullptr, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        native_als_hid_stats[0] = 0;
        if (dispatchTimer) {
            dispatchTimer->cancelTimeout();
            if (workLoop) workLoop->removeEventSource(dispatchTimer);
            OSSafeReleaseNULL(dispatchTimer);
        }
        IOHIDEventService::handleStop(provider);
    }

    void free() override {
        ShengAlsHidService *expected = this;
        (void)__atomic_compare_exchange_n(&gAlsHidService, &expected, nullptr, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        if (dispatchTimer) {
            dispatchTimer->cancelTimeout();
            if (workLoop) workLoop->removeEventSource(dispatchTimer);
            OSSafeReleaseNULL(dispatchTimer);
        }
        OSSafeReleaseNULL(transportStr);
        OSSafeReleaseNULL(manufacturerStr);
        OSSafeReleaseNULL(productStr);
        OSSafeReleaseNULL(workLoop);
        if (stateLock) {
            IOLockFree(stateLock);
            stateLock = nullptr;
        }
        IOHIDEventService::free();
    }

    OSString *getTransport() override { return transportStr; }
    OSString *getManufacturer() override { return manufacturerStr; }
    OSString *getProduct() override { return productStr; }
    UInt32 getLocationID() override { return 5u; }
    UInt32 getVendorID() override { return 0u; }
    UInt32 getProductID() override { return 0u; }
    UInt32 getPrimaryUsagePage() override { return SHENG_ALS_HID_USAGE_PAGE_APPLE_VENDOR; }
    UInt32 getPrimaryUsage() override { return SHENG_ALS_HID_USAGE_ALS; }

    UInt32 getReportInterval() override {
        if (!stateLock) return SHENG_ALS_HID_DEFAULT_INTERVAL_US;
        IOLockLock(stateLock);
        const UInt32 interval = filter.report_interval_us;
        IOLockUnlock(stateLock);
        return interval;
    }

    IOReturn setSystemProperties(OSDictionary *properties) override {
        if (properties && stateLock) {
            if (OSNumber *ri = OSDynamicCast(OSNumber, properties->getObject("ReportInterval"))) {
                const uint32_t clamped = sheng_als_clamp_report_interval_us(ri->unsigned32BitValue());
                IOLockLock(stateLock);
                sheng_als_hid_filter_set_interval(&filter, clamped);
                IOLockUnlock(stateLock);
                setProperty("ReportInterval", static_cast<unsigned long long>(clamped), 32);
                native_als_hid_stats[4] = native_als_hid_stats[4] + 1;
                native_als_hid_stats[6] = static_cast<int32_t>(clamped);
            }
        }
        return IOHIDEventService::setSystemProperties(properties);
    }

    IOHIDEvent *copyEvent(IOHIDEventType type, IOHIDEvent *, IOOptionBits) override {
        if (type != kIOHIDEventTypeAmbientLightSensor || !stateLock) return nullptr;
        IOLockLock(stateLock);
        const bool ok = hasSample;
        const uint32_t lux = lastLux;
        const uint32_t mlux = lastMlux;
        const uint32_t kelvin = lastKelvin;
        IOLockUnlock(stateLock);
        if (!ok) return nullptr;
        native_als_hid_stats[3] = native_als_hid_stats[3] + 1;
        bool colored = false;
        IOHIDEvent *event = makeEvent(mach_absolute_time(), lux, mlux, kelvin, &colored);
        if (event && colored) native_als_hid_stats[9] = native_als_hid_stats[9] + 1;
        return event;
    }

    IOHIDEvent *copyMatchingEvent(OSDictionary *matching) override {
        if (matching) {
            if (OSNumber *typeNum = OSDynamicCast(OSNumber, matching->getObject("EventType"))) {
                if (typeNum->unsigned32BitValue() != kIOHIDEventTypeAmbientLightSensor) return nullptr;
            }
        }
        return copyEvent(kIOHIDEventTypeAmbientLightSensor, nullptr, 0u);
    }

    void onLuxSample(uint32_t mlux) {
        if (!stateLock || !dispatchTimer) return;
        IOLockLock(stateLock);
        pendingMlux = mlux;
        pendingMluxValid = true;
        IOLockUnlock(stateLock);
        native_als_hid_stats[1] = native_als_hid_stats[1] + 1;
        dispatchTimer->setTimeoutUS(1);
    }

    void onCctSample(uint32_t kelvin) {
        if (!stateLock || !dispatchTimer || kelvin == 0u) return;
        IOLockLock(stateLock);
        pendingKelvin = kelvin;
        pendingKelvinValid = true;
        IOLockUnlock(stateLock);
        native_als_hid_stats[8] = native_als_hid_stats[8] + 1;
        dispatchTimer->setTimeoutUS(1);
    }
};

OSDefineMetaClassAndStructors(ShengAlsHidService, IOHIDEventService)

extern "C" IOService *sheng_als_hid_allocate(void) {
    return new ShengAlsHidService;
}

extern "C" int sheng_als_hid_active(void) {
    return __atomic_load_n(&gAlsHidService, __ATOMIC_ACQUIRE) != nullptr ? 1 : 0;
}

extern "C" void sheng_als_hid_report_lux(uint32_t mlux) {
    ShengAlsHidService *svc = __atomic_load_n(&gAlsHidService, __ATOMIC_ACQUIRE);
    if (svc) svc->onLuxSample(mlux);
}

extern "C" void sheng_als_hid_report_cct(uint32_t kelvin) {
    ShengAlsHidService *svc = __atomic_load_n(&gAlsHidService, __ATOMIC_ACQUIRE);
    if (svc) svc->onCctSample(kelvin);
}
