/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#import "FingerprintReader.h"
#import <CryptoTokenKit/CryptoTokenKit.h>
#import <Security/Security.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

// Board transport SPI, pinned to the installed macOS profile. Authentication
// and token objects use CTK's normal smart-card path. Never change authdb here.
@interface TKSlotParameters : NSObject
- (instancetype)initWithMaxBlockSize:(NSInteger)size;
@property NSInteger maxInputLength;
@property NSInteger maxOutputLength;
@property BOOL securePINVerificationSupported;
@end
@interface TKSmartCardSlotEngine : NSObject
- (instancetype)initWithSlotParameters:(TKSlotParameters *)parameters;
- (BOOL)setupWithName:(NSString *)name delegate:(id)delegate;
- (void)cardPresent:(BOOL)present;
@end
static NSData *readCertificateAt(const char *path) {
    int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if(fd<0)return nil;
    struct stat st;
    if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_uid||st.st_mode&077||st.st_nlink!=1||st.st_size<=0||st.st_size>8192){close(fd);return nil;}
    NSMutableData *data=[NSMutableData dataWithLength:(NSUInteger)st.st_size];
    ssize_t n=read(fd,data.mutableBytes,data.length);close(fd);
    if(n!=(ssize_t)data.length)return nil;
    SecCertificateRef cert=SecCertificateCreateWithData(NULL,(__bridge CFDataRef)data);
    if(!cert)return nil;CFRelease(cert);return data;
}
static NSData *readCertificate(void){return readCertificateAt("/var/db/sheng-fp/token/authentication.der");}
static NSData *readAgreementCertificate(void){return readCertificateAt("/var/db/sheng-fp/token/key-management.der");}
static NSData *reply(NSData *data,uint16_t sw){
    NSMutableData *result=data?[data mutableCopy]:[NSMutableData data];
    uint8_t status[]={(uint8_t)(sw>>8),(uint8_t)sw};[result appendBytes:status length:2];return result;
}
static void readerState(BOOL registered,BOOL present,NSString *error){
    NSDictionary *state=@{@"pid":@(getpid()),@"registered":@(registered),@"card_advertised":@(present),@"error":error?:@""};
    NSData *data=[NSJSONSerialization dataWithJSONObject:state options:0 error:nil];
    NSString *path=@"/var/run/sheng-fp-reader.json";
    if([data writeToFile:path options:NSDataWritingAtomic error:nil])
        [[NSFileManager defaultManager] setAttributes:@{NSFilePosixPermissions:@0600} ofItemAtPath:path error:nil];
}
// The public interaction object exposes its request APDU to the slot engine.
@interface TKSmartCardUserInteractionForSecurePINVerification (ShengRequest)
@property(readonly) NSData *APDU;
@end
@interface ShengFingerprintReader : NSObject
@property TKSmartCardSlotEngine *engine;
@property(copy) NSData *(^signDigest)(NSData *);
@property(copy) BOOL (^verify)(void);
@property(copy) BOOL (^verifyAgreement)(void);
@property(copy) NSData *(^agree)(NSData *);
@property NSData *agreementCertificate;
@property BOOL agreementReceipt;
@property(copy) void (^cancel)(void);
@property NSData *receipt;
@property NSTimeInterval receiptExpires;
@property NSUInteger generation;
@property BOOL verifying;
- (void)cancelVerification;
- (BOOL)identityIsCurrent:(NSData *)certificate;
@property NSData *certificate;
@property dispatch_source_t timer;
@property BOOL selected;
@property NSData *pendingResponse;
- (void)refresh;
- (NSData *)responseChunk:(NSUInteger)maximum;
@end
@implementation ShengFingerprintReader
- (BOOL)identityIsCurrent:(NSData *)certificate {
    return access("/var/db/sheng-fp/smartcard_disabled",F_OK)!=0&&[certificate isEqual:readCertificate()];
}
- (void)cancelVerification {
    @synchronized(self){self.receipt=nil;self.generation++;}
    if(self.cancel)self.cancel();
}
- (void)refresh {
    BOOL expired=NO;
    @synchronized(self){if(self.receipt&&NSProcessInfo.processInfo.systemUptime>=self.receiptExpires)expired=YES;}
    if(expired)[self cancelVerification];
    // Pairing makes one native token available to login, lock and authorization.
    // macOS selects the authentication policy; no custom login mechanisms.
    BOOL enabled=access("/var/db/sheng-fp/smartcard_disabled",F_OK)!=0;
    NSData *cert=enabled?readCertificate():nil;
    NSData *management=cert?readAgreementCertificate():nil;
    BOOL sameManagement=(management==nil&&self.agreementCertificate==nil)||[management isEqual:self.agreementCertificate];
    if(((cert==nil&&self.certificate==nil)||[cert isEqual:self.certificate])&&sameManagement)return;
    [self cancelVerification];
    if(self.certificate)[self.engine cardPresent:NO];
    self.selected=NO;self.pendingResponse=nil;self.certificate=cert;self.agreementCertificate=management;
    if(cert)[self.engine cardPresent:YES];
    readerState(YES,cert!=nil,nil);
}
- (TKSmartCardATR *)engineResetCard:(id)engine {
    (void)engine;[self cancelVerification];self.selected=NO;self.pendingResponse=nil;
    if(!self.certificate)return nil;
    // T=1 ATR, historical bytes identify this board transport. XOR(T0..TCK)=0.
    const uint8_t atr[]={0x3b,0x85,0x01,'S','H','E','N','G',0xd3};
    return [[TKSmartCardATR alloc] initWithBytes:[NSData dataWithBytes:atr length:sizeof(atr)]];
}
- (BOOL)engine:(id)engine setProtocol:(NSUInteger)protocol {(void)engine;return protocol==2;}
- (void)engine:(id)engine powerDownWithEject:(BOOL)eject {(void)engine;(void)eject;[self cancelVerification];self.selected=NO;self.pendingResponse=nil;}
- (NSData *)responseChunk:(NSUInteger)maximum {
    NSData *pending=self.pendingResponse;
    if(!pending)return reply(nil,0x6a86);
    NSUInteger count=MIN(maximum,pending.length);
    NSData *chunk=[pending subdataWithRange:NSMakeRange(0,count)];
    self.pendingResponse=count<pending.length?[pending subdataWithRange:NSMakeRange(count,pending.length-count)]:nil;
    NSUInteger remaining=self.pendingResponse.length;
    return reply(chunk,remaining?(uint16_t)(0x6100|(remaining<256?remaining:0)):0x9000);
}
- (NSData *)engine:(id)engine runUserInteraction:(TKSmartCardUserInteraction *)interaction error:(NSError **)error {
    (void)engine;
    if(![interaction isKindOfClass:[TKSmartCardUserInteractionForSecurePINVerification class]]) {
        if(error)*error=[NSError errorWithDomain:TKErrorDomain code:TKErrorCodeNotImplemented userInfo:nil];return nil;
    }
    TKSmartCardUserInteractionForSecurePINVerification *verification=(id)interaction;
    NSData *command=verification.APDU;
    uint8_t verify[]={0,0x20,0,0x80,8,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff};
    // OpenHanko's independent VERIFY template. A host-supplied PIN cannot use
    // this path: only the slot's secure interaction delegate may call verify.
    BOOL agreement=command.length==sizeof(verify)&&((const uint8_t *)command.bytes)[3]==0x81;
    if(agreement)verify[3]=0x81;
    if(![command isEqual:[NSData dataWithBytes:verify length:sizeof(verify)]]||(agreement&&!self.agreementCertificate)){
        if(error)*error=[NSError errorWithDomain:TKErrorDomain code:TKErrorCodeBadParameter userInfo:nil];return nil;
    }
    NSUInteger generation;NSData *certificate;
    @synchronized(self){
        if(self.verifying||!self.selected||!self.certificate||access("/var/db/sheng-fp/smartcard_disabled",F_OK)==0){
            if(error)*error=[NSError errorWithDomain:TKErrorDomain code:TKErrorCodeCanceledByUser userInfo:nil];return nil;
        }
        [self cancelVerification];self.verifying=YES;
        generation=self.generation;certificate=self.certificate;
    }
    NSLog(@"Sheng reader OpenHanko VERIFY starting hardware operation");
    BOOL success=agreement?(self.verifyAgreement&&self.verifyAgreement()):(self.verify&&self.verify());
    NSData *response=nil;
    @synchronized(self){
        self.verifying=NO;
        success=success&&generation==self.generation&&self.selected&&
            [self identityIsCurrent:certificate];
        if(success){
            uint8_t receipt[16];arc4random_buf(receipt,sizeof(receipt));
            self.receipt=[NSData dataWithBytes:receipt length:sizeof(receipt)];
            self.receiptExpires=NSProcessInfo.processInfo.systemUptime+8;self.agreementReceipt=agreement;
            response=reply(self.receipt,0x9000);
        }else{[self cancelVerification];response=reply(nil,0x6985);}
    }
    NSLog(@"Sheng reader OpenHanko VERIFY completed success=%d",success);
    return response;
}
- (NSData *)engine:(id)engine transmit:(NSData *)command {
    (void)engine;
    const uint8_t *b=command.bytes;NSUInteger n=command.length;
    if(n<4||n>1024||b[0]!=0)return reply(nil,0x6e00);
    if(!self.certificate||access("/var/db/sheng-fp/smartcard_disabled",F_OK)==0)return reply(nil,0x6985);
    if(b[1]==0xa4){
        [self cancelVerification];self.pendingResponse=nil;
        const uint8_t aid[]={0xf0,0x53,0x48,0x45,0x4e,0x47,0x01};
        self.selected=n>=12&&b[2]==4&&(b[3]==0||b[3]==0x0c)&&b[4]==sizeof(aid)&&!memcmp(b+5,aid,sizeof(aid))&&(n==12||n==13);
        return reply(nil,self.selected?0x9000:0x6a82);
    }
    if(!self.selected)return reply(nil,0x6985);
    NSUInteger le=256;
    if(n==5)le=b[4]?b[4]:256;
    if(n==7&&b[4]==0) {le=((NSUInteger)b[5]<<8)|b[6];if(!le)le=65536;}
    if(b[1]==0xc0&&b[2]==0&&b[3]==0&&n==5)return [self responseChunk:le];
    self.pendingResponse=nil;
    if(b[1]==0xca&&b[2]==0&&(b[3]==0||b[3]==1)&&(n==4||n==5||(n==7&&b[4]==0))){
        self.pendingResponse=b[3]?self.agreementCertificate:self.certificate;
        if(!self.pendingResponse)return reply(nil,0x6a82);
        return [self responseChunk:le];
    }
    if(b[1]==0x87&&b[2]==0x11&&(b[3]==0x9a||b[3]==0x9d)){
        BOOL agreement=b[3]==0x9d;NSUInteger inputLength=agreement?65:32;
        if(agreement&&!self.agreementCertificate)return reply(nil,0x6a82);
        NSUInteger generation=0;NSData *certificate=nil;NSData *(^signBlock)(NSData *)=nil;BOOL invalidReceipt=NO;
        @synchronized(self){
            // A first SIGN asks CTK for authentication without touching FPC.
            if((n==inputLength+5||n==inputLength+6)&&b[4]==inputLength)return reply(nil,0x6982);
            if((n!=inputLength+21&&n!=inputLength+22)||b[4]!=inputLength+16)return reply(nil,0x6a80);
            NSData *receipt=[NSData dataWithBytes:b+5+inputLength length:16];
            if(!self.receipt||self.agreementReceipt!=agreement||![receipt isEqual:self.receipt]||NSProcessInfo.processInfo.systemUptime>=self.receiptExpires){
                invalidReceipt=YES;
            }else{
                self.receipt=nil; // consume before calling hardware, including failure
                generation=self.generation;certificate=self.certificate;signBlock=agreement?self.agree:self.signDigest;
            }
        }
        if(invalidReceipt){[self cancelVerification];return reply(nil,0x6985);}
        NSData *signature=signBlock?signBlock([NSData dataWithBytes:b+5 length:inputLength]):nil;
        BOOL current=NO;
        @synchronized(self){current=generation==self.generation&&[self identityIsCurrent:certificate];}
        [self cancelVerification];
        if(!current)signature=nil;
        NSLog(@"Sheng reader SIGN finished hardware operation success=%d",signature!=nil);
        return reply(signature,signature?0x9000:0x6985);
    }
    return reply(nil,0x6d00);
}
@end
void sheng_fp_reader_start_with_agreement(BOOL (^verify)(void),NSData *(^signDigest)(NSData *),BOOL (^verifyAgreement)(void),NSData *(^agree)(NSData *),void (^cancel)(void)) {
    static ShengFingerprintReader *reader;
    static dispatch_once_t once;
    dispatch_once(&once,^{
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY,0),^{
            @autoreleasepool {
                readerState(NO,NO,@"Starting slot transport");
                Class params=NSClassFromString(@"TKSlotParameters"),engine=NSClassFromString(@"TKSmartCardSlotEngine");
                if(![params instancesRespondToSelector:@selector(initWithMaxBlockSize:)]||
                   ![engine instancesRespondToSelector:@selector(initWithSlotParameters:)]||
                   ![engine instancesRespondToSelector:@selector(setupWithName:delegate:)]){
                    readerState(NO,NO,@"No compatible slot transport");NSLog(@"Sheng fingerprint: this macOS has no compatible slot transport");return;
                }
                reader=[ShengFingerprintReader new];reader.signDigest=signDigest;reader.verify=verify;reader.verifyAgreement=verifyAgreement;reader.agree=agree;reader.cancel=cancel;
                TKSlotParameters *p=[[params alloc] initWithMaxBlockSize:8194];p.maxInputLength=1024;p.maxOutputLength=8194;
                if(![p respondsToSelector:@selector(setSecurePINVerificationSupported:)]){
                    readerState(NO,NO,@"No device-side verification capability");reader=nil;return;
                }
                p.securePINVerificationSupported=YES;
                reader.engine=[[engine alloc] initWithSlotParameters:p];
                if(![reader.engine setupWithName:@"Sheng Fingerprint" delegate:reader]){
                    readerState(NO,NO,@"CTK slot registration refused");NSLog(@"Sheng fingerprint: CTK slot registration refused");reader=nil;return;
                }
                readerState(YES,NO,nil);
                dispatch_queue_t queue=dispatch_queue_create("org.unixnu.sheng.fingerprint.presence",DISPATCH_QUEUE_SERIAL);
                reader.timer=dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER,0,0,queue);
                dispatch_source_set_timer(reader.timer,DISPATCH_TIME_NOW,NSEC_PER_SEC,NSEC_PER_SEC/10);
                dispatch_source_set_event_handler(reader.timer,^{[reader refresh];});dispatch_resume(reader.timer);
            }
        });
    });
}

void sheng_fp_reader_start(BOOL (^verify)(void),NSData *(^signDigest)(NSData *),void (^cancel)(void)) {
    sheng_fp_reader_start_with_agreement(verify,signDigest,^BOOL{return NO;},^NSData *(NSData *point){(void)point;return nil;},cancel);
}
