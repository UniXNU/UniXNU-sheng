/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#import <CryptoTokenKit/CryptoTokenKit.h>
#import <Security/Security.h>
#import "OpenHankoAuthOperation.h"
#import <CommonCrypto/CommonDigest.h>
// OpenHanko records extension breadcrumbs in its sandbox because unified log
// delivery is not guaranteed. Keep only bounded lifecycle metadata here too.
static void ctkNote(NSString *message){
    NSLog(@"%@",message);
    if(![NSBundle.mainBundle.bundleIdentifier isEqual:@"org.unixnu.sheng.fingerprint.token"])return;
    @synchronized([TKTokenDriver class]){
        NSString *path=[NSHomeDirectory() stringByAppendingPathComponent:@"sheng-ctk-flow.log"];
        NSFileHandle *file=[NSFileHandle fileHandleForWritingAtPath:path];
        @try {
            if(!file){[[NSFileManager defaultManager] createFileAtPath:path contents:nil attributes:@{NSFilePosixPermissions:@0600}];file=[NSFileHandle fileHandleForWritingAtPath:path];}
            if([file seekToEndOfFile]>32768)[file truncateFileAtOffset:0];
            [file writeData:[[NSString stringWithFormat:@"%@ %@\n",[NSDate date],message] dataUsingEncoding:NSUTF8StringEncoding]];
        }@catch(NSException *exception){(void)exception;}@finally{[file closeFile];}
    }
}
static NSString *const keyID=@"authentication";
static NSString *const managementID=@"key-management";
static NSString *const agreementConstraint=@"sheng.fpc.operation-agreement.v1";
static NSString *const biometricConstraint=@"sheng.fpc.operation-signature.v1";
static NSError *tokenError(TKErrorCode code){return [NSError errorWithDomain:TKErrorDomain code:code userInfo:nil];}
static NSData *exchange(TKSmartCard *card,uint8_t ins,uint8_t p1,uint8_t p2,NSData *input,NSError **error){
    UInt16 sw=0;NSError *failure=nil;
    NSData *output=[card sendIns:ins p1:p1 p2:p2 data:input le:@0 sw:&sw error:&failure];
    ctkNote([NSString stringWithFormat:@"APDU ins=%02x sw=%04x transport_error=%d",ins,sw,failure!=nil]);
    // Unlike the Swift overlay used upstream, Objective-C sendIns fills NSError
    // even for a valid non-9000 card status. Map the status before propagating
    // that generic error, or CTK never reaches beginAuth.
    if(sw==0x6982){if(error)*error=tokenError(TKErrorCodeAuthenticationNeeded);return nil;}
    if(sw&&sw!=0x9000){if(error)*error=tokenError(TKErrorCodeCanceledByUser);return nil;}
    if(!output&&error)*error=failure?:tokenError(TKErrorCodeCorruptedData);
    return output;
}
@interface ShengFingerprintSession : TKSmartCardTokenSession<TKTokenSessionDelegate>
@property(copy) NSData *verificationReceipt;
@property BOOL agreementReceipt;
@end
@interface ShengFingerprintToken : TKSmartCardToken<TKTokenDelegate>
@end
@interface ShengFingerprintTokenDriver : TKSmartCardTokenDriver<TKSmartCardTokenDriverDelegate>
@end
@implementation ShengFingerprintTokenDriver
- (instancetype)init {if((self=[super init]))self.delegate=self;return self;}
- (TKSmartCardToken *)tokenDriver:(TKSmartCardTokenDriver *)driver createTokenForSmartCard:(TKSmartCard *)card AID:(NSData *)aid error:(NSError **)error {
    ctkNote(@"createToken start");
    NSData *data=exchange(card,0xca,0,0,nil,error);if(!data)return nil;
    SecCertificateRef cert=SecCertificateCreateWithData(NULL,(__bridge CFDataRef)data);
    if(!cert){if(error)*error=tokenError(TKErrorCodeCorruptedData);return nil;}
    uint8_t hash[CC_SHA256_DIGEST_LENGTH];CC_SHA256(data.bytes,(CC_LONG)data.length,hash);
    NSMutableString *identifier=[NSMutableString stringWithString:@"sheng-"];
    for(NSUInteger i=0;i<sizeof(hash);i++)[identifier appendFormat:@"%02x",hash[i]];
    // CTK constraints are immutable for one instance lifetime. Keep the same
    // certificate/public-key pairing and introduce the new auth contract ID.
    NSError *managementError=nil;
    NSData *managementData=exchange(card,0xca,0,1,nil,&managementError);
    SecCertificateRef managementCert=managementData?SecCertificateCreateWithData(NULL,(__bridge CFDataRef)managementData):NULL;
    [identifier appendString:managementCert?@".bio3.agreement":@".bio3.sign"];
    if(managementCert){
        uint8_t managementHash[CC_SHA256_DIGEST_LENGTH];CC_SHA256(managementData.bytes,(CC_LONG)managementData.length,managementHash);
        for(NSUInteger i=0;i<sizeof(managementHash);i++)[identifier appendFormat:@"%02x",managementHash[i]];
    }
    ShengFingerprintToken *token=[[ShengFingerprintToken alloc] initWithSmartCard:card AID:aid instanceID:identifier tokenDriver:driver];
    token.delegate=token;
    TKTokenKeychainCertificate *certificate=[[TKTokenKeychainCertificate alloc] initWithCertificate:cert objectID:@"certificate"];
    TKTokenKeychainKey *key=[[TKTokenKeychainKey alloc] initWithCertificate:cert objectID:keyID];CFRelease(cert);
    if(!certificate||!key){if(managementCert)CFRelease(managementCert);if(error)*error=tokenError(TKErrorCodeCorruptedData);return nil;}
    certificate.label=@"Sheng Fingerprint";key.label=@"Sheng Fingerprint Authentication";
    key.canSign=YES;key.canDecrypt=NO;key.canPerformKeyExchange=NO;key.suitableForLogin=YES;
    key.constraints=@{@(TKTokenOperationSignData):biometricConstraint};
    NSMutableArray *items=[NSMutableArray arrayWithObjects:certificate,key,nil];
    if(managementCert){
        TKTokenKeychainCertificate *certItem=[[TKTokenKeychainCertificate alloc] initWithCertificate:managementCert objectID:@"key-management-certificate"];
        TKTokenKeychainKey *managementKey=[[TKTokenKeychainKey alloc] initWithCertificate:managementCert objectID:managementID];
        CFRelease(managementCert);
        if(!certItem||!managementKey){if(error)*error=tokenError(TKErrorCodeCorruptedData);return nil;}
        certItem.label=@"Sheng Keychain Management";managementKey.label=certItem.label;
        managementKey.canSign=NO;managementKey.canDecrypt=NO;managementKey.canPerformKeyExchange=YES;managementKey.suitableForLogin=NO;
        managementKey.constraints=@{@(TKTokenOperationPerformKeyExchange):agreementConstraint};
        [items addObject:certItem];[items addObject:managementKey];
    }
    [token.keychainContents fillWithItems:items];
    ctkNote([NSString stringWithFormat:@"publish login=%d",key.isSuitableForLogin]);return token;
}
@end
@implementation ShengFingerprintToken
- (TKTokenSession *)token:(TKToken *)token createSessionWithError:(NSError **)error {
    ctkNote(@"createSession");(void)error;return [[ShengFingerprintSession alloc] initWithToken:token];
}
@end
@implementation ShengFingerprintSession
- (instancetype)initWithToken:(TKToken *)token {if((self=[super initWithToken:token]))self.delegate=self;return self;}
- (BOOL)tokenSession:(TKTokenSession *)session supportsOperation:(TKTokenOperation)operation usingKey:(id)objectID algorithm:(TKTokenKeyAlgorithm *)algorithm {
    (void)session;
    if(operation==TKTokenOperationPerformKeyExchange&&[objectID isEqual:managementID])
        return [algorithm isAlgorithm:kSecKeyAlgorithmECDHKeyExchangeStandard]||[algorithm isAlgorithm:kSecKeyAlgorithmECDHKeyExchangeCofactor];
    return operation==TKTokenOperationSignData&&[objectID isEqual:keyID]&&
        [algorithm isAlgorithm:kSecKeyAlgorithmECDSASignatureDigestX962SHA256];
}
- (NSData *)tokenSession:(TKTokenSession *)session signData:(NSData *)digest usingKey:(id)objectID algorithm:(TKTokenKeyAlgorithm *)algorithm error:(NSError **)error {
    if(![self tokenSession:session supportsOperation:TKTokenOperationSignData usingKey:objectID algorithm:algorithm]||digest.length!=32){if(error)*error=tokenError(TKErrorCodeNotImplemented);return nil;}
    TKSmartCard *card=[self getSmartCardWithError:error];if(!card)return nil;
    NSMutableData *body=[digest mutableCopy];
    if(self.verificationReceipt.length==16&&!self.agreementReceipt)[body appendData:self.verificationReceipt];
    self.verificationReceipt=nil;
    // OpenHanko sends SIGN and maps only 6982 to authenticationNeeded.
    // Without a receipt the reader returns 6982 without opening the sensor.
    NSData *signature=exchange(card,0x87,0x11,0x9a,body,error);
    ctkNote([NSString stringWithFormat:@"sign completed=%d needs_auth=%d",signature!=nil,error&&*error&&(*error).code==TKErrorCodeAuthenticationNeeded]);
    if(signature&&(signature.length<8||signature.length>80)){if(error)*error=tokenError(TKErrorCodeCorruptedData);return nil;}
    return signature;
}
- (NSData *)tokenSession:(TKTokenSession *)session performKeyExchangeWithPublicKey:(NSData *)point usingKey:(id)objectID algorithm:(TKTokenKeyAlgorithm *)algorithm parameters:(TKTokenKeyExchangeParameters *)parameters error:(NSError **)error {
    (void)parameters;
    if(point.length!=65||((const uint8_t *)point.bytes)[0]!=4||![self tokenSession:session supportsOperation:TKTokenOperationPerformKeyExchange usingKey:objectID algorithm:algorithm]){
        if(error)*error=tokenError(TKErrorCodeBadParameter);return nil;
    }
    TKSmartCard *card=[self getSmartCardWithError:error];if(!card)return nil;
    NSMutableData *body=[point mutableCopy];
    if(self.verificationReceipt.length==16&&self.agreementReceipt)[body appendData:self.verificationReceipt];
    self.verificationReceipt=nil;
    NSData *secret=exchange(card,0x87,0x11,0x9d,body,error);
    if(secret&&secret.length!=32){if(error)*error=tokenError(TKErrorCodeCorruptedData);return nil;}
    ctkNote([NSString stringWithFormat:@"key agreement completed=%d",secret!=nil]);return secret;
}
- (TKTokenAuthOperation *)tokenSession:(TKTokenSession *)session beginAuthForOperation:(TKTokenOperation)operation constraint:(id)constraint error:(NSError **)error {
    (void)session;
    ctkNote([NSString stringWithFormat:@"beginAuth operation=%ld constraint_match=%d",(long)operation,[constraint isEqual:biometricConstraint]]);
    self.verificationReceipt=nil;
    BOOL agreement=operation==TKTokenOperationPerformKeyExchange&&[constraint isEqual:agreementConstraint];
    if(!agreement&&(operation!=TKTokenOperationSignData||![constraint isEqual:biometricConstraint])){if(error)*error=tokenError(TKErrorCodeNotImplemented);return nil;}
    TKSmartCard *card=[self getSmartCardWithError:error];if(!card)return nil;
    if(![OpenHankoPinpadAuthOperation interactionForCard:card agreement:agreement]){if(error)*error=tokenError(TKErrorCodeNotImplemented);return nil;}
    __weak ShengFingerprintSession *weakSelf=self;
    return [[OpenHankoPinpadAuthOperation alloc] initWithCard:card agreement:agreement completion:^(NSData *receipt){weakSelf.verificationReceipt=receipt;weakSelf.agreementReceipt=agreement;}];
}
@end
