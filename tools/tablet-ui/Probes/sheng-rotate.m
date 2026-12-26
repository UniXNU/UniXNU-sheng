// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-userspace macOS display rotation & touch-coordinate probe for sheng (3048x2032 panel).
// Structure adapted from OPPO OPPO-Pad-Mini-macOS-Release tools/tablet/opd-display-rotate.m
// (BSD-2-Clause-Patent); geometry generalized so it never assumes portrait 1680x2520.
//
// Build: xcrun clang -arch arm64 -O2 -fobjc-arc -framework Cocoa -framework CoreGraphics \
//          tools/tablet-ui/Probes/sheng-rotate.m -o sheng-rotate
// Usage:
//   sheng-rotate status
//   sheng-rotate <0|90|180|270|--reset> [--api=auto|mp|sls] [--keep-size] [--scale=2.0] [--display=0xID]
//   sheng-rotate probe-touch [seconds] [--max-events=N]

#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>
#import <dlfcn.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mach/mach_time.h>

typedef CGError (*SLSSetDisplayRotationFn)(CGDirectDisplayID display, uint32_t rotation);

static CGDirectDisplayID explicitDisplay = kCGNullDirectDisplay;

static CGDirectDisplayID resolveBuiltinDisplayID(void) {
    if (explicitDisplay != kCGNullDirectDisplay) return explicitDisplay;
    CGDirectDisplayID ids[32] = {0};
    uint32_t count = 0;
    if (CGGetOnlineDisplayList(32, ids, &count) == kCGErrorSuccess && count > 0) {
        for (uint32_t i = 0; i < count; i++) {
            if (CGDisplayIsBuiltin(ids[i])) return ids[i];
        }
        for (uint32_t i = 0; i < count; i++) {
            size_t w = CGDisplayPixelsWide(ids[i]), h = CGDisplayPixelsHigh(ids[i]);
            size_t sw = w < h ? w : h, lw = w < h ? h : w;
            if (sw == 2032 && lw == 3048) return ids[i];
        }
    }
    return CGMainDisplayID();
}

static double now_ms(void) {
    static mach_timebase_info_data_t tb = {0, 0};
    if (tb.denom == 0) mach_timebase_info(&tb);
    return (double)mach_absolute_time() * (double)tb.numer / (double)tb.denom / 1e6;
}

static double currentBackingScale(CGDirectDisplayID d) {
    CGDisplayModeRef cur = CGDisplayCopyDisplayMode(d);
    if (!cur) return 2.0;
    size_t w = CGDisplayModeGetWidth(cur), pw = CGDisplayModeGetPixelWidth(cur);
    CGDisplayModeRelease(cur);
    return (w > 0) ? ((double)pw / (double)w) : 2.0;
}

static void printDisplayStatus(const char *tag, CGDirectDisplayID d) {
    double rot = CGDisplayRotation(d);
    CGRect bounds = CGDisplayBounds(d);
    CGDisplayModeRef cur = CGDisplayCopyDisplayMode(d);
    size_t w = 0, h = 0, pw = 0, ph = 0;
    double hz = 0.0;
    if (cur) {
        w = CGDisplayModeGetWidth(cur);
        h = CGDisplayModeGetHeight(cur);
        pw = CGDisplayModeGetPixelWidth(cur);
        ph = CGDisplayModeGetPixelHeight(cur);
        hz = CGDisplayModeGetRefreshRate(cur);
        CGDisplayModeRelease(cur);
    }
    double scale = (w > 0) ? ((double)pw / (double)w) : 0.0;
    printf("[%s] id=0x%x builtin=%d main=%d online_rot=%.0f bounds=(%.0f,%.0f %.0fx%.0f) mode=%zux%zu pt (%zux%zu px @ %.1f Hz, backing=%.2fx)\n",
           tag, d, CGDisplayIsBuiltin(d), d == CGMainDisplayID(), rot,
           bounds.origin.x, bounds.origin.y, bounds.size.width, bounds.size.height,
           w, h, pw, ph, hz, scale);
    fflush(stdout);
}

static id loadMPDisplay(CGDirectDisplayID d, BOOL verbose) {
    void *h = dlopen("/System/Library/PrivateFrameworks/MonitorPanel.framework/MonitorPanel", RTLD_NOW);
    if (!h) {
        if (verbose) fprintf(stderr, "[mp] dlopen failed: %s\n", dlerror());
        return nil;
    }
    Class mgrCls = NSClassFromString(@"MPDisplayMgr");
    if (!mgrCls) {
        if (verbose) fprintf(stderr, "[mp] MPDisplayMgr class not found\n");
        return nil;
    }
    id mgr = [[mgrCls alloc] init];
    if (!mgr) return nil;
    id mp = nil;
    SEL selWithID = NSSelectorFromString(@"displayWithID:");
    if ([mgr respondsToSelector:selWithID]) {
        mp = ((id (*)(id, SEL, int))objc_msgSend)(mgr, selWithID, (int)d);
    }
    if (!mp && [mgr respondsToSelector:NSSelectorFromString(@"mainDisplay")]) {
        mp = ((id (*)(id, SEL))objc_msgSend)(mgr, NSSelectorFromString(@"mainDisplay"));
    }
    if (mp && verbose) {
        BOOL canRot = NO, hasSens = NO;
        int mpOrient = -1, mpID = -1;
        if ([mp respondsToSelector:NSSelectorFromString(@"canChangeOrientation")])
            canRot = ((BOOL (*)(id, SEL))objc_msgSend)(mp, NSSelectorFromString(@"canChangeOrientation"));
        if ([mp respondsToSelector:NSSelectorFromString(@"hasRotationSensor")])
            hasSens = ((BOOL (*)(id, SEL))objc_msgSend)(mp, NSSelectorFromString(@"hasRotationSensor"));
        if ([mp respondsToSelector:NSSelectorFromString(@"orientation")])
            mpOrient = ((int (*)(id, SEL))objc_msgSend)(mp, NSSelectorFromString(@"orientation"));
        if ([mp respondsToSelector:NSSelectorFromString(@"displayID")])
            mpID = ((int (*)(id, SEL))objc_msgSend)(mp, NSSelectorFromString(@"displayID"));
        printf("[mp] MPDisplay id=0x%x canChangeOrientation=%d orientation=%d hasRotationSensor=%d\n",
               mpID, canRot ? 1 : 0, mpOrient, hasSens ? 1 : 0);
        fflush(stdout);
    }
    return mp;
}

// Restore previous point dimensions (swapped for 90/270 if landscape flips) and backing scale.
static int applyTargetPointSize(CGDirectDisplayID d, double targetScale, size_t prevW, size_t prevH, int targetDeg) {
    if (targetScale <= 0.5) return 0;
    CGDisplayModeRef cur = CGDisplayCopyDisplayMode(d);
    if (!cur) return -1;
    size_t cw = CGDisplayModeGetWidth(cur), ch = CGDisplayModeGetHeight(cur);
    CGDisplayModeRelease(cur);

    BOOL prevLandscape = (prevW >= prevH);
    BOOL nowLandscape = ((targetDeg % 180) == 0);
    size_t tw = (prevLandscape == nowLandscape) ? prevW : prevH;
    size_t th = (prevLandscape == nowLandscape) ? prevH : prevW;
    (void)cw; (void)ch;

    NSDictionary *opts = @{(__bridge NSString *)kCGDisplayShowDuplicateLowResolutionModes: @YES};
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(d, (__bridge CFDictionaryRef)opts);
    if (!modes) return -1;

    CGDisplayModeRef best = NULL;
    double bestScore = 1e9;
    for (CFIndex i = 0; i < CFArrayGetCount(modes); i++) {
        CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
        size_t w = CGDisplayModeGetWidth(m), h = CGDisplayModeGetHeight(m);
        size_t pw = CGDisplayModeGetPixelWidth(m);
        if (w != tw || h != th) continue;
        double modeScale = (double)pw / (double)w;
        double score = fabs(modeScale - targetScale) * 1000.0;
        if (score < bestScore) {
            bestScore = score;
            best = m;
        }
    }

    int rc = 0;
    if (best) {
        printf("[mode] restore %zux%zu pt (scale=%.2fx)\n", tw, th, (double)CGDisplayModeGetPixelWidth(best) / (double)tw);
        fflush(stdout);
        CGDisplayConfigRef cfg = NULL;
        CGBeginDisplayConfiguration(&cfg);
        CGConfigureDisplayWithDisplayMode(cfg, d, best, NULL);
        CGError err = CGCompleteDisplayConfiguration(cfg, kCGConfigureForSession);
        printf("[mode] CGCompleteDisplayConfiguration -> err=%d\n", err);
        rc = (err == kCGErrorSuccess) ? 0 : (int)err;
    } else {
        printf("[mode] no mode matching %zux%zu pt; leaving WindowServer mode untouched\n", tw, th);
        fflush(stdout);
    }
    CFRelease(modes);
    return rc;
}

@interface ShengTouchProbeView : NSView
@property (nonatomic, assign) int eventCount;
@property (nonatomic, assign) int maxEvents;
@end

@implementation ShengTouchProbeView
- (BOOL)acceptsFirstMouse:(NSEvent *)event { return YES; }
- (void)logEvent:(const char *)kind event:(NSEvent *)ev {
    CGDirectDisplayID d = resolveBuiltinDisplayID();
    CGRect b = CGDisplayBounds(d);
    double rot = CGDisplayRotation(d);
    CGPoint cgLoc = CGEventGetLocation([ev CGEvent]);
    double nx = b.size.width  > 0 ? (cgLoc.x - b.origin.x) / b.size.width  : 0.0;
    double ny = b.size.height > 0 ? (cgLoc.y - b.origin.y) / b.size.height : 0.0;
    printf("[touch-probe] #%d %s rot=%.0f bounds=%.0fx%.0f cg=(%.1f,%.1f) norm=(%.3f,%.3f) subtype=%ld\n",
           self.eventCount + 1, kind, rot, b.size.width, b.size.height,
           cgLoc.x, cgLoc.y, nx, ny, (long)ev.subtype);
    fflush(stdout);
    self.eventCount++;
    if (self.maxEvents > 0 && self.eventCount >= self.maxEvents) {
        [NSApp stop:nil];
    }
}
- (void)mouseDown:(NSEvent *)ev { [self logEvent:"mouseDown" event:ev]; }
- (void)rightMouseDown:(NSEvent *)ev { [self logEvent:"rightMouseDown" event:ev]; }
@end

static int runTouchProbe(double seconds, int maxEvents) {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    CGDirectDisplayID d = resolveBuiltinDisplayID();
    printDisplayStatus("probe-start", d);
    NSScreen *scr = [NSScreen mainScreen];
    NSRect frame = scr ? scr.frame : NSMakeRect(0, 0, 1524, 1016);
    NSWindow *win = [[NSWindow alloc] initWithContentRect:frame
                                                styleMask:NSWindowStyleMaskBorderless
                                                  backing:NSBackingStoreBuffered
                                                    defer:NO];
    [win setLevel:NSScreenSaverWindowLevel];
    [win setOpaque:NO];
    [win setBackgroundColor:[NSColor colorWithWhite:0.0 alpha:0.02]];
    [win setIgnoresMouseEvents:NO];
    [win setCollectionBehavior:NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary];

    ShengTouchProbeView *view = [[ShengTouchProbeView alloc] initWithFrame:NSMakeRect(0, 0, frame.size.width, frame.size.height)];
    view.maxEvents = maxEvents;
    [win setContentView:view];
    [win makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];

    printf("[probe-ready] listening %.1fs maxEvents=%d frame=(%.0f,%.0f %.0fx%.0f) — tap corners/edges with finger\n",
           seconds, maxEvents, frame.origin.x, frame.origin.y, frame.size.width, frame.size.height);
    fflush(stdout);

    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(seconds * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        [NSApp stop:nil];
        NSEvent *dummy = [NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                            location:NSZeroPoint
                                       modifierFlags:0
                                           timestamp:0
                                        windowNumber:0
                                             context:nil
                                             subtype:0
                                               data1:0
                                               data2:0];
        [NSApp postEvent:dummy atStart:YES];
    });
    [NSApp run];
    printf("[probe-done] events=%d\n", view.eventCount);
    fflush(stdout);
    return 0;
}

static int tryRotate(CGDirectDisplayID d, int targetDeg, const char *api) {
    if (strcmp(api, "mp") == 0) {
        id mp = loadMPDisplay(d, YES);
        if (!mp) {
            fprintf(stderr, "[mp] failed to load MPDisplay\n");
            return 3;
        }
        SEL selSet = NSSelectorFromString(@"setOrientation:");
        if (![mp respondsToSelector:selSet]) {
            fprintf(stderr, "[mp] setOrientation: missing\n");
            return 3;
        }
        ((void (*)(id, SEL, int))objc_msgSend)(mp, selSet, targetDeg);
        return 0;
    } else if (strcmp(api, "sls") == 0) {
        void *sls = dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight", RTLD_NOW);
        SLSSetDisplayRotationFn fn = sls ? (SLSSetDisplayRotationFn)dlsym(sls, "SLSSetDisplayRotation") : NULL;
        if (!fn) {
            fprintf(stderr, "[sls] SLSSetDisplayRotation not found\n");
            return 3;
        }
        CGError err = fn(d, (uint32_t)targetDeg);
        printf("[sls] SLSSetDisplayRotation(0x%x, %d) -> err=%d\n", d, targetDeg, err);
        fflush(stdout);
        return (err == kCGErrorSuccess) ? 0 : (int)err;
    }
    return 2;
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        for (int i = 1; i < argc; i++) {
            if (strncmp(argv[i], "--display=", 10) == 0) {
                explicitDisplay = (CGDirectDisplayID)strtoul(argv[i] + 10, NULL, 0);
            }
        }

        if (argc < 2 || strcmp(argv[1], "status") == 0) {
            CGDirectDisplayID ids[32] = {0};
            uint32_t count = 0;
            printf("=== online displays ===\n");
            if (CGGetOnlineDisplayList(32, ids, &count) == kCGErrorSuccess) {
                for (uint32_t i = 0; i < count; i++) printDisplayStatus("display", ids[i]);
            }
            CGDirectDisplayID d = resolveBuiltinDisplayID();
            printf("=== selected builtin ===\n");
            printDisplayStatus("selected", d);
            (void)loadMPDisplay(d, YES);
            void *sls = dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight", RTLD_NOW);
            void *fn = sls ? dlsym(sls, "SLSSetDisplayRotation") : NULL;
            printf("[sls] SLSSetDisplayRotation=%s\n", fn ? "AVAILABLE" : "MISSING");
            return 0;
        }

        if (strcmp(argv[1], "probe-touch") == 0) {
            double sec = (argc >= 3 && argv[2][0] != '-') ? atof(argv[2]) : 10.0;
            int maxEv = 0;
            for (int i = 2; i < argc; i++) {
                if (strncmp(argv[i], "--max-events=", 13) == 0) maxEv = atoi(argv[i] + 13);
            }
            return runTouchProbe(sec, maxEv);
        }

        int targetDeg = -1;
        const char *api = "auto";
        BOOL keepSize = YES;
        double explicitScale = 0.0;

        for (int i = 1; i < argc; i++) {
            if (strcmp(argv[i], "--reset") == 0) targetDeg = 0;
            else if (strcmp(argv[i], "0") == 0 || strcmp(argv[i], "90") == 0 ||
                     strcmp(argv[i], "180") == 0 || strcmp(argv[i], "270") == 0) targetDeg = atoi(argv[i]);
            else if (strncmp(argv[i], "--api=", 6) == 0) api = argv[i] + 6;
            else if (strcmp(argv[i], "--keep-size") == 0) keepSize = YES;
            else if (strcmp(argv[i], "--no-keep-size") == 0) keepSize = NO;
            else if (strncmp(argv[i], "--scale=", 8) == 0) explicitScale = atof(argv[i] + 8);
        }

        if (targetDeg < 0) {
            fprintf(stderr, "Usage: %s [status | <0|90|180|270|--reset> [--api=auto|mp|sls] [--keep-size|--no-keep-size] [--scale=2.0] [--display=0xID] | probe-touch [sec]]\n", argv[0]);
            return 2;
        }

        CGDirectDisplayID d = resolveBuiltinDisplayID();
        CGDisplayModeRef cm = CGDisplayCopyDisplayMode(d);
        size_t prevW = cm ? CGDisplayModeGetWidth(cm) : 0, prevH = cm ? CGDisplayModeGetHeight(cm) : 0;
        if (cm) CGDisplayModeRelease(cm);
        double prevScale = explicitScale > 0.5 ? explicitScale : currentBackingScale(d);

        printDisplayStatus("before", d);
        double t0 = now_ms();
        int rc = 0;
        if (strcmp(api, "auto") == 0) {
            rc = tryRotate(d, targetDeg, "mp");
            if (rc != 0) {
                printf("[auto] mp API failed rc=%d; falling back to sls\n", rc);
                rc = tryRotate(d, targetDeg, "sls");
            }
        } else {
            rc = tryRotate(d, targetDeg, api);
        }

        double dt = now_ms() - t0;
        printf("[rotate] api=%s target=%d elapsed_ms=%.1f\n", api, targetDeg, dt);
        usleep(150000);
        printDisplayStatus("after", d);

        if (keepSize && prevW > 0) {
            (void)applyTargetPointSize(d, prevScale, prevW, prevH, targetDeg);
            usleep(100000);
            printDisplayStatus("after-size", d);
        }
        printf("[result] verify visually: screen orientation, HiDPI sharpness, cursor lag, black screen or tearing.\n");
        return rc;
    }
}
