/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#import <Foundation/Foundation.h>
#import <CryptoTokenKit/CryptoTokenKit.h>
#import <objc/runtime.h>
#import "../../scripts/fp/FingerprintReader.m"
#import "../../scripts/fp/FingerprintTokenDriver.m"

@interface FlowReader:ShengFingerprintReader
@property BOOL identityCurrent;
@end
@implementation FlowReader
- (BOOL)identityIsCurrent:(NSData *)certificate {(void)certificate;return self.identityCurrent;}
@end
static FlowReader *reader;
static NSUInteger verifies,signatures;
static BOOL hardwareReady,match=YES,cancelDuringVerify;
static NSData *signature;
@interface FlowInteraction:TKSmartCardUserInteractionForSecurePINVerification @end
@implementation FlowInteraction
- (void)runWithReply:(void(^)(BOOL,NSError *))completion {
 NSError *error=nil;NSData *result=[reader engine:nil runUserInteraction:self error:&error];
 if([result isKindOfClass:[NSData class]]&&result.length>=2){
  const uint8_t *b=result.bytes;
  self.resultData=[result subdataWithRange:NSMakeRange(0,result.length-2)];
  self.resultSW=((uint16_t)b[result.length-2]<<8)|b[result.length-1];
 }else{self.resultData=[NSData data];self.resultSW=0;}
 completion(result&&self.resultSW==0x9000,error);
}
@end
@interface FlowCard:TKSmartCard @end
@implementation FlowCard
- (TKSmartCardUserInteractionForSecurePINVerification *)userInteractionForSecurePINVerificationWithPINFormat:(TKSmartCardPINFormat *)format APDU:(NSData *)apdu PINByteOffset:(NSInteger)offset {
 NSCAssert(apdu.length==13&&offset==5&&format.minPINLength==6&&format.maxPINLength==8&&format.PINBlockByteLength==8,@"OpenHanko VERIFY layout");
 FlowInteraction *interaction=[FlowInteraction new];[interaction setValue:apdu forKey:@"APDU"];return interaction;
}
- (NSData *)sendIns:(uint8_t)ins p1:(uint8_t)p1 p2:(uint8_t)p2 data:(NSData *)data le:(NSNumber *)le sw:(uint16_t *)sw error:(NSError **)error {
 (void)le;uint8_t header[]={0,ins,p1,p2,(uint8_t)data.length};NSMutableData *command=[NSMutableData dataWithBytes:header length:5];[command appendData:data];
 NSData *response=[reader engine:nil transmit:command];const uint8_t *b=response.bytes;*sw=((uint16_t)b[response.length-2]<<8)|b[response.length-1];
 // Reproduce the documented Objective-C API, including its generic NSError.
 if(*sw!=0x9000){if(error)*error=[NSError errorWithDomain:TKErrorDomain code:TKErrorCodeCorruptedData userInfo:nil];return nil;}
 return [response subdataWithRange:NSMakeRange(0,response.length-2)];
}
@end
@interface FlowSession:ShengFingerprintSession @end
@implementation FlowSession
- (TKSmartCard *)getSmartCardWithError:(NSError **)error {(void)error;return class_createInstance([FlowCard class],0);}
- (BOOL)tokenSession:(TKTokenSession *)session supportsOperation:(TKTokenOperation)operation usingKey:(id)objectID algorithm:(TKTokenKeyAlgorithm *)algorithm {
 (void)session;(void)algorithm;return (operation==TKTokenOperationSignData&&[objectID isEqual:keyID])||(operation==TKTokenOperationPerformKeyExchange&&[objectID isEqual:managementID]);
}
@end
static NSData *sign(FlowSession *s,NSError **e){return [s tokenSession:s signData:[NSMutableData dataWithLength:32] usingKey:keyID algorithm:(TKTokenKeyAlgorithm *)(id)[NSObject new] error:e];}
static TKTokenAuthOperation *auth(FlowSession *s){NSError *e=nil;id op=[s tokenSession:s beginAuthForOperation:TKTokenOperationSignData constraint:biometricConstraint error:&e];NSCAssert(op&&!e&&![op isKindOfClass:TKTokenPasswordAuthOperation.class],@"device authentication context without host PIN");return op;}
static void verify(FlowSession *s){NSError *e=nil;NSCAssert([auth(s) finishWithError:&e]&&!e,@"physical authentication succeeds");}
static NSData *agree(FlowSession *s,NSError **e){NSMutableData *point=[NSMutableData dataWithLength:65];((uint8_t *)point.mutableBytes)[0]=4;return [s tokenSession:s performKeyExchangeWithPublicKey:point usingKey:managementID algorithm:(TKTokenKeyAlgorithm *)(id)[NSObject new] parameters:(TKTokenKeyExchangeParameters *)(id)[NSObject new] error:e];}
static TKTokenAuthOperation *agreementAuth(FlowSession *s){NSError *e=nil;id op=[s tokenSession:s beginAuthForOperation:TKTokenOperationPerformKeyExchange constraint:agreementConstraint error:&e];NSCAssert(op&&!e,@"agreement auth");return op;}
@interface TKSmartCardSlotEngine (Host)
- (void)setDelegate:(id)delegate;
- (void)runUserInteraction:(TKSmartCardUserInteraction *)interaction reply:(void(^)(NSData *,NSError *))reply;
@end
int main(void){@autoreleasepool{
 reader=[FlowReader new];reader.certificate=[@"test identity" dataUsingEncoding:NSUTF8StringEncoding];reader.selected=YES;reader.identityCurrent=YES;
 signature=[NSData dataWithBytes:(uint8_t[]){0x30,6,2,1,1,2,1,1} length:8];
 reader.cancel=^{hardwareReady=NO;};
 reader.verify=^{verifies++;hardwareReady=match;if(cancelDuringVerify)[reader cancelVerification];return match;};
 reader.signDigest=^NSData *(NSData *digest){NSCAssert(digest.length==32,@"digest");if(!hardwareReady)return nil;hardwareReady=NO;signatures++;return signature;};
 FlowSession *s=class_createInstance(FlowSession.class,0);NSError *e=nil;
 // The previously missing order: auth first, with no pending signing digest.
 verify(s);NSCAssert([sign(s,&e) isEqual:signature]&&signatures==1,@"auth-before-sign");
 e=nil;NSCAssert(!sign(s,&e)&&e.code==TKErrorCodeAuthenticationNeeded&&verifies==1,@"one operation, no extra touch on initial sign");
 verify(s);e=nil;NSCAssert([sign(s,&e) isEqual:signature]&&signatures==2,@"sign-before-auth retry");
 verify(s);reader.receiptExpires-=9;e=nil;NSCAssert(!sign(s,&e)&&e.code==TKErrorCodeCanceledByUser&&!hardwareReady,@"expired operation aborted, terminal result");
 match=NO;e=nil;NSCAssert(![auth(s) finishWithError:&e]&&e.code==TKErrorCodeCanceledByUser&&!s.verificationReceipt,@"nonmatch terminal, no PIN retry loop");match=YES;
 cancelDuringVerify=YES;e=nil;NSCAssert(![auth(s) finishWithError:&e]&&e.code==TKErrorCodeCanceledByUser&&!reader.receipt,@"cancel during touch");cancelDuringVerify=NO;
 verify(s);[reader engine:nil powerDownWithEject:YES];reader.selected=YES;e=nil;NSCAssert(!sign(s,&e)&&e.code==TKErrorCodeCanceledByUser&&!hardwareReady,@"power down revokes operation");
 verify(s);reader.identityCurrent=NO;e=nil;NSCAssert(!sign(s,&e)&&e.code==TKErrorCodeCanceledByUser,@"identity replacement discards result");reader.identityCurrent=YES;
 // Key management has its own operation, purpose and one-use receipt.
 reader.agreementCertificate=[@"management identity" dataUsingEncoding:NSUTF8StringEncoding];
 reader.verifyAgreement=^{verifies++;hardwareReady=match;return match;};
 NSData *secret=[NSMutableData dataWithLength:32];
 reader.agree=^NSData *(NSData *point){NSCAssert(point.length==65,@"peer point");if(!hardwareReady)return nil;hardwareReady=NO;return secret;};
 e=nil;NSCAssert(!agree(s,&e)&&e.code==TKErrorCodeAuthenticationNeeded,@"agreement requests authentication");
 e=nil;NSCAssert([agreementAuth(s) finishWithError:&e],@"agreement hardware verification");
 e=nil;NSCAssert([agree(s,&e) isEqual:secret],@"agreement succeeds");
 e=nil;NSCAssert(!agree(s,&e)&&e.code==TKErrorCodeAuthenticationNeeded,@"agreement receipt consumed");
 verify(s);e=nil;NSCAssert(!agree(s,&e)&&e.code==TKErrorCodeAuthenticationNeeded,@"sign receipt cannot authorize agreement");
 e=nil;NSCAssert([agreementAuth(s) finishWithError:&e],@"separate key-agreement operation");
 e=nil;NSCAssert(!sign(s,&e)&&e.code==TKErrorCodeAuthenticationNeeded,@"agreement receipt cannot authorize signing");
 [reader cancelVerification];
 // A plain VERIFY APDU must never accept a host PIN.
 NSData *plainVerify=[NSData dataWithBytes:(uint8_t[]){0,0x20,0,0x80,8,1,1,1,1,1,1,0xff,0xff} length:13];
 NSData *replyData=[reader engine:nil transmit:plainVerify];const uint8_t *r=replyData.bytes;NSCAssert(r[replyData.length-2]!=0x90,@"host PIN cannot authenticate");
 // Exercise actual Apple slot-engine routing, without registering a reader.
 (void)[TKSmartCardSlotManager defaultManager];
 TKSlotParameters *params=[[NSClassFromString(@"TKSlotParameters") alloc] initWithMaxBlockSize:8194];params.securePINVerificationSupported=YES;
 TKSmartCardSlotEngine *engine=[[NSClassFromString(@"TKSmartCardSlotEngine") alloc] initWithSlotParameters:params];[engine setDelegate:reader];
 TKSmartCardUserInteractionForSecurePINVerification *interaction=[OpenHankoPinpadAuthOperation interactionForCard:class_createInstance(FlowCard.class,0)];
 dispatch_semaphore_t done=dispatch_semaphore_create(0);__block BOOL routed=NO;
 [engine runUserInteraction:interaction reply:^(NSData *result,NSError *error){const uint8_t *b=result.bytes;routed=[result isKindOfClass:[NSData class]]&&!error&&result.length==18&&b[16]==0x90&&b[17]==0x00;dispatch_semaphore_signal(done);}];
 NSCAssert(dispatch_semaphore_wait(done,dispatch_time(DISPATCH_TIME_NOW,3*NSEC_PER_SEC))==0&&routed,@"actual slot engine returns verification receipt");[reader cancelVerification];
 puts("PASS CTK/OpenHanko: auth-first, sign-first, single-use, expiry, cancel, powerdown, identity replacement, host PIN refusal, real slot-engine routing. Hardware is simulated; no device/policy changed.");
}return 0;}
