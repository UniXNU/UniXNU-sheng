// SPDX-License-Identifier: BSD-2-Clause-Patent
// Route A pure-userspace keyboard injection bridge for Xiaomi Pad 6S Pro (sheng).
//
// Backends:
//   - iohid   : IOHIDUserDeviceCreateWithProperties (public IOKit API) -> real HID keyboard
//               input report pipeline. No Accessibility permission needed when kernel allows
//               user-space virtual HID devices. May require root or entitlement depending on AMFI.
//   - cgevent : CGEventCreateKeyboardEvent / CGEventPost(kCGHIDEventTap). Needs Accessibility
//               permission once; blocked by Secure Event Input and native lock screen.
//
// DirectRect / touch-routing split is intentionally stubbed out: sheng NativeHidInput already
// delivers direct touch through its own digitizer.

#import "OPDHidBridge.h"

#import <ApplicationServices/ApplicationServices.h>
#import <CoreGraphics/CoreGraphics.h>
#import <IOKit/IOKitLib.h>
#import <IOKit/hid/IOHIDKeys.h>
#import <IOKit/hid/IOHIDDevice.h>
#import <IOKit/hid/IOHIDManager.h>
#import <IOKit/hidsystem/IOHIDUserDevice.h>
#import <dlfcn.h>
#import <mach/mach_time.h>
#import <os/log.h>

static const uint16_t kShengVKVendorID  = 0x0627; // 1575
static const uint16_t kShengVKProductID = 0x0001; // 1 -> keyboardtype key "1-1575-0"

static NSString *const kPrefBackend = @"ShengKeyboardBackend";

// Keyboard Report ID 1: standard boot 6KRO ({1, mods, 0, k0..k5}, 9 bytes, LED output 1B)
// Consumer Report ID 2: 16-bit Consumer usage ({2, lo, hi}, 3 bytes)
static const uint8_t kVKReportDescriptor[] = {
    0x05, 0x01,       // Usage Page (Generic Desktop)
    0x09, 0x06,       // Usage (Keyboard)
    0xA1, 0x01,       // Collection (Application)
    0x85, 0x01,       //   Report ID (1)
    0x05, 0x07,       //   Usage Page (Key Codes)
    0x19, 0xE0,       //   Usage Minimum (224)
    0x29, 0xE7,       //   Usage Maximum (231)
    0x15, 0x00,       //   Logical Minimum (0)
    0x25, 0x01,       //   Logical Maximum (1)
    0x75, 0x01,       //   Report Size (1)
    0x95, 0x08,       //   Report Count (8)
    0x81, 0x02,       //   Input (Data, Variable, Absolute)
    0x95, 0x01,       //   Report Count (1)
    0x75, 0x08,       //   Report Size (8)
    0x81, 0x01,       //   Input (Constant, Array, Absolute)
    0x95, 0x05,       //   Report Count (5)
    0x75, 0x01,       //   Report Size (1)
    0x05, 0x08,       //   Usage Page (LEDs)
    0x19, 0x01,       //   Usage Minimum (1)
    0x29, 0x05,       //   Usage Maximum (5)
    0x91, 0x02,       //   Output (Data, Variable, Absolute)
    0x95, 0x01,       //   Report Count (1)
    0x75, 0x03,       //   Report Size (3)
    0x91, 0x01,       //   Output (Constant, Array, Absolute)
    0x95, 0x06,       //   Report Count (6)
    0x75, 0x08,       //   Report Size (8)
    0x15, 0x00,       //   Logical Minimum (0)
    0x26, 0xFF, 0x00, //   Logical Maximum (255)
    0x05, 0x07,       //   Usage Page (Key Codes)
    0x19, 0x00,       //   Usage Minimum (0)
    0x29, 0xE7,       //   Usage Maximum (231)
    0x81, 0x00,       //   Input (Data, Array)
    0xC0,             // End Collection

    0x05, 0x0C,       // Usage Page (Consumer)
    0x09, 0x01,       // Usage (Consumer Control)
    0xA1, 0x01,       // Collection (Application)
    0x85, 0x02,       //   Report ID (2)
    0x05, 0x0C,       //   Usage Page (Consumer)
    0x19, 0x00,       //   Usage Minimum (0)
    0x2A, 0xFF, 0x0F, //   Usage Maximum (0x0FFF, covers 0xE9/0xEA/0x029D Globe)
    0x15, 0x00,       //   Logical Minimum (0)
    0x26, 0xFF, 0x0F, //   Logical Maximum (0x0FFF)
    0x75, 0x10,       //   Report Size (16)
    0x95, 0x01,       //   Report Count (1)
    0x81, 0x00,       //   Input (Data, Array, Absolute)
    0xC0              // End Collection
};

static uint32_t shengResolveBuiltinDisplayIDObjC(void) {
    CGDirectDisplayID ids[16] = {0};
    uint32_t count = 0;
    if (CGGetOnlineDisplayList(16, ids, &count) == kCGErrorSuccess && count > 0) {
        for (uint32_t i = 0; i < count; i++) {
            if (CGDisplayIsBuiltin(ids[i])) return ids[i];
        }
        // Fallback: sheng native panel geometry 3048x2032 (either orientation).
        for (uint32_t i = 0; i < count; i++) {
            size_t w = CGDisplayPixelsWide(ids[i]);
            size_t h = CGDisplayPixelsHigh(ids[i]);
            size_t sw = w < h ? w : h, lw = w < h ? h : w;
            if (sw == 2032 && lw == 3048) return ids[i];
        }
    }
    return CGMainDisplayID();
}

@implementation OPDTouchBridge {
    dispatch_queue_t _txQueue;
    IOHIDUserDeviceRef _vkDev;           // owned (CFBridgingRetain-style manual CFRelease on teardown)
    IOHIDDeviceRef _kbdHidDev;           // Route B1 kernel ShengVkbdDevice IOHIDDevice client
    uint64_t _lastVkbdRetryMs;           // throttles auto-reconnect attempts to once per 2s
    BOOL _vkNeedsCancel;                 // YES if activated via dispatch queue
    BOOL _useIOHID;                      // active IOHIDUserDevice backend flag
    BOOL _useKernelVkbd;                 // active Route B1 kernel virtual keyboard flag
    BOOL _started;

    uint8_t _curMods;                    // current logical 6KRO state
    uint8_t _curKeys[6];
    uint32_t _keyGen;                    // watchdog generation

    // CGEvent backend state
    uint8_t _cgPrevMods;
    NSMutableSet<NSNumber *> *_cgPrevKeys;
    NSMutableSet<NSNumber *> *_cgPrevModUsages;

    // External hardware keyboard monitor
    IOHIDManagerRef _hidMgr;
    int32_t _extKbdCount;
    NSMutableSet<NSValue *> *_liveHidDevices; // CFRetain'd IOHIDDeviceRefs tracked by _hidMgr callbacks

    NSString *_lastStatusMessage;
}

- (instancetype)init {
    self = [super init];
    if (self) {
        _txQueue = dispatch_queue_create("org.unixnu.sheng.vkbd.tx", DISPATCH_QUEUE_SERIAL);
        _cgPrevKeys = [NSMutableSet set];
        _cgPrevModUsages = [NSMutableSet set];
        _liveHidDevices = [NSMutableSet set];
        _builtinDisplayID = shengResolveBuiltinDisplayIDObjC();
        _displayRotationDeg = (int32_t)lrint(CGDisplayRotation(_builtinDisplayID));
    }
    return self;
}

- (uint32_t)mode { return 1; }
- (BOOL)hidConnected { return _started; }

- (NSString *)currentBackendSetting {
    NSString *s = [[NSUserDefaults standardUserDefaults] stringForKey:kPrefBackend];
    if ([s isEqualToString:@"vkbd"] || [s isEqualToString:@"iohid"] || [s isEqualToString:@"cgevent"] || [s isEqualToString:@"auto"]) return s;
    return @"vkbd";
}

- (BOOL)accessibilityTrusted {
    return AXIsProcessTrusted();
}

- (NSString *)activeBackendDescription {
    if (_useKernelVkbd) return _kbdHidDev ? @"内核 HID (ShengVkbd)" : @"内核 HID 未连接";
    if (_useIOHID) return @"IOHIDUserDevice 虚拟键盘";
    if (_started) return @"CGEvent 合成事件";
    return @"未启动";
}

- (BOOL)usingIOHIDUserDevice { return _useIOHID; }
- (BOOL)usingKernelVkbdBackend { return _useKernelVkbd; }
- (BOOL)usingCGEventBackend { return _started && !_useIOHID && !_useKernelVkbd; }

- (void)setActiveBackendDescription:(NSString *)s { /* read-only facade */ }
- (void)setUsingIOHIDUserDevice:(BOOL)v {}
- (void)setUsingKernelVkbdBackend:(BOOL)v {}
- (void)setUsingCGEventBackend:(BOOL)v {}
- (void)setLastStatusMessage:(NSString *)s { _lastStatusMessage = [s copy]; }

- (void)start {
    if (_started) return;
    _started = YES;
    NSString *pref = self.currentBackendSetting;
    if ([pref isEqualToString:@"cgevent"]) {
        _useIOHID = NO;
        _useKernelVkbd = NO;
        _lastStatusMessage = @"手动指定 CGEvent 后端";
        printf("[sheng-kbd] backend=cgevent (forced)\n");
        fflush(stdout);
    } else if ([pref isEqualToString:@"iohid"]) {
        _useKernelVkbd = NO;
        _useIOHID = [self setupIOHIDUserDevice];
        _lastStatusMessage = _useIOHID ? nil : @"已指定 iohid，但 IOHIDUserDevice 创建失败";
        fflush(stdout);
    } else {
        // "vkbd" (default) or "auto": kernel ShengVkbdDevice first.
        _useKernelVkbd = [self setupKernelVkbdDevice];
        if (_useKernelVkbd) {
            printf("[sheng-kbd] backend=vkbd (kernel ShengVkbdDevice ready)\n");
        } else if ([pref isEqualToString:@"vkbd"]) {
            _lastStatusMessage = [NSString stringWithFormat:@"%@；已回退 CGEvent", _lastStatusMessage ?: @"未找到内核 ShengVkbd"];
            printf("[sheng-kbd] backend=cgevent (kernel vkbd failed; fallback) %s\n", _lastStatusMessage.UTF8String);
        } else {
            _useIOHID = [self setupIOHIDUserDevice];
            _lastStatusMessage = _useIOHID ? nil : [NSString stringWithFormat:@"%@；IOHIDUserDevice 也不可用，回退 CGEvent", _lastStatusMessage ?: @"内核 vkbd 连接失败"];
        }
        fflush(stdout);
    }
    [self startExternalKeyboardMonitor];
    _displayRotationDeg = (int32_t)lrint(CGDisplayRotation(_builtinDisplayID));
}

- (void)stop {
    [self stopExternalKeyboardMonitor];
    [self clearAllKeysSync];
    dispatch_sync(_txQueue, ^{});
    if (_vkDev) {
        if (_vkNeedsCancel) IOHIDUserDeviceCancel(_vkDev);
        CFRelease(_vkDev);
        _vkDev = NULL;
    }
    _vkNeedsCancel = NO;
    _useIOHID = NO;
    if (_kbdHidDev) {
        IOHIDDeviceClose(_kbdHidDev, kIOHIDOptionsTypeNone);
        CFRelease(_kbdHidDev);
        _kbdHidDev = NULL;
    }
    _useKernelVkbd = NO;
    _started = NO;
}

- (BOOL)setBackendSetting:(NSString *)backend {
    NSString *norm = backend ?: @"vkbd";
    if (![norm isEqualToString:@"vkbd"] && ![norm isEqualToString:@"iohid"] && ![norm isEqualToString:@"cgevent"] && ![norm isEqualToString:@"auto"]) norm = @"vkbd";
    [[NSUserDefaults standardUserDefaults] setObject:norm forKey:kPrefBackend];
    [self stop];
    [self start];
    return self.usingKernelVkbdBackend || self.usingIOHIDUserDevice || self.usingCGEventBackend;
}

- (void)refreshNow {
    _builtinDisplayID = shengResolveBuiltinDisplayIDObjC();
    _displayRotationDeg = (int32_t)lrint(CGDisplayRotation(_builtinDisplayID));
    NSString *pref = self.currentBackendSetting;
    if (_started && !_useKernelVkbd && ![pref isEqualToString:@"cgevent"]) {
        if ([self setupKernelVkbdDevice]) {
            if (_useIOHID && _vkDev) {
                if (_vkNeedsCancel) IOHIDUserDeviceCancel(_vkDev);
                CFRelease(_vkDev);
                _vkDev = NULL;
            }
            _useIOHID = NO;
            _useKernelVkbd = YES;
            printf("[sheng-kbd] switched to kernel vkbd on refresh\n");
        }
    }
    [self updateExternalKeyboardCount];
}

#pragma mark - Route B1 kernel ShengVkbdDevice (Feature Report 7)

- (BOOL)setupKernelVkbdDevice {
    if (_kbdHidDev) {
        IOHIDDeviceClose(_kbdHidDev, kIOHIDOptionsTypeNone);
        CFRelease(_kbdHidDev);
        _kbdHidDev = NULL;
    }

    // Gather candidate IOHIDDeviceRefs from two independent paths:
    //  (a) IOHIDManager matching VID/PID (OPPO's proven path),
    //  (b) direct IORegistry services with "ShengVkbd"=Yes or class ShengVkbdDevice.
    NSMutableArray *candidates = [NSMutableArray array];
    NSMutableString *diag = [NSMutableString string];

    IOHIDManagerRef mgr = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
    if (mgr) {
        NSDictionary *match = @{
            @(kIOHIDVendorIDKey): @(0x27c6),
            @(kIOHIDProductIDKey): @(0x9969),
        };
        IOHIDManagerSetDeviceMatching(mgr, (__bridge CFDictionaryRef)match);
        IOReturn mkr = IOHIDManagerOpen(mgr, kIOHIDOptionsTypeNone);
        [diag appendFormat:@"mgrOpen=0x%x ", mkr];
        if (mkr == kIOReturnSuccess) {
            CFSetRef set = IOHIDManagerCopyDevices(mgr);
            if (set) {
                CFIndex n = CFSetGetCount(set);
                const void **vals = (const void **)calloc((size_t)MAX(n, 1), sizeof(void *));
                CFSetGetValues(set, vals);
                for (CFIndex i = 0; i < n; i++) {
                    [candidates addObject:(__bridge id)vals[i]];
                }
                free(vals);
                CFRelease(set);
            }
        }
        [diag appendFormat:@"mgrN=%lu ", (unsigned long)candidates.count];
        CFRelease(mgr);
    }

    io_iterator_t it = IO_OBJECT_NULL;
    kern_return_t skr = IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOHIDDevice"), &it);
    int regN = 0;
    if (skr == KERN_SUCCESS && it != IO_OBJECT_NULL) {
        io_service_t service;
        while ((service = IOIteratorNext(it)) != IO_OBJECT_NULL) {
            CFTypeRef sVkbd = IORegistryEntryCreateCFProperty(service, CFSTR("ShengVkbdCtrl"), kCFAllocatorDefault, 0);
            BOOL isOurs = (sVkbd && CFGetTypeID(sVkbd) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)sVkbd));
            if (sVkbd) CFRelease(sVkbd);
            if (isOurs) {
                IOHIDDeviceRef dev = IOHIDDeviceCreate(kCFAllocatorDefault, service);
                if (dev) {
                    [candidates addObject:(__bridge id)dev];
                    CFRelease(dev); // candidates holds a strong reference via NSMutableArray
                    regN++;
                }
            }
            IOObjectRelease(service);
        }
        IOObjectRelease(it);
    }
    [diag appendFormat:@"regN=%d total=%lu ", regN, (unsigned long)candidates.count];

    // Deduplicate by pointer and try opening each.
    NSMutableSet<NSValue *> *seen = [NSMutableSet set];
    IOReturn lastOpen = kIOReturnNotFound;
    for (id obj in candidates) {
        IOHIDDeviceRef dev = (__bridge IOHIDDeviceRef)obj;
        NSValue *key = [NSValue valueWithPointer:(const void *)dev];
        if ([seen containsObject:key]) continue;
        [seen addObject:key];

        IOReturn orc = IOHIDDeviceOpen(dev, kIOHIDOptionsTypeNone);
        lastOpen = orc;
        if (orc == kIOReturnSuccess || orc == kIOReturnExclusiveAccess) {
            // Zero-key release packet verifies Feature 7 setReport without typing anything.
            uint8_t probe[12] = {7, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
            IOReturn pkr = IOHIDDeviceSetReport(dev, kIOHIDReportTypeFeature, 7, probe, sizeof(probe));
            if (pkr != kIOReturnSuccess) {
                pkr = IOHIDDeviceSetReport(dev, kIOHIDReportTypeFeature, 7, probe + 1, sizeof(probe) - 1);
            }
            NSString *msg = [NSString stringWithFormat:@"内核键盘已连接（open=0x%x setReport=0x%x）", orc, pkr];
            if (pkr == kIOReturnSuccess) {
                _kbdHidDev = (IOHIDDeviceRef)CFRetain(dev); // keep open device reference
                _lastStatusMessage = msg;
                printf("[sheng-kbd] %s\n", msg.UTF8String);
                fflush(stdout);
                return YES;
            } else {
                // Open succeeded but Feature 7 failed: still keep it and report exact code for diagnostics.
                _kbdHidDev = (IOHIDDeviceRef)CFRetain(dev);
                _lastStatusMessage = msg;
                printf("[sheng-kbd] %s (setReport probe failed)\n", msg.UTF8String);
                fflush(stdout);
                return YES;
            }
        }
    }

    _lastStatusMessage = [NSString stringWithFormat:@"内核键盘连接失败 lastOpen=0x%x (%@)", lastOpen, diag];
    printf("[sheng-kbd] setupKernelVkbdDevice failed: %s\n", _lastStatusMessage.UTF8String);
    fflush(stdout);
    return NO;
}

- (void)tryAutoReconnectKernelVkbdOnQueue {
    NSString *pref = self.currentBackendSetting;
    if ([pref isEqualToString:@"cgevent"]) return;
    uint64_t nowMs = 0;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    nowMs = (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
    if (nowMs - _lastVkbdRetryMs < 2000ULL) return;
    _lastVkbdRetryMs = nowMs;
    if ([self setupKernelVkbdDevice]) {
        _useKernelVkbd = YES;
        _useIOHID = NO;
    }
}

- (BOOL)sendFeature7OnQueue:(NSData *)packet {
    if (!_kbdHidDev) {
        [self tryAutoReconnectKernelVkbdOnQueue];
    }
    if (!_kbdHidDev || packet.length == 0) return NO;
    const uint8_t *bytes = (const uint8_t *)packet.bytes;
    CFIndex len = packet.length;
    IOReturn kr = IOHIDDeviceSetReport(_kbdHidDev, kIOHIDReportTypeFeature, 7, bytes, len);
    if (kr != kIOReturnSuccess && bytes[0] == 7 && len > 1) {
        kr = IOHIDDeviceSetReport(_kbdHidDev, kIOHIDReportTypeFeature, 7, bytes + 1, len - 1);
    }
    if (kr != kIOReturnSuccess) {
        NSString *msg = [NSString stringWithFormat:@"ShengVkbd 发送失败 kr=0x%x（点“重新检测”或稍后自动重连）", kr];
        printf("[sheng-kbd] %s\n", msg.UTF8String);
        fflush(stdout);
        dispatch_async(dispatch_get_main_queue(), ^{ self->_lastStatusMessage = msg; });
        if (kr == kIOReturnNotOpen || kr == kIOReturnOffline || kr == kIOReturnNoDevice) {
            IOHIDDeviceClose(_kbdHidDev, kIOHIDOptionsTypeNone);
            CFRelease(_kbdHidDev);
            _kbdHidDev = NULL;
            _useKernelVkbd = NO;
        }
        return NO;
    }
    return YES;
}

#pragma mark - IOHIDUserDevice setup

- (BOOL)setupIOHIDUserDevice {
    NSData *desc = [NSData dataWithBytes:kVKReportDescriptor length:sizeof(kVKReportDescriptor)];
    NSDictionary *props = @{
        @(kIOHIDReportDescriptorKey): desc,
        @(kIOHIDVendorIDKey): @(kShengVKVendorID),
        @(kIOHIDProductIDKey): @(kShengVKProductID),
        @(kIOHIDVersionNumberKey): @0x0100,
        @(kIOHIDManufacturerKey): @"Sheng",
        @(kIOHIDProductKey): @"Sheng Virtual Keyboard",
        @(kIOHIDSerialNumberKey): @"SHENG-VKBD-0001",
        @(kIOHIDCountryCodeKey): @0,
        @"PrimaryUsagePage": @1,
        @"PrimaryUsage": @6,
    };

    // Attempt 1: default creation options (kernel device created immediately).
    IOHIDUserDeviceRef dev = IOHIDUserDeviceCreateWithProperties(kCFAllocatorDefault, (__bridge CFDictionaryRef)props, 0);
    printf("[sheng-kbd] IOHIDUserDeviceCreateWithProperties(options=0) -> %s\n", dev ? "OK" : "NULL");
    fflush(stdout);
    if (dev) {
        _vkDev = dev;
        _vkNeedsCancel = NO;
        return YES;
    }

    // Attempt 2: CreateOnActivate + explicit serial dispatch queue + get/set report handlers.
    dev = IOHIDUserDeviceCreateWithProperties(kCFAllocatorDefault, (__bridge CFDictionaryRef)props, IOHIDUserDeviceOptionsCreateOnActivate);
    printf("[sheng-kbd] IOHIDUserDeviceCreateWithProperties(CreateOnActivate) -> %s\n", dev ? "OK" : "NULL");
    fflush(stdout);
    if (dev) {
        __weak OPDTouchBridge *weakSelf = self;
        IOHIDUserDeviceSetDispatchQueue(dev, _txQueue);
        IOHIDUserDeviceRegisterSetReportBlock(dev, ^IOReturn(IOHIDReportType type, uint32_t reportID, const uint8_t *report, CFIndex reportLength) {
            return kIOReturnSuccess;
        });
        IOHIDUserDeviceRegisterGetReportBlock(dev, ^IOReturn(IOHIDReportType type, uint32_t reportID, uint8_t *report, CFIndex *reportLength) {
            if (reportID == 1 && *reportLength >= 9) {
                __strong OPDTouchBridge *strongSelf = weakSelf;
                report[0] = 1;
                report[1] = strongSelf ? strongSelf->_curMods : 0;
                report[2] = 0;
                if (strongSelf) memcpy(&report[3], strongSelf->_curKeys, 6);
                else memset(&report[3], 0, 6);
                *reportLength = 9;
                return kIOReturnSuccess;
            }
            if (reportID == 2 && *reportLength >= 3) {
                memset(report, 0, 3);
                report[0] = 2;
                *reportLength = 3;
                return kIOReturnSuccess;
            }
            return kIOReturnUnsupported;
        });
        IOHIDUserDeviceActivate(dev);
        _vkDev = dev;
        _vkNeedsCancel = YES;
        return YES;
    }

    // Attempt 3: legacy IOHIDUserDeviceCreate symbol (present in IOKit.tbd on macOS).
    typedef IOHIDUserDeviceRef (*LegacyCreateFn)(CFAllocatorRef, CFDictionaryRef);
    void *hIOKit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_LAZY | RTLD_NOLOAD);
    LegacyCreateFn legacyCreate = hIOKit ? (LegacyCreateFn)dlsym(hIOKit, "IOHIDUserDeviceCreate") : NULL;
    if (legacyCreate) {
        dev = legacyCreate(kCFAllocatorDefault, (__bridge CFDictionaryRef)props);
        printf("[sheng-kbd] legacy IOHIDUserDeviceCreate -> %s\n", dev ? "OK" : "NULL");
        fflush(stdout);
        if (dev) {
            _vkDev = dev;
            _vkNeedsCancel = NO;
            return YES;
        }
    } else {
        printf("[sheng-kbd] legacy IOHIDUserDeviceCreate symbol not found\n");
        fflush(stdout);
    }

    return NO;
}

#pragma mark - Keyboard state & injection

static inline void pushUnique(uint8_t *arr, uint32_t *count, uint8_t usage) {
    if (usage < 0x04 || usage > 0xDF || *count >= 6) return; // modifiers sent in mods byte
    for (uint32_t i = 0; i < *count; i++) {
        if (arr[i] == usage) return;
    }
    arr[(*count)++] = usage;
}

- (BOOL)sendKeyStateMods:(uint8_t)mods keys:(const uint8_t *)keys count:(uint32_t)count {
    if (!_started) [self start];
    uint8_t nextMods = mods;
    uint8_t nextKeys[6] = {0};
    uint32_t n = 0;
    if (keys && count > 0) {
        for (uint32_t i = 0; i < count; i++) pushUnique(nextKeys, &n, keys[i]);
    }
    memcpy(_curKeys, nextKeys, 6);
    _curMods = nextMods;
    uint32_t gen = ++_keyGen;
    NSData *nextKeysData = [NSData dataWithBytes:nextKeys length:sizeof(nextKeys)];
    const uint8_t capturedMods = nextMods;
    const uint32_t capturedCount = n;

    dispatch_async(_txQueue, ^{
        if (!self->_useKernelVkbd && ![self.currentBackendSetting isEqualToString:@"cgevent"]) {
            [self tryAutoReconnectKernelVkbdOnQueue];
        }
        const uint8_t *kp = (const uint8_t *)nextKeysData.bytes;
        BOOL ok = NO;
        if (self->_useKernelVkbd) {
            uint8_t pkt[12] = {7, 1, capturedMods, kp[0], kp[1], kp[2], kp[3], kp[4], kp[5], 0, 0};
            ok = [self sendFeature7OnQueue:[NSData dataWithBytes:pkt length:sizeof(pkt)]];
        } else if (self->_useIOHID) {
            ok = [self sendReport9IOHIDWithMods:capturedMods keys:kp];
        } else {
            ok = [self sendCGEventWithMods:capturedMods keys:kp count:capturedCount];
        }
        // 3s stuck-key safety watchdog (mirrors OPPO kernel watchdog, in userspace).
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(3.0 * NSEC_PER_SEC)), self->_txQueue, ^{
            BOOL anyDown = (self->_curMods != 0);
            for (int i = 0; i < 6; i++) anyDown = anyDown || (self->_curKeys[i] != 0);
            if (gen == self->_keyGen && anyDown) {
                memset(self->_curKeys, 0, 6);
                self->_curMods = 0;
                const uint8_t zeroKeys[6] = {0, 0, 0, 0, 0, 0};
                NSData *zeroData = [NSData dataWithBytes:zeroKeys length:6];
                if (self->_useKernelVkbd) {
                    uint8_t pkt[12] = {7, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
                    [self sendFeature7OnQueue:[NSData dataWithBytes:pkt length:sizeof(pkt)]];
                } else if (self->_useIOHID) {
                    [self sendReport9IOHIDWithMods:0 keys:(const uint8_t *)zeroData.bytes];
                } else {
                    (void)[self sendCGEventWithMods:0 keys:(const uint8_t *)zeroData.bytes count:0];
                }
            }
        });
        (void)ok;
    });
    return YES;
}

- (BOOL)sendReport9IOHIDWithMods:(uint8_t)mods keys:(const uint8_t *)keys {
    if (!_vkDev) return NO;
    uint8_t report[9] = {1, mods, 0, keys[0], keys[1], keys[2], keys[3], keys[4], keys[5]};
    IOReturn kr = IOHIDUserDeviceHandleReportWithTimeStamp(_vkDev, mach_absolute_time(), report, sizeof(report));
    if (kr != kIOReturnSuccess) {
        NSString *msg = [NSString stringWithFormat:@"IOHIDUserDeviceHandleReport kr=0x%x", kr];
        dispatch_async(dispatch_get_main_queue(), ^{ self.lastStatusMessage = msg; });
        printf("[sheng-kbd] %s\n", msg.UTF8String);
        fflush(stdout);
        return NO;
    }
    return YES;
}

- (BOOL)sendConsumerTap:(uint16_t)usage {
    if (!_started) [self start];
    dispatch_async(_txQueue, ^{
        if (self->_useKernelVkbd) {
            uint8_t pkt[12] = {7, 2, (uint8_t)(usage & 0xff), (uint8_t)(usage >> 8), 0, 0, 0, 0, 0, 0, 0, 0};
            [self sendFeature7OnQueue:[NSData dataWithBytes:pkt length:sizeof(pkt)]];
            return;
        }
        if (self->_useIOHID && self->_vkDev) {
            uint8_t down[3] = {2, (uint8_t)(usage & 0xFF), (uint8_t)(usage >> 8)};
            uint8_t up[3]   = {2, 0, 0};
            IOHIDUserDeviceHandleReportWithTimeStamp(self->_vkDev, mach_absolute_time(), down, sizeof(down));
            usleep(40000);
            IOHIDUserDeviceHandleReportWithTimeStamp(self->_vkDev, mach_absolute_time(), up, sizeof(up));
            return;
        }
        [self postConsumerViaCGEvent:usage];
    });
    return YES;
}

- (BOOL)clearAllKeys {
    _curMods = 0;
    memset(_curKeys, 0, 6);
    ++_keyGen;
    if (!_started) return YES;
    [self clearAllKeysSync];
    return YES;
}

- (void)clearAllKeysSync {
    NSData *zeroData = [NSData dataWithBytes:"\0\0\0\0\0\0" length:6];
    dispatch_async(_txQueue, ^{
        if (self->_useKernelVkbd) {
            uint8_t pkt[12] = {7, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
            [self sendFeature7OnQueue:[NSData dataWithBytes:pkt length:sizeof(pkt)]];
        } else if (self->_useIOHID) {
            [self sendReport9IOHIDWithMods:0 keys:(const uint8_t *)zeroData.bytes];
        } else {
            (void)[self sendCGEventWithMods:0 keys:(const uint8_t *)zeroData.bytes count:0];
        }
    });
}

#pragma mark - CGEvent backend

- (CGEventFlags)cgFlagsForMods:(uint8_t)mods {
    CGEventFlags f = 0;
    if (mods & (0x01 | 0x10)) f |= kCGEventFlagMaskControl;
    if (mods & (0x02 | 0x20)) f |= kCGEventFlagMaskShift;
    if (mods & (0x04 | 0x40)) f |= kCGEventFlagMaskAlternate;
    if (mods & (0x08 | 0x80)) f |= kCGEventFlagMaskCommand;
    return f;
}

static uint16_t shengHIDUsageToMacVK(uint8_t u) {
    static dispatch_once_t once;
    static uint16_t table[256];
    dispatch_once(&once, ^{
        for (int i = 0; i < 256; i++) table[i] = 0xFFFF;
        const uint8_t lettersVK[26] = {0,11,8,2,14,3,5,4,34,38,40,37,46,45,31,35,12,15,1,17,32,9,13,7,16,6}; // a..z
        for (int i = 0; i < 26; i++) table[0x04 + i] = lettersVK[i];
        const uint8_t digitsVK[10] = {18,19,20,21,23,22,26,28,25,29}; // 1..0
        for (int i = 0; i < 10; i++) table[0x1E + i] = digitsVK[i];
        table[0x28] = 36;  table[0x29] = 53;  table[0x2A] = 51;  table[0x2B] = 48;
        table[0x2C] = 49;  table[0x2D] = 27;  table[0x2E] = 24;  table[0x2F] = 33;
        table[0x30] = 30;  table[0x31] = 42;  table[0x32] = 10;  table[0x33] = 41;
        table[0x34] = 39;  table[0x35] = 50;  table[0x36] = 43;  table[0x37] = 47;
        table[0x38] = 44;  table[0x39] = 57;
        const uint8_t fKeysVK[12] = {122,120,99,118,96,97,98,100,101,109,103,111};
        for (int i = 0; i < 12; i++) table[0x3A + i] = fKeysVK[i];
        table[0x46] = 105; table[0x47] = 107; table[0x48] = 113; table[0x49] = 114;
        table[0x4A] = 115; table[0x4B] = 116; table[0x4C] = 117; table[0x4D] = 119;
        table[0x4E] = 121; table[0x4F] = 124; table[0x50] = 123; table[0x51] = 125;
        table[0x52] = 126; table[0x53] = 71;  table[0x54] = 75;  table[0x55] = 67;
        table[0x56] = 78;  table[0x57] = 69;  table[0x58] = 76;
        const uint8_t kpVK[11] = {83,84,85,86,87,88,89,91,92,82,65}; // kp 1..9,0,.
        for (int i = 0; i < 11; i++) table[0x59 + i] = kpVK[i];
        // Left/right modifier keycodes indexed by usage - 0xE0 (8 entries)
        const uint8_t modVK[8] = {59,56,58,55,62,60,61,54};
        for (int i = 0; i < 8; i++) table[0xE0 + i] = modVK[i];
        table[0x65] = 63; // Fn / Globe keyboard usage
    });
    return table[u];
}

static void postKeyEvent(uint16_t vk, bool down, CGEventFlags flags) {
    if (vk == 0xFFFF) return;
    CGEventRef ev = CGEventCreateKeyboardEvent(NULL, (CGKeyCode)vk, down);
    if (!ev) return;
    CGEventSetFlags(ev, flags);
    CGEventPost(kCGHIDEventTap, ev);
    CFRelease(ev);
}

- (BOOL)sendCGEventWithMods:(uint8_t)mods keys:(const uint8_t *)keys count:(uint32_t)count {
    CGEventFlags newFlags = [self cgFlagsForMods:mods];

    // Release removed modifier bits with their own key transitions.
    const uint8_t modBits[8]   = {0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80};
    const uint8_t modUsage[8]  = {0xE0,0xE1,0xE2,0xE3,0xE4,0xE5,0xE6,0xE7};
    for (int i = 0; i < 8; i++) {
        BOOL was = (_cgPrevMods & modBits[i]) != 0;
        BOOL is  = (mods & modBits[i]) != 0;
        uint16_t vk = shengHIDUsageToMacVK(modUsage[i]);
        if (was && !is) {
            CGEventFlags f = [self cgFlagsForMods:_cgPrevMods & ~modBits[i]];
            postKeyEvent(vk, false, f);
        }
    }

    // Release keys no longer in current 6KRO set.
    NSMutableSet<NSNumber *> *nextSet = [NSMutableSet setWithCapacity:count];
    for (uint32_t i = 0; i < count; i++) {
        NSNumber *k = @(keys[i]);
        [nextSet addObject:k];
        if (![_cgPrevKeys containsObject:k]) {
            // Newly pressed: handled below.
        }
    }
    for (NSNumber *k in [_cgPrevKeys copy]) {
        if (![nextSet containsObject:k]) {
            postKeyEvent(shengHIDUsageToMacVK(k.unsignedCharValue), false, newFlags);
        }
    }
    for (uint32_t i = 0; i < count; i++) {
        NSNumber *k = @(keys[i]);
        if (![_cgPrevKeys containsObject:k]) {
            postKeyEvent(shengHIDUsageToMacVK(keys[i]), true, newFlags);
        }
    }

    // Press newly set modifier bits (after key flags so shortcuts see clean modifiers).
    for (int i = 0; i < 8; i++) {
        BOOL was = (_cgPrevMods & modBits[i]) != 0;
        BOOL is  = (mods & modBits[i]) != 0;
        if (is && !was) postKeyEvent(shengHIDUsageToMacVK(modUsage[i]), true, newFlags);
    }

    _cgPrevMods = mods;
    [_cgPrevKeys setSet:nextSet];
    return AXIsProcessTrusted();
}

- (void)postConsumerViaCGEvent:(uint16_t)usage {
    if (usage == 0x029D) {
        // Globe: try Carbon Next Input Source hotkey equivalent via Fn keycode 63.
        postKeyEvent(63, true, 0);
        postKeyEvent(63, false, 0);
        return;
    }
    int keyCode = -1;
    switch (usage) {
        case 0x00E9: keyCode = 0;  break; // NX_KEYTYPE_SOUND_UP
        case 0x00EA: keyCode = 1;  break; // NX_KEYTYPE_SOUND_DOWN
        case 0x00E2: keyCode = 7;  break; // NX_KEYTYPE_MUTE
        case 0x006F: keyCode = 2;  break; // NX_KEYTYPE_BRIGHTNESS_UP
        case 0x0070: keyCode = 3;  break; // NX_KEYTYPE_BRIGHTNESS_DOWN
        default: break;
    }
    if (keyCode < 0) return;
    for (int phase = 0; phase < 2; phase++) {
        int flags = 0xa00 | (phase ? 0xb00 : 0xa00);
        NSEvent *ev = [NSEvent otherEventWithType:NSEventTypeSystemDefined
                                         location:NSZeroPoint
                                    modifierFlags:(NSEventModifierFlags)flags
                                        timestamp:0
                                     windowNumber:0
                                          context:nil
                                          subtype:8
                                            data1:(keyCode << 16) | (phase ? 0x100 : 0xa00)
                                            data2:-1];
        if (ev && ev.CGEvent) CGEventPost(kCGHIDEventTap, ev.CGEvent);
        usleep(20000);
    }
}

#pragma mark - External hardware keyboard detection

// Live device set from IOHIDManager callbacks (the same approach as OPPO's OPDHidBridge.mm).
// The raw IORegistry scan used before counted the sheng cover's persistent HID node forever.
// Matching covers PrimaryUsage 1:6, DeviceUsage 1:6 and the cover's VID/PID 15d9:00a3.
static void shengKbdDeviceMatchedCallback(void *context, IOReturn result, void *sender, IOHIDDeviceRef device) {
    (void)result;
    (void)sender;
    OPDTouchBridge *self = (__bridge OPDTouchBridge *)context;
    if (!self || !device) return;
    [self noteLiveHidDevice:device];
    [self updateExternalKeyboardCount];
}

static void shengKbdDeviceRemovedCallback(void *context, IOReturn result, void *sender, IOHIDDeviceRef device) {
    (void)result;
    (void)sender;
    OPDTouchBridge *self = (__bridge OPDTouchBridge *)context;
    if (!self || !device) return;
    [self forgetLiveHidDevice:device];
    [self updateExternalKeyboardCount];
}

- (void)noteLiveHidDevice:(IOHIDDeviceRef)device {
    if (!device || !_liveHidDevices) return;
    NSValue *key = [NSValue valueWithPointer:(const void *)device];
    if ([_liveHidDevices containsObject:key]) return;
    CFRetain(device);
    [_liveHidDevices addObject:key];
}

- (void)forgetLiveHidDevice:(IOHIDDeviceRef)device {
    if (!device || !_liveHidDevices) return;
    NSValue *key = [NSValue valueWithPointer:(const void *)device];
    if (![_liveHidDevices containsObject:key]) return;
    [_liveHidDevices removeObject:key];
    CFRelease(device);
}

- (void)clearLiveHidDevices {
    NSArray<NSValue *> *all = _liveHidDevices ? [_liveHidDevices allObjects] : @[];
    for (NSValue *v in all) {
        IOHIDDeviceRef dev = (IOHIDDeviceRef)v.pointerValue;
        if (dev) CFRelease(dev);
    }
    [_liveHidDevices removeAllObjects];
}

- (void)startExternalKeyboardMonitor {
    if (_hidMgr) return;
    if (!_liveHidDevices) _liveHidDevices = [NSMutableSet set];
    IOHIDManagerRef mgr = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
    if (!mgr) return;
    NSArray *matches = @[
        @{ @"PrimaryUsagePage": @0x01, @"PrimaryUsage": @0x06 },
        @{ @"DeviceUsagePage": @0x01, @"DeviceUsage": @0x06 },
        @{ @"VendorID": @0x15d9, @"ProductID": @0x00a3 },
    ];
    IOHIDManagerSetDeviceMatchingMultiple(mgr, (__bridge CFArrayRef)matches);
    IOHIDManagerRegisterDeviceMatchingCallback(mgr, shengKbdDeviceMatchedCallback, (__bridge void *)self);
    IOHIDManagerRegisterDeviceRemovalCallback(mgr, shengKbdDeviceRemovedCallback, (__bridge void *)self);
    IOHIDManagerScheduleWithRunLoop(mgr, CFRunLoopGetMain(), kCFRunLoopDefaultMode);
    IOReturn kr = IOHIDManagerOpen(mgr, kIOHIDOptionsTypeNone);
    if (kr != kIOReturnSuccess) {
        printf("[sheng-kbd] IOHIDManagerOpen failed kr=0x%x (will use IOHIDInterface fallback)\n", kr);
        fflush(stdout);
        IOHIDManagerUnscheduleFromRunLoop(mgr, CFRunLoopGetMain(), kCFRunLoopDefaultMode);
        CFRelease(mgr);
        [self updateExternalKeyboardCount];
        return;
    }
    _hidMgr = mgr;
    // Seed the tracked set with devices already present (callbacks only fire on later changes).
    CFSetRef set = IOHIDManagerCopyDevices(mgr);
    if (set) {
        CFIndex n = CFSetGetCount(set);
        const void **vals = (const void **)calloc((size_t)MAX(n, 1), sizeof(void *));
        if (vals) {
            CFSetGetValues(set, vals);
            for (CFIndex i = 0; i < n; i++) [self noteLiveHidDevice:(IOHIDDeviceRef)vals[i]];
            free(vals);
        }
        CFRelease(set);
    }
    [self updateExternalKeyboardCount];
}

- (void)stopExternalKeyboardMonitor {
    if (_hidMgr) {
        IOHIDManagerUnscheduleFromRunLoop(_hidMgr, CFRunLoopGetMain(), kCFRunLoopDefaultMode);
        IOHIDManagerClose(_hidMgr, kIOHIDOptionsTypeNone);
        CFRelease(_hidMgr);
        _hidMgr = NULL;
    }
    [self clearLiveHidDevices];
    _extKbdCount = 0;
    _hasExternalHardwareKeyboard = NO;
}

static int regIntProp(io_service_t service, const char *key) {
    int val = -1;
    CFStringRef k = CFStringCreateWithCStringNoCopy(NULL, key, kCFStringEncodingUTF8, kCFAllocatorNull);
    CFTypeRef ref = IORegistryEntryCreateCFProperty(service, k, kCFAllocatorDefault, 0);
    if (ref) {
        if (CFGetTypeID(ref) == CFNumberGetTypeID()) {
            CFNumberGetValue((CFNumberRef)ref, kCFNumberIntType, &val);
        }
        CFRelease(ref);
    }
    return val;
}

static BOOL shengServiceClassIs(io_service_t service, NSString *name) {
    if (!service) return NO;
    CFTypeRef clsRef = IOObjectCopyClass(service);
    BOOL ok = NO;
    if (clsRef) {
        NSString *cls = CFBridgingRelease(clsRef);
        ok = [cls isEqualToString:name];
    }
    return ok;
}

static int shengHIDIntProp(IOHIDDeviceRef dev, CFStringRef key, int fallback) {
    CFTypeRef ref = IOHIDDeviceGetProperty(dev, key);
    if (ref && CFGetTypeID(ref) == CFNumberGetTypeID()) {
        int val = fallback;
        CFNumberGetValue((CFNumberRef)ref, kCFNumberIntType, &val);
        return val;
    }
    return fallback;
}

static BOOL shengHIDBoolProp(IOHIDDeviceRef dev, CFStringRef key) {
    CFTypeRef ref = IOHIDDeviceGetProperty(dev, key);
    return ref && CFGetTypeID(ref) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)ref);
}

static NSString *shengHIDStringProp(IOHIDDeviceRef dev, CFStringRef key) {
    CFTypeRef ref = IOHIDDeviceGetProperty(dev, key);
    if (ref && CFGetTypeID(ref) == CFStringGetTypeID()) return (__bridge NSString *)ref;
    return nil;
}

// Our own HID devices: ShengVkbdDevice keyboard (0627:0001) and control (27c6:9969), NativeHidInput and
// ShengAlsHidService must never count as an external physical keyboard.
static BOOL shengExcludedHIDDevice(IOHIDDeviceRef dev) {
    int vid = shengHIDIntProp(dev, CFSTR("VendorID"), 0);
    int pid = shengHIDIntProp(dev, CFSTR("ProductID"), 0);
    if ((vid == 0x0627 && pid == 0x0001) || (vid == 0x27c6 && pid == 0x9969)) return YES;
    if (shengHIDBoolProp(dev, CFSTR("ShengVkbdKbd")) || shengHIDBoolProp(dev, CFSTR("ShengVkbdCtrl"))) return YES;
    NSString *product = shengHIDStringProp(dev, CFSTR("Product"));
    if ([product isEqualToString:@"Sheng Virtual Keyboard"] || [product isEqualToString:@"Sheng Keyboard Control"]) return YES;
    io_service_t svc = IOHIDDeviceGetService(dev);
    if (svc) {
        if (shengServiceClassIs(svc, @"NativeHidInput") ||
            shengServiceClassIs(svc, @"ShengAlsHidService") ||
            shengServiceClassIs(svc, @"ShengVkbdDevice")) return YES;
    }
    return NO;
}

// The sheng cover driver keeps its ShengKeyboardCover HID device registered across detach by design
// (WindowServer never sees churn), so the live HID node alone cannot tell attached from detached.
// KeyboardCover.cpp publishes ShengCoverAttached on the cover device from the driver's link state.
static BOOL shengCoverAttached(IOHIDDeviceRef dev) {
    io_service_t svc = IOHIDDeviceGetService(dev);
    if (!svc) return NO;
    CFTypeRef ref = IORegistryEntryCreateCFProperty(svc, CFSTR("ShengCoverAttached"), kCFAllocatorDefault, 0);
    if (!ref) return YES; // older kernel without the property: keep the previous default
    BOOL attached = (CFGetTypeID(ref) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)ref));
    CFRelease(ref);
    return attached;
}

static BOOL shengUsagePairsHaveKeyboard(IOHIDDeviceRef dev) {
    CFTypeRef pairs = IOHIDDeviceGetProperty(dev, CFSTR("DeviceUsagePairs"));
    if (!pairs || CFGetTypeID(pairs) != CFArrayGetTypeID()) return NO;
    CFArrayRef arr = (CFArrayRef)pairs;
    CFIndex n = CFArrayGetCount(arr);
    for (CFIndex i = 0; i < n; i++) {
        CFTypeRef d = CFArrayGetValueAtIndex(arr, i);
        if (!d || CFGetTypeID(d) != CFDictionaryGetTypeID()) continue;
        CFDictionaryRef dict = (CFDictionaryRef)d;
        CFTypeRef page = CFDictionaryGetValue(dict, CFSTR("DeviceUsagePage"));
        CFTypeRef usage = CFDictionaryGetValue(dict, CFSTR("DeviceUsage"));
        int p = -1, u = -1;
        if (page && CFGetTypeID(page) == CFNumberGetTypeID()) CFNumberGetValue((CFNumberRef)page, kCFNumberIntType, &p);
        if (usage && CFGetTypeID(usage) == CFNumberGetTypeID()) CFNumberGetValue((CFNumberRef)usage, kCFNumberIntType, &u);
        if (p == 0x01 && u == 0x06) return YES;
    }
    return NO;
}

static BOOL shengIsExternalKeyboardDevice(IOHIDDeviceRef dev) {
    if (!dev || shengExcludedHIDDevice(dev)) return NO;
    int vid = shengHIDIntProp(dev, CFSTR("VendorID"), 0);
    int pid = shengHIDIntProp(dev, CFSTR("ProductID"), 0);
    if (vid == 0x15d9 && pid == 0x00a3) return shengCoverAttached(dev);
    int page = shengHIDIntProp(dev, CFSTR("PrimaryUsagePage"), -1);
    int usage = shengHIDIntProp(dev, CFSTR("PrimaryUsage"), -1);
    if (page == 0x01 && usage == 0x06) return YES;
    return shengUsagePairsHaveKeyboard(dev);
}

// Fallback when IOHIDManager cannot open: IOHIDInterface entries with PrimaryUsage 1:6 whose owning
// provider is an IOHIDDevice, using the same exclusions and cover-attached check.
static int shengCountKeyboardInterfacesFallback(void) {
    io_iterator_t it = IO_OBJECT_NULL;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOHIDInterface"), &it) != KERN_SUCCESS ||
        it == IO_OBJECT_NULL) return 0;
    NSMutableSet<NSNumber *> *seen = [NSMutableSet set];
    int count = 0;
    io_service_t iface;
    while ((iface = IOIteratorNext(it)) != IO_OBJECT_NULL) {
        int page = regIntProp(iface, "PrimaryUsagePage");
        int usage = regIntProp(iface, "PrimaryUsage");
        io_service_t entry = iface;
        IOObjectRetain(entry);
        io_service_t device = IO_OBJECT_NULL;
        if (page == 0x01 && usage == 0x06) {
            for (int depth = 0; depth < 6 && entry != IO_OBJECT_NULL; depth++) {
                if (shengServiceClassIs(entry, @"IOHIDDevice")) { device = entry; break; }
                io_registry_entry_t parent = IO_OBJECT_NULL;
                if (IORegistryEntryGetParentEntry(entry, kIOServicePlane, &parent) != KERN_SUCCESS) break;
                IOObjectRelease(entry);
                entry = parent;
            }
        }
        if (device != IO_OBJECT_NULL) {
            uint64_t regID = 0;
            IORegistryEntryGetRegistryEntryID(device, &regID);
            NSNumber *key = @(regID);
            if (![seen containsObject:key]) {
                IOHIDDeviceRef dev = IOHIDDeviceCreate(kCFAllocatorDefault, device);
                if (dev) {
                    if (shengIsExternalKeyboardDevice(dev)) { [seen addObject:key]; count++; }
                    CFRelease(dev);
                }
            }
        }
        if (entry != IO_OBJECT_NULL) IOObjectRelease(entry);
        IOObjectRelease(iface);
    }
    IOObjectRelease(it);
    return count;
}

- (void)updateExternalKeyboardCount {
    int count = 0;
    if (_hidMgr && _liveHidDevices) {
        NSArray<NSValue *> *devices = [_liveHidDevices allObjects];
        for (NSValue *v in devices) {
            IOHIDDeviceRef dev = (IOHIDDeviceRef)v.pointerValue;
            if (shengIsExternalKeyboardDevice(dev)) count++;
        }
    } else {
        count = shengCountKeyboardInterfacesFallback();
    }
    _extKbdCount = count;
    BOOL ext = (count > 0);
    BOOL changed = (ext != _hasExternalHardwareKeyboard);
    _hasExternalHardwareKeyboard = ext;
    if (changed && self.onExternalKeyboardChanged) {
        self.onExternalKeyboardChanged(ext);
    }
}

#pragma mark - DirectRect stubs (not needed in Route A)

- (BOOL)setDirectTouchRectX0:(uint16_t)x0 y0:(uint16_t)y0 x1:(uint16_t)x1 y1:(uint16_t)y1 flags:(uint8_t)flags { return YES; }
- (BOOL)syncLogicalPanelFrame:(NSRect)panelFrame inScreenFrame:(NSRect)screenFrame rotationDeg:(int32_t)rotationDeg { return YES; }
- (BOOL)syncSecondaryLogicalPanelFrame:(NSRect)panelFrame inScreenFrame:(NSRect)screenFrame rotationDeg:(int32_t)rotationDeg { return YES; }
- (BOOL)clearDirectTouchRect { return YES; }

@end
