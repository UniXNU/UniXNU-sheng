// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-kernel macOS IOHIDEventService for Xiaomi Focus Stylus 1st-Gen (M80p).
// Modeled after ShengAlsHidService.cpp and PAC-verified against
// scripts/hid-event-service-26C5035r.json so hidd/WindowServer consume Stylus
// IOHIDEvents directly with ZERO AppleUserHIDEventDriver DEXT in the stack:
//   - Eliminates forced DigitizerTipThreshold = 75% (which blocked clicks)
//   - Preserves full 0..1.0 pressure and independent X/Y tilt (avoids Apple's
//     26C5035r IOHIDEvent::digitizerEventWithTiltOrientation yTilt bug)
//   - Publishes exact built-in display IOMFBUUID (live IORegistry lookup with
//     bit-exact NativeHidInput/ShengAlsHidCore v5 FNV-1a fallback)
//   - Supports touch-pen=4 (Primary: Stylus collection parent + Stylus child),
//     touch-pen=5 (A/B: Apple IOHIDEventDriver Finger collection parent + Stylus child),
//     and touch-pen=6 (A/B: Flat single Stylus IOHIDEvent).
#include <IOKit/hid/IOHIDEventService.h>
#include <IOKit/hid/IOHIDEvent.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <mach/mach_time.h>
#include <string.h>
#include "ShengPenHidCore.h"
#include "ShengPenHidService.h"

// Direct non-virtual bindings into com.apple.iokit.IOHIDFamily (26C5035r) so
// mutating IOHIDEvent never depends on IOHIDEvent's C++ vtable slot order/PAC.
extern "C" {
void sheng_iohid_event_set_int(IOHIDEvent *ev, uint32_t field, int32_t value, uint32_t options)
    __asm__("__ZN10IOHIDEvent15setIntegerValueEjij");
void sheng_iohid_event_set_fixed(IOHIDEvent *ev, uint32_t field, int32_t value, uint32_t options)
    __asm__("__ZN10IOHIDEvent13setFixedValueEjij");
void sheng_iohid_event_append_child(IOHIDEvent *parent, IOHIDEvent *child)
    __asm__("__ZN10IOHIDEvent11appendChildEPS_");
extern volatile uint32_t sheng_pen_pscale __attribute__((weak_import));
extern volatile uint32_t sheng_pen_tilt_scale __attribute__((weak_import));
extern volatile uint32_t sheng_pen_pmax __attribute__((weak_import));
extern volatile uint32_t sheng_pen_barrel_btns __attribute__((weak_import));
extern volatile uint32_t sheng_pen_hover_move __attribute__((weak_import));
}

class ShengPenHidService;
static ShengPenHidService *volatile gPenHidService = nullptr;
static volatile uint32_t gPenHidEventCount = 0u;

struct ShengPenSample {
    int x;
    int y;
    unsigned pressure;
    unsigned flags;
    int tx;
    int ty;
};

class ShengPenHidService : public IOHIDEventService {
    OSDeclareDefaultStructors(ShengPenHidService)

    IOWorkLoop *workLoop = nullptr;
    OSString *transportStr = nullptr;
    OSString *manufacturerStr = nullptr;
    OSString *productStr = nullptr;
    OSArray *usagePairs = nullptr;

    unsigned penMode = 4u;      // 4 = Stylus collection+child, 5 = Finger parent+Stylus child, 6 = flat Stylus
    unsigned pressureMax = 4095u;
    unsigned tiltScale = SHENG_PEN_TILT_SCALE_S16;
    unsigned pressureScale = SHENG_PEN_PRESSURE_SCALE_U16;
    char displayUuidStr[37] = {};

    bool prevInRange = false;
    bool prevTouch = false;
    int32_t prevX = -1;
    int32_t prevY = -1;
    uint32_t prevButtons = 0u;
    int32_t prevPressure = -1;
    int32_t prevTiltX = 0;
    int32_t prevTiltY = 0;

    const char *resolveDisplayUUID(char out[37]) {
        // 1. Prefer live built-in IOMobileFramebufferLegacy's IOMFBUUID directly
        //    (skip any external DP framebuffer where external == true).
        if (OSDictionary *match = IOService::serviceMatching("IOMobileFramebufferLegacy")) {
            if (OSIterator *it = IOService::getMatchingServices(match)) {
                bool found = false;
                while (!found) {
                    OSObject *obj = it->getNextObject();
                    if (!obj) break;
                    IOService *fb = OSDynamicCast(IOService, obj);
                    if (!fb) continue;
                    OSObject *extObj = fb->copyProperty("external");
                    const bool isExternal = (extObj == kOSBooleanTrue);
                    OSSafeReleaseNULL(extObj);
                    if (isExternal) continue;
                    OSObject *uuidObj = fb->copyProperty("IOMFBUUID");
                    if (OSString *s = OSDynamicCast(OSString, uuidObj)) {
                        if (s->getLength() == 36u && s->getCStringNoCopy()) {
                            memcpy(out, s->getCStringNoCopy(), 36u);
                            out[36] = '\0';
                            found = true;
                        }
                    }
                    OSSafeReleaseNULL(uuidObj);
                }
                it->release();
                if (found) {
                    match->release();
                    return "iomfb";
                }
            }
            match->release();
        }

        // 2. Fallback: exact NativeLegacyDisplay / NativeHidInput / ShengAlsHidCore
        //    FNV-1a UUID v5 derivation from /chosen/unique-chip-id.
        uint64_t seed = 0;
        if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
            OSObject *idObj = chosen->copyProperty("unique-chip-id");
            if (OSData *id = OSDynamicCast(OSData, idObj)) {
                if (id->getLength() >= sizeof(seed) && id->getBytesNoCopy() != nullptr) {
                    memcpy(&seed, id->getBytesNoCopy(), sizeof(seed));
                }
            }
            OSSafeReleaseNULL(idObj);
            chosen->release();
        }
        sheng_pen_format_container_uuid(seed, out);
        return "chipid";
    }

    const char *publishDisplayIdentity() {
        const char *src = resolveDisplayUUID(displayUuidStr);
        setProperty("kUSBContainerID", displayUuidStr);
        setProperty("displayUUID", displayUuidStr);
        return src;
    }

    static bool appendUsagePair(OSArray *pairs, uint32_t usagePage, uint32_t usage) {
        OSDictionary *pair = OSDictionary::withCapacity(2);
        OSNumber *pageNum = OSNumber::withNumber((unsigned long long)usagePage, 32);
        OSNumber *usageNum = OSNumber::withNumber((unsigned long long)usage, 32);
        bool ok = false;
        if (pairs && pair && pageNum && usageNum) {
            pair->setObject("DeviceUsagePage", pageNum);
            pair->setObject("DeviceUsage", usageNum);
            ok = pairs->setObject(pair);
        }
        OSSafeReleaseNULL(usageNum);
        OSSafeReleaseNULL(pageNum);
        OSSafeReleaseNULL(pair);
        return ok;
    }

    bool buildUsagePairs() {
        // BackBoard:HID matches built-in pens only when DeviceUsagePairs includes BOTH
        // (Digitizer=0x0D, Pen=0x02) AND (Digitizer=0x0D, Stylus=0x20). Returned from
        // getDeviceUsagePairs() (vtable slot 294, PAC 0xefa8) so IOHIDEventService::start()
        // preserves both pairs when SET_HID_PROPERTIES runs prior to registerService().
        OSArray *pairs = OSArray::withCapacity(2);
        if (!pairs) return false;
        if (!appendUsagePair(pairs, SHENG_HID_USAGE_PAGE_DIGITIZER, SHENG_HID_USAGE_DIG_PEN) ||
            !appendUsagePair(pairs, SHENG_HID_USAGE_PAGE_DIGITIZER, SHENG_HID_USAGE_DIG_STYLUS)) {
            pairs->release();
            return false;
        }
        OSSafeReleaseNULL(usagePairs);
        usagePairs = pairs;
        setProperty("DeviceUsagePairs", usagePairs);
        return true;
    }

    void publishSurfaceAndThresholds() {
        const bool collectionMode = (penMode != 6u);

        OSDictionary *dims = OSDictionary::withCapacity(2);
        OSNumber *w = OSNumber::withNumber((unsigned long long)SHENG_PEN_WIDTH_MM_FIXED, 32);
        OSNumber *h = OSNumber::withNumber((unsigned long long)SHENG_PEN_HEIGHT_MM_FIXED, 32);
        if (dims && w && h) {
            dims->setObject("Width", w);
            dims->setObject("Height", h);
            setProperty("SurfaceDimensions", dims);
        }
        OSSafeReleaseNULL(h);
        OSSafeReleaseNULL(w);
        OSSafeReleaseNULL(dims);

        setProperty("SupportedHIDEventMask", SHENG_HID_SUPPORTED_EVENT_MASK_DIG, 64);
        setProperty("SupportsInk", 1ULL, 32);
        setProperty("HIDPointerResolution", (unsigned long long)SHENG_PEN_POINTER_RESOLUTION_FIXED, 32);
        setProperty("HIDPointerButtonCount", 3ULL, 32);
        setProperty("DigitizerTipThreshold", 0ULL, 32);
        setProperty("DigitizerCollectionDispatch", collectionMode);

        OSDictionary *digDict = OSDictionary::withCapacity(2);
        if (digDict) {
            digDict->setObject("collectionDispatch", collectionMode ? kOSBooleanTrue : kOSBooleanFalse);
            setProperty("Digitizer", digDict);
            digDict->release();
        }

        // Expose displayUUID, kUSBContainerID, and DigitizerTipThreshold inside
        // HIDEventServiceProperties too so IOHIDServiceClientCopyProperty / hidutil
        // and WindowServer always see them cleanly.
        OSDictionary *svcProps = OSDictionary::withCapacity(4);
        OSNumber *thr = OSNumber::withNumber(0ULL, 32);
        OSString *uuidObj = OSString::withCString(displayUuidStr);
        if (svcProps && thr && uuidObj) {
            svcProps->setObject("DigitizerTipThreshold", thr);
            svcProps->setObject("displayUUID", uuidObj);
            svcProps->setObject("kUSBContainerID", uuidObj);
            setProperty("HIDEventServiceProperties", svcProps);
        }
        OSSafeReleaseNULL(uuidObj);
        OSSafeReleaseNULL(thr);
        OSSafeReleaseNULL(svcProps);
    }

    IOHIDEvent *buildDigitizerEvent(uint64_t ts, uint32_t transducerId, uint32_t type,
                                    int32_t identity, bool inRange, bool touch, uint32_t buttons,
                                    IOFixed fx, IOFixed fy, int32_t pressureVal,
                                    int32_t tiltXVal, int32_t tiltYVal,
                                    uint32_t eventMask, bool isCollection,
                                    unsigned curPressureScale, unsigned curTiltScale) {
        const IOOptionBits opts = SHENG_HID_TRANSDUCER_OPT_DISPLAY_INT |
            (inRange ? SHENG_HID_TRANSDUCER_OPT_RANGE : 0u) |
            (touch ? SHENG_HID_TRANSDUCER_OPT_TOUCH : 0u);
        const IOFixed initPressure = (type == SHENG_HID_TRANSDUCER_TYPE_STYLUS &&
                                      curPressureScale == SHENG_PEN_PRESSURE_SCALE_NORM)
                                         ? (IOFixed)pressureVal
                                         : 0;
        IOHIDEvent *ev = IOHIDEvent::digitizerEvent(
            ts, transducerId, type, inRange, buttons,
            fx, fy, 0, initPressure, 0, 0, opts);
        if (!ev) return nullptr;
        sheng_iohid_event_set_int(ev, SHENG_HID_FIELD_DIG_IDENTITY, identity, 0u);
        sheng_iohid_event_set_int(ev, SHENG_HID_FIELD_DIG_DISPLAY_INT, 1, 0u);
        sheng_iohid_event_set_int(ev, SHENG_HID_FIELD_DIG_RANGE, inRange ? 1 : 0, 0u);
        sheng_iohid_event_set_int(ev, SHENG_HID_FIELD_DIG_TOUCH, touch ? 1 : 0, 0u);
        sheng_iohid_event_set_int(ev, SHENG_HID_FIELD_DIG_EVENT_MASK, (int32_t)eventMask, 0u);
        sheng_iohid_event_set_int(ev, SHENG_HID_FIELD_DIG_BUTTON_MASK, (int32_t)buttons, 0u);
        sheng_iohid_event_set_int(ev, SHENG_HID_FIELD_DIG_COLLECTION, isCollection ? 1 : 0, 0u);
        if (type == SHENG_HID_TRANSDUCER_TYPE_STYLUS) {
            if (curPressureScale == SHENG_PEN_PRESSURE_SCALE_U16) {
                // 26C5035r setIntegerValue(0x000b000a) stores exact (double)val at _data+0x40
                // (avoids 16.16 IOFixed +32767.9999 ceiling when scaling to 0..65535).
                sheng_iohid_event_set_int(ev, SHENG_HID_FIELD_DIG_PRESSURE, pressureVal, 0u);
            } else {
                sheng_iohid_event_set_fixed(ev, SHENG_HID_FIELD_DIG_PRESSURE, (IOFixed)pressureVal, 0u);
            }
            // Set TiltX and TiltY independently (26C5035r orientationType is 0 = Tilt
            // for Stylus; avoids Apple's digitizerEventWithTiltOrientation yTilt bug).
            if (curTiltScale == SHENG_PEN_TILT_SCALE_S16) {
                sheng_iohid_event_set_int(ev, SHENG_HID_FIELD_DIG_TILT_X, tiltXVal, 0u);
                sheng_iohid_event_set_int(ev, SHENG_HID_FIELD_DIG_TILT_Y, tiltYVal, 0u);
            } else {
                sheng_iohid_event_set_fixed(ev, SHENG_HID_FIELD_DIG_TILT_X, (IOFixed)tiltXVal, 0u);
                sheng_iohid_event_set_fixed(ev, SHENG_HID_FIELD_DIG_TILT_Y, (IOFixed)tiltYVal, 0u);
            }
        }
        return ev;
    }

    static IOReturn reportAction(OSObject *owner, void *arg0, void *, void *, void *) {
        ShengPenHidService *self = OSDynamicCast(ShengPenHidService, owner);
        const auto *s = static_cast<const ShengPenSample *>(arg0);
        if (!self || !s) return kIOReturnBadArgument;
        return self->dispatchSample(*s);
    }

    IOReturn dispatchSingleStep(uint64_t ts, bool stepInRange, bool stepTouch,
                                IOFixed fx, IOFixed fy, uint32_t buttons,
                                int32_t curPressure, int32_t curTiltX, int32_t curTiltY,
                                uint32_t curPscale, uint32_t curTscale) {
        const bool posChanged = (fx != prevX || fy != prevY);
        const bool attrChanged = (buttons != prevButtons || curPressure != prevPressure ||
                                  curTiltX != prevTiltX || curTiltY != prevTiltY);
        uint32_t eventMask = sheng_pen_hid_event_mask(
            stepInRange ? 1 : 0, prevInRange ? 1 : 0,
            stepTouch ? 1 : 0, prevTouch ? 1 : 0,
            posChanged ? 1 : 0, attrChanged ? 1 : 0);
        if (!eventMask && stepInRange) {
            eventMask = SHENG_HID_DIG_EVENT_POSITION;
        }

        IOHIDEvent *root = nullptr;
        if (penMode == 6u) {
            // Mode 6 (A/B): Flat single Stylus IOHIDEvent (collection=0).
            root = buildDigitizerEvent(ts, 1u, SHENG_HID_TRANSDUCER_TYPE_STYLUS, 1,
                                       stepInRange, stepTouch, buttons, fx, fy, curPressure, curTiltX, curTiltY,
                                       eventMask, false, curPscale, curTscale);
        } else if (penMode == 5u) {
            // Mode 5 (A/B): Exact Apple IOHIDEventDriver::handleDigitizerCollectionReport
            // framing — Finger (2) collection parent + Stylus (0) child with full pressure/tilt.
            root = buildDigitizerEvent(ts, 0u, SHENG_HID_TRANSDUCER_TYPE_FINGER, 2,
                                       stepInRange, stepTouch, buttons, fx, fy, 0, 0, 0,
                                       eventMask, true, curPscale, curTscale);
            if (root) {
                IOHIDEvent *child = buildDigitizerEvent(ts, 1u, SHENG_HID_TRANSDUCER_TYPE_STYLUS, 1,
                                                        stepInRange, stepTouch, buttons, fx, fy, curPressure, curTiltX, curTiltY,
                                                        eventMask, false, curPscale, curTscale);
                if (!child) {
                    root->release();
                    return kIOReturnNoMemory;
                }
                sheng_iohid_event_append_child(root, child);
                child->release();
            }
        } else {
            // Mode 4 (Primary): Collection parent (Stylus, collection=1) + Stylus child
            // (collection=0), carrying full pressure and independent TiltX/TiltY on both.
            root = buildDigitizerEvent(ts, 0u, SHENG_HID_TRANSDUCER_TYPE_STYLUS, 1,
                                       stepInRange, stepTouch, buttons, fx, fy, curPressure, curTiltX, curTiltY,
                                       eventMask, true, curPscale, curTscale);
            if (root) {
                IOHIDEvent *child = buildDigitizerEvent(ts, 1u, SHENG_HID_TRANSDUCER_TYPE_STYLUS, 1,
                                                        stepInRange, stepTouch, buttons, fx, fy, curPressure, curTiltX, curTiltY,
                                                        eventMask, false, curPscale, curTscale);
                if (!child) {
                    root->release();
                    return kIOReturnNoMemory;
                }
                sheng_iohid_event_append_child(root, child);
                child->release();
            }
        }

        if (!root) return kIOReturnNoMemory;
        dispatchEvent(root, 0u);
        root->release();

        prevInRange = stepInRange;
        prevTouch = stepTouch;
        prevX = fx;
        prevY = fy;
        prevButtons = buttons;
        prevPressure = curPressure;
        prevTiltX = curTiltX;
        prevTiltY = curTiltY;
        __atomic_add_fetch(&gPenHidEventCount, 1u, __ATOMIC_RELAXED);
        return kIOReturnSuccess;
    }

    IOReturn dispatchSample(const ShengPenSample &s) {
        uint32_t curPmax = pressureMax;
        if (&sheng_pen_pmax) {
            const uint32_t v = __atomic_load_n(&sheng_pen_pmax, __ATOMIC_RELAXED);
            if (v >= 256u && v <= 65535u) curPmax = v;
        }
        uint32_t curPscale = pressureScale;
        if (&sheng_pen_pscale) {
            const uint32_t v = __atomic_load_n(&sheng_pen_pscale, __ATOMIC_RELAXED);
            if (v <= SHENG_PEN_PRESSURE_SCALE_U16) curPscale = v;
        }
        uint32_t curTscale = tiltScale;
        if (&sheng_pen_tilt_scale) {
            const uint32_t v = __atomic_load_n(&sheng_pen_tilt_scale, __ATOMIC_RELAXED);
            if (v <= SHENG_PEN_TILT_SCALE_S16) curTscale = v;
        }
        uint32_t curBarrelBtns = 0u;
        if (&sheng_pen_barrel_btns) {
            curBarrelBtns = __atomic_load_n(&sheng_pen_barrel_btns, __ATOMIC_RELAXED) ? 1u : 0u;
        }
        uint32_t curHoverMove = 0u;
        if (&sheng_pen_hover_move) {
            curHoverMove = __atomic_load_n(&sheng_pen_hover_move, __ATOMIC_RELAXED) ? 1u : 0u;
        }

        const bool inRange = (s.flags & 1u) != 0u;
        const bool touch = inRange && ((s.flags & 2u) != 0u) && s.pressure > 0u;
        const ShengPenHidPlan plan = sheng_pen_hid_plan_dispatch(
            curHoverMove ? 1 : 0,
            inRange ? 1 : 0,
            touch ? 1 : 0,
            prevInRange ? 1 : 0,
            prevTouch ? 1 : 0);
        if (plan.count == 0u) {
            return kIOReturnSuccess;
        }

        const IOFixed fx = sheng_pen_scale_axis_fixed(s.x, SHENG_PEN_RAW_X_MAX);
        const IOFixed fy = sheng_pen_scale_axis_fixed(s.y, SHENG_PEN_RAW_Y_MAX);
        const int32_t scaledPressure = touch
            ? ((curPscale == SHENG_PEN_PRESSURE_SCALE_U16)
                   ? (int32_t)sheng_pen_scale_pressure_u16(s.pressure, curPmax)
                   : (int32_t)sheng_pen_scale_pressure_fixed(s.pressure, curPmax))
            : 0;
        const int32_t scaledTiltX = inRange
            ? ((curTscale == SHENG_PEN_TILT_SCALE_S16)
                   ? (int32_t)sheng_pen_scale_tilt_s16(s.tx)
                   : (int32_t)sheng_pen_scale_tilt_fixed(s.tx, curTscale))
            : 0;
        const int32_t scaledTiltY = inRange
            ? ((curTscale == SHENG_PEN_TILT_SCALE_S16)
                   ? (int32_t)sheng_pen_scale_tilt_s16(s.ty)
                   : (int32_t)sheng_pen_scale_tilt_fixed(s.ty, curTscale))
            : 0;

        const uint64_t baseTs = mach_absolute_time();
        for (uint8_t idx = 0u; idx < plan.count; ++idx) {
            const bool stepInRange = plan.steps[idx].in_range != 0u;
            const bool stepTouch = plan.steps[idx].touch != 0u;
            const uint32_t stepButtons = stepInRange
                ? sheng_pen_hid_button_mask_ex(s.flags, stepTouch ? 1 : 0, curBarrelBtns)
                : 0u;
            const int32_t stepPressure = stepTouch ? scaledPressure : 0;
            const int32_t stepTiltX = stepInRange ? scaledTiltX : 0;
            const int32_t stepTiltY = stepInRange ? scaledTiltY : 0;
            const IOReturn rc = dispatchSingleStep(baseTs + idx, stepInRange, stepTouch,
                                                   fx, fy, stepButtons, stepPressure,
                                                   stepTiltX, stepTiltY, curPscale, curTscale);
            if (rc != kIOReturnSuccess) return rc;
        }
        return kIOReturnSuccess;
    }

public:
    void configure(unsigned mode, unsigned pmax, unsigned tscale, unsigned pscale) {
        penMode = (mode >= 4u && mode <= 6u) ? mode : 4u;
        pressureMax = (pmax >= 256u && pmax <= 65535u) ? pmax : 4095u;
        tiltScale = (tscale <= SHENG_PEN_TILT_SCALE_S16) ? tscale : SHENG_PEN_TILT_SCALE_S16;
        pressureScale = (pscale <= SHENG_PEN_PRESSURE_SCALE_U16) ? pscale : SHENG_PEN_PRESSURE_SCALE_U16;
        if (&sheng_pen_pmax) __atomic_store_n(&sheng_pen_pmax, pressureMax, __ATOMIC_RELEASE);
        if (&sheng_pen_tilt_scale) __atomic_store_n(&sheng_pen_tilt_scale, tiltScale, __ATOMIC_RELEASE);
        if (&sheng_pen_pscale) __atomic_store_n(&sheng_pen_pscale, pressureScale, __ATOMIC_RELEASE);
    }

    IOWorkLoop *getWorkLoop() const override {
        return workLoop;
    }

    bool handleStart(IOService *provider) override {
        if (!IOHIDEventService::handleStart(provider)) return false;

        workLoop = IOWorkLoop::workLoop();
        transportStr = OSString::withCString("SPI");
        manufacturerStr = OSString::withCString("Xiaomi");
        productStr = OSString::withCString("Sheng Focus Pen Service");
        if (!workLoop || !transportStr || !manufacturerStr || !productStr) return false;
        if (!buildUsagePairs()) return false;

        setProperty("Built-In", true);
        setProperty("DisplayIntegrated", true);
        setProperty("HIDServiceSupport", true);
        setProperty("HIDDefaultBehavior", true);
        setProperty("PrimaryUsagePage", (unsigned long long)SHENG_HID_USAGE_PAGE_DIGITIZER, 32);
        setProperty("PrimaryUsage", (unsigned long long)SHENG_HID_USAGE_DIG_PEN, 32);
        const char *uuidSrc = publishDisplayIdentity();
        publishSurfaceAndThresholds();

        __atomic_store_n(&gPenHidService, this, __ATOMIC_RELEASE);
        IOLog("[sheng-pen-svc] started mode=%u pmax=%u pscale=%u tiltScale=%u uuid=%s src=%s\n",
              penMode, pressureMax, pressureScale, tiltScale, displayUuidStr, uuidSrc);
        return true;
    }

    void handleStop(IOService *provider) override {
        ShengPenHidService *expected = this;
        (void)__atomic_compare_exchange_n(&gPenHidService, &expected, nullptr, false,
                                          __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        IOHIDEventService::handleStop(provider);
    }

    void free() override {
        ShengPenHidService *expected = this;
        (void)__atomic_compare_exchange_n(&gPenHidService, &expected, nullptr, false,
                                          __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        OSSafeReleaseNULL(usagePairs);
        OSSafeReleaseNULL(transportStr);
        OSSafeReleaseNULL(manufacturerStr);
        OSSafeReleaseNULL(productStr);
        OSSafeReleaseNULL(workLoop);
        IOHIDEventService::free();
    }

    OSString *getTransport() override { return transportStr; }
    OSString *getManufacturer() override { return manufacturerStr; }
    OSString *getProduct() override { return productStr; }
    OSArray *getDeviceUsagePairs() override { return usagePairs; }
    UInt32 getLocationID() override { return 6u; }
    UInt32 getVendorID() override { return 0x0022u; }
    UInt32 getProductID() override { return 0x4d80u; }
    UInt32 getPrimaryUsagePage() override { return SHENG_HID_USAGE_PAGE_DIGITIZER; }
    UInt32 getPrimaryUsage() override { return SHENG_HID_USAGE_DIG_PEN; }

    bool submitSample(const ShengPenSample &sample) {
        if (!workLoop) return false;
        ShengPenSample copy = sample;
        return workLoop->runAction(&ShengPenHidService::reportAction, this, &copy) == kIOReturnSuccess;
    }
};

OSDefineMetaClassAndStructors(ShengPenHidService, IOHIDEventService)

extern "C" IOService *sheng_pen_hid_allocate(unsigned mode, unsigned pmax, unsigned tilt_scale, unsigned pressure_scale) {
    ShengPenHidService *svc = new ShengPenHidService;
    if (svc) svc->configure(mode, pmax, tilt_scale, pressure_scale);
    return svc;
}

extern "C" int sheng_pen_hid_active(void) {
    return __atomic_load_n(&gPenHidService, __ATOMIC_ACQUIRE) != nullptr ? 1 : 0;
}

extern "C" uint32_t sheng_pen_hid_event_count(void) {
    return __atomic_load_n(&gPenHidEventCount, __ATOMIC_RELAXED);
}

extern "C" int sheng_pen_hid_report(int x, int y, unsigned pressure, unsigned flags, int tx, int ty) {
    ShengPenHidService *svc = __atomic_load_n(&gPenHidService, __ATOMIC_ACQUIRE);
    if (!svc) return 0;
    ShengPenSample sample = { x, y, pressure, flags, tx, ty };
    return svc->submitSample(sample) ? 1 : 0;
}
