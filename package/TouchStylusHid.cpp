// SPDX-License-Identifier: BSD-2-Clause-Patent
// Cross-OS IOHIDDevice digitizer for Xiaomi Pad 6S Pro OEM styluses (M80p Focus Pen and P81c Focus Pen Pro),
// compiled against the selected IOHIDFamily source interface on both iPadOS 27 (24A446, Built-In + DisplayIntegrated
// -> IOHIDEventDriver -> backboardd UITouchTypePencil) and macOS 27.3 (26C5035r, paired to the built-in display via
// displayUUID and kUSBContainerID). One 12-byte report buffer is serialized by IOCommandGate with zero runtime heap churn.
#include <IOKit/hid/IOHIDDevice.h>
#include "TouchStylus.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOCommandGate.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX && defined(__APPLE__)
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#endif

// [0] devices started, [1] input reports delivered, [2] failed input reports, [3] last error code
extern "C" {volatile int32_t native_stylus_hid_stats[4];}

class ShengStylusDigitizer : public IOHIDDevice {
    OSDeclareDefaultStructors(ShengStylusDigitizer)
    IOWorkLoop *inputLoop = nullptr;
    IOCommandGate *gate = nullptr;
    IOBufferMemoryDescriptor *inputReport = nullptr;
    bool gateAdded = false, stopping = false, reporting = false;

    static IOReturn submitAction(OSObject *owner, void *bytes, void *length, void *, void *) {
        ShengStylusDigitizer *self = OSDynamicCast(ShengStylusDigitizer, owner);
        if (!self) return kIOReturnBadArgument;
        const uintptr_t count = reinterpret_cast<uintptr_t>(length);
        if (self->stopping || self->reporting) return kIOReturnNotReady;
        if (!self->inputReport || count != SHENG_STYLUS_HID_REPORT_BYTES) return kIOReturnBadArgument;
        self->reporting = true;
        self->inputReport->setLength(count);
        const IOReturn result = self->inputReport->writeBytes(0, bytes, count) == count
            ? self->handleReport(self->inputReport, kIOHIDReportTypeInput, 0)
            : kIOReturnNoSpace;
        self->reporting = false;
        if (result) {
            native_stylus_hid_stats[2] = native_stylus_hid_stats[2] + 1;
            native_stylus_hid_stats[3] = result;
        } else {
            native_stylus_hid_stats[1] = native_stylus_hid_stats[1] + 1;
        }
        return result;
    }

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX && defined(__APPLE__)
    void publishContainerID() {
        uint64_t seed = 0;
        if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
            OSData *id = OSDynamicCast(OSData, chosen->getProperty("unique-chip-id"));
            if (id && id->getLength() >= sizeof seed) memcpy(&seed, id->getBytesNoCopy(), sizeof seed);
            chosen->release();
        }
        static const char label[] = "builtin-display-container";
        uint8_t u[16];
        uint64_t h = 0xcbf29ce484222325ull;
        for (unsigned i = 0; i < 8; ++i) h = (h ^ ((seed >> (8 * i)) & 0xff)) * 0x100000001b3ull;
        for (unsigned half = 0; half < 2; ++half) {
            for (const char *c = label; *c; ++c) h = (h ^ static_cast<uint8_t>(*c)) * 0x100000001b3ull;
            h = (h ^ half) * 0x100000001b3ull;
            for (unsigned i = 0; i < 8; ++i) u[half * 8 + i] = static_cast<uint8_t>(h >> (8 * i));
        }
        u[6] = static_cast<uint8_t>((u[6] & 0x0f) | 0x50);
        u[8] = static_cast<uint8_t>((u[8] & 0x3f) | 0x80);
        char text[37];
        snprintf(text, sizeof text, "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
                 u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
        setProperty("kUSBContainerID", text);
        setProperty("displayUUID", text);
    }
#endif

public:
    using IOHIDDevice::getReport;
    using IOHIDDevice::setReport;

    void submitRaw(const uint8_t *bytes, uint32_t length) {
        if (!gate || !bytes || length != SHENG_STYLUS_HID_REPORT_BYTES) return;
        uint8_t copy[SHENG_STYLUS_HID_REPORT_BYTES];
        memcpy(copy, bytes, length);
        gate->runAction(&ShengStylusDigitizer::submitAction, copy, reinterpret_cast<void *>(uintptr_t(length)));
    }

    void submitSample(const sheng_stylus_hid_sample *sample) {
        if (!sample) return;
        uint8_t report[SHENG_STYLUS_HID_REPORT_BYTES];
        if (sheng_stylus_pack_hid_report(sample, report) == SHENG_STYLUS_HID_REPORT_BYTES)
            submitRaw(report, sizeof report);
    }

    void releaseAt(int32_t lastX, int32_t lastY) {
        uint8_t report[SHENG_STYLUS_HID_REPORT_BYTES];
        if (sheng_stylus_pack_hid_release(lastX, lastY, report) == SHENG_STYLUS_HID_REPORT_BYTES)
            submitRaw(report, sizeof report);
    }

    IOWorkLoop *getWorkLoop() const override {return inputLoop;}
    OSString *newTransportString() const override {return OSString::withCString("SPI");}
    OSString *newProductString() const override {return OSString::withCString("Xiaomi Focus Pen Digitizer");}
    OSNumber *newVendorIDNumber() const override {return OSNumber::withNumber(0x2717, 32);}
    OSNumber *newProductIDNumber() const override {return OSNumber::withNumber(0x3654, 32);}
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out) return kIOReturnBadArgument;
        size_t len = 0;
        const uint8_t *desc = sheng_stylus_hid_descriptor(&len);
        *out = IOBufferMemoryDescriptor::withBytes(desc, len, kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }

    bool start(IOService *provider) override {
        inputLoop = IOWorkLoop::workLoop();
        if (!inputLoop) return false;
        gate = IOCommandGate::commandGate(this);
        if (!gate || inputLoop->addEventSource(gate) != kIOReturnSuccess) return false;
        gateAdded = true;
        inputReport = IOBufferMemoryDescriptor::withCapacity(SHENG_STYLUS_HID_REPORT_BYTES, kIODirectionNone);
        if (!inputReport) return false;
        if (!setProperty("HIDDefaultBehavior", true)) return false;
        if (!setProperty("Built-In", true)) return false;
        if (!setProperty("DisplayIntegrated", true)) return false;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX && defined(__APPLE__)
        publishContainerID();
#endif
        if (!IOHIDDevice::start(provider)) return false;
        native_stylus_hid_stats[0] = native_stylus_hid_stats[0] + 1;
        return true;
    }

    void stop(IOService *provider) override {
        if (gateAdded) gate->runAction([](OSObject *owner, void *, void *, void *, void *) -> IOReturn {
            static_cast<ShengStylusDigitizer *>(owner)->stopping = true;
            return kIOReturnSuccess;
        });
        IOHIDDevice::stop(provider);
    }

    void free() override {
        if (gateAdded) inputLoop->removeEventSource(gate);
        OSSafeReleaseNULL(inputReport);
        OSSafeReleaseNULL(gate);
        OSSafeReleaseNULL(inputLoop);
        IOHIDDevice::free();
    }
};

OSDefineMetaClassAndStructors(ShengStylusDigitizer, IOHIDDevice)

extern "C" IOService *sheng_touch_stylus_hid_allocate(void) {return new ShengStylusDigitizer;}
extern "C" void sheng_touch_stylus_hid_submit(IOService *service, const struct sheng_stylus_hid_sample *sample) {
    if (ShengStylusDigitizer *d = OSDynamicCast(ShengStylusDigitizer, service)) d->submitSample(sample);
}
extern "C" void sheng_touch_stylus_hid_release(IOService *service, int32_t last_x, int32_t last_y) {
    if (ShengStylusDigitizer *d = OSDynamicCast(ShengStylusDigitizer, service)) d->releaseAt(last_x, last_y);
}
