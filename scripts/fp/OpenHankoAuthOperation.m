/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 OpenHanko
 * Ported from TokenDriver.swift at 9b505f4ea8a8bf171e44bd10bfd3e923f394008d:
 * pinFormat, verifyTemplate, performSecurePINVerification, PinpadAuthOperation.
 * Full MIT notice and original source: third_party/openhanko/.
 */
#import "OpenHankoAuthOperation.h"

@interface OpenHankoPinpadAuthOperation ()
@property TKSmartCard *card;
@property BOOL agreement;
@property(copy) void (^completion)(NSData *);
@end

static BOOL cancelled(NSError **error){
    if(error)*error=[NSError errorWithDomain:TKErrorDomain code:TKErrorCodeCanceledByUser userInfo:nil];return NO;
}
@implementation OpenHankoPinpadAuthOperation
+ (TKSmartCardUserInteractionForSecurePINVerification *)interactionForCard:(TKSmartCard *)card {return [self interactionForCard:card agreement:NO];}
+ (TKSmartCardUserInteractionForSecurePINVerification *)interactionForCard:(TKSmartCard *)card agreement:(BOOL)agreement {
    TKSmartCardPINFormat *format=[TKSmartCardPINFormat new];
    format.charset=TKSmartCardPINCharsetNumeric;format.encoding=TKSmartCardPINEncodingASCII;
    format.minPINLength=6;format.maxPINLength=8;format.PINBlockByteLength=8;
    format.PINJustification=TKSmartCardPINJustificationLeft;
    const uint8_t verify[]={0,0x20,0,agreement?0x81:0x80,8,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff};
    return [card userInteractionForSecurePINVerificationWithPINFormat:format
        APDU:[NSData dataWithBytes:verify length:sizeof(verify)] PINByteOffset:5];
}
- (instancetype)initWithCard:(TKSmartCard *)card completion:(void (^)(NSData *))completion {
    return [self initWithCard:card agreement:NO completion:completion];
}
- (instancetype)initWithCard:(TKSmartCard *)card agreement:(BOOL)agreement completion:(void (^)(NSData *))completion {
    if((self=[super init])){self.card=card;self.agreement=agreement;self.completion=completion;}return self;
}
- (BOOL)finishWithError:(NSError **)error {
    // Upstream creates the context in beginAuth and does the blocking reader
    // interaction here, independently of any pending signing digest.
    TKSmartCard *card=self.card;self.card=nil;
    void (^completion)(NSData *)=self.completion;self.completion=nil;
    TKSmartCardUserInteractionForSecurePINVerification *interaction=card?[[self class] interactionForCard:card agreement:self.agreement]:nil;
    dispatch_semaphore_t finished=dispatch_semaphore_create(0);
    __block BOOL succeeded=NO;
    if(!interaction||!completion)return cancelled(error);
    interaction.initialTimeout=20;interaction.interactionTimeout=20;
    [interaction runWithReply:^(BOOL success,NSError *failure){succeeded=success&&!failure;dispatch_semaphore_signal(finished);}];
    if(dispatch_semaphore_wait(finished,dispatch_time(DISPATCH_TIME_NOW,22*NSEC_PER_SEC))!=0){[interaction cancel];return cancelled(error);}
    // sheng returns a receipt for one live, hardware-authenticated KM operation.
    // It is not the signature and never substitutes for KeyMint's HAT check.
    if(!succeeded||interaction.resultSW!=0x9000||interaction.resultData.length!=16)return cancelled(error);
    completion(interaction.resultData);return YES;
    // Upstream reports terminal failures as canceledByUser to avoid PIN retries.
}
@end
