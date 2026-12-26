// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sheng Route A userspace bridge compatible with OPPO Keyboard/*.swift.
// Pure userspace: uses public IOHIDUserDevice first (when permitted by kernel),
// and falls back to CGEventPost. Never talks to any custom kernel control device.

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

/// Reported on the bridge for status display; values match what OPPO Keyboard expects
/// (`mode == 1` means direct touch input is already flowing from NativeHidInput).
@interface OPDTouchBridge : NSObject

@property (nonatomic, readonly) uint32_t mode; // 1=touch (sheng NativeHidInput already in direct touch)
@property (nonatomic, readonly) uint32_t modeSeq;
@property (nonatomic, readonly) BOOL hidConnected;
@property (nonatomic, readonly) BOOL hasExternalHardwareKeyboard;

@property (nonatomic, readonly) uint32_t builtinDisplayID;
@property (nonatomic, readonly) int32_t displayRotationDeg;

@property (nonatomic, copy, nullable) void (^onStateChanged)(void);
@property (nonatomic, copy, nullable) void (^onModeSwitched)(uint32_t newMode);
@property (nonatomic, copy, nullable) void (^onTogglePanelRequested)(void);
@property (nonatomic, copy, nullable) void (^onExternalKeyboardChanged)(BOOL connected);
@property (nonatomic, copy, nullable) void (^onToggleKeyboardRequested)(void);
@property (nonatomic, copy, nullable) void (^onOrientationHUD)(int32_t deg, BOOL locked, BOOL lockToggleOnly);
@property (nonatomic, copy, nullable) void (^onControlAction)(NSString *action, NSString *value);

// Zero-TCC edge callback property kept so OPDFocusMonitor-compatible callers link cleanly.
@property (nonatomic, copy, nullable) void (^onTouchScreenEdge)(BOOL isDown, double normX, double normY);

// Extra Route A status surface for ShengTabletUI host UI.
@property (nonatomic, readonly) NSString *activeBackendDescription;
@property (nonatomic, readonly) BOOL usingIOHIDUserDevice;
@property (nonatomic, readonly) BOOL usingKernelVkbdBackend;
@property (nonatomic, readonly) BOOL usingCGEventBackend;
@property (nonatomic, readonly, nullable) NSString *lastStatusMessage;
@property (nonatomic, readonly) BOOL accessibilityTrusted;
@property (nonatomic, readonly, copy) NSString *currentBackendSetting; // "auto" | "iohid" | "cgevent"

- (instancetype)init;
- (void)start;
- (void)stop;
- (void)refreshNow;

/// backend: "auto", "iohid", or "cgevent". Persisted to UserDefaults key ShengKeyboardBackend.
- (BOOL)setBackendSetting:(NSString *)backend; // "vkbd" (Route B1 kernel), "auto", "cgevent", or "iohid"

// Virtual keyboard zero-TCC-compatible surface used by OPPO Keyboard/:
- (BOOL)sendKeyStateMods:(uint8_t)mods keys:(nullable const uint8_t *)keys count:(uint32_t)count;
- (BOOL)sendConsumerTap:(uint16_t)usage;
- (BOOL)clearAllKeys;

// DirectRect is only needed for OPPO trackpad/keyboard touch-routing split (not in Route A).
- (BOOL)setDirectTouchRectX0:(uint16_t)x0 y0:(uint16_t)y0 x1:(uint16_t)x1 y1:(uint16_t)y1 flags:(uint8_t)flags;
- (BOOL)syncLogicalPanelFrame:(NSRect)panelFrame inScreenFrame:(NSRect)screenFrame rotationDeg:(int32_t)rotationDeg;
- (BOOL)syncSecondaryLogicalPanelFrame:(NSRect)panelFrame inScreenFrame:(NSRect)screenFrame rotationDeg:(int32_t)rotationDeg;
- (BOOL)clearDirectTouchRect;

@end

NS_ASSUME_NONNULL_END
