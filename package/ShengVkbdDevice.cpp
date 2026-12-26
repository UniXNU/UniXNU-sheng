// SPDX-License-Identifier: BSD-2-Clause-Patent
// sheng kernel virtual keyboard (Route B1, macOS): two IOHIDDevice instances sharing this class.
// - Keyboard instance (0x0627:0x0001, USB): pure keyboard (Report 1 6KRO) + Consumer (Report 2)
//   descriptor. Userspace never opens it; macOS TCC treats it like a normal keyboard.
// - Control instance (0x27c6:0x9969, SPI): pure Vendor UsagePage 0xFF00 Feature Report ID 7
//   (11 data bytes + 1 report ID = 12 bytes total). Userspace opens it without TCC prompts and
//   forwards commands to the keyboard instance on the keyboard's IOCommandGate.

#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <IOKit/IOMessage.h>

#if defined(__APPLE__)
#define VKBD_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define VKBD_CONST
#endif

namespace {

constexpr uint32_t kKindKeyboard = 2;
constexpr uint32_t kKindControl = 4;
constexpr uint16_t kVKBDVendorID = 0x0627;
constexpr uint16_t kVKBDProductID = 0x0001;
constexpr uint16_t kVKBDCtrlVendorID = 0x27c6;
constexpr uint16_t kVKBDCtrlProductID = 0x9969;
constexpr uint32_t kVKBDKeyReportID = 1;
constexpr uint32_t kVKBDConsumerReportID = 2;
constexpr uint32_t kVKBDFeatureReportID = 7;
constexpr uint32_t kVKBDKeyReportBytes = 9;
constexpr uint32_t kVKBDConsumerReportBytes = 3;
constexpr uint32_t kVKBDMaxFeatureBytes = 32;
constexpr uint32_t kVKBDWatchdogMs = 3000;

// [0] started instances, [1] control feature setReport calls, [2] key input reports sent,
// [3] consumer input reports sent, [4] rejected/unsupported reports, [5] last failing IOReturn
extern "C" volatile int32_t sheng_vkbd_stats[6] = {0, 0, 0, 0, 0, 0};

const uint8_t kVKBDKbdDescriptor[] VKBD_CONST = {
    // Keyboard: 8 modifiers, reserved byte, 6 key array usages (0..0xE7), 5-bit LED output.
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x85, 0x01,
    0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x08, 0x81, 0x01,
    0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x95, 0x05, 0x75, 0x01, 0x91, 0x02,
    0x95, 0x01, 0x75, 0x03, 0x91, 0x01,
    0x05, 0x07, 0x19, 0x00, 0x2a, 0xe7, 0x00, 0x15, 0x00, 0x26, 0xff, 0x00, 0x95, 0x06, 0x75, 0x08, 0x81, 0x00,
    0xc0,
    // Consumer control: one 16-bit usage (covers volume and Globe 0x029D).
    0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x85, 0x02,
    0x05, 0x0c, 0x19, 0x00, 0x2a, 0xff, 0x0f, 0x15, 0x00, 0x26, 0xff, 0x0f, 0x75, 0x10, 0x95, 0x01, 0x81, 0x00,
    0xc0,
};

// Vendor UsagePage 0xFF00 only: Feature Report ID 7, 11 data bytes (12 bytes with report ID).
const uint8_t kVKBDCtrlDescriptor[] VKBD_CONST = {
    0x06, 0x00, 0xff,             // Usage Page (Vendor Defined 0xFF00)
    0x09, 0x01,                   // Usage (1)
    0xa1, 0x01,                   // Collection (Application)
    0x85, 0x07,                   //   Report ID (7)
    0x09, 0x03,                   //   Usage (3 - Keyboard injection)
    0x15, 0x00,                   //   Logical Minimum (0)
    0x26, 0xff, 0x00,             //   Logical Maximum (255)
    0x75, 0x08,                   //   Report Size (8)
    0x95, 0x0b,                   //   Report Count (11 data bytes)
    0xb1, 0x02,                   //   Feature (Data, Var, Abs)
    0xc0,                         // End Collection
};

}  // namespace

class ShengVkbdDevice;
static ShengVkbdDevice *gVkbdKeyboard = nullptr;

class ShengVkbdDevice : public IOHIDDevice {
    OSDeclareDefaultStructors(ShengVkbdDevice)

    uint32_t kind = kKindKeyboard;
    IOWorkLoop *inputLoop = nullptr;
    IOCommandGate *gate = nullptr;
    IOBufferMemoryDescriptor *keyReport = nullptr;
    IOBufferMemoryDescriptor *consumerReport = nullptr;
    IOTimerEventSource *watchdogTimer = nullptr;
    IOTimerEventSource *consumerReleaseTimer = nullptr;
    bool gateAdded = false, watchdogAdded = false, consumerTimerAdded = false, stopping = false, reporting = false;
    uint8_t curMods = 0;
    uint8_t curKeys[6] = {0};
    bool consumerDown = false;
    uint16_t consumerUsage = 0;

    struct FeaturePacket {
        uint8_t bytes[kVKBDMaxFeatureBytes];
        uint32_t length;
    };

    static IOReturn emitOnGate(OSObject *owner, void *a0, void *a1, void *, void *) {
        ShengVkbdDevice *self = OSDynamicCast(ShengVkbdDevice, owner);
        if (!self || self->stopping) return kIOReturnOffline;
        const FeaturePacket *p = reinterpret_cast<const FeaturePacket *>(a0);
        bool asKey = a1 != nullptr;
        if (!self->keyReport || !self->consumerReport) return kIOReturnNoMemory;
        IOBufferMemoryDescriptor *buf = asKey ? self->keyReport : self->consumerReport;
        uint32_t n = asKey ? kVKBDKeyReportBytes : kVKBDConsumerReportBytes;
        buf->setLength(n);
        if (buf->writeBytes(0, p->bytes, n) != n) return kIOReturnNoSpace;
        self->reporting = true;
        const IOReturn kr = self->handleReport(buf, kIOHIDReportTypeInput, 0);
        self->reporting = false;
        sheng_vkbd_stats[asKey ? 2 : 3] = sheng_vkbd_stats[asKey ? 2 : 3] + 1;
        if (kr) sheng_vkbd_stats[5] = kr;
        return kr;
    }

    IOReturn emitKey(uint8_t mods, const uint8_t keys[6]) {
        FeaturePacket p = {};
        p.bytes[0] = kVKBDKeyReportID;
        p.bytes[1] = mods;
        p.bytes[2] = 0;
        memcpy(&p.bytes[3], keys, 6);
        p.length = kVKBDKeyReportBytes;
        return emitOnGate(this, &p, reinterpret_cast<void *>(1), nullptr, nullptr);
    }

    IOReturn emitConsumer(uint16_t usage) {
        FeaturePacket p = {};
        p.bytes[0] = kVKBDConsumerReportID;
        p.bytes[1] = static_cast<uint8_t>(usage & 0xff);
        p.bytes[2] = static_cast<uint8_t>(usage >> 8);
        p.length = kVKBDConsumerReportBytes;
        return emitOnGate(this, &p, nullptr, nullptr, nullptr);
    }

    void releaseAllKeys() {
        curMods = 0;
        memset(curKeys, 0, sizeof(curKeys));
        if (watchdogTimer) watchdogTimer->cancelTimeout();
        emitKey(0, curKeys);
        if (consumerDown) {
            consumerDown = false;
            consumerUsage = 0;
            emitConsumer(0);
        }
    }

    static void watchdogFired(OSObject *owner, IOTimerEventSource *) {
        ShengVkbdDevice *self = OSDynamicCast(ShengVkbdDevice, owner);
        if (!self || self->stopping || !self->gate) return;
        self->gate->runAction([](OSObject *o, void *, void *, void *, void *) -> IOReturn {
            ShengVkbdDevice *s = OSDynamicCast(ShengVkbdDevice, o);
            if (s && !s->stopping) s->releaseAllKeys();
            return kIOReturnSuccess;
        });
    }

    static void consumerReleaseFired(OSObject *owner, IOTimerEventSource *) {
        ShengVkbdDevice *self = OSDynamicCast(ShengVkbdDevice, owner);
        if (!self || self->stopping || !self->gate) return;
        self->gate->runAction([](OSObject *o, void *, void *, void *, void *) -> IOReturn {
            ShengVkbdDevice *s = OSDynamicCast(ShengVkbdDevice, o);
            if (s && !s->stopping && s->consumerDown) {
                s->consumerDown = false;
                s->consumerUsage = 0;
                s->emitConsumer(0);
            }
            return kIOReturnSuccess;
        });
    }

    void applyFeatureOnGate(const FeaturePacket *p) {
        if (stopping || !p || p->length < 1) return;
        // Locate op byte (1/2/3): tolerate report ID 7 either present at [0] or stripped by IOHIDFamily.
        uint32_t off = p->length;
        if (p->bytes[0] == 1 || p->bytes[0] == 2 || p->bytes[0] == 3) {
            off = 0;
        } else if (p->length >= 2 && (p->bytes[1] == 1 || p->bytes[1] == 2 || p->bytes[1] == 3)) {
            off = 1;
        } else {
            sheng_vkbd_stats[4] = sheng_vkbd_stats[4] + 1;
            return;
        }

        if (p->bytes[off] == 1) {
            if (p->length < off + 8) {
                sheng_vkbd_stats[4] = sheng_vkbd_stats[4] + 1;
                return;
            }
            const uint8_t nextMods = p->bytes[off + 1];
            uint8_t nextKeys[6] = {0};
            uint32_t count = 0;
            for (uint32_t i = 0; i < 6; ++i) {
                const uint8_t u = p->bytes[off + 2 + i];
                if (u < 0x04 || u >= 0xe0) continue;
                bool dup = false;
                for (uint32_t j = 0; j < count; ++j) {
                    if (nextKeys[j] == u) dup = true;
                }
                if (!dup && count < 6) nextKeys[count++] = u;
            }
            curMods = nextMods;
            memcpy(curKeys, nextKeys, sizeof(curKeys));
            emitKey(curMods, curKeys);
            bool anyDown = (curMods != 0);
            for (int i = 0; i < 6; ++i) anyDown = anyDown || (curKeys[i] != 0);
            if (watchdogTimer) {
                watchdogTimer->cancelTimeout();
                if (anyDown) watchdogTimer->setTimeoutMS(kVKBDWatchdogMs);
            }
        } else if (p->bytes[off] == 2) {
            if (p->length < off + 3) {
                sheng_vkbd_stats[4] = sheng_vkbd_stats[4] + 1;
                return;
            }
            const uint16_t usage = static_cast<uint16_t>(p->bytes[off + 1] | (p->bytes[off + 2] << 8));
            if (!usage) return;
            consumerUsage = usage;
            consumerDown = true;
            emitConsumer(usage);
            if (consumerReleaseTimer) {
                consumerReleaseTimer->cancelTimeout();
                consumerReleaseTimer->setTimeoutMS(20);
            }
        } else if (p->bytes[off] == 3) {
            if (consumerReleaseTimer) consumerReleaseTimer->cancelTimeout();
            releaseAllKeys();
        }
    }

    static IOReturn applyFeatureAction(OSObject *owner, void *a0, void *, void *, void *) {
        ShengVkbdDevice *self = OSDynamicCast(ShengVkbdDevice, owner);
        if (!self) return kIOReturnBadArgument;
        self->applyFeatureOnGate(reinterpret_cast<const FeaturePacket *>(a0));
        return kIOReturnSuccess;
    }

    static IOReturn stopOnGate(OSObject *owner, void *, void *, void *, void *) {
        ShengVkbdDevice *self = OSDynamicCast(ShengVkbdDevice, owner);
        if (self) self->stopping = true;
        return kIOReturnSuccess;
    }

public:
    using IOHIDDevice::getReport;
    using IOHIDDevice::setReport;

    // Non-virtual: does not alter the vtable layout.
    void setKindForAllocation(uint32_t k) { kind = k; }

    IOWorkLoop *getWorkLoop() const override { return inputLoop; }
    OSString *newTransportString() const override { return OSString::withCString(kind == kKindControl ? "SPI" : "USB"); }
    OSString *newProductString() const override {
        return OSString::withCString(kind == kKindControl ? "Sheng Keyboard Control" : "Sheng Virtual Keyboard");
    }
    OSNumber *newVendorIDNumber() const override {
        return OSNumber::withNumber(kind == kKindControl ? kVKBDCtrlVendorID : kVKBDVendorID, 32);
    }
    OSNumber *newProductIDNumber() const override {
        return OSNumber::withNumber(kind == kKindControl ? kVKBDCtrlProductID : kVKBDProductID, 32);
    }

    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out) return kIOReturnBadArgument;
        const uint8_t *desc = kind == kKindControl ? kVKBDCtrlDescriptor : kVKBDKbdDescriptor;
        size_t size = kind == kKindControl ? sizeof(kVKBDCtrlDescriptor) : sizeof(kVKBDKbdDescriptor);
        *out = IOBufferMemoryDescriptor::withBytes(desc, size, kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }

    IOReturn getReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) override {
        if (kind != kKindControl) return kIOReturnUnsupported;
        if (!report || type != kIOHIDReportTypeFeature || (options & 0xff) != kVKBDFeatureReportID) {
            return kIOReturnUnsupported;
        }
        uint8_t bytes[12] = {0};
        bytes[0] = kVKBDFeatureReportID;
        bytes[1] = 1;
        if (gVkbdKeyboard) {
            bytes[2] = gVkbdKeyboard->curMods;
            memcpy(&bytes[3], gVkbdKeyboard->curKeys, 6);
        }
        const IOByteCount len = report->getLength();
        if (len == 11) return report->writeBytes(0, bytes + 1, 11) == 11 ? kIOReturnSuccess : kIOReturnNoSpace;
        if (len < 12) return kIOReturnNoSpace;
        const IOByteCount n = len < 12 ? len : 12;
        return report->writeBytes(0, bytes, n) == n ? kIOReturnSuccess : kIOReturnNoSpace;
    }

    IOReturn setReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) override {
        if (type == kIOHIDReportTypeOutput) return kIOReturnSuccess;  // LED reports on keyboard
        if (!report || type != kIOHIDReportTypeFeature) {
            sheng_vkbd_stats[4] = sheng_vkbd_stats[4] + 1;
            return kIOReturnUnsupported;
        }
        if ((options & 0xff) != 0 && (options & 0xff) != kVKBDFeatureReportID) return kIOReturnUnsupported;

        FeaturePacket p = {};
        IOByteCount n = report->getLength();
        if (n == 0) return kIOReturnBadArgument;
        if (n > sizeof(p.bytes)) n = sizeof(p.bytes);
        if (report->readBytes(0, p.bytes, n) != n) return kIOReturnNoSpace;
        p.length = static_cast<uint32_t>(n);

        if (kind == kKindControl) {
            ShengVkbdDevice *target = gVkbdKeyboard;
            if (!target || target->stopping || !target->gate) return kIOReturnOffline;
            sheng_vkbd_stats[1] = sheng_vkbd_stats[1] + 1;
            // Runs applyFeatureOnGate on the keyboard instance's gate and curMods/curKeys state.
            return target->gate->runAction(&ShengVkbdDevice::applyFeatureAction, &p);
        }

        if (!gate || stopping) return kIOReturnOffline;
        sheng_vkbd_stats[1] = sheng_vkbd_stats[1] + 1;
        return gate->runAction(&ShengVkbdDevice::applyFeatureAction, &p);
    }

    bool start(IOService *provider) override {
        inputLoop = IOWorkLoop::workLoop();
        if (!inputLoop) return false;
        gate = IOCommandGate::commandGate(this);
        if (!gate || inputLoop->addEventSource(gate) != kIOReturnSuccess) return false;
        gateAdded = true;

        if (kind == kKindKeyboard) {
            watchdogTimer = IOTimerEventSource::timerEventSource(this, &ShengVkbdDevice::watchdogFired);
            consumerReleaseTimer = IOTimerEventSource::timerEventSource(this, &ShengVkbdDevice::consumerReleaseFired);
            if (!watchdogTimer || !consumerReleaseTimer) return false;
            if (inputLoop->addEventSource(watchdogTimer) != kIOReturnSuccess) return false;
            watchdogAdded = true;
            if (inputLoop->addEventSource(consumerReleaseTimer) != kIOReturnSuccess) return false;
            consumerTimerAdded = true;

            keyReport = IOBufferMemoryDescriptor::withCapacity(kVKBDKeyReportBytes, kIODirectionNone);
            consumerReport = IOBufferMemoryDescriptor::withCapacity(kVKBDConsumerReportBytes, kIODirectionNone);
            if (!keyReport || !consumerReport) return false;

            if (!setProperty("ShengVkbdKbd", kOSBooleanTrue)) return false;
            if (!setProperty("Built-In", kOSBooleanTrue)) return false;
            OSNumber *cc = OSNumber::withNumber(0ULL, 32);
            if (cc) { setProperty("CountryCode", cc); cc->release(); }
        } else {
            if (!setProperty("ShengVkbdCtrl", kOSBooleanTrue)) return false;
        }

        if (!IOHIDDevice::start(provider)) return false;
        if (kind == kKindKeyboard) gVkbdKeyboard = this;
        sheng_vkbd_stats[0] = sheng_vkbd_stats[0] + 1;
        return true;
    }

    void stop(IOService *provider) override {
        if (gVkbdKeyboard == this) gVkbdKeyboard = nullptr;
        if (gateAdded && gate) {
            gate->runAction(&ShengVkbdDevice::stopOnGate);
            if (watchdogTimer) watchdogTimer->cancelTimeout();
            if (consumerReleaseTimer) consumerReleaseTimer->cancelTimeout();
        }
        IOHIDDevice::stop(provider);
    }

    void free() override {
        if (inputLoop) {
            if (consumerTimerAdded && consumerReleaseTimer) inputLoop->removeEventSource(consumerReleaseTimer);
            if (watchdogAdded && watchdogTimer) inputLoop->removeEventSource(watchdogTimer);
            if (gateAdded && gate) inputLoop->removeEventSource(gate);
        }
        OSSafeReleaseNULL(consumerReleaseTimer);
        OSSafeReleaseNULL(watchdogTimer);
        OSSafeReleaseNULL(keyReport);
        OSSafeReleaseNULL(consumerReport);
        OSSafeReleaseNULL(gate);
        OSSafeReleaseNULL(inputLoop);
        IOHIDDevice::free();
    }
};

OSDefineMetaClassAndStructors(ShengVkbdDevice, IOHIDDevice)

extern "C" IOService *sheng_vkbd_allocate(void) { return new ShengVkbdDevice; }

extern "C" IOService *sheng_vkbd_ctrl_allocate(void) {
    ShengVkbdDevice *d = new ShengVkbdDevice;
    if (d) d->setKindForAllocation(kKindControl);
    return d;
}

extern "C" void sheng_vkbd_publish_orient(int deg, int stage) {
    ShengVkbdDevice *kbd = gVkbdKeyboard;
    if (!kbd) return;
    static uint32_t seq = 0;
    ++seq;
    kbd->setProperty("ShengOrient", static_cast<unsigned long long>(deg), 32);
    kbd->setProperty("ShengOrientSeq", static_cast<unsigned long long>(seq), 32);
    kbd->setProperty("ShengOrientStage", static_cast<unsigned long long>(stage), 32);
    kbd->messageClients(kIOMessageServicePropertyChange);
}


extern "C" void sheng_vkbd_set_orient_stage(int stage) {
    IOService *kbd = gVkbdKeyboard;
    if (!kbd) return;
    OSNumber *num = OSNumber::withNumber((uint32_t)stage, 32);
    if (num) {
        kbd->setProperty("ShengOrientStage", num);
        num->release();
    }
}

// Gravity auto-rotation calibration diagnostics (accel-only filter): read with
// `ioreg -l -w0 | grep -E '"ShengOrient'`. setProperty only: never messageClients and never
// touches ShengOrient/ShengOrientSeq, so ShengAutoRotateMonitor only sees real degree changes.
extern "C" void sheng_vkbd_set_orient_debug(int xMilli, int yMilli, int zMilli, int samplesLo, int accEnabled) {
    ShengVkbdDevice *kbd = gVkbdKeyboard;
    if (!kbd) return;
    kbd->setProperty("ShengOrientX", static_cast<unsigned long long>(static_cast<uint32_t>(xMilli)), 32);
    kbd->setProperty("ShengOrientY", static_cast<unsigned long long>(static_cast<uint32_t>(yMilli)), 32);
    kbd->setProperty("ShengOrientZ", static_cast<unsigned long long>(static_cast<uint32_t>(zMilli)), 32);
    kbd->setProperty("ShengOrientSamples", static_cast<unsigned long long>(static_cast<uint32_t>(samplesLo)), 32);
    kbd->setProperty("ShengOrientAccEn", static_cast<unsigned long long>(accEnabled ? 1u : 0u), 32);
}
