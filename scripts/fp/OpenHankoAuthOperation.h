/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 OpenHanko
 * Objective-C port and sheng transport adaptation: see third_party/openhanko.
 */
#import <CryptoTokenKit/CryptoTokenKit.h>

@interface OpenHankoPinpadAuthOperation : TKTokenAuthOperation
+ (TKSmartCardUserInteractionForSecurePINVerification *)interactionForCard:(TKSmartCard *)card;
- (instancetype)initWithCard:(TKSmartCard *)card completion:(void (^)(NSData *receipt))completion;
+ (TKSmartCardUserInteractionForSecurePINVerification *)interactionForCard:(TKSmartCard *)card agreement:(BOOL)agreement;
- (instancetype)initWithCard:(TKSmartCard *)card agreement:(BOOL)agreement completion:(void (^)(NSData *receipt))completion;
@end
