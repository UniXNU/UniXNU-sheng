// SPDX-License-Identifier: BSD-2-Clause-Patent
// Probe whether sheng macOS allows pure-userspace IOHIDUserDevice creation and report injection.
// Run both plain and entitlement-signed builds (build script emits sheng-hid-probe and sheng-hid-probe-ent),
// and run as normal user and with `sudo` to map kernel entitlement/root policy.

#import <CoreFoundation/CoreFoundation.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOKit/hid/IOHIDKeys.h>
#import <IOKit/hid/IOHIDDevice.h>
#import <IOKit/hidsystem/IOHIDUserDevice.h>
#include <dlfcn.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const uint8_t kDesc[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01,
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x08, 0x81, 0x01,
    0x95, 0x05, 0x75, 0x01, 0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91, 0x02,
    0x95, 0x01, 0x75, 0x03, 0x91, 0x01,
    0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x26, 0xFF, 0x00,
    0x05, 0x07, 0x19, 0x00, 0x29, 0xE7, 0x81, 0x00,
    0xC0
};

static NSDictionary *makeProps(void) {
    NSData *desc = [NSData dataWithBytes:kDesc length:sizeof(kDesc)];
    return @{
        @(kIOHIDReportDescriptorKey): desc,
        @(kIOHIDVendorIDKey): @0x0627,
        @(kIOHIDProductIDKey): @0x0001,
        @(kIOHIDManufacturerKey): @"ShengProbe",
        @(kIOHIDProductKey): @"Sheng HID Probe Keyboard",
        @(kIOHIDCountryCodeKey): @0,
        @"PrimaryUsagePage": @1,
        @"PrimaryUsage": @6,
    };
}

static int countKernelDevices(void) {
    CFMutableDictionaryRef m = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(m, CFSTR("VendorID"), (__bridge CFTypeRef)@0x0627);
    CFDictionarySetValue(m, CFSTR("ProductID"), (__bridge CFTypeRef)@1);
    io_iterator_t it = 0;
    kern_return_t kr = IOServiceGetMatchingServices(kIOMainPortDefault, m, &it);
    int count = 0;
    if (kr == KERN_SUCCESS && it) {
        io_object_t obj;
        while ((obj = IOIteratorNext(it)) != IO_OBJECT_NULL) {
            count++;
            IOObjectRelease(obj);
        }
        IOObjectRelease(it);
    }
    return count;
}

typedef IOHIDUserDeviceRef (*LegacyCreateFn)(CFAllocatorRef, CFDictionaryRef);

static IOHIDUserDeviceRef tryCreate(BOOL verbose, int *outMethod) {
    NSDictionary *props = makeProps();
    *outMethod = 0;

    IOHIDUserDeviceRef d0 = IOHIDUserDeviceCreateWithProperties(kCFAllocatorDefault, (__bridge CFDictionaryRef)props, 0);
    if (verbose) printf("[try1] IOHIDUserDeviceCreateWithProperties(options=0) -> %s\n", d0 ? "OK" : "NULL");
    if (d0) { *outMethod = 1; return d0; }

    IOHIDUserDeviceRef d1 = IOHIDUserDeviceCreateWithProperties(kCFAllocatorDefault, (__bridge CFDictionaryRef)props, IOHIDUserDeviceOptionsCreateOnActivate);
    if (verbose) printf("[try2] IOHIDUserDeviceCreateWithProperties(CreateOnActivate) -> %s\n", d1 ? "OK" : "NULL");
    if (d1) {
        dispatch_queue_t q = dispatch_queue_create("org.unixnu.sheng.probe.hidq", DISPATCH_QUEUE_SERIAL);
        IOHIDUserDeviceSetDispatchQueue(d1, q);
        IOHIDUserDeviceRegisterGetReportBlock(d1, ^IOReturn(IOHIDReportType type, uint32_t reportID, uint8_t *report, CFIndex *reportLength) {
            if (*reportLength >= 9) { memset(report, 0, 9); report[0] = 1; *reportLength = 9; return kIOReturnSuccess; }
            return kIOReturnUnsupported;
        });
        IOHIDUserDeviceRegisterSetReportBlock(d1, ^IOReturn(IOHIDReportType type, uint32_t reportID, const uint8_t *report, CFIndex reportLength) {
            return kIOReturnSuccess;
        });
        IOHIDUserDeviceActivate(d1);
        *outMethod = 2;
        return d1;
    }

    void *h = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_LAZY | RTLD_NOLOAD);
    LegacyCreateFn legacyCreate = h ? (LegacyCreateFn)dlsym(h, "IOHIDUserDeviceCreate") : NULL;
    if (legacyCreate) {
        IOHIDUserDeviceRef d2 = legacyCreate(kCFAllocatorDefault, (__bridge CFDictionaryRef)props);
        if (verbose) printf("[try3] legacy IOHIDUserDeviceCreate -> %s\n", d2 ? "OK" : "NULL");
        if (d2) { *outMethod = 3; return d2; }
    } else {
        if (verbose) printf("[try3] legacy IOHIDUserDeviceCreate symbol not found\n");
    }
    return NULL;
}

static int sendHIDUsageChar(IOHIDUserDeviceRef dev, uint8_t usage) {
    uint8_t down[9] = {1, 0, 0, usage, 0, 0, 0, 0, 0};
    uint8_t up[9]   = {1, 0, 0, 0,     0, 0, 0, 0, 0};
    IOReturn kr1 = IOHIDUserDeviceHandleReportWithTimeStamp(dev, mach_absolute_time(), down, 9);
    usleep(50000);
    IOReturn kr2 = IOHIDUserDeviceHandleReportWithTimeStamp(dev, mach_absolute_time(), up, 9);
    usleep(35000);
    return (kr1 == kIOReturnSuccess && kr2 == kIOReturnSuccess) ? 0 : (int)(kr1 ? kr1 : kr2);
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        printf("uid=%d euid=%d entitlement_sign_check: check code signature externally if needed\n", getuid(), geteuid());
        fflush(stdout);

        if (argc >= 2 && strcmp(argv[1], "type-test") == 0) {
            int method = 0;
            IOHIDUserDeviceRef dev = tryCreate(YES, &method);
            if (!dev) {
                printf("RESULT type-test=FAIL_CREATE (IOHIDUserDevice not allowed)\n");
                return 10;
            }
            usleep(300000);
            printf("Created virtual keyboard via method=%d; kernel HID instances with 0x0627:0x0001 = %d\n", method, countKernelDevices());
            printf(">>> 请在 5 秒内点击备忘录/文本编辑器，让光标处于输入状态 <<<\n");
            fflush(stdout);
            for (int s = 5; s >= 1; s--) { printf("  %d...\n", s); fflush(stdout); sleep(1); }

            // "sheng ok" : s=0x16 h=0x0B e=0x08 n=0x11 g=0x0A space=0x2C o=0x12 k=0x0E
            const uint8_t seq[] = {0x16, 0x0B, 0x08, 0x11, 0x0A, 0x2C, 0x12, 0x0E, 0x2C};
            int errors = 0;
            for (size_t i = 0; i < sizeof(seq); i++) {
                int rc = sendHIDUsageChar(dev, seq[i]);
                if (rc != 0) errors++;
            }
            uint8_t zero[9] = {1,0,0,0,0,0,0,0,0};
            IOHIDUserDeviceHandleReportWithTimeStamp(dev, mach_absolute_time(), zero, 9);
            if (method == 2) IOHIDUserDeviceCancel(dev);
            CFRelease(dev);
            usleep(100000);
            printf("RESULT type-test=%s errors=%d (check if \"sheng ok\" appeared in focused text field)\n",
                   errors == 0 ? "SENT_OK" : "HANDLE_REPORT_ERROR", errors);
            return errors == 0 ? 0 : 11;
        }

        int method = 0;
        IOHIDUserDeviceRef dev = tryCreate(YES, &method);
        if (!dev) {
            printf("RESULT iohid_create=FAIL_ALL_METHODS kernel_instances=%d\n", countKernelDevices());
            printf("SUMMARY: IOHIDUserDevice is NOT usable in this signature/session context. Route A falls back to CGEventPost.\n");
            return 10;
        }
        usleep(200000);
        int afterCount = countKernelDevices();
        uint8_t zero[9] = {1,0,0,0,0,0,0,0,0};
        IOReturn kr = IOHIDUserDeviceHandleReportWithTimeStamp(dev, mach_absolute_time(), zero, 9);
        printf("RESULT iohid_create=OK method=%d kernel_instances=%d handle_report_kr=0x%x\n", method, afterCount, kr);
        if (method == 2) IOHIDUserDeviceCancel(dev);
        CFRelease(dev);
        usleep(100000);
        printf("RESULT kernel_instances_after_release=%d\n", countKernelDevices());
        printf("SUMMARY: IOHIDUserDevice works! Next run: sudo sheng-hid-probe-ent  (or non-root), then 'sheng-hid-probe type-test' to test live typing.\n");
        return kr == kIOReturnSuccess ? 0 : 12;
    }
}
