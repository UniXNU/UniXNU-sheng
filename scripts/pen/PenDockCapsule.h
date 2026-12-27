// SPDX-License-Identifier: GPL-2.0-only
#ifndef SHENG_PEN_DOCK_CAPSULE_H
#define SHENG_PEN_DOCK_CAPSULE_H
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>

// Dynamic Island-style top-center transient HUD pill.
// Non-activating, mouse-passthrough, zero focus stealing, identical on macOS 27.2 & 27.3.
@interface PenDockCapsule : NSPanel {
    NSView *pillView;
    NSTextField *headline, *detail, *badgeLabel;
    NSView *badgeView;
    NSImageView *symbol;
    NSTimer *dismissTimer;
    BOOL attached;
    BOOL showing;
}
- (void)showDocked:(BOOL)docked battery:(NSNumber *)battery;
- (void)configureDocked:(BOOL)docked battery:(NSNumber *)battery;
- (void)updateBattery:(NSNumber *)battery;
- (void)showStatusTitle:(NSString *)title detail:(NSString *)subtitle badge:(NSString *)badge accent:(NSColor *)accent symbolName:(NSString *)symbolName autoDismiss:(NSTimeInterval)seconds;
- (void)dismiss;
@end

@implementation PenDockCapsule
static const CGFloat kPenPillFullW = 332.0;
static const CGFloat kPenPillFullH = 58.0;
static const CGFloat kPenPillCompactW = 136.0;
static const CGFloat kPenPillCompactH = 34.0;

- (instancetype)init {
    if ((self = [super initWithContentRect:NSMakeRect(0, 0, kPenPillFullW, kPenPillFullH)
        styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
        backing:NSBackingStoreBuffered defer:NO])) {
        self.opaque = NO;
        self.backgroundColor = NSColor.clearColor;
        self.hasShadow = YES;
        self.level = NSStatusWindowLevel;
        self.ignoresMouseEvents = YES;
        self.hidesOnDeactivate = NO;
        self.floatingPanel = YES;
        self.releasedWhenClosed = NO;
        self.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces |
            NSWindowCollectionBehaviorFullScreenAuxiliary |
            NSWindowCollectionBehaviorIgnoresCycle;

        pillView = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, kPenPillFullW, kPenPillFullH)];
        pillView.wantsLayer = YES;
        pillView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        pillView.layer.backgroundColor = [NSColor colorWithRed:0.04 green:0.04 blue:0.05 alpha:0.95].CGColor;
        pillView.layer.cornerRadius = kPenPillFullH / 2.0;
        pillView.layer.cornerCurve = kCACornerCurveContinuous;
        pillView.layer.borderWidth = 0.75;
        pillView.layer.borderColor = [NSColor colorWithWhite:1.0 alpha:0.14].CGColor;
        pillView.layer.masksToBounds = YES;

        symbol = [[NSImageView alloc] initWithFrame:NSMakeRect(18, 15, 28, 28)];
        symbol.imageScaling = NSImageScaleProportionallyUpOrDown;
        symbol.contentTintColor = NSColor.whiteColor;
        symbol.autoresizingMask = NSViewMaxXMargin | NSViewMinYMargin | NSViewMaxYMargin;

        headline = [NSTextField labelWithString:@""];
        headline.frame = NSMakeRect(56, 29, 184, 20);
        headline.font = [NSFont systemFontOfSize:14.5 weight:NSFontWeightSemibold];
        headline.textColor = NSColor.whiteColor;
        headline.lineBreakMode = NSLineBreakByTruncatingTail;
        headline.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;

        detail = [NSTextField labelWithString:@""];
        detail.frame = NSMakeRect(56, 11, 184, 16);
        detail.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightRegular];
        detail.textColor = [NSColor colorWithWhite:0.74 alpha:1.0];
        detail.lineBreakMode = NSLineBreakByTruncatingTail;
        detail.autoresizingMask = NSViewWidthSizable | NSViewMaxYMargin;

        badgeView = [[NSView alloc] initWithFrame:NSMakeRect(kPenPillFullW - 86, 16, 72, 26)];
        badgeView.wantsLayer = YES;
        badgeView.layer.cornerRadius = 13.0;
        badgeView.layer.cornerCurve = kCACornerCurveContinuous;
        badgeView.layer.backgroundColor = [NSColor colorWithRed:0.18 green:0.82 blue:0.44 alpha:0.22].CGColor;
        badgeView.autoresizingMask = NSViewMinXMargin | NSViewMinYMargin | NSViewMaxYMargin;

        badgeLabel = [NSTextField labelWithString:@""];
        badgeLabel.frame = NSMakeRect(0, 4, 72, 18);
        badgeLabel.alignment = NSTextAlignmentCenter;
        badgeLabel.font = [NSFont monospacedDigitSystemFontOfSize:12.0 weight:NSFontWeightSemibold];
        badgeLabel.textColor = [NSColor colorWithRed:0.30 green:0.92 blue:0.52 alpha:1.0];
        [badgeView addSubview:badgeLabel];

        [pillView addSubview:symbol];
        [pillView addSubview:headline];
        [pillView addSubview:detail];
        [pillView addSubview:badgeView];
        self.contentView = pillView;
    }
    return self;
}

- (BOOL)canBecomeKeyWindow { return NO; }
- (BOOL)canBecomeMainWindow { return NO; }

- (NSRect)pillFrameForScreen:(NSScreen *)screen width:(CGFloat)w height:(CGFloat)h {
    NSRect visible = screen.visibleFrame;
    CGFloat x = round(NSMidX(visible) - w / 2.0);
    CGFloat y = round(NSMaxY(visible) - h - 6.0);
    return NSMakeRect(x, y, w, h);
}

- (void)applyBadgeForDocked:(BOOL)docked battery:(NSNumber *)battery {
    if (!docked) {
        badgeLabel.stringValue = @"Ready";
        badgeLabel.textColor = [NSColor colorWithWhite:0.85 alpha:1.0];
        badgeView.layer.backgroundColor = [NSColor colorWithWhite:1.0 alpha:0.12].CGColor;
        symbol.contentTintColor = NSColor.whiteColor;
        return;
    }
    if (!battery) {
        badgeLabel.stringValue = @"···";
        badgeLabel.textColor = [NSColor colorWithWhite:0.80 alpha:1.0];
        badgeView.layer.backgroundColor = [NSColor colorWithWhite:1.0 alpha:0.12].CGColor;
        symbol.contentTintColor = [NSColor colorWithRed:0.35 green:0.92 blue:0.56 alpha:1.0];
        return;
    }
    const int pct = battery.intValue;
    badgeLabel.stringValue = [NSString stringWithFormat:@"%d%%", pct];
    if (pct >= 20) {
        badgeLabel.textColor = [NSColor colorWithRed:0.32 green:0.94 blue:0.54 alpha:1.0];
        badgeView.layer.backgroundColor = [NSColor colorWithRed:0.18 green:0.82 blue:0.44 alpha:0.22].CGColor;
        symbol.contentTintColor = [NSColor colorWithRed:0.35 green:0.92 blue:0.56 alpha:1.0];
    } else {
        badgeLabel.textColor = [NSColor colorWithRed:1.0 green:0.45 blue:0.32 alpha:1.0];
        badgeView.layer.backgroundColor = [NSColor colorWithRed:1.0 green:0.32 blue:0.22 alpha:0.22].CGColor;
        symbol.contentTintColor = [NSColor colorWithRed:1.0 green:0.48 blue:0.34 alpha:1.0];
    }
}

- (void)showDocked:(BOOL)docked battery:(NSNumber *)battery {
    [dismissTimer invalidate];
    dismissTimer = nil;
    [self configureDocked:docked battery:battery];
    NSScreen *screen = NSScreen.mainScreen ?: NSScreen.screens.firstObject;
    if (!screen) return;

    NSRect startFrame = [self pillFrameForScreen:screen width:kPenPillCompactW height:kPenPillCompactH];
    NSRect fullFrame = [self pillFrameForScreen:screen width:kPenPillFullW height:kPenPillFullH];
    showing = YES;
    self.alphaValue = 0.0;
    [self setFrame:startFrame display:NO];
    pillView.layer.cornerRadius = kPenPillCompactH / 2.0;
    [self orderFrontRegardless];

    [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
        ctx.duration = 0.36;
        ctx.timingFunction = [CAMediaTimingFunction functionWithControlPoints:0.22f :1.26f :0.36f :1.0f];
        ctx.allowsImplicitAnimation = YES;
        [self.animator setFrame:fullFrame display:YES];
        self.animator.alphaValue = 1.0;
        pillView.layer.cornerRadius = kPenPillFullH / 2.0;
    } completionHandler:nil];

    __weak PenDockCapsule *weakSelf = self;
    dismissTimer = [NSTimer timerWithTimeInterval:3.2 repeats:NO block:^(NSTimer *timer) {
        (void)timer;
        [weakSelf dismiss];
    }];
    [[NSRunLoop mainRunLoop] addTimer:dismissTimer forMode:NSRunLoopCommonModes];
}

- (void)configureDocked:(BOOL)docked battery:(NSNumber *)battery {
    attached = docked;
    headline.stringValue = docked ? @"Focus Pen Attached" : @"Focus Pen Detached";
    symbol.image = [NSImage imageWithSystemSymbolName:docked ? @"pencil.tip.crop.circle.badge.plus" : @"pencil.tip"
                              accessibilityDescription:@"Focus Pen"];
    detail.stringValue = docked ? (battery ? @"Magnetic Charging" : @"Reading battery…") : @"Removed from dock";
    [self applyBadgeForDocked:docked battery:battery];
}

- (void)updateBattery:(NSNumber *)battery {
    if (!self.visible || !attached || !battery) return;
    if (![detail.stringValue isEqual:@"Magnetic Charging"]) detail.stringValue = @"Magnetic Charging";
    [self applyBadgeForDocked:YES battery:battery];
}

- (void)showStatusTitle:(NSString *)title detail:(NSString *)subtitle badge:(NSString *)badge accent:(NSColor *)accent symbolName:(NSString *)symbolName autoDismiss:(NSTimeInterval)seconds {
    [dismissTimer invalidate];
    dismissTimer = nil;
    attached = NO;
    headline.stringValue = title ?: @"";
    detail.stringValue = subtitle ?: @"";
    symbol.image = [NSImage imageWithSystemSymbolName:symbolName ?: @"pencil.tip" accessibilityDescription:@"Focus Pen"];
    NSColor *tint = accent ?: [NSColor colorWithRed:0.30 green:0.68 blue:1.0 alpha:1.0];
    symbol.contentTintColor = tint;
    badgeLabel.stringValue = badge ?: @"";
    badgeLabel.textColor = tint;
    badgeView.layer.backgroundColor = [tint colorWithAlphaComponent:0.20].CGColor;

    NSScreen *screen = NSScreen.mainScreen ?: NSScreen.screens.firstObject;
    if (!screen) return;
    if (!self.visible || !showing) {
        NSRect startFrame = [self pillFrameForScreen:screen width:kPenPillCompactW height:kPenPillCompactH];
        NSRect fullFrame = [self pillFrameForScreen:screen width:kPenPillFullW height:kPenPillFullH];
        showing = YES;
        self.alphaValue = 0.0;
        [self setFrame:startFrame display:NO];
        pillView.layer.cornerRadius = kPenPillCompactH / 2.0;
        [self orderFrontRegardless];
        [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
            ctx.duration = 0.34;
            ctx.timingFunction = [CAMediaTimingFunction functionWithControlPoints:0.22f :1.26f :0.36f :1.0f];
            ctx.allowsImplicitAnimation = YES;
            [self.animator setFrame:fullFrame display:YES];
            self.animator.alphaValue = 1.0;
            pillView.layer.cornerRadius = kPenPillFullH / 2.0;
        } completionHandler:nil];
    }
    if (seconds > 0) {
        __weak PenDockCapsule *weakSelf = self;
        dismissTimer = [NSTimer timerWithTimeInterval:seconds repeats:NO block:^(NSTimer *timer) {
            (void)timer;
            [weakSelf dismiss];
        }];
        [[NSRunLoop mainRunLoop] addTimer:dismissTimer forMode:NSRunLoopCommonModes];
    }
}

- (void)dismiss {
    [dismissTimer invalidate];
    dismissTimer = nil;
    if (!self.visible) { showing = NO; return; }
    NSScreen *screen = self.screen ?: NSScreen.mainScreen ?: NSScreen.screens.firstObject;
    showing = NO;
    if (!screen) { [self orderOut:nil]; return; }
    NSRect endFrame = [self pillFrameForScreen:screen width:kPenPillCompactW height:kPenPillCompactH];
    [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
        ctx.duration = 0.24;
        ctx.timingFunction = [CAMediaTimingFunction functionWithControlPoints:0.4f :0.0f :0.2f :1.0f];
        ctx.allowsImplicitAnimation = YES;
        [self.animator setFrame:endFrame display:YES];
        self.animator.alphaValue = 0.0;
        pillView.layer.cornerRadius = kPenPillCompactH / 2.0;
    } completionHandler:^{
        if (!self->showing) {
            [self orderOut:nil];
            self.alphaValue = 1.0;
        }
    }];
}
@end
#endif
