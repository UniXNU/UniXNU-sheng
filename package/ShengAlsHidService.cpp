// SPDX-License-Identifier: BSD-2-Clause-Patent
// Native macOS IOHIDEventService for the SM8550 ADSP QSH Ambient Light Sensor.
// Publishes a built-in AppleVendor ALS service (UsagePage 0xFF00 / Usage 0x04, Built-In = true,
// kUSBContainerID matching the built-in display) so CoreBrightness exposes the native
// System Settings "Automatically adjust brightness" switch and consumes live hardware lux events.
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

// [0] stage (0=off, 1=started, <0=err), [1] reports_in, [2] events_dispatched, [3] copy_events,
// [4] report_interval_sets, [5] last_lux, [6] report_interval_us, [7] reserved (kept free for True Tone)
extern "C" {
volatile int32_t native_als_hid_stats[8];
// Separate sleep-suppression counter (avoids colliding with native_als_hid_stats[7]).
volatile uint32_t native_als_hid_sleep_suppressed;
extern volatile uint32_t sheng_system_sleeping __attribute__((weak_import));
}

class ShengAlsHidService;
static IOSimpleLock *volatile gAlsHidLock = nullptr;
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
    uint32_t lastLux = 0u;
    bool pendingValid = false;
    bool hasSample = false;
    bool stopping = false;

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

    static uint32_t sleepingFlag() {
        return (&sheng_system_sleeping != nullptr)
                   ? __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE)
                   : 0u;
    }

    void flushPending() {
        if (!stateLock) return;
        uint32_t mlux = 0u;
        bool valid = false;
        bool suppressed = false;
        IOLockLock(stateLock);
        if (stopping) {
            pendingValid = false;
        } else if (!sheng_als_hid_should_dispatch(sleepingFlag())) {
            suppressed = pendingValid;
            pendingValid = false;
        } else if (pendingValid) {
            mlux = pendingMlux;
            pendingValid = false;
            valid = true;
        }
        IOLockUnlock(stateLock);
        if (suppressed) {
            __atomic_fetch_add(&native_als_hid_sleep_suppressed, 1u, __ATOMIC_RELAXED);
            return;
        }
        if (!valid) return;

        const uint32_t lux = sheng_als_mlux_to_lux(mlux);
        const uint64_t ms = nowMs();
        bool emit = false;
        IOLockLock(stateLock);
        if (stopping) {
            IOLockUnlock(stateLock);
            return;
        }
        if (!sheng_als_hid_should_dispatch(sleepingFlag())) {
            IOLockUnlock(stateLock);
            __atomic_fetch_add(&native_als_hid_sleep_suppressed, 1u, __ATOMIC_RELAXED);
            return;
        }
        lastLux = lux;
        hasSample = true;
        emit = sheng_als_hid_filter_accept(&filter, lux, ms) != 0;
        IOLockUnlock(stateLock);

        native_als_hid_stats[5] = static_cast<int32_t>(lux);
        if (!emit) return;

        if (!sheng_als_hid_should_dispatch(sleepingFlag())) {
            __atomic_fetch_add(&native_als_hid_sleep_suppressed, 1u, __ATOMIC_RELAXED);
            return;
        }
        setProperty("CurrentLux", static_cast<unsigned long long>(lux), 32);
        IOHIDEvent *event = IOHIDEvent::ambientLightSensorEvent(
            mach_absolute_time(), lux, 0u, 0u, 0u, 0u, 0u);
        if (event) {
            if (sheng_als_hid_should_dispatch(sleepingFlag())) {
                dispatchEvent(event, 0u);
                native_als_hid_stats[2] = native_als_hid_stats[2] + 1;
            } else {
                __atomic_fetch_add(&native_als_hid_sleep_suppressed, 1u, __ATOMIC_RELAXED);
            }
            event->release();
        }
    }

    static IOReturn armTimerAction(OSObject *owner, void *, void *, void *, void *) {
        ShengAlsHidService *self = OSDynamicCast(ShengAlsHidService, owner);
        if (!self || !self->stateLock) return kIOReturnSuccess;
        IOTimerEventSource *timer = nullptr;
        bool shouldArm = false;
        IOLockLock(self->stateLock);
        if (!self->stopping && self->dispatchTimer && self->pendingValid &&
            sheng_als_hid_should_dispatch(sleepingFlag())) {
            timer = self->dispatchTimer;
            shouldArm = true;
        }
        IOLockUnlock(self->stateLock);
        if (shouldArm && timer) timer->setTimeoutUS(1);
        return kIOReturnSuccess;
    }

    static IOReturn quiesceAction(OSObject *owner, void *arg0, void *, void *, void *) {
        ShengAlsHidService *self = OSDynamicCast(ShengAlsHidService, owner);
        int *rcOut = static_cast<int *>(arg0);
        if (!self || !self->stateLock) {
            if (rcOut) *rcOut = 0;
            return kIOReturnSuccess;
        }
        IOTimerEventSource *timer = nullptr;
        bool hadPending = false;
        bool active = false;
        IOLockLock(self->stateLock);
        active = !self->stopping;
        hadPending = self->pendingValid;
        self->pendingValid = false;
        timer = self->dispatchTimer;
        if (timer) timer->retain();
        IOLockUnlock(self->stateLock);
        if (timer) {
            timer->cancelTimeout();
            timer->release();
        }
        if (hadPending) {
            __atomic_fetch_add(&native_als_hid_sleep_suppressed, 1u, __ATOMIC_RELAXED);
        }
        if (rcOut) *rcOut = active ? 1 : 0;
        return kIOReturnSuccess;
    }

    static IOReturn stopAction(OSObject *owner, void *, void *, void *, void *) {
        ShengAlsHidService *self = OSDynamicCast(ShengAlsHidService, owner);
        if (!self) return kIOReturnSuccess;
        IOTimerEventSource *timer = nullptr;
        if (self->stateLock) {
            IOLockLock(self->stateLock);
            self->stopping = true;
            self->pendingValid = false;
            timer = self->dispatchTimer;
            self->dispatchTimer = nullptr;
            IOLockUnlock(self->stateLock);
        } else {
            timer = self->dispatchTimer;
            self->dispatchTimer = nullptr;
        }
        if (timer) {
            timer->cancelTimeout();
            if (self->workLoop) self->workLoop->removeEventSource(timer);
            timer->release();
        }
        return kIOReturnSuccess;
    }

    void unregisterGlobal() {
        IOSimpleLock *lk = __atomic_load_n(&gAlsHidLock, __ATOMIC_ACQUIRE);
        ShengAlsHidService *dropped = nullptr;
        if (lk) {
            IOSimpleLockLock(lk);
            if (__atomic_load_n(&gAlsHidService, __ATOMIC_RELAXED) == this) {
                __atomic_store_n(&gAlsHidService, nullptr, __ATOMIC_RELEASE);
                dropped = this;
            }
            IOSimpleLockUnlock(lk);
        }
        if (dropped) dropped->release();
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
        publishContainerID();

        IOSimpleLock *lk = __atomic_load_n(&gAlsHidLock, __ATOMIC_ACQUIRE);
        if (!lk) {
            IOSimpleLock *fresh = IOSimpleLockAlloc();
            if (!fresh) return false;
            IOSimpleLock *expected = nullptr;
            if (!__atomic_compare_exchange_n(&gAlsHidLock, &expected, fresh, false,
                                             __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                IOSimpleLockFree(fresh);
                lk = expected;
            } else {
                lk = fresh;
            }
        }
        native_als_hid_stats[6] = static_cast<int32_t>(filter.report_interval_us);
        ShengAlsHidService *prev = nullptr;
        IOSimpleLockLock(lk);
        prev = __atomic_load_n(&gAlsHidService, __ATOMIC_RELAXED);
        this->retain();
        __atomic_store_n(&gAlsHidService, this, __ATOMIC_RELEASE);
        IOSimpleLockUnlock(lk);
        if (prev) prev->release();
        native_als_hid_stats[0] = 1;
        return true;
    }

    void handleStop(IOService *provider) override {
        unregisterGlobal();
        native_als_hid_stats[0] = 0;
        if (workLoop) {
            workLoop->runAction(&ShengAlsHidService::stopAction, this);
        } else {
            stopAction(this, nullptr, nullptr, nullptr, nullptr);
        }
        IOHIDEventService::handleStop(provider);
    }

    void free() override {
        unregisterGlobal();
        stopAction(this, nullptr, nullptr, nullptr, nullptr);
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
        IOLockUnlock(stateLock);
        if (!ok) return nullptr;
        native_als_hid_stats[3] = native_als_hid_stats[3] + 1;
        return IOHIDEvent::ambientLightSensorEvent(mach_absolute_time(), lux, 0u, 0u, 0u, 0u, 0u);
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
        if (!stateLock || !workLoop) return;
        IOLockLock(stateLock);
        if (stopping || !dispatchTimer) {
            IOLockUnlock(stateLock);
            return;
        }
        if (!sheng_als_hid_should_dispatch(sleepingFlag())) {
            const uint32_t drops = pendingValid ? 2u : 1u;
            pendingValid = false;
            IOLockUnlock(stateLock);
            __atomic_fetch_add(&native_als_hid_sleep_suppressed, drops, __ATOMIC_RELAXED);
            return;
        }
        pendingMlux = mlux;
        pendingValid = true;
        IOLockUnlock(stateLock);
        __atomic_fetch_add(&native_als_hid_stats[1], 1, __ATOMIC_RELAXED);
        // Serialize timer arming under workLoop gate so it cannot race handleStop()/removeEventSource()
        // or re-arm dispatchTimer after quiesceAction() returns during WillSleep.
        workLoop->runAction(&ShengAlsHidService::armTimerAction, this);
    }

    int quiesceForSleep() {
        if (!workLoop || !stateLock) return 0;
        int rc = 0;
        workLoop->runAction(&ShengAlsHidService::quiesceAction, this, &rc);
        return rc;
    }
};

OSDefineMetaClassAndStructors(ShengAlsHidService, IOHIDEventService)

static ShengAlsHidService *acquireAlsHidService() {
    IOSimpleLock *lk = __atomic_load_n(&gAlsHidLock, __ATOMIC_ACQUIRE);
    if (!lk) return nullptr;
    IOSimpleLockLock(lk);
    ShengAlsHidService *svc = __atomic_load_n(&gAlsHidService, __ATOMIC_RELAXED);
    if (svc) svc->retain();
    IOSimpleLockUnlock(lk);
    return svc;
}

extern "C" IOService *sheng_als_hid_allocate(void) {
    return new ShengAlsHidService;
}

extern "C" int sheng_als_hid_active(void) {
    return __atomic_load_n(&gAlsHidService, __ATOMIC_ACQUIRE) != nullptr ? 1 : 0;
}

extern "C" void sheng_als_hid_report_lux(uint32_t mlux) {
    ShengAlsHidService *svc = acquireAlsHidService();
    if (svc) {
        svc->onLuxSample(mlux);
        svc->release();
    }
}

extern "C" int sheng_als_hid_sleep_quiesce(void) {
    ShengAlsHidService *svc = acquireAlsHidService();
    if (!svc) return 0;
    const int rc = svc->quiesceForSleep();
    svc->release();
    return rc;
}
