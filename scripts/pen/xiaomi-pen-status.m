// SPDX-License-Identifier: GPL-2.0-only
// Native macOS adaptation of ianchb/xiaomi-pen-status
// fcf349109d2e69aedf7170479cc38b102ba1d4c0. See README.md and licenses/.
// Modified 2026-11-28: IOKit power snapshots, native BLE discovery/pairing and AppKit UI.
#import <AppKit/AppKit.h>
#import <CoreBluetooth/CoreBluetooth.h>
#import <IOKit/IOKitLib.h>
#import <IOKit/IOMessage.h>
#import <mach/mach_time.h>
#import <objc/runtime.h>
#include <dlfcn.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include "PenConnectionPolicy.h"
#include "PenDockPolicy.h"
#include "PenBatteryPolicy.h"
#import "PenDockCapsule.h"
#include "../../drivers/ShengHidInput/PenMotionSettings.h"
#ifdef SHENG_PEN_LIVE_ACTIVITY
extern bool sheng_pen_live_activity_show(bool docked, int32_t battery);
extern void sheng_pen_live_activity_update_battery(int32_t battery);
extern void sheng_pen_live_activity_dismiss(void);
#endif

// Weak-linked IOPowerSources accessory publication (referenced from
// Allenwdk/NativeFocusPenPro/UkePenRadio.m). Fails silently if unprivileged.
typedef struct OpaqueIOPSPowerSourceID *IOPSPowerSourceID;
extern IOReturn IOPSCreatePowerSource(IOPSPowerSourceID *source) __attribute__((weak_import));
extern IOReturn IOPSSetPowerSourceDetails(IOPSPowerSourceID source, CFDictionaryRef details) __attribute__((weak_import));
extern IOReturn IOPSReleasePowerSource(IOPSPowerSourceID source) __attribute__((weak_import));

// CBCentralManagerConnectionLatencyToString names -8 Low-Fixed
// (referenced from Allenwdk/NativeFocusPenPro/UkePenRadio.m).
static const NSInteger kShengPenConnectionLatencyLowFixed = -8;
static NSString *const kShengPenBatteryServiceUUID = @"180F";
static NSString *const kShengPenBatteryLevelUUID = @"2A19";

// These native selectors are private and version-sensitive. Validate their ABI before use.
// Pairing and key storage stay inside Apple's bluetoothd; no parallel HCI/SMP stack.
@protocol NativePenPairing
- (BOOL)isPeerPaired:(id)peer;
- (void)pairPeer:(id)peer;
- (void)respondToPairingRequest:(id)peer type:(NSInteger)type accept:(BOOL)accept data:(id)data;
- (void)setDelegate:(id)delegate;
@end
@interface CBCentralManager (ShengPenNative)
- (id)sharedPairingAgent;
- (id)retrieveAddressForPeripheral:(CBPeripheral *)peripheral;
- (void)setDesiredConnectionLatency:(NSInteger)latency forPeripheral:(CBPeripheral *)peripheral;
@end
@protocol NativePenBluetooth
+ (id)sharedInstance;
- (id)deviceFromAddressString:(NSString *)address;
- (void)connectDevice:(id)device;
- (BOOL)paired;
- (BOOL)connected;
@end

static volatile sig_atomic_t stopping;
static void stopSignal(int signalNumber) { (void)signalNumber; stopping = 1; }
static uint64_t nowMs(void) {
    static mach_timebase_info_data_t tb;
    if (!tb.denom) mach_timebase_info(&tb);
    const uint64_t ticks = mach_absolute_time();
    // Quotient/remainder avoids overflowing ticks * numer on a long-running system.
    return (ticks / tb.denom * tb.numer + ticks % tb.denom * tb.numer / tb.denom) / 1000000;
}
static NSDictionary *powerSnapshot(void) {
    io_iterator_t iterator = IO_OBJECT_NULL;
    NSDictionary *result = nil;
    unsigned count = 0;
    const char *const classes[] = { "AppleSmartBattery", "ShengBattery" };
    for (unsigned c = 0; c < 2 && count == 0; ++c) {
        if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching(classes[c]), &iterator)) continue;
        io_service_t service;
        while ((service = IOIteratorNext(iterator))) {
            CFTypeRef raw = IORegistryEntryCreateCFProperty(service, CFSTR("ShengPenState"), kCFAllocatorDefault, 0);
            IOObjectRelease(service);
            if (raw) {
                id value = CFBridgingRelease(raw);
                if ([value isKindOfClass:[NSDictionary class]]) { result = value; ++count; }
            }
        }
        IOObjectRelease(iterator);
        iterator = IO_OBJECT_NULL;
    }
    return count == 1 ? result : @{}; // Do not merge different power sources into one identity.
}
static uint64_t number(NSDictionary *dict, NSString *key) {
    id value = dict[key];
    return [value isKindOfClass:[NSNumber class]] ? [value unsignedLongLongValue] : 0;
}
static NSDictionary *validatedPressureSnapshot(id raw,uint64_t now) {
    if(![raw isKindOfClass:[NSDictionary class]]) return @{};
    NSDictionary *d=raw;
    for(NSString *key in @[@"version",@"running",@"sampled_ms",@"last_report_ms",@"reports",@"pressure",@"buttons",@"devices",@"input_result",@"bridge_error"])
        if(![d[key] isKindOfClass:[NSNumber class]]) return @{};
    uint64_t sample=number(d,@"sampled_ms");
    if(number(d,@"version")!=1 || now<sample || now-sample>5000 || number(d,@"pressure")>8191 ||
        number(d,@"buttons")>7 || number(d,@"running")>1 || number(d,@"last_report_ms")>sample) return @{};
    if(d[@"input_access"] && (![d[@"input_access"] isKindOfClass:[NSNumber class]] || number(d,@"input_access")>2))return @{};
    if(d[@"keymap_options"] && (![d[@"keymap_options"] isKindOfClass:[NSNumber class]] ||
        (number(d,@"keymap_options") && !pen_motion_valid((unsigned)number(d,@"keymap_options"))) || number(d,@"keymap_options")>1073741823u))return @{};
    if(d[@"keymap_error"] && (![d[@"keymap_error"] isKindOfClass:[NSNumber class]] || number(d,@"keymap_error")>4096))return @{};
    return d;
}
static NSDictionary *pressureSnapshot(void) {
    NSString *path=@"/private/var/run/unixnu-focus-pen/status.json";
    NSDictionary *attributes=[[NSFileManager defaultManager] attributesOfItemAtPath:path error:NULL];
    if(!attributes || [attributes fileSize]>2048) return @{};
    NSData *data=[NSData dataWithContentsOfFile:path];
    id raw=data?[NSJSONSerialization JSONObjectWithData:data options:0 error:NULL]:nil;
    return validatedPressureSnapshot(raw,nowMs());
}
static NSTextField *panelLabel(NSString *text, CGFloat size, BOOL bold) {
    NSTextField *label=[NSTextField wrappingLabelWithString:text];
    label.font=bold?[NSFont systemFontOfSize:size weight:NSFontWeightSemibold]:[NSFont systemFontOfSize:size];
    label.preferredMaxLayoutWidth=540;
    return label;
}
static void panelText(NSTextField *field,NSString *value) {
    if(field && ![field.stringValue isEqual:value])field.stringValue=value;
}
static NSStackView *panelStack(NSArray<NSView *> *views) {
    NSStackView *stack=[NSStackView stackViewWithViews:views];
    stack.orientation=NSUserInterfaceLayoutOrientationVertical;stack.alignment=NSLayoutAttributeLeading;
    stack.spacing=14;stack.edgeInsets=NSEdgeInsetsMake(22,22,22,22);
    return stack;
}
static PenConnectionInput connectionInput(NSDictionary *d) {
    PenConnectionInput in = {0};
    const uint32_t required = 3u;
    NSArray *keys = @[@"Version", @"ValidMask", @"PenMacLow", @"PenMacHigh", @"SampleTimeMs", @"Sequence"];
    in.valid = number(d, @"Version") == 1 && (number(d, @"ValidMask") & required) == required;
    for (NSString *key in keys) in.valid &= [d[key] isKindOfClass:[NSNumber class]];
    in.address = ((number(d, @"PenMacHigh") & 0xffff) << 32) | (number(d, @"PenMacLow") & 0xffffffff);
    const uint32_t placement = (1u << 5) | (1u << 6) | (1u << 8);
    in.docked = (number(d, @"ValidMask") & placement) == placement &&
        [d[@"Hall3"] isKindOfClass:[NSNumber class]] && [d[@"Hall4"] isKindOfClass:[NSNumber class]] &&
        [d[@"PlaceError"] isKindOfClass:[NSNumber class]] && number(d, @"Hall3") <= 1 && number(d, @"Hall4") <= 1 &&
        (number(d, @"Hall3") == 0 || number(d, @"Hall4") == 0) && number(d, @"PlaceError") == 0;
    in.sampled_ms = number(d, @"SampleTimeMs"); in.sequence = (uint32_t)number(d, @"Sequence");
    return in;
}
static PenDockInput dockNoticeInput(NSDictionary *d,uint64_t now) {
    PenDockInput in={0};const unsigned mask=(1u<<5)|(1u<<6);
    for(NSString *key in @[@"Version",@"ValidMask",@"Sequence",@"SampleTimeMs",@"Hall3",@"Hall4"])
        if(![d[key] isKindOfClass:[NSNumber class]])return in;
    in.valid=number(d,@"Version")==1 && (number(d,@"ValidMask")&mask)==mask && number(d,@"Hall3")<=1 && number(d,@"Hall4")<=1;
    in.sampled_ms=number(d,@"SampleTimeMs");in.sequence=(uint32_t)number(d,@"Sequence");
    in.valid &= now>=in.sampled_ms && now-in.sampled_ms<=5000;
    in.docked=number(d,@"Hall3")==0 || number(d,@"Hall4")==0;return in;
}
static NSNumber *dockNoticeBattery(NSDictionary *d,uint64_t now) {
    if(number(d,@"Version")!=1 || !(number(d,@"ValidMask")&(1u<<4)) ||
        ![d[@"Soc"] isKindOfClass:[NSNumber class]] || number(d,@"Soc")>100 ||
        ![d[@"SampleTimeMs"] isKindOfClass:[NSNumber class]] || now<number(d,@"SampleTimeMs") || now-number(d,@"SampleTimeMs")>5000)return nil;
    return @((unsigned)number(d,@"Soc"));
}
static NSString *addressText(uint64_t address) {
    return [NSString stringWithFormat:@"%02X:%02X:%02X:%02X:%02X:%02X",
        (unsigned)(address >> 40) & 255, (unsigned)(address >> 32) & 255, (unsigned)(address >> 24) & 255,
        (unsigned)(address >> 16) & 255, (unsigned)(address >> 8) & 255, (unsigned)address & 255];
}
static NSString *normalizedAddress(id value) {
    if ([value isKindOfClass:[NSData class]]) {
        // CoreBluetooth returns six address octets in display/network order.
        // Do not guess reversed order or reinterpret arbitrary data as text.
        NSData *data = value;
        if (data.length != 6) return nil;
        const uint8_t *bytes = data.bytes;
        uint64_t address = 0;
        for (unsigned i = 0; i < 6; ++i) address = (address << 8) | bytes[i];
        return addressText(address);
    }
    if (![value isKindOfClass:[NSString class]]) return nil;
    // 26C5035r's device cache uses "Public XX:XX:XX:XX:XX:XX".
    // PMIC supplies this pen's public identity; do not equate a typed random address.
    if ([value hasPrefix:@"Public "]) value = [value substringFromIndex:7];
    NSString *s = [[value stringByReplacingOccurrencesOfString:@"-" withString:@":"] uppercaseString];
    if (s.length != 17) return nil;
    const char *text = s.UTF8String;
    for (unsigned i = 0; i < 17; ++i) {
        if (i % 3 == 2 ? text[i] != ':' : !((text[i] >= '0' && text[i] <= '9') || (text[i] >= 'A' && text[i] <= 'F'))) return nil;
    }
    return s;
}
static BOOL checkMethod(Class cls, const char *name, const char *result, const char *argument) {
    Method m = class_getInstanceMethod(cls, sel_registerName(name));
    if (!m) return NO;
    NSMethodSignature *s = [NSMethodSignature signatureWithObjCTypes:method_getTypeEncoding(m)];
    if (strcmp(s.methodReturnType, result) || s.numberOfArguments != (argument ? 3u : 2u)) return NO;
    return !argument || !strcmp([s getArgumentTypeAtIndex:2], argument);
}
static BOOL isXiaomiStylusDict(NSDictionary *d) {
    NSInteger vid = number(d, @"VendorID"), pid = number(d, @"ProductID");
    if (vid == 0x22 && pid == 0x4d80) return YES;
    if (vid == 0x22) return YES;
    if (vid == 0x038f || vid == 0x2717) {
        NSString *prod = [d[@"Product"] isKindOfClass:NSString.class] ? [d[@"Product"] lowercaseString] : @"";
        if ([prod containsString:@"pen"] || [prod containsString:@"stylus"]) return YES;
    }
    return NO;
}
static BOOL isBleTransportName(NSString *transport) {
    return [transport isEqual:@"Bluetooth"] || [transport isEqual:@"Bluetooth Low Energy"] ||
           [transport isEqual:@"BluetoothLowEnergy"];
}
static BOOL penHidAttached(uint64_t address) {
    if (!address) return NO;
    io_iterator_t iterator = IO_OBJECT_NULL;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOHIDUserDevice"), &iterator)) return NO;
    BOOL found = NO;
    NSString *target = addressText(address);
    io_service_t service;
    while ((service = IOIteratorNext(iterator))) {
        NSString *transport=CFBridgingRelease(IORegistryEntryCreateCFProperty(service,CFSTR("Transport"),NULL,0));
        id identity=CFBridgingRelease(IORegistryEntryCreateCFProperty(service,CFSTR("DeviceAddress"),NULL,0));
        if(isBleTransportName(transport) && [normalizedAddress(identity) isEqual:target])found=YES;
        IOObjectRelease(service);
    }
    IOObjectRelease(iterator);
    return found;
}
static NSString *uniquePairedPenHid(id<NativePenBluetooth> bluetooth) {
    io_iterator_t iterator = IO_OBJECT_NULL;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOHIDUserDevice"), &iterator)) return nil;
    NSMutableSet *addresses = [NSMutableSet set];
    io_service_t service;
    while ((service = IOIteratorNext(iterator))) {
        CFMutableDictionaryRef raw = NULL;
        if (!IORegistryEntryCreateCFProperties(service, &raw, kCFAllocatorDefault, 0)) {
            NSDictionary *d = CFBridgingRelease(raw);
            NSString *address = normalizedAddress(d[@"DeviceAddress"]);
            NSString *transport = d[@"Transport"];
            if (address && isXiaomiStylusDict(d) && isBleTransportName(transport)) {
                id<NativePenBluetooth> device = [bluetooth deviceFromAddressString:address];
                if (device && [device paired]) [addresses addObject:address];
            }
        }
        IOObjectRelease(service);
    }
    IOObjectRelease(iterator);
    return addresses.count == 1 ? addresses.anyObject : nil;
}
static BOOL lowLatencyMethodCompatible(Class cls) {
    Method m = class_getInstanceMethod(cls, @selector(setDesiredConnectionLatency:forPeripheral:));
    if (!m) return NO;
    NSMethodSignature *s = [NSMethodSignature signatureWithObjCTypes:method_getTypeEncoding(m)];
    return !strcmp(s.methodReturnType, "v") && s.numberOfArguments == 4 &&
           !strcmp([s getArgumentTypeAtIndex:2], "q") && !strcmp([s getArgumentTypeAtIndex:3], "@");
}
static PenBatteryState resolvedBattery(NSDictionary *snapshot, BOOL docked, BOOL fresh,
                                       BOOL bleConnected, NSInteger blePercent) {
    const uint32_t validMask = fresh ? (uint32_t)number(snapshot, @"ValidMask") : 0u;
    const BOOL pmicSocValid = fresh && (validMask & (1u << 4)) &&
        [snapshot[@"Soc"] isKindOfClass:[NSNumber class]] && number(snapshot, @"Soc") <= 100;
    const uint32_t txIout = [snapshot[@"TxIout"] isKindOfClass:[NSNumber class]] ? (uint32_t)number(snapshot, @"TxIout") : 0u;
    const uint32_t txState = [snapshot[@"TxState"] isKindOfClass:[NSNumber class]] ? (uint32_t)number(snapshot, @"TxState") : 0u;
    const int pmicCharging = pen_battery_pmic_charging(docked ? 1 : 0, validMask, txIout, txState);
    return pen_battery_resolve(docked ? 1 : 0, pmicSocValid ? 1 : 0,
                               pmicSocValid ? (unsigned)number(snapshot, @"Soc") : 0u,
                               pmicCharging, bleConnected ? 1 : 0, (int)blePercent);
}
static NSDictionary *accessoryPowerDetails(NSString *peerId, PenBatteryState bat) {
    if (!bat.has_percent || !peerId.length) return nil;
    NSMutableDictionary *details = [@{
        @"Type": @"Accessory Source",
        @"Transport Type": @"Bluetooth Low Energy",
        @"Name": @"Xiaomi Focus Pen",
        @"Accessory Category": @"Pencil",
        @"Accessory Identifier": peerId,
        @"Is Present": @YES,
        @"Current Capacity": @(bat.percent),
        @"Max Capacity": @100,
        @"Power Source State": bat.charging == 1 ? @"AC Power" : @"Battery Power",
    } mutableCopy];
    if (bat.charging >= 0) details[@"Is Charging"] = @(bat.charging == 1);
    return details;
}
static BOOL pairingResponseCompatible(Class cls) {
    Method method = class_getInstanceMethod(cls, @selector(respondToPairingRequest:type:accept:data:));
    if (!method) return NO;
    NSMethodSignature *s = [NSMethodSignature signatureWithObjCTypes:method_getTypeEncoding(method)];
    const char *arguments[] = {"@", "q", "B", "@"};
    if (strcmp(s.methodReturnType, "v") || s.numberOfArguments != 6) return NO;
    for (unsigned i = 0; i < 4; ++i)
        if (strcmp([s getArgumentTypeAtIndex:i + 2], arguments[i])) return NO;
    return YES;
}
static BOOL pairingIdentityAuthorized(PenConnectionPolicy p, PenConnectionInput in, uint64_t address, uint64_t now) {
    return in.valid && in.docked && address && address != 0xffffffffffffULL && in.address == address &&
        now >= in.sampled_ms && now - in.sampled_ms <= 5000 &&
        p.has_identity && p.address == address && p.stable >= 2 && p.deadline_ms > now;
}
static BOOL pairingDelegateCompatible(void) {
    Protocol *p = objc_getProtocol("CBPairingAgentDelegate");
    if (!p) return NO;
    const char *names[] = {"pairingAgent:peerDidCompletePairing:", "pairingAgent:peerDidFailToCompletePairing:error:",
        "pairingAgent:peerDidRequestPairing:type:passkey:"};
    const char *types[] = {"v32@0:8@16@24", "v40@0:8@16@24@32", "v48@0:8@16@24q32@40"};
    for (unsigned i = 0; i < 3; ++i) {
        struct objc_method_description d = protocol_getMethodDescription(p, sel_registerName(names[i]), NO, YES);
        if (!d.types) d = protocol_getMethodDescription(p, sel_registerName(names[i]), YES, YES);
        if (!d.types || strcmp(d.types, types[i])) return NO;
    }
    return YES;
}
static Class nativeBluetoothClass(void) {
    static void *framework;
    if (!framework) framework = dlopen("/System/Library/PrivateFrameworks/BluetoothManager.framework/BluetoothManager", RTLD_NOW | RTLD_LOCAL);
    if (!framework) return Nil;
    Class manager = NSClassFromString(@"BluetoothManager"), device = NSClassFromString(@"BluetoothDevice");
    Class pairing = NSClassFromString(@"CBPairingAgent"), central = [CBCentralManager class];
    if (!manager || !device || !pairing || !pairingDelegateCompatible() ||
        !checkMethod(object_getClass(manager), "sharedInstance", "@", NULL) ||
        !checkMethod(manager, "deviceFromAddressString:", "@", "@") ||
        !checkMethod(manager, "connectDevice:", "v", "@") ||
        !checkMethod(device, "paired", "B", NULL) || !checkMethod(device, "connected", "B", NULL) ||
        !checkMethod(central, "sharedPairingAgent", "@", NULL) ||
        !checkMethod(central, "retrieveAddressForPeripheral:", "@", "@") ||
        !checkMethod(pairing, "isPeerPaired:", "B", "@") ||
        !checkMethod(pairing, "pairPeer:", "v", "@") || !checkMethod(pairing, "setDelegate:", "v", "@")) return Nil;
    return manager;
}
// One user-session auto connector, shared by menu and headless modes. The OS removes the lock on exit.
static int instanceLock(void) {
    char directory[4096];
    size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, directory, sizeof directory);
    if (!n || n > sizeof directory) return -1;
    NSString *path = [[NSString stringWithUTF8String:directory] stringByAppendingPathComponent:@"org.unixnu.xiaomi-pen-status.lock"];
    int fd = open(path.fileSystemRepresentation, O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
    struct stat st;
    if (fd < 0) return -1;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || flock(fd, LOCK_EX | LOCK_NB)) {
        close(fd); return -1;
    }
    return fd;
}

@interface PenStatus : NSObject <NSApplicationDelegate, CBCentralManagerDelegate, CBPeripheralDelegate> {
    PenConnectionPolicy policy;
    CBCentralManager *central;
    id<NativePenPairing> pairing;
    id<NativePenBluetooth> bluetooth;
    CBPeripheral *target;
    uint64_t targetAddress;
    BOOL automatic, ownsConnection, pairingPending, manualPairing, profileRequested, pairingConsentSent, identityPaired;
    unsigned discoveries, rejectedAddresses, matchingDiscoveries;
    BOOL discoverySummaryLogged;
    unsigned lowLatencyRequests;
    BOOL slowPenConnection;
    NSUInteger penLinkGeneration;
    double lastBleIntervalMs;
    NSInteger lastBleLatency;
    CBCharacteristic *bleBatteryChar;
    NSInteger bleBatteryPercent;
    uint64_t nextBleBatteryReadMs;
    BOOL bleBatteryServiceDiscovered;
    IOPSPowerSourceID accessoryPowerSource;
    NSInteger publishedPowerPercent, publishedPowerCharging;
    NSString *publishedPowerPeer;
    BOOL powerPublishFailed, disablePowerSourcePublish;
    NSString *lastState, *failure;
    NSStatusItem *item;
    NSMenuItem *stateRow, *batteryRow, *placementRow;
    NSWindow *controlWindow;
    NSTextField *connectionDetail,*serviceDetail,*batteryDetail,*placementDetail,*pressureValue,*buttonDetail;
    NSProgressIndicator *pressureBar;
    NSSlider *scrollSpeed;
    NSPopUpButton *stabilization,*scrollDirection,*keyActionA,*keyActionB,*keyActionFocus;
    NSTextField *speedInput;
    uint64_t nextPollMs,nextPowerNotifySetupMs;
    PenDockPolicy dockPolicy;
    PenDockCapsule *dockCapsule;
    BOOL pairingToastActive;
    IONotificationPortRef powerNotifyPort;
    io_object_t powerInterest;
    BOOL powerNotifyActive;
    NSTextField *motionDetail,*speedDetail;
    NSTabView *controlTabs;
    NSArray<NSButton *> *tabButtons;
    BOOL displayAsleep;
}
- (instancetype)initAutomatic:(BOOL)enabled menu:(BOOL)menu;
- (void)tick;
- (NSDictionary *)currentPowerSnapshot;
- (BOOL)hasPenHid:(uint64_t)address;
- (void)cleanup;
- (void)handleDisplaySleep:(NSNotification *)note;
- (void)handleDisplayWake:(NSNotification *)note;
- (BOOL)isTargetPeer:(id)peer;
- (void)showSettings:(id)sender;
- (void)makeSettingsWindow;
- (void)recoverConnectionFailure:(NSError *)error;
- (void)powerStateChanged;
- (void)ensurePowerNotifications;
- (void)handleDockSnapshot:(NSDictionary *)snapshot now:(uint64_t)now;
- (void)resetPenLinkTuning;
- (void)requestPenLowLatency;
- (void)startPenGattServices;
- (void)publishAccessoryPower:(PenBatteryState)bat peerId:(NSString *)peerId;
- (void)centralManager:(CBCentralManager *)manager didUpdateConnectionParameters:(CBPeripheral *)peripheral
              interval:(NSNumber *)interval latency:(NSNumber *)latency supervisionTimeout:(NSNumber *)timeout;
@end
static void powerInterestChanged(void *context,io_service_t service,natural_t message,void *argument) {
    (void)service;(void)argument;
    if(message==kIOMessageServicePropertyChange)[(__bridge PenStatus *)context powerStateChanged];
}
@implementation PenStatus
- (instancetype)init {
    if ((self = [super init])) {
        bleBatteryPercent = -1;
        publishedPowerPercent = -1;
        publishedPowerCharging = -2;
    }
    return self;
}
- (instancetype)initAutomatic:(BOOL)enabled menu:(BOOL)menu {
    if ((self = [self init])) {
        automatic = enabled;
        [[NSUserDefaults standardUserDefaults] registerDefaults:@{@"ShowDockNotice":@YES}];
        // Observation mode never creates a Bluetooth client or requests permissions.
        Class cls = enabled ? nativeBluetoothClass() : Nil;
        if (cls) {
            bluetooth = [(id<NativePenBluetooth>)cls sharedInstance];
            NSString *saved = normalizedAddress([[NSUserDefaults standardUserDefaults] stringForKey:@"PairedPenAddress"]);
            // Upgrade from versions without a saved identity: adopt only one
            // already-paired physical M80p HID, never a discovery/name match.
            if (!saved) saved = uniquePairedPenHid(bluetooth);
            if (saved) {
                unsigned a[6];
                if (sscanf(saved.UTF8String, "%x:%x:%x:%x:%x:%x", a,a+1,a+2,a+3,a+4,a+5) == 6) {
                    uint64_t address = 0;
                    for (unsigned i = 0; i < 6; ++i) address = (address << 8) | a[i];
                    id<NativePenBluetooth> device = [bluetooth deviceFromAddressString:saved];
                    if ((device && [device paired]) || penHidAttached(address)) {
                        targetAddress = address; identityPaired = YES;
                    }
                }
            }
            central = [[CBCentralManager alloc] initWithDelegate:self queue:dispatch_get_main_queue()
                options:@{CBCentralManagerOptionShowPowerAlertKey: @NO}];
        }
        if(enabled && menu) {
            NSUserDefaults *defaults=[NSUserDefaults standardUserDefaults];
            NSNumber *savedV3=[defaults objectForKey:@"PenMotionOptionsV3"];
            NSNumber *savedV2=[defaults objectForKey:@"PenMotionOptionsV2"];
            unsigned options=savedV3?savedV3.unsignedIntValue:(savedV2?savedV2.unsignedIntValue:PEN_MOTION_DEFAULT_V3);
            if(pen_motion_valid(options))sysctlbyname("kern.unixnu_pen_motion",NULL,NULL,&options,sizeof options);
        }
        if (menu) {
            item = [[NSStatusBar systemStatusBar] statusItemWithLength:NSVariableStatusItemLength];
            item.button.image=[NSImage imageWithSystemSymbolName:@"pencil.tip.crop.circle" accessibilityDescription:@"Xiaomi Pen"];
            item.button.image.template=YES;
            if(!item.button.image)item.button.title=@"Pen";
            NSMenu *m = [[NSMenu alloc] initWithTitle:@"Xiaomi Pen"];
            stateRow = [m addItemWithTitle:@"Waiting for pen status" action:NULL keyEquivalent:@""];
            batteryRow = [m addItemWithTitle:@"Battery unknown" action:NULL keyEquivalent:@""];
            placementRow = [m addItemWithTitle:@"Dock state unknown" action:NULL keyEquivalent:@""];
            [m addItem:[NSMenuItem separatorItem]];
            NSMenuItem *panel=[m addItemWithTitle:@"Open Xiaomi Pen…" action:@selector(showSettings:) keyEquivalent:@","];panel.target=self;
            NSMenuItem *retry = [m addItemWithTitle:@"Retry Connection" action:@selector(retry:) keyEquivalent:@""]; retry.target = self;
            NSMenuItem *settings = [m addItemWithTitle:@"Open Bluetooth Settings" action:@selector(settings:) keyEquivalent:@""]; settings.target = self;
            NSMenuItem *about = [m addItemWithTitle:@"Source, Licenses & Scope" action:@selector(about:) keyEquivalent:@""]; about.target = self;
            NSMenuItem *quit = [m addItemWithTitle:@"Quit" action:@selector(quit:) keyEquivalent:@"q"]; quit.target = self;
            item.menu = m;
            [[NSDistributedNotificationCenter defaultCenter] addObserver:self selector:@selector(showSettings:)
                name:@"org.unixnu.xiaomi-pen-status.show" object:nil];
            NSNotificationCenter *ws = [[NSWorkspace sharedWorkspace] notificationCenter];
            [ws addObserver:self selector:@selector(handleDisplaySleep:) name:NSWorkspaceScreensDidSleepNotification object:nil];
            [ws addObserver:self selector:@selector(handleDisplaySleep:) name:NSWorkspaceWillSleepNotification object:nil];
            [ws addObserver:self selector:@selector(handleDisplayWake:) name:NSWorkspaceScreensDidWakeNotification object:nil];
            [ws addObserver:self selector:@selector(handleDisplayWake:) name:NSWorkspaceDidWakeNotification object:nil];
        }
    }
    return self;
}
- (NSDictionary *)currentPowerSnapshot { return powerSnapshot(); }
- (BOOL)hasPenHid:(uint64_t)address { return penHidAttached(address); }
- (void)makeSettingsWindow {
    if(controlWindow)return;
    controlWindow=[[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,650,610)
        styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskMiniaturizable
        backing:NSBackingStoreBuffered defer:NO];
    controlWindow.title=@"Xiaomi Pen";controlWindow.releasedWhenClosed=NO;
    NSImageView *icon=[[NSImageView alloc] initWithFrame:NSMakeRect(0,0,64,64)];
    NSString *iconPath=[[NSBundle mainBundle] pathForResource:@"AppIcon" ofType:@"icns"];
    icon.image=iconPath?[[NSImage alloc] initWithContentsOfFile:iconPath]:[NSImage imageNamed:NSImageNameApplicationIcon];
    [icon.widthAnchor constraintEqualToConstant:64].active=YES;[icon.heightAnchor constraintEqualToConstant:64].active=YES;
    NSStackView *heading=[NSStackView stackViewWithViews:@[icon,panelStack(@[panelLabel(@"Xiaomi Pen",25,YES),panelLabel(@"Focus Pen · macOS",13,NO)])]];
    heading.spacing=10;
    connectionDetail=panelLabel(@"Reading device status…",16,YES);
    serviceDetail=panelLabel(@"Reading pressure service…",13,NO);
    batteryDetail=panelLabel(@"Battery unknown",13,NO);placementDetail=panelLabel(@"Dock state unknown",13,NO);
    pressureValue=panelLabel(@"Waiting for pen input",15,YES);
    pressureBar=[[NSProgressIndicator alloc] initWithFrame:NSMakeRect(0,0,540,14)];
    pressureBar.indeterminate=NO;pressureBar.minValue=0;pressureBar.maxValue=8191;
    [pressureBar.widthAnchor constraintEqualToConstant:540].active=YES;
    buttonDetail=panelLabel(@"Buttons: waiting for service",13,NO);
    NSButton *batteryToggle=[NSButton checkboxWithTitle:@"Show battery in menu bar" target:self action:@selector(toggleBattery:)];
    batteryToggle.state=[[NSUserDefaults standardUserDefaults] boolForKey:@"ShowBattery"]?NSControlStateValueOn:NSControlStateValueOff;
    NSButton *dockToggle=[NSButton checkboxWithTitle:@"Show top popup when docked" target:self action:@selector(toggleDockNotice:)];
    dockToggle.state=[[NSUserDefaults standardUserDefaults] boolForKey:@"ShowDockNotice"]?NSControlStateValueOn:NSControlStateValueOff;
    NSStackView *displayOptions=[NSStackView stackViewWithViews:@[batteryToggle,dockToggle]];displayOptions.spacing=20;
    NSView *status=panelStack(@[connectionDetail,serviceDetail,batteryDetail,placementDetail,
        panelLabel(@"Live Pressure",13,YES),pressureValue,pressureBar,buttonDetail,displayOptions]);
    unsigned motion=PEN_MOTION_DEFAULT_V3;size_t motionSize=sizeof motion;
    BOOL motionAvailable=sysctlbyname("kern.unixnu_pen_motion",&motion,&motionSize,NULL,0)==0 && motionSize==sizeof motion && pen_motion_valid(motion);
    if(!motionAvailable)motion=PEN_MOTION_DEFAULT_V3;
    scrollSpeed=[NSSlider sliderWithValue:pen_motion_slider_position(motion&8191) minValue:0 maxValue:1000 target:self action:@selector(changeMotion:)];
    scrollSpeed.continuous=NO;scrollSpeed.enabled=motionAvailable;
    [scrollSpeed.widthAnchor constraintEqualToConstant:380].active=YES;
    speedDetail=panelLabel(@"Scroll Speed (0–50, low-speed curve)",14,YES);
    speedInput=[NSTextField textFieldWithString:[NSString stringWithFormat:@"%.2f",(motion&8191)/100.0]];
    NSNumberFormatter *format=[NSNumberFormatter new];format.numberStyle=NSNumberFormatterDecimalStyle;
    format.minimum=@0;format.maximum=@50;format.maximumFractionDigits=2;format.minimumFractionDigits=2;
    speedInput.formatter=format;speedInput.target=self;speedInput.action=@selector(changeMotion:);speedInput.enabled=motionAvailable;
    [speedInput.widthAnchor constraintEqualToConstant:80].active=YES;
    scrollDirection=[[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    [scrollDirection addItemsWithTitles:@[@"Normal",@"Reverse"]];[scrollDirection selectItemAtIndex:(motion>>15)&1];
    stabilization=[[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    [stabilization addItemsWithTitles:@[@"Stabilization Off",@"Light Stabilization",@"Balanced",@"Strong"]];
    [stabilization selectItemAtIndex:(motion>>13)&3];
    NSArray<NSString *> *(^keyTitles)(NSString *) = ^NSArray<NSString *> *(NSString *nativeTitle) {
        return @[@"Hold & Move to Scroll",nativeTitle,@"Disabled",@"Hold Right Click",@"Hold Middle Click",
                 @"Area Screenshot (⌘⇧4)",@"Undo (⌘Z)",@"Redo (⌘⇧Z)",@"Copy (⌘C)",
                 @"Paste (⌘V)",@"Spotlight (⌘Space)",@"Eraser (E)",@"Brush (B)"];
    };
    keyActionA=[[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    keyActionB=[[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    keyActionFocus=[[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    [keyActionA addItemsWithTitles:keyTitles(@"Native Page Down")];
    [keyActionB addItemsWithTitles:keyTitles(@"Native Page Up")];
    [keyActionFocus addItemsWithTitles:keyTitles(@"Native F19")];
    [keyActionA selectItemAtIndex:pen_motion_key_mode(motion,0)];
    [keyActionB selectItemAtIndex:pen_motion_key_mode(motion,1)];
    [keyActionFocus selectItemAtIndex:pen_motion_key_mode(motion,2)];
    for(NSPopUpButton *control in @[scrollDirection,stabilization,keyActionA,keyActionB,keyActionFocus]) {
        control.target=self;control.action=@selector(changeMotion:);control.enabled=motionAvailable;
    }
    NSStackView *(^keyLine)(NSString *, NSPopUpButton *) = ^NSStackView *(NSString *name, NSPopUpButton *popup) {
        NSTextField *lbl=panelLabel(name,12,NO);[lbl.widthAnchor constraintEqualToConstant:155].active=YES;
        [popup.widthAnchor constraintEqualToConstant:195].active=YES;
        NSStackView *row=[NSStackView stackViewWithViews:@[lbl,popup]];row.spacing=10;return row;
    };
    NSStackView *speedRow=[NSStackView stackViewWithViews:@[speedInput,scrollDirection,stabilization]];speedRow.spacing=12;
    NSStackView *keyList=[NSStackView stackViewWithViews:@[
        keyLine(@"Side Button A (Tip)",keyActionA),
        keyLine(@"Side Button B (Tail)",keyActionB),
        keyLine(@"Focus Button (Top Dot)",keyActionFocus)]];
    keyList.orientation=NSUserInterfaceLayoutOrientationVertical;keyList.alignment=NSLayoutAttributeLeading;keyList.spacing=8;
    motionDetail=panelLabel(motionAvailable?@"Saved settings; take effect after releasing buttons (no Accessibility permission required).":@"Not supported by current kernel; install matching kernel.",12,NO);
    NSView *controls=panelStack(@[speedDetail,scrollSpeed,
        panelLabel(@"Left half: 0–1 fine control; right half: 1–50; 0 disables scrolling (0.01 step).",12,NO),
        speedRow,panelLabel(@"Button Actions (all 3 buttons configurable)",14,YES),keyList,motionDetail,
        panelLabel(@"Shortcut actions are emitted via native kernel HID and also work off-screen.",12,NO)]);
    NSView *about=panelStack(@[
        panelLabel(@"Xiaomi Pen 0.6",18,YES),
        panelLabel(@"@UniXnu · @DinnerABC",14,YES),
        panelLabel(@"macOS Xiaomi Focus Pen utility for Xiaomi Pad 6S Pro.",14,NO),
        panelLabel(@"Connection and dock state come from system power telemetry; pressure and all three physical buttons (A / B / Focus) are handled directly in the kernel without Input Monitoring or Accessibility permissions.",13,NO),
        panelLabel(@"Top dock notifications use a non-activating floating capsule without stealing focus.",13,NO),
        panelLabel(@"Per-app keymaps and custom pressure curves are not yet implemented. Diagnostic exports exclude pen addresses, device IDs, and keys.",13,NO),
        [NSButton buttonWithTitle:@"View Source & Licenses" target:self action:@selector(about:)]]);
    NSTabView *tabs=[[NSTabView alloc] initWithFrame:NSMakeRect(0,0,606,360)];controlTabs=tabs;
    tabs.tabViewType=NSNoTabsNoBorder;
    for(NSArray *entry in @[@[@"Device",status],@[@"Controls",controls],@[@"About",about]]) {
        NSTabViewItem *tab=[[NSTabViewItem alloc] initWithIdentifier:entry[0]];tab.label=entry[0];tab.view=entry[1];[tabs addTabViewItem:tab];
    }
    [tabs.widthAnchor constraintEqualToConstant:606].active=YES;[tabs.heightAnchor constraintEqualToConstant:360].active=YES;
    NSMutableArray *selectors=[NSMutableArray array];
    for(NSString *title in @[@"Device",@"Controls",@"About"]) {
        NSButton *button=[NSButton buttonWithTitle:title target:self action:@selector(selectPanelTab:)];
        button.bordered=NO;button.font=[NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
        button.tag=selectors.count;[selectors addObject:button];
    }
    tabButtons=selectors;
    NSStackView *tabRow=[NSStackView stackViewWithViews:tabButtons];tabRow.spacing=24;
    [self selectPanelTab:tabButtons.firstObject];
    NSStackView *actions=[NSStackView stackViewWithViews:@[
        [NSButton buttonWithTitle:@"Reconnect" target:self action:@selector(retry:)],
        [NSButton buttonWithTitle:@"Bluetooth Settings" target:self action:@selector(settings:)],
        [NSButton buttonWithTitle:@"Reveal Service" target:self action:@selector(revealService:)],
        [NSButton buttonWithTitle:@"Copy Diagnostics" target:self action:@selector(copyDiagnostics:)]]];actions.spacing=12;
    NSStackView *root=panelStack(@[heading,tabRow,tabs,actions]);root.spacing=8;
    NSView *content=[[NSView alloc] initWithFrame:NSMakeRect(0,0,650,590)];
    content.wantsLayer=YES;content.layer.backgroundColor=NSColor.windowBackgroundColor.CGColor;
    root.translatesAutoresizingMaskIntoConstraints=NO;[content addSubview:root];
    [NSLayoutConstraint activateConstraints:@[
        [root.leadingAnchor constraintEqualToAnchor:content.leadingAnchor],
        [root.trailingAnchor constraintEqualToAnchor:content.trailingAnchor],
        [root.topAnchor constraintEqualToAnchor:content.topAnchor]]];
    controlWindow.contentView=content;[controlWindow center];
}
- (void)selectPanelTab:(NSButton *)sender {
    [controlTabs selectTabViewItemAtIndex:sender.tag];
    for(NSButton *button in tabButtons)button.attributedTitle=[[NSAttributedString alloc] initWithString:button.title
        attributes:@{NSForegroundColorAttributeName:button==sender?NSColor.controlAccentColor:NSColor.secondaryLabelColor,
            NSFontAttributeName:[NSFont systemFontOfSize:13 weight:NSFontWeightSemibold]}];
}
- (void)showSettings:(id)sender {
    (void)sender;[self makeSettingsWindow];
    [controlWindow makeKeyAndOrderFront:nil];nextPollMs=0;[self tick];[NSApp activateIgnoringOtherApps:YES];
}
- (BOOL)applicationShouldHandleReopen:(NSApplication *)application hasVisibleWindows:(BOOL)visible {
    (void)application;(void)visible;[self showSettings:nil];return YES;
}
- (void)changeMotion:(id)sender {
    unsigned units=sender==scrollSpeed?pen_motion_slider_units(scrollSpeed.doubleValue):
        (unsigned)(speedInput.doubleValue*100.0+0.5);
    if(units>5000){motionDetail.stringValue=@"Enter sensitivity from 0 to 50 (up to 2 decimals).";return;}
    unsigned options=pen_motion_pack_v3(units,(unsigned)stabilization.indexOfSelectedItem,
        (unsigned)scrollDirection.indexOfSelectedItem,(unsigned)keyActionA.indexOfSelectedItem,
        (unsigned)keyActionB.indexOfSelectedItem,(unsigned)keyActionFocus.indexOfSelectedItem);
    if(pen_motion_valid(options) && sysctlbyname("kern.unixnu_pen_motion",NULL,NULL,&options,sizeof options)==0) {
        [[NSUserDefaults standardUserDefaults] setInteger:options forKey:@"PenMotionOptionsV3"];
        speedInput.stringValue=[NSString stringWithFormat:@"%.2f",units/100.0];
        scrollSpeed.doubleValue=pen_motion_slider_position(units);
        motionDetail.stringValue=@"Saved; takes effect immediately after releasing buttons.";
    } else motionDetail.stringValue=@"Settings did not apply; check kernel support. Changes were not saved.";
}
- (void)toggleDockNotice:(NSButton *)sender {
    [[NSUserDefaults standardUserDefaults] setBool:sender.state==NSControlStateValueOn forKey:@"ShowDockNotice"];
    if(sender.state!=NSControlStateValueOn) {
#ifdef SHENG_PEN_LIVE_ACTIVITY
        sheng_pen_live_activity_dismiss();
#endif
        [dockCapsule dismiss];
    }
}
- (void)powerStateChanged {
    if(stopping || !powerNotifyActive)return;
    nextPollMs=0;[self tick];
}
- (void)ensurePowerNotifications {
    if(!automatic || !item || powerNotifyActive || nowMs()<nextPowerNotifySetupMs)return;
    nextPowerNotifySetupMs=nowMs()+30000;
    io_iterator_t iterator=IO_OBJECT_NULL;
    io_service_t service=IO_OBJECT_NULL,other=IO_OBJECT_NULL;
    const char *const classes[]={"AppleSmartBattery","ShengBattery"};
    for(unsigned c=0;c<2 && !service;++c) {
        if(IOServiceGetMatchingServices(kIOMainPortDefault,IOServiceMatching(classes[c]),&iterator))continue;
        service=IOIteratorNext(iterator);
        other=IOIteratorNext(iterator);
        IOObjectRelease(iterator);
        iterator=IO_OBJECT_NULL;
        if(other) {if(service)IOObjectRelease(service);IOObjectRelease(other);return;}
    }
    if(!service)return;
    powerNotifyPort=IONotificationPortCreate(kIOMainPortDefault);
    if(powerNotifyPort) {
        IONotificationPortSetDispatchQueue(powerNotifyPort,dispatch_get_main_queue());
        if(IOServiceAddInterestNotification(powerNotifyPort,service,kIOGeneralInterest,powerInterestChanged,
            (__bridge void *)self,&powerInterest)==KERN_SUCCESS)powerNotifyActive=YES;
        else {IONotificationPortDestroy(powerNotifyPort);powerNotifyPort=NULL;}
    }
    IOObjectRelease(service);
}
- (void)handleDockSnapshot:(NSDictionary *)snapshot now:(uint64_t)now {
    const PenDockInput in=dockNoticeInput(snapshot,now);
    const int notice=pen_dock_step(&dockPolicy,in,now);
    const BOOL enabled=[[NSUserDefaults standardUserDefaults] boolForKey:@"ShowDockNotice"];
    if(!enabled)return; // Still learn physical state while the preference is off.
    NSNumber *battery=dockNoticeBattery(snapshot,now);
    if(!battery && bleBatteryPercent>=0 && bleBatteryPercent<=100)battery=@(bleBatteryPercent);
    if(notice && automatic && item) {
        const BOOL docked=notice==PenDockNoticeAttached;
        if(!dockCapsule)dockCapsule=[PenDockCapsule new];
        [dockCapsule showDocked:docked battery:battery];
    } else {
        [dockCapsule updateBattery:battery];
    }
}
- (void)toggleBattery:(NSButton *)sender {
    [[NSUserDefaults standardUserDefaults] setBool:sender.state==NSControlStateValueOn forKey:@"ShowBattery"];[self tick];
}
- (void)revealService:(id)sender {
    (void)sender;[[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:
        @[[NSURL fileURLWithPath:@"/private/var/ngpu/bin/unixnu-focus-pen"]]];
}
- (void)copyDiagnostics:(id)sender {
    (void)sender;NSDictionary *power=[self currentPowerSnapshot],*pressure=pressureSnapshot();
    NSDictionary *safe=@{@"appVersion":@"0.6",@"connection":penHidAttached(targetAddress)?@"hid_connected":identityPaired?@"paired":@"waiting",
        @"pairedIdentityKnown":@(identityPaired),@"hidAttached":@(penHidAttached(targetAddress)),
        @"powerStateAvailable":@(power.count>0),@"powerErrors":@(number(power,@"Errors")),
        @"pressureServiceFresh":@(pressure.count>0),@"pressureServiceRunning":pressure[@"running"]?:@NO,
        @"reports":pressure[@"reports"]?:@0,@"bridgeError":pressure[@"bridge_error"]?:@0,
        @"lowLatencyRequests":@(lowLatencyRequests),@"bleIntervalMs":@(lastBleIntervalMs),
        @"bleLatency":@(lastBleLatency),@"bleBatteryAvailable":@(bleBatteryPercent>=0)};
    NSData *data=[NSJSONSerialization dataWithJSONObject:safe options:NSJSONWritingPrettyPrinted error:NULL];
    NSPasteboard *clipboard=[NSPasteboard generalPasteboard];[clipboard clearContents];
    [clipboard setString:[[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] forType:NSPasteboardTypeString];
}
- (void)resetPenLinkTuning {
    if ([target respondsToSelector:@selector(setDelegate:)]) target.delegate = nil;
    lowLatencyRequests = 0;
    slowPenConnection = NO;
    ++penLinkGeneration;
    lastBleIntervalMs = 0;
    lastBleLatency = 0;
    bleBatteryChar = nil;
    bleBatteryServiceDiscovered = NO;
    bleBatteryPercent = -1;
    nextBleBatteryReadMs = 0;
}
- (void)requestPenLowLatency {
    if (!automatic || !central || !target || target.state != CBPeripheralStateConnected ||
        lowLatencyRequests >= 2 || !lowLatencyMethodCompatible([central class])) return;
    ++lowLatencyRequests;
    [central setDesiredConnectionLatency:kShengPenConnectionLatencyLowFixed forPeripheral:target];
    fprintf(stderr, "xiaomi-pen-status: BLE low-latency (%ld) requested attempt=%u\n",
            (long)kShengPenConnectionLatencyLowFixed, lowLatencyRequests);
}
- (void)startPenGattServices {
    if (!automatic || !target || target.state != CBPeripheralStateConnected || bleBatteryServiceDiscovered ||
        ![target respondsToSelector:@selector(setDelegate:)] ||
        ![target respondsToSelector:@selector(discoverServices:)]) return;
    bleBatteryServiceDiscovered = YES;
    target.delegate = self;
    [target discoverServices:@[[CBUUID UUIDWithString:kShengPenBatteryServiceUUID]]];
}
- (void)publishAccessoryPower:(PenBatteryState)bat peerId:(NSString *)peerId {
    if (disablePowerSourcePublish || !automatic ||
        &IOPSCreatePowerSource == NULL || &IOPSSetPowerSourceDetails == NULL || &IOPSReleasePowerSource == NULL)
        return;
    if (!bat.has_percent || !peerId.length) {
        if (accessoryPowerSource) {
            IOPSReleasePowerSource(accessoryPowerSource);
            accessoryPowerSource = NULL;
            publishedPowerPercent = -1;
            publishedPowerCharging = -2;
            publishedPowerPeer = nil;
        }
        return;
    }
    if (accessoryPowerSource && [peerId isEqualToString:publishedPowerPeer] &&
        (NSInteger)bat.percent == publishedPowerPercent && bat.charging == publishedPowerCharging) return;
    IOPSPowerSourceID source = accessoryPowerSource;
    IOReturn rc = source ? kIOReturnSuccess : IOPSCreatePowerSource(&source);
    if (rc == kIOReturnSuccess) {
        NSDictionary *details = accessoryPowerDetails(peerId, bat);
        rc = details ? IOPSSetPowerSourceDetails(source, (__bridge CFDictionaryRef)details) : kIOReturnBadArgument;
    }
    if (rc != kIOReturnSuccess) {
        if (source) IOPSReleasePowerSource(source);
        accessoryPowerSource = NULL;
        publishedPowerPercent = -1;
        publishedPowerCharging = -2;
        publishedPowerPeer = nil;
        if (!powerPublishFailed) {
            fprintf(stderr, "xiaomi-pen-status: IOPowerSources publication unavailable rc=0x%x (menu/panel battery active)\n", (unsigned)rc);
            powerPublishFailed = YES;
        }
        return;
    }
    powerPublishFailed = NO;
    accessoryPowerSource = source;
    publishedPowerPercent = (NSInteger)bat.percent;
    publishedPowerCharging = bat.charging;
    publishedPowerPeer = [peerId copy];
}
- (void)stopSession {
    if (central.isScanning) [central stopScan]; // Only this CBCentralManager's scan session.
    if (ownsConnection && target) [central cancelPeripheralConnection:target];
    [self resetPenLinkTuning];
    ownsConnection = pairingPending = pairingConsentSent = NO;
}
- (void)retry:(id)sender {
    (void)sender; [self stopSession]; memset(&policy, 0, sizeof(policy));
    target = nil; targetAddress = 0; manualPairing = profileRequested = NO; failure = nil;
    identityPaired = NO;
    discoveries = rejectedAddresses = matchingDiscoveries = 0; discoverySummaryLogged = NO;
}
- (void)settings:(id)sender {
    (void)sender; [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:@"x-apple.systempreferences:com.apple.BluetoothSettings"]];
}
- (void)about:(id)sender {
    (void)sender;
    NSString *path = [[NSBundle mainBundle].resourcePath stringByAppendingPathComponent:@"README.md"];
    if (path) [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:path]];
}
- (void)quit:(id)sender { (void)sender; [self cleanup]; [NSApp terminate:nil]; }
- (void)cleanup {
    powerNotifyActive=NO;
    if(powerInterest){IOObjectRelease(powerInterest);powerInterest=IO_OBJECT_NULL;}
    if(powerNotifyPort){IONotificationPortDestroy(powerNotifyPort);powerNotifyPort=NULL;}
    if(accessoryPowerSource && &IOPSReleasePowerSource != NULL) {
        IOPSReleasePowerSource(accessoryPowerSource);
        accessoryPowerSource = NULL;
    }
#ifdef SHENG_PEN_LIVE_ACTIVITY
    sheng_pen_live_activity_dismiss();
#endif
    [dockCapsule dismiss];
    [[[NSWorkspace sharedWorkspace] notificationCenter] removeObserver:self];
    [[NSDistributedNotificationCenter defaultCenter] removeObserver:self];[self stopSession]; [pairing setDelegate:nil]; central.delegate = nil; }
- (void)handleDisplaySleep:(NSNotification *)note { (void)note; displayAsleep = YES; }
- (void)handleDisplayWake:(NSNotification *)note { (void)note; displayAsleep = NO; nextPollMs = 0; [self tick]; }
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender {
    (void)sender; [self cleanup]; return NSTerminateNow;
}
- (void)centralManagerDidUpdateState:(CBCentralManager *)manager {
    nextPollMs=0;
    if (manager.state != CBManagerStatePoweredOn) { [self stopSession]; return; }
    pairing = [manager sharedPairingAgent]; [pairing setDelegate:self];
}
- (void)centralManager:(CBCentralManager *)manager didDiscoverPeripheral:(CBPeripheral *)peripheral
     advertisementData:(NSDictionary<NSString *, id> *)data RSSI:(NSNumber *)rssi {
    (void)rssi;
    if (!automatic || !targetAddress) return;
    id raw = [manager retrieveAddressForPeripheral:peripheral];
    NSString *address = normalizedAddress(raw);
    ++discoveries;
    if (!address) ++rejectedAddresses;
    if (discoveries <= 8) {
        const BOOL isString = [raw isKindOfClass:[NSString class]];
        const BOOL isData = [raw isKindOfClass:[NSData class]];
        const NSUInteger length = isString ? [(NSString *)raw length] : isData ? [(NSData *)raw length] : 0;
        fprintf(stderr, "xiaomi-pen-status: discovery %u addressClass=%s addressLength=%lu dataAddress=%d publicPrefix=%d parsed=%d\n",
            discoveries, raw ? class_getName([raw class]) : "nil", (unsigned long)length, isData,
            isString && [raw hasPrefix:@"Public "], address != nil);
    }
    if (![address isEqualToString:addressText(targetAddress)]) return;
    ++matchingDiscoveries;
    id connectable = data[CBAdvertisementDataIsConnectable];
    id services = data[CBAdvertisementDataServiceUUIDsKey];
    const BOOL advertisesHid = [services isKindOfClass:[NSArray class]] &&
        [services containsObject:[CBUUID UUIDWithString:@"1812"]];
    fprintf(stderr, "xiaomi-pen-status: matched exact PMIC pen; connectable=%s advertisedHID=%d\n",
        [connectable isKindOfClass:[NSNumber class]] ? ([connectable boolValue] ? "yes" : "no") : "unknown", advertisesHid);
    target = peripheral; [central stopScan]; policy.next_action_ms = 0; nextPollMs = 0;
    if (item) [self tick];
}
- (BOOL)isTargetPeer:(id)peer {
    return target && [peer isKindOfClass:[CBPeer class]] &&
        [((CBPeer *)peer).identifier isEqual:target.identifier];
}
- (void)centralManager:(CBCentralManager *)manager didConnectPeripheral:(CBPeripheral *)peripheral {
    (void)manager;
    if (peripheral != target || !ownsConnection || manualPairing) return;
    failure=nil;
    fprintf(stderr, "xiaomi-pen-status: exact pen BLE link connected\n");
    if (![pairing isPeerPaired:target] && !pairingPending) {
        const PenConnectionInput in = connectionInput([self currentPowerSnapshot]);
        if (!in.docked) {
            [self stopSession]; target = nil;
            fprintf(stderr, "xiaomi-pen-status: skipped pairing because pen is not docked\n");
            return;
        }
        pairingPending = YES; [pairing pairPeer:target];
        fprintf(stderr, "xiaomi-pen-status: native pairing requested; awaiting confirmation\n");
        return;
    }
    if ([pairing isPeerPaired:target]) {
        [self requestPenLowLatency];
        [self startPenGattServices];
    }
}
- (void)centralManager:(CBCentralManager *)manager didUpdateConnectionParameters:(CBPeripheral *)peripheral
              interval:(NSNumber *)interval latency:(NSNumber *)latency supervisionTimeout:(NSNumber *)timeout {
    if (manager != central || peripheral != target) return;
    lastBleIntervalMs = interval.doubleValue;
    lastBleLatency = latency.integerValue;
    fprintf(stderr, "xiaomi-pen-status: BLE connection parameters interval=%.2fms latency=%ld timeout=%ld\n",
            lastBleIntervalMs, (long)lastBleLatency, (long)timeout.integerValue);
    slowPenConnection = pen_ble_connection_slow(lastBleIntervalMs, (int)lastBleLatency) != 0;
    if (!slowPenConnection || lowLatencyRequests != 1) return;
    const NSUInteger generation = penLinkGeneration;
    __weak PenStatus *owner = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 2), dispatch_get_main_queue(), ^{
        PenStatus *status = owner;
        if (!status) return;
        if (status->penLinkGeneration == generation && status->target == peripheral &&
            status->slowPenConnection && status->lowLatencyRequests == 1) {
            [status requestPenLowLatency];
        }
    });
}
- (void)peripheral:(CBPeripheral *)peripheral didDiscoverServices:(NSError *)error {
    if (peripheral != target || error) return;
    CBUUID *batteryUUID = [CBUUID UUIDWithString:kShengPenBatteryServiceUUID];
    for (CBService *service in peripheral.services) {
        if ([service.UUID isEqual:batteryUUID]) {
            [peripheral discoverCharacteristics:@[[CBUUID UUIDWithString:kShengPenBatteryLevelUUID]] forService:service];
            break;
        }
    }
}
- (void)peripheral:(CBPeripheral *)peripheral didDiscoverCharacteristicsForService:(CBService *)service error:(NSError *)error {
    if (peripheral != target || error || ![service.UUID isEqual:[CBUUID UUIDWithString:kShengPenBatteryServiceUUID]]) return;
    CBUUID *levelUUID = [CBUUID UUIDWithString:kShengPenBatteryLevelUUID];
    for (CBCharacteristic *ch in service.characteristics) {
        if (![ch.UUID isEqual:levelUUID]) continue;
        bleBatteryChar = ch;
        if (ch.properties & CBCharacteristicPropertyRead) {
            nextBleBatteryReadMs = nowMs() + 5000;
            [peripheral readValueForCharacteristic:ch];
        }
        if (ch.properties & (CBCharacteristicPropertyNotify | CBCharacteristicPropertyIndicate)) {
            [peripheral setNotifyValue:YES forCharacteristic:ch];
        }
        break;
    }
}
- (void)peripheral:(CBPeripheral *)peripheral didUpdateValueForCharacteristic:(CBCharacteristic *)characteristic error:(NSError *)error {
    if (peripheral != target || error || ![characteristic.UUID isEqual:[CBUUID UUIDWithString:kShengPenBatteryLevelUUID]]) return;
    NSData *data = characteristic.value;
    if (![data isKindOfClass:[NSData class]] || data.length != 1) return;
    const uint8_t percent = ((const uint8_t *)data.bytes)[0];
    if (percent > 100) return;
    bleBatteryPercent = percent;
    nextPollMs = 0;
    if (item) [self tick];
}
- (void)recoverConnectionFailure:(NSError *)error {
    nextPollMs=0;
    [self stopSession];target=nil;profileRequested=NO;
    failure=error.localizedDescription;policy.next_action_ms=nowMs()+800;
    discoverySummaryLogged=NO;
    fprintf(stderr,"xiaomi-pen-status: link recovery scheduled; exact identity retained, peripheral will be rediscovered\n");
}
- (void)centralManager:(CBCentralManager *)manager didFailToConnectPeripheral:(CBPeripheral *)peripheral error:(NSError *)error {
    (void)manager;
    if (peripheral == target) { ownsConnection=NO;[self recoverConnectionFailure:error]; }
}
- (void)centralManager:(CBCentralManager *)manager didDisconnectPeripheral:(CBPeripheral *)peripheral error:(NSError *)error {
    (void)manager;
    if (peripheral == target) { ownsConnection=NO;[self recoverConnectionFailure:error]; }
}
// Delegate selectors and signatures are read from the installed CBPairingAgentDelegate protocol.
- (void)pairingAgent:(id)agent peerDidCompletePairing:(id)peer {
    (void)agent;
    if (agent == pairing && [self isTargetPeer:peer]) {
        pairingPending = NO; identityPaired = YES; failure = nil; policy.next_action_ms = 0; nextPollMs = 0;
        fprintf(stderr, "xiaomi-pen-status: exact pen native pairing completed\n");
        [self requestPenLowLatency];
        [self startPenGattServices];
        if (item) [self tick];
    }
}
- (void)pairingAgent:(id)agent peerDidFailToCompletePairing:(id)peer error:(NSError *)error {
    (void)agent;
    if (agent == pairing && [self isTargetPeer:peer]) {
        [self recoverConnectionFailure:error];
        fprintf(stderr, "xiaomi-pen-status: exact pen native pairing failed; domain=%s code=%ld\n",
            error.domain.UTF8String, (long)error.code);
    }
}
- (void)pairingAgent:(id)agent peerDidRequestPairing:(id)peer type:(NSInteger)type passkey:(id)passkey {
    if (agent != pairing || !automatic || !ownsConnection || !pairingPending || ![self isTargetPeer:peer]) return;
    const PenConnectionInput in = connectionInput([self currentPowerSnapshot]);
    const BOOL identity = pairingIdentityAuthorized(policy, in, targetAddress, nowMs()) &&
        [normalizedAddress([central retrieveAddressForPeripheral:target]) isEqualToString:addressText(targetAddress)];
    const BOOL response = pairingResponseCompatible([agent class]);
    fprintf(stderr, "xiaomi-pen-status: exact pen pairing confirmation; type=%ld passkeyPresent=%d identityFresh=%d responseABI=%d\n",
        (long)type, passkey != nil, identity, response);
    // Native IOBluetoothDevicePair handles type 0 as consent with accept=YES and an empty dictionary.
    // The whitelist is this live PMIC identity, not a name or a global Bluetooth exception.
    if (type == 0 && identity && response) {
        if (!pairingConsentSent) {
            pairingConsentSent = YES;
            [pairing respondToPairingRequest:peer type:type accept:YES data:@{}];
            fprintf(stderr, "xiaomi-pen-status: whitelisted exact PMIC pen consent accepted; awaiting native pairing result\n");
        }
        return;
    }
    // Unknown/numeric/PIN requests need a separate supported path; never invent an authentication value.
    manualPairing = YES; [self stopSession];
    fprintf(stderr, "xiaomi-pen-status: pairing confirmation needs manual handling; type=%ld identityFresh=%d responseABI=%d\n",
        (long)type, identity, response);
}
- (void)tick {
    if (stopping) { [self cleanup]; if (NSApp) [NSApp terminate:nil]; return; }
    if (displayAsleep) return;
    const BOOL panelVisible=controlWindow.isVisible && !controlWindow.miniaturized;
    if(item && !panelVisible && nextPollMs>nowMs())return;
    [self ensurePowerNotifications];
    NSDictionary *snapshot = [self currentPowerSnapshot];
    [self handleDockSnapshot:snapshot now:nowMs()];
    NSDictionary *health=pressureSnapshot();
    PenConnectionInput in = connectionInput(snapshot);
    const uint64_t now = nowMs();
    const BOOL fresh = in.valid && now >= in.sampled_ms && now - in.sampled_ms <= 5000;
    const BOOL freshPhysicalIdentity=fresh && in.address && in.address!=0xffffffffffffULL;
    id<NativePenBluetooth> remembered = targetAddress ? [bluetooth deviceFromAddressString:addressText(targetAddress)] : nil;
    // PMIC clears its address when the pen leaves the charging link. A known,
    // system-paired peer remains the same identity; it is never used for consent.
    const BOOL attached = targetAddress && [self hasPenHid:targetAddress];
    const BOOL peerPaired = target && [pairing isPeerPaired:target];
    const BOOL systemPaired = attached || peerPaired || (remembered && [remembered paired]);
    if (identityPaired && !systemPaired && !pairingPending) {
        identityPaired = NO;
        if (targetAddress && [[[NSUserDefaults standardUserDefaults] stringForKey:@"PairedPenAddress"] isEqual:addressText(targetAddress)])
            [[NSUserDefaults standardUserDefaults] removeObjectForKey:@"PairedPenAddress"];
        if (!in.docked) {
            [self stopSession]; target = nil; targetAddress = 0;
            manualPairing = profileRequested = NO; failure = nil;
            memset(&policy, 0, sizeof policy);
        }
    }
    const BOOL redocked=fresh && in.docked && !policy.was_docked;
    if(redocked && !attached) {
        [self stopSession];target=nil;manualPairing=profileRequested=NO;failure=nil;
        discoveries=rejectedAddresses=matchingDiscoveries=0;discoverySummaryLogged=NO;
    }
    const BOOL retainedPair = targetAddress && systemPaired;
    if (!in.address && retainedPair) {
        in = pen_retain_paired_identity(in, targetAddress, retainedPair, now);
        in.sequence = policy.sequence + 1;
    }
    if (in.address && in.address != 0xffffffffffffULL && in.address != targetAddress && fresh) {
        [self stopSession]; target = nil; targetAddress = in.address; manualPairing = profileRequested = NO; failure = nil;
        identityPaired = NO;
        discoveries = rejectedAddresses = matchingDiscoveries = 0; discoverySummaryLogged = NO;
    }
    id<NativePenBluetooth> device = nil;
    if (automatic && bluetooth && in.valid && in.address) {
        in.powered = central.state == CBManagerStatePoweredOn;
        if(in.powered && !target) {
            for(CBPeripheral *peer in [central retrieveConnectedPeripheralsWithServices:@[[CBUUID UUIDWithString:@"1812"]]]) {
                if([normalizedAddress([central retrieveAddressForPeripheral:peer]) isEqual:addressText(in.address)]) {
                    target=peer;break;
                }
            }
        }
        device = [bluetooth deviceFromAddressString:addressText(in.address)];
        const BOOL hidAttached=in.address==targetAddress?attached:[self hasPenHid:in.address];
        // Cached identity is not a credential. Forgetting in system settings
        // must return to discovery and native pairing, even for the same pen.
        in.paired = target && [pairing isPeerPaired:target];
        // A BLE HID registry object can exist before native bonding completes.
        in.connected = hidAttached && in.paired;
        if (in.paired) identityPaired = YES;
        in.found = target != nil;
        if (in.paired && policy.stable >= 2 && policy.address == in.address &&
            ![[[NSUserDefaults standardUserDefaults] stringForKey:@"PairedPenAddress"] isEqual:addressText(in.address)])
            [[NSUserDefaults standardUserDefaults] setObject:addressText(in.address) forKey:@"PairedPenAddress"];
    }
    const int action = pen_connection_step(&policy, in, nowMs());
    if (action == PenExpired && !discoverySummaryLogged) {
        fprintf(stderr, "xiaomi-pen-status: discovery window expired; reports=%u rejectedAddresses=%u exactMatches=%u\n",
            discoveries, rejectedAddresses, matchingDiscoveries);
        discoverySummaryLogged = YES;
    }
    NSString *state = pairingPending?@"Waiting for system to finish pairing":@"Waiting for stable pen status";
    const BOOL idleUndockedUnpaired = !in.connected && !in.paired && !in.docked;
    if (action == PenUnavailable || action == PenExpired || !in.powered || idleUndockedUnpaired) [self stopSession];
    if (action == PenConnected && central.isScanning) [central stopScan];
    if (automatic && in.connected && target && central.state == CBManagerStatePoweredOn) {
        if (target.state == CBPeripheralStateConnected) {
            if (!lowLatencyRequests) [self requestPenLowLatency];
            if (!bleBatteryServiceDiscovered) [self startPenGattServices];
            if (bleBatteryChar && (bleBatteryPercent < 0 || !bleBatteryChar.isNotifying) &&
                (bleBatteryChar.properties & CBCharacteristicPropertyRead) && now >= nextBleBatteryReadMs) {
                nextBleBatteryReadMs = now + (bleBatteryPercent < 0 ? 5000 : 60000);
                [target readValueForCharacteristic:bleBatteryChar];
            }
        } else if (!ownsConnection && !manualPairing) {
            // Hold a non-destructive client ref on the already-paired HID pen so
            // low-latency (-8) negotiation and BLE 180F/2A19 battery stay live.
            ownsConnection = YES;
            [central connectPeripheral:target options:nil];
        }
    }
    if (!snapshot.count) state = @"Pen power telemetry not yet available";
    else if (!automatic) state = @"Read-only monitoring (Bluetooth disabled)";
    else if (!bluetooth || !central) state = @"Incompatible system Bluetooth API";
    else if (central.state == CBManagerStateUnauthorized) state = @"Allow Bluetooth access in System Settings";
    else if (central.state == CBManagerStateUnsupported) state = @"System BLE service unavailable";
    else if (in.connected) state = [health[@"input_access"] isEqual:@0] && number(health,@"running") && !number(health,@"bridge_error") ? @"Pen connected" : @"Pen connected (pressure service not ready)";
    else if(in.docked && !freshPhysicalIdentity && !in.paired) state=@"Dock detected; reseat pen on charger to read ID";
    else if (idleUndockedUnpaired) { state = @"Not paired — attach pen to dock to auto-pair"; manualPairing = NO; }
    else if (action == PenUnavailable) { state = @"Pen address unavailable or stale"; manualPairing = NO; }
    else if (!in.powered) state = @"Waiting for Bluetooth to turn on";
    else if (action == PenExpired) state = in.docked?@"Connection timed out; retrying while docked":@"Attach pen to dock to reconnect";
    else if (manualPairing) state = @"Confirm pairing in Bluetooth Settings";
    else if (action == PenScan) {
        failure = nil;
        state = @"Searching for docked pen…";
        if (!central.isScanning) [central scanForPeripheralsWithServices:nil options:nil];
    } else if (action == PenConnect) {
        failure = nil;
        if (central.isScanning) [central stopScan];
        if (target.state==CBPeripheralStateConnected && !in.paired && !pairingPending && in.docked) {
            state=@"Auto-pairing docked pen…";
            ownsConnection=YES;pairingPending=YES;
            [central connectPeripheral:target options:nil];[pairing pairPeer:target];
        } else if (target.state==CBPeripheralStateConnected && in.paired && device) {
            state = @"Paired; requesting HID connection…";
            [bluetooth connectDevice:device]; profileRequested = YES;
        } else if (target && !ownsConnection && !pairingPending) {
            state = @"Connecting BLE link…";
            ownsConnection = YES; [central connectPeripheral:target options:nil];
        }
    } else if (pairingPending) state = pairingConsentSent ? @"Confirmed docked pen; finishing pairing…" : @"Waiting for pairing result…";
    else if (profileRequested) state = @"Paired; waiting for HID input…";
    else if (ownsConnection) state = @"Connecting BLE link…";
    else if (central.isScanning) state = @"Searching for docked pen…";
    if (failure.length && (action == PenExpired || manualPairing))
        state = [state stringByAppendingFormat:@": %@", failure];
    if (![state isEqualToString:lastState]) {
        fprintf(stderr, "xiaomi-pen-status: %s\n", state.UTF8String); lastState = state;
    }
    const BOOL activeConnecting = automatic && item && !in.connected && !idleUndockedUnpaired &&
        (action == PenScan || action == PenConnect || pairingPending || profileRequested || ownsConnection || central.isScanning);
    if ([[NSUserDefaults standardUserDefaults] boolForKey:@"ShowDockNotice"] && automatic && item) {
        if (activeConnecting) {
            pairingToastActive = YES;
            if (!dockCapsule) dockCapsule = [PenDockCapsule new];
            NSString *badge = pairingPending ? @"Pairing" : profileRequested ? @"Linking" : @"Scanning";
            NSString *title = pairingPending ? @"Pairing Focus Pen" : @"Connecting Focus Pen";
            [dockCapsule showStatusTitle:title detail:state badge:badge
                accent:[NSColor colorWithRed:0.32 green:0.70 blue:1.0 alpha:1.0]
                symbolName:@"dot.radiowaves.left.and.right" autoDismiss:0];
        } else if (pairingToastActive && in.connected) {
            pairingToastActive = NO;
            if (!dockCapsule) dockCapsule = [PenDockCapsule new];
            NSNumber *bat = dockNoticeBattery(snapshot, now);
            NSString *badge = bat ? [NSString stringWithFormat:@"%@%%", bat] : @"Linked";
            [dockCapsule showStatusTitle:@"Focus Pen Connected" detail:@"Pressure & buttons ready" badge:badge
                accent:[NSColor colorWithRed:0.32 green:0.94 blue:0.54 alpha:1.0]
                symbolName:@"checkmark.circle.fill" autoDismiss:2.8];
        } else if (pairingToastActive && idleUndockedUnpaired) {
            pairingToastActive = NO;
            [dockCapsule dismiss];
        } else if (pairingToastActive && (action == PenExpired || action == PenUnavailable || manualPairing)) {
            pairingToastActive = NO;
            if (dockCapsule) [dockCapsule showStatusTitle:@"Pen Not Connected" detail:state badge:@"Retry"
                accent:[NSColor colorWithRed:1.0 green:0.62 blue:0.28 alpha:1.0]
                symbolName:@"exclamationmark.circle" autoDismiss:2.5];
        }
    }
    nextPollMs=now+((dockPolicy.stable || dockCapsule.visible || activeConnecting)?500:action==PenConnected?3000:action==PenUnavailable?2000:1000);
    if(![stateRow.title isEqual:state])stateRow.title=state;
    const BOOL bleLinkLive = in.connected && target && target.state == CBPeripheralStateConnected;
    const PenBatteryState bat = resolvedBattery(snapshot, in.docked, fresh, bleLinkLive, bleBatteryPercent);
    NSString *powerPeerId = target.identifier.UUIDString ?: (targetAddress ? addressText(targetAddress) : nil);
    [self publishAccessoryPower:bat peerId:powerPeerId];
    NSString *batteryTitle = !bat.has_percent ? @"Battery unknown" :
        bat.charging == 1 ? [NSString stringWithFormat:@"Pen Battery %u%% (Charging)", bat.percent] :
        bat.from_ble ? [NSString stringWithFormat:@"Pen Battery %u%% (BLE)", bat.percent] :
        [NSString stringWithFormat:@"Pen Battery %u%%", bat.percent];
    if(![batteryRow.title isEqual:batteryTitle])batteryRow.title=batteryTitle;
    const uint32_t placement = (1u << 5) | (1u << 6) | (1u << 8);
    const BOOL placementKnown = fresh && (number(snapshot, @"ValidMask") & placement) == placement &&
        [snapshot[@"Hall3"] isKindOfClass:[NSNumber class]] && [snapshot[@"Hall4"] isKindOfClass:[NSNumber class]] &&
        [snapshot[@"PlaceError"] isKindOfClass:[NSNumber class]] && number(snapshot, @"Hall3") <= 1 && number(snapshot, @"Hall4") <= 1;
    NSString *placementTitle = !placementKnown ? @"Dock state unknown" : number(snapshot, @"PlaceError") ? @"Dock alignment error" : in.docked ? @"Docked" : @"Detached";
    if(![placementRow.title isEqual:placementTitle])placementRow.title=placementTitle;
    NSString *tooltip=[NSString stringWithFormat:@"Xiaomi Pen · %@ · %@",state,batteryRow.title?:@"Battery unknown"];
    if(![item.button.toolTip isEqual:tooltip])item.button.toolTip=tooltip;
    NSString *menuTitle=bat.has_percent && [[NSUserDefaults standardUserDefaults] boolForKey:@"ShowBattery"]?
        [NSString stringWithFormat:@" %u%%",bat.percent]:@"";
    if(![item.button.title isEqual:menuTitle])item.button.title=menuTitle;
    if(!panelVisible)return; // No offscreen labels, progress or layout work.
    if(![connectionDetail.stringValue isEqual:state])connectionDetail.stringValue=state;
    NSString *service=@"Pressure service status unavailable; update service for live pressure.";
    if(health.count) {
        const BOOL kernelIntake=number(health,@"kernel_intake")!=0;
        if(health[@"input_access"] && number(health,@"input_access"))service=@"Legacy service requires Input Monitoring; update to kernel intake.";
        else if(number(health,@"input_result"))service=@"Pressure service could not open input.";
        else if(!number(health,@"running"))service=@"Pressure service stopped.";
        else if(number(health,@"bridge_error"))service=@"Pressure service running, but kernel telemetry is unavailable.";
        else if(kernelIntake)service=number(health,@"reports")?@"Kernel direct pressure active (no Input Monitoring needed).":@"Kernel direct intake ready; waiting for pen input.";
        else service=number(health,@"reports")?@"Pressure service receiving input.":@"Pressure service ready; waiting for pen input.";
    }
    if(!number(health,@"input_access") && number(health,@"devices") && number(health,@"keymap_error"))service=@"Pressure ready; side button config pending — release buttons.";
    if(![serviceDetail.stringValue isEqual:service])serviceDetail.stringValue=service;
    NSString *batteryPanel = !bat.has_percent ? @"Battery: waiting for dock or BLE connection." :
        bat.charging == 1 ? [NSString stringWithFormat:@"Battery: %u%% (Magnetic Charging)", bat.percent] :
        bat.from_ble ? [NSString stringWithFormat:@"Battery: %u%% (BLE Live)", bat.percent] :
        [NSString stringWithFormat:@"Battery: %u%%", bat.percent];
    panelText(batteryDetail,batteryPanel);
    panelText(placementDetail,placementRow.title?:@"Dock state unknown");
    uint64_t reportTime=number(health,@"last_report_ms");
    unsigned pressure=reportTime && now>=reportTime && now-reportTime<=500 && number(health,@"running")?(unsigned)number(health,@"pressure"):0;
    if(pressureBar.doubleValue!=pressure)pressureBar.doubleValue=pressure;
    panelText(pressureValue,health.count?[NSString stringWithFormat:@"%u / 8191",pressure]:@"Waiting for pressure service");
    unsigned buttonMask=(unsigned)number(health,@"buttons");
    panelText(buttonDetail,health.count?[NSString stringWithFormat:@"Side A (Tip): %@   Side B (Tail): %@   Focus: %@",
        buttonMask&1?@"Pressed":@"Released",buttonMask&2?@"Pressed":@"Released",buttonMask&4?@"Pressed":@"Released"]:@"Buttons: waiting for service");
}
@end
int main(int argc, const char **argv) { @autoreleasepool {
    BOOL menu = argc==1, automatic = argc==1, once = NO, probe = NO, openWindow=argc==1;
    NSString *previewPath=nil;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--status")) once = YES;
        else if (!strcmp(argv[i], "--probe-api")) probe = YES;
        else if (!strcmp(argv[i], "--auto")) automatic = YES;
        else if (!strcmp(argv[i], "--menu")) { menu = YES; automatic = YES; }
        else if (!strcmp(argv[i], "--render-preview") && i+1<argc) previewPath=[NSString stringWithUTF8String:argv[++i]];
        else if (!strcmp(argv[i], "--watch")) { /* observation only unless --auto */ }
        else { fprintf(stderr, "Usage: xiaomi-pen-status --status | --probe-api | --watch [--auto] | --menu\n"); return 64; }
    }
    if(previewPath) {
        [NSApplication sharedApplication];[NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        [NSApp finishLaunching];
        PenStatus *preview=[[PenStatus alloc] initAutomatic:NO menu:NO];[preview makeSettingsWindow];[preview tick];
        NSWindow *window=[preview valueForKey:@"controlWindow"];
        [window setFrameOrigin:NSMakePoint(-10000,-10000)];[window orderFront:nil];
        NSTabView *tabs=[preview valueForKey:@"controlTabs"];
        BOOL saved=YES;
        for(NSInteger i=0;i<tabs.numberOfTabViewItems;++i) {
            [preview selectPanelTab:((NSArray *)[preview valueForKey:@"tabButtons"])[i]];
            [window.contentView layoutSubtreeIfNeeded];[window displayIfNeeded];
            NSBitmapImageRep *bitmap=[window.contentView bitmapImageRepForCachingDisplayInRect:window.contentView.bounds];
            [window.contentView cacheDisplayInRect:window.contentView.bounds toBitmapImageRep:bitmap];
            NSData *png=[bitmap representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
            NSString *path=i?[[previewPath stringByDeletingPathExtension] stringByAppendingFormat:@"-%lu.png",(unsigned long)i]:previewPath;
            saved&=[png writeToFile:path atomically:YES];
        }
        [window orderOut:nil];
        PenDockCapsule *capsule=[PenDockCapsule new];
        for(NSString *kind in @[@"attached",@"removed",@"unknown"]) {
            [capsule configureDocked:![kind isEqual:@"removed"] battery:[kind isEqual:@"attached"]?@93:nil];
            [capsule setFrameOrigin:NSMakePoint(-10000,-10000)];[capsule orderFront:nil];
            [capsule.contentView layoutSubtreeIfNeeded];[capsule displayIfNeeded];
            NSBitmapImageRep *bitmap=[capsule.contentView bitmapImageRepForCachingDisplayInRect:capsule.contentView.bounds];
            [capsule.contentView cacheDisplayInRect:capsule.contentView.bounds toBitmapImageRep:bitmap];
            NSString *path=[[previewPath stringByDeletingPathExtension] stringByAppendingFormat:@"-dock-%@.png",kind];
            saved&=[[bitmap representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:path atomically:YES];
            [capsule orderOut:nil];
        }
        return saved?0:1;
    }
    if (once || probe) {
        NSDictionary *result = probe ? @{@"apiCompatible": @(nativeBluetoothClass() != Nil), @"bluetoothClientStarted": @NO} :
            @{@"backend": @"IOKit/ShengPenState", @"snapshot": powerSnapshot(),
              @"app_version":@"0.6",@"pressure_service":pressureSnapshot()};
        NSData *data = [NSJSONSerialization dataWithJSONObject:result options:NSJSONWritingPrettyPrinted error:NULL];
        puts([[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding].UTF8String);
        return probe ? ([result[@"apiCompatible"] boolValue] ? 0 : 2) : ([result[@"snapshot"] count] ? 0 : 2);
    }
    int lock = automatic ? instanceLock() : -1;
    if (automatic && lock < 0) {
        if(openWindow) {[[NSDistributedNotificationCenter defaultCenter] postNotificationName:@"org.unixnu.xiaomi-pen-status.show" object:nil];return 0;}
        fprintf(stderr, "xiaomi-pen-status: another connector is running or session lock unavailable\n"); return 73;
    }
    signal(SIGINT, stopSignal); signal(SIGTERM, stopSignal);
    if (menu) { [NSApplication sharedApplication]; [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory]; }
    PenStatus *status = [[PenStatus alloc] initAutomatic:automatic menu:menu];
    if (menu) NSApp.delegate = status;
    [status tick];
    if(openWindow)[status showSettings:nil];
    NSTimer *timer = [NSTimer timerWithTimeInterval:1 repeats:YES block:^(NSTimer *t) { (void)t; [status tick]; }];
    timer.tolerance=0.4;
    [[NSRunLoop mainRunLoop] addTimer:timer forMode:NSRunLoopCommonModes];
    if (menu) [NSApp run];
    else while (!stopping) [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.25]];
    [timer invalidate]; [status cleanup]; if (lock >= 0) close(lock); return 0;
} }
