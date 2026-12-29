// SPDX-License-Identifier: BSD-2-Clause-Patent
// Focus Pen companion daemon: manages per-service UserKeyMapping for side keys
// and publishes read-only kernel BLE pressure/button telemetry to status.json.
// Pressure and side-key HID reports are ingested directly in kernel space
// (NativeHidInput.cpp), so no IOHIDManagerOpen or Input Monitoring TCC permission is required.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <sys/sysctl.h>
#include <stdint.h>
#include <stdbool.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <mach/mach_time.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include "pen/FocusPenKeymap.h"

static volatile sig_atomic_t stopping;
static uint32_t currentPressure, buttons;
static uint64_t reportCount, lastReportMs, lastPublishMs, attachedDevices;
static int bridgeError, keymapError;
static unsigned keymapOptions;
static bool keymapDirty = true;
static IOHIDEventSystemClientRef eventClient;
static CFMutableDictionaryRef keymapRecords;
static uint64_t nextKeymapMs;

static uint64_t nowMs(void) {
    static mach_timebase_info_data_t tb;
    if (!tb.denom) mach_timebase_info(&tb);
    uint64_t ticks = mach_absolute_time();
    return (ticks / tb.denom * tb.numer + ticks % tb.denom * tb.numer / tb.denom) / 1000000;
}

static void stopSignal(int number) { (void)number; stopping = 1; }

static void submit(uint32_t kind, uint32_t value) {
    uint32_t sample[] = {kind, value};
    static int lastError;
    int error = sysctlbyname("kern.unixnu_pen_input", NULL, NULL, sample, sizeof sample) ? errno : 0;
    bridgeError = error;
    if (error && error != lastError) fprintf(stderr, "unixnu-focus-pen: pen bridge: %s\n", strerror(error));
    lastError = error;
}

static void pollKernelTelemetry(void) {
    uint64_t state[6] = {0};
    size_t size = sizeof state;
    if (sysctlbyname("kern.unixnu_pen_ble_state", state, &size, NULL, 0) == 0 &&
        size == sizeof state && state[0] == 1) {
        const uint64_t prevDevices = attachedDevices;
        attachedDevices = state[1];
        currentPressure = state[2] <= 8191 ? (uint32_t)state[2] : 8191u;
        buttons = state[3] <= 7 ? (uint32_t)state[3] : 0u;
        reportCount = state[4];
        lastReportMs = state[5];
        bridgeError = 0;
        if (attachedDevices != prevDevices) {
            keymapDirty = true;
            nextKeymapMs = 0;
            if (!attachedDevices) {
                keymapOptions = 0;
                submit(2, 0);
            }
        }
    } else {
        bridgeError = errno ? errno : ENOENT;
        attachedDevices = 0;
        currentPressure = 0;
        buttons = 0;
    }
}

// Anonymous, read-only health data. Never used to authorize pairing or input.
static void publishStatus(bool running) {
    const char *directory = "/private/var/run/unixnu-focus-pen";
    if (geteuid() != 0) return;
    if (mkdir(directory, 0755) && errno != EEXIST) return;
    int dir = open(directory, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (dir < 0) return;
    if (fstat(dir, &st) || !S_ISDIR(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022)) {
        close(dir);
        return;
    }
    char temporary[64], body[768];
    snprintf(temporary, sizeof temporary, "status.%ld.tmp", (long)getpid());
    int fd = openat(dir, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) {
        close(dir);
        return;
    }
    const uint64_t now = nowMs();
    const uint64_t clampedReportMs = lastReportMs <= now ? lastReportMs : now;
    int n = snprintf(body, sizeof body,
        "{\"version\":1,\"running\":%s,\"sampled_ms\":%llu,\"last_report_ms\":%llu,"
        "\"reports\":%llu,\"pressure\":%u,\"buttons\":%u,\"devices\":%llu,"
        "\"input_result\":0,\"bridge_error\":%d,\"input_access\":0,\"kernel_intake\":1,"
        "\"keymap_options\":%u,\"keymap_error\":%d}\n",
        running ? "true" : "false", (unsigned long long)now, (unsigned long long)clampedReportMs,
        (unsigned long long)reportCount, currentPressure, buttons, (unsigned long long)attachedDevices,
        bridgeError, keymapOptions, keymapError);
    bool success = n > 0 && (size_t)n < sizeof body && fchmod(fd, 0644) == 0;
    size_t written = 0;
    while (success && written < (size_t)n) {
        ssize_t count = write(fd, body + written, (size_t)n - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) success = false;
        else written += (size_t)count;
    }
    if (close(fd)) success = false;
    if (success) success = renameat(dir, temporary, dir, "status.json") == 0;
    if (!success) unlinkat(dir, temporary, 0);
    close(dir);
    lastPublishMs = now;
}

static void restoreKeymaps(void) {
    if (!keymapRecords) return;
    const CFIndex count = CFDictionaryGetCount(keymapRecords);
    const void **records = calloc((size_t)count, sizeof(void *));
    if (records) {
        CFDictionaryGetKeysAndValues(keymapRecords, NULL, records);
        for (CFIndex i = 0; i < count; ++i) {
            CFDictionaryRef record = records[i];
            IOHIDServiceClientRef service = (IOHIDServiceClientRef)CFDictionaryGetValue(record, CFSTR("service"));
            CFTypeRef current = IOHIDServiceClientCopyProperty(service, CFSTR("UserKeyMapping"));
            if (current && CFEqual(current, CFDictionaryGetValue(record, CFSTR("applied"))))
                IOHIDServiceClientSetProperty(service, CFSTR("UserKeyMapping"),
                                              CFDictionaryGetValue(record, CFSTR("original")));
            if (current) CFRelease(current);
        }
        free(records);
    }
    CFRelease(keymapRecords);
    keymapRecords = NULL;
}

static void updateKeymaps(uint64_t now) {
    unsigned options = 0;
    size_t size = sizeof options;
    if (sysctlbyname("kern.unixnu_pen_motion", &options, &size, NULL, 0) || !pen_motion_valid(options)) return;
    if (options != keymapOptions) keymapDirty = true;
    if (!keymapDirty || buttons || now < nextKeymapMs) return;
    nextKeymapMs = now + 1000;
    if (!attachedDevices) {
        nextKeymapMs = now + 3000;
        keymapOptions = 0;
        submit(2, 0);
        return;
    }
    if (!eventClient) eventClient = IOHIDEventSystemClientCreateSimpleClient(NULL);
    if (!keymapRecords) keymapRecords = CFDictionaryCreateMutable(NULL, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFArrayRef services = eventClient ? IOHIDEventSystemClientCopyServices(eventClient) : NULL;
    unsigned matched = 0;
    bool ok = services && keymapRecords;
    for (CFIndex i = 0; ok && i < CFArrayGetCount(services); ++i) {
        IOHIDServiceClientRef service = (IOHIDServiceClientRef)CFArrayGetValueAtIndex(services, i);
        if (!penKeyboardService(service)) continue;
        ++matched;
        CFTypeRef identifier = IOHIDServiceClientGetRegistryID(service);
        CFDictionaryRef old = identifier ? CFDictionaryGetValue(keymapRecords, identifier) : NULL;
        CFTypeRef original = old ? CFRetain(CFDictionaryGetValue(old, CFSTR("original"))) :
            IOHIDServiceClientCopyProperty(service, CFSTR("UserKeyMapping"));
        if (!original) original = CFArrayCreate(NULL, NULL, 0, &kCFTypeArrayCallBacks);
        CFMutableArrayRef map = penKeymap(original, options);
        ok = identifier && map && IOHIDServiceClientSetProperty(service, CFSTR("UserKeyMapping"), map);
        CFTypeRef actual = ok ? IOHIDServiceClientCopyProperty(service, CFSTR("UserKeyMapping")) : NULL;
        ok = ok && actual && CFEqual(actual, map);
        if (ok) {
            const void *keys[] = {CFSTR("service"), CFSTR("original"), CFSTR("applied")};
            const void *values[] = {service, original, map};
            CFDictionaryRef record = CFDictionaryCreate(NULL, keys, values, 3,
                &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            if (record) {
                CFDictionarySetValue(keymapRecords, identifier, record);
                CFRelease(record);
            } else {
                ok = false;
            }
        }
        if (actual) CFRelease(actual);
        if (map) CFRelease(map);
        if (original) CFRelease(original);
    }
    if (services && keymapRecords) {
        CFIndex count = CFDictionaryGetCount(keymapRecords);
        const void **identifiers = calloc((size_t)count, sizeof(void *));
        if (identifiers) {
            CFDictionaryGetKeysAndValues(keymapRecords, identifiers, NULL);
            for (CFIndex i = 0; i < count; ++i) {
                bool live = false;
                for (CFIndex j = 0; j < CFArrayGetCount(services); ++j) {
                    CFTypeRef id = IOHIDServiceClientGetRegistryID((IOHIDServiceClientRef)CFArrayGetValueAtIndex(services, j));
                    if (id && CFEqual(id, identifiers[i])) { live = true; break; }
                }
                if (!live) CFDictionaryRemoveValue(keymapRecords, identifiers[i]);
            }
            free(identifiers);
        }
    }
    if (services) CFRelease(services);
    keymapError = ok && matched ? 0 : ENODEV;
    keymapOptions = keymapError ? 0 : options;
    submit(2, keymapOptions);
    keymapDirty = keymapError != 0;
    if (keymapDirty) nextKeymapMs = now + 5000;
}

int main(void) {
    signal(SIGINT, stopSignal);
    signal(SIGTERM, stopSignal);
    pollKernelTelemetry();
    publishStatus(true);
    uint64_t lastPubDevices = UINT64_MAX;
    uint32_t lastPubButtons = UINT32_MAX, lastPubPressure = UINT32_MAX;
    unsigned lastPubKeymap = UINT_MAX;
    int lastPubBridgeErr = INT_MIN, lastPubKeymapErr = INT_MIN;
    while (!stopping) {
        const uint64_t preNow = nowMs();
        const bool activeBefore = (buttons != 0) ||
            (lastReportMs && preNow >= lastReportMs && preNow - lastReportMs < 3000);
        const double sleepSec = activeBefore ? 0.25 : (attachedDevices ? 1.0 : 3.0);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, sleepSec, false);
        pollKernelTelemetry();
        const uint64_t now = nowMs();
        updateKeymaps(now);
        const bool active = (buttons != 0) ||
            (lastReportMs && now >= lastReportMs && now - lastReportMs < 3000);
        const bool changed = (attachedDevices != lastPubDevices) ||
            (buttons != lastPubButtons) ||
            (currentPressure != lastPubPressure) ||
            (keymapOptions != lastPubKeymap) ||
            (bridgeError != lastPubBridgeErr) ||
            (keymapError != lastPubKeymapErr);
        const uint64_t period = active ? 250 : (attachedDevices ? 5000 : 30000);
        if (changed || now - lastPublishMs >= period) {
            publishStatus(true);
            lastPubDevices = attachedDevices;
            lastPubButtons = buttons;
            lastPubPressure = currentPressure;
            lastPubKeymap = keymapOptions;
            lastPubBridgeErr = bridgeError;
            lastPubKeymapErr = keymapError;
        }
    }
    submit(2, 0);
    restoreKeymaps();
    if (eventClient) CFRelease(eventClient);
    currentPressure = buttons = 0;
    publishStatus(false);
    return 0;
}
