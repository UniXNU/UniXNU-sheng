/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Aqua session helper that ensures pressing the power button / sleeping
 * actually locks the macOS screen (just like native macOS with Ask for Password
 * enabled), compensating for the stateless offline AppleKeyStore whose
 * nullKeybagUnlockForScreenLock would otherwise auto-dismiss kLWLockFromDisplayDim.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <dlfcn.h>
#include <syslog.h>
#include <unistd.h>

typedef void (*SACLockScreenImmediateFn)(void);

static io_connect_t g_root_port = IO_OBJECT_NULL;
static SACLockScreenImmediateFn g_sac_lock = NULL;
static int g_locked_before_sleep = 0;

static void load_sac_lock(void) {
    static const char *paths[] = {
        "/System/Library/PrivateFrameworks/login.framework/Versions/A/login",
        "/System/Library/PrivateFrameworks/login.framework/login",
        NULL
    };
    for (int i = 0; paths[i]; ++i) {
        void *handle = dlopen(paths[i], RTLD_LAZY | RTLD_LOCAL);
        if (!handle) continue;
        void *sym = dlsym(handle, "SACLockScreenImmediate");
        if (sym) {
            g_sac_lock = (SACLockScreenImmediateFn)sym;
            return;
        }
    }
    syslog(LOG_ERR, "sheng-fp-lock-agent: SACLockScreenImmediate symbol not found");
}

static int cf_dict_bool(CFDictionaryRef dict, CFStringRef key, int fallback) {
    if (!dict) return fallback;
    CFTypeRef v = CFDictionaryGetValue(dict, key);
    if (!v) return fallback;
    if (CFGetTypeID(v) == CFBooleanGetTypeID()) return CFBooleanGetValue((CFBooleanRef)v) ? 1 : 0;
    if (CFGetTypeID(v) == CFNumberGetTypeID()) {
        int n = 0;
        if (CFNumberGetValue((CFNumberRef)v, kCFNumberIntType, &n)) return n != 0;
    }
    return fallback;
}

static int session_state(int *on_console, int *screen_locked) {
    CFDictionaryRef dict = CGSessionCopyCurrentDictionary();
    if (!dict) return 0;
    if (on_console) *on_console = cf_dict_bool(dict, kCGSessionOnConsoleKey, 0);
    if (screen_locked) *screen_locked = cf_dict_bool(dict, CFSTR("CGSSessionScreenIsLocked"), 0);
    CFRelease(dict);
    return 1;
}

static int should_lock_on_sleep(void) {
    CFPropertyListRef val = CFPreferencesCopyAppValue(CFSTR("askForPassword"), CFSTR("com.apple.screensaver"));
    if (!val) return 1; /* Default to locking when preference is unset. */
    int enabled = 1;
    if (CFGetTypeID(val) == CFBooleanGetTypeID()) {
        enabled = CFBooleanGetValue((CFBooleanRef)val) ? 1 : 0;
    } else if (CFGetTypeID(val) == CFNumberGetTypeID()) {
        int n = 1;
        if (CFNumberGetValue((CFNumberRef)val, kCFNumberIntType, &n)) enabled = (n != 0);
    }
    CFRelease(val);
    return enabled;
}

static void lock_screen_now(int wait_for_lock) {
    if (!g_sac_lock) return;
    g_sac_lock();
    if (!wait_for_lock) return;
    for (int i = 0; i < 25; ++i) {
        int on_console = 0, locked = 0;
        if (session_state(&on_console, &locked) && locked) break;
        usleep(20000);
    }
}

static void wake_check_timer(CFRunLoopTimerRef timer, void *info) {
    (void)timer;
    (void)info;
    if (!g_locked_before_sleep) return;
    g_locked_before_sleep = 0;
    int on_console = 0, locked = 0;
    if (session_state(&on_console, &locked) && on_console && !locked && should_lock_on_sleep()) {
        syslog(LOG_NOTICE, "sheng-fp-lock-agent: re-enforcing screen lock after wake");
        lock_screen_now(0);
    }
}

static void power_callback(void *refcon, io_service_t service, natural_t msg_type, void *msg_arg) {
    (void)refcon;
    (void)service;
    switch (msg_type) {
    case kIOMessageCanSystemSleep:
        IOAllowPowerChange(g_root_port, (long)msg_arg);
        break;
    case kIOMessageSystemWillSleep: {
        int on_console = 0, locked = 0;
        if (session_state(&on_console, &locked) && on_console && should_lock_on_sleep()) {
            g_locked_before_sleep = 1;
            if (!locked) {
                syslog(LOG_NOTICE, "sheng-fp-lock-agent: locking screen before sleep");
                lock_screen_now(1);
            }
        } else {
            g_locked_before_sleep = 0;
        }
        IOAllowPowerChange(g_root_port, (long)msg_arg);
        break;
    }
    case kIOMessageSystemHasPoweredOn:
        if (g_locked_before_sleep) {
            CFRunLoopTimerRef timer = CFRunLoopTimerCreate(
                kCFAllocatorDefault, CFAbsoluteTimeGetCurrent() + 0.15, 0, 0, 0, wake_check_timer, NULL);
            if (timer) {
                CFRunLoopAddTimer(CFRunLoopGetCurrent(), timer, kCFRunLoopCommonModes);
                CFRelease(timer);
            }
        }
        break;
    default:
        break;
    }
}

int main(void) {
    openlog("sheng-fp-lock-agent", LOG_PID, LOG_AUTH);
    load_sac_lock();
    if (!g_sac_lock) return 1;

    IONotificationPortRef notify_port = NULL;
    io_object_t notifier = IO_OBJECT_NULL;
    g_root_port = IORegisterForSystemPower(NULL, &notify_port, power_callback, &notifier);
    if (g_root_port == IO_OBJECT_NULL || !notify_port) {
        syslog(LOG_ERR, "sheng-fp-lock-agent: IORegisterForSystemPower failed");
        return 1;
    }
    CFRunLoopAddSource(
        CFRunLoopGetCurrent(),
        IONotificationPortGetRunLoopSource(notify_port),
        kCFRunLoopCommonModes);
    syslog(LOG_NOTICE, "sheng-fp-lock-agent: started");
    CFRunLoopRun();
    return 0;
}
