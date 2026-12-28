// SPDX-License-Identifier: GPL-2.0-only
#define main pen_program_main
#include "../xiaomi-pen-status.m"
#undef main
#include <assert.h>
// Exercise the production discovery callback without starting a Bluetooth client.
@interface AddressFixture : NSObject
@property id value;
@property unsigned scans,connections,latencyRequests;
@property NSInteger lastDesiredLatency;
@property BOOL scanning;
- (id)retrieveAddressForPeripheral:(CBPeripheral *)peripheral;
- (void)setDesiredConnectionLatency:(NSInteger)latency forPeripheral:(CBPeripheral *)peripheral;
@end
@implementation AddressFixture
- (id)retrieveAddressForPeripheral:(CBPeripheral *)peripheral { (void)peripheral; return self.value; }
- (BOOL)isScanning { return self.scanning; }
- (CBManagerState)state { return CBManagerStatePoweredOn; }
- (NSArray *)retrieveConnectedPeripheralsWithServices:(NSArray *)services {(void)services;return @[];}
- (void)scanForPeripheralsWithServices:(NSArray *)services options:(NSDictionary *)options {(void)services;(void)options;++self.scans;self.scanning=YES;}
- (void)stopScan {self.scanning=NO;}
- (void)connectPeripheral:(id)peer options:(id)options {(void)peer;(void)options;++self.connections;}
- (void)cancelPeripheralConnection:(CBPeripheral *)peripheral { (void)peripheral; }
- (void)setDesiredConnectionLatency:(NSInteger)latency forPeripheral:(CBPeripheral *)peripheral {
    (void)peripheral; ++self.latencyRequests; self.lastDesiredLatency = latency;
}
@end
@interface WrongLatencyABI : NSObject
@end
@implementation WrongLatencyABI
- (void)setDesiredConnectionLatency:(int)latency forPeripheral:(CBPeripheral *)peripheral {
    (void)latency; (void)peripheral; assert(!"wrong latency ABI must not be called");
}
@end
@interface BleBatteryCharFixture : NSObject
@property CBUUID *UUID;
@property NSData *value;
@property CBCharacteristicProperties properties;
@property BOOL isNotifying;
@end
@implementation BleBatteryCharFixture
@end
@interface PeerFixture : NSObject
@property NSUUID *identifier;
@property CBPeripheralState state;
@property (weak) id delegate;
@property unsigned discoverServicesCalls;
@end
@implementation PeerFixture
- (BOOL)isKindOfClass:(Class)cls { return cls == [CBPeer class] || [super isKindOfClass:cls]; }
- (void)discoverServices:(NSArray *)services { (void)services; ++self.discoverServicesCalls; }
@end
@interface PairingFixture : NSObject
@property unsigned responses;
@property id peer;
@property NSInteger type;
@property BOOL accepted;
@property id data;
@property unsigned pairRequests;
@property BOOL paired;
@end
@implementation PairingFixture
- (BOOL)isPeerPaired:(id)peer {(void)peer;return self.paired;}
- (void)pairPeer:(id)peer {(void)peer;++self.pairRequests;}
- (void)respondToPairingRequest:(id)peer type:(NSInteger)type accept:(BOOL)accepted data:(id)data {
    ++self.responses; self.peer=peer; self.type=type; self.accepted=accepted; self.data=data;
}
@end
@interface WrongPairingABI : NSObject
@end
@implementation WrongPairingABI
- (void)respondToPairingRequest:(id)peer type:(NSInteger)type accept:(int)accepted data:(id)data {
    (void)peer; (void)type; (void)accepted; (void)data; assert(!"wrong ABI must not be called");
}
@end
@interface ConsentStatusFixture : PenStatus
@property NSDictionary *snapshot;
@property BOOL fixtureHidAttached;
@end
@implementation ConsentStatusFixture
- (NSDictionary *)currentPowerSnapshot { return self.snapshot; }
- (BOOL)hasPenHid:(uint64_t)address {(void)address;return self.fixtureHidAttached;}
@end
@interface BluetoothFixture : NSObject
@property unsigned profileRequests;
@property BOOL pairedValue;
@end
@implementation BluetoothFixture
- (id)deviceFromAddressString:(NSString *)address {(void)address;return self;}
- (BOOL)paired {return self.pairedValue;}
- (void)connectDevice:(id)device {(void)device;++self.profileRequests;}
@end
static void setPolicy(PenStatus *status, PenConnectionPolicy policy) {
    Ivar ivar=class_getInstanceVariable([PenStatus class], "policy"); assert(ivar);
    memcpy((uint8_t *)(__bridge void *)status + ivar_getOffset(ivar), &policy, sizeof policy);
}
static ConsentStatusFixture *consentStatus(id agent) {
    ConsentStatusFixture *s=[ConsentStatusFixture new];
    const uint64_t now=nowMs(), address=0x123456789abcULL;
    s.snapshot=@{@"Version":@1,@"ValidMask":@511,@"PenMacLow":@0x56789abc,@"PenMacHigh":@0x1234,
        @"Hall3":@0,@"Hall4":@1,@"PlaceError":@0,@"SampleTimeMs":@(now),@"Sequence":@2};
    PeerFixture *peer=[PeerFixture new];peer.identifier=[NSUUID UUID];
    AddressFixture *central=[AddressFixture new];central.value=@"Public 12:34:56:78:9A:BC";
    [s setValue:peer forKey:@"target"];[s setValue:central forKey:@"central"];[s setValue:agent forKey:@"pairing"];
    [s setValue:@(address) forKey:@"targetAddress"];[s setValue:@YES forKey:@"automatic"];
    [s setValue:@YES forKey:@"ownsConnection"];[s setValue:@YES forKey:@"pairingPending"];
    PenConnectionPolicy policy={.address=address,.deadline_ms=now+30000,.sequence=2,.stable=2,.has_identity=1};
    setPolicy(s,policy);return s;
}
static void testConsent(void) {
    PairingFixture *agent=[PairingFixture new];ConsentStatusFixture *s=consentStatus(agent);id peer=[s valueForKey:@"target"];
    assert(pairingResponseCompatible([PairingFixture class]));
    assert(!pairingResponseCompatible([NSObject class]) && !pairingResponseCompatible([WrongPairingABI class]));
    [s pairingAgent:agent peerDidRequestPairing:peer type:0 passkey:nil];
    assert(agent.responses==1 && agent.peer==peer && agent.type==0 && agent.accepted);
    assert([agent.data isKindOfClass:[NSDictionary class]] && ![agent.data count]);
    assert([[s valueForKey:@"pairingPending"] boolValue] && ![[s valueForKey:@"manualPairing"] boolValue]);
    [s pairingAgent:agent peerDidRequestPairing:peer type:0 passkey:nil];assert(agent.responses==1);
    PeerFixture *foreign=[PeerFixture new];foreign.identifier=[NSUUID UUID];
    [s pairingAgent:agent peerDidRequestPairing:foreign type:0 passkey:nil];assert(agent.responses==1);
    PairingFixture *other=[PairingFixture new];[s pairingAgent:other peerDidRequestPairing:peer type:0 passkey:nil];assert(!other.responses);
    for (NSString *key in @[@"automatic",@"ownsConnection",@"pairingPending"]) {
        agent=[PairingFixture new];s=consentStatus(agent);peer=[s valueForKey:@"target"];
        [s setValue:@NO forKey:key];[s pairingAgent:agent peerDidRequestPairing:peer type:0 passkey:nil];assert(!agent.responses);
    }
    for (NSInteger type=1;type<=8;++type) {
        agent=[PairingFixture new];s=consentStatus(agent);peer=[s valueForKey:@"target"];
        [s pairingAgent:agent peerDidRequestPairing:peer type:type passkey:@123456];
        assert(!agent.responses && [[s valueForKey:@"manualPairing"] boolValue]);
    }
    for (unsigned reason=0;reason<8;++reason) {
        agent=[PairingFixture new];s=consentStatus(agent);peer=[s valueForKey:@"target"];
        NSMutableDictionary *snapshot=[s.snapshot mutableCopy];const uint64_t now=nowMs();
        PenConnectionPolicy policy={.address=0x123456789abcULL,.deadline_ms=now+30000,.sequence=2,.stable=2,.has_identity=1};
        if(reason==0)snapshot[@"PenMacLow"]=@0;
        if(reason==1)snapshot[@"SampleTimeMs"]=@(now-6000);
        if(reason==2)snapshot[@"SampleTimeMs"]=@(now+6000);
        if(reason==3)snapshot[@"ValidMask"]=@0;
        if(reason==4)policy.deadline_ms=now-1;
        if(reason==5)policy.stable=1;
        if(reason==6)policy.has_identity=0;
        if(reason==7)[[s valueForKey:@"central"] setValue:@"12:34:56:78:9A:BD" forKey:@"value"];
        setPolicy(s,policy);s.snapshot=snapshot;
        [s pairingAgent:agent peerDidRequestPairing:peer type:0 passkey:nil];
        assert(!agent.responses && [[s valueForKey:@"manualPairing"] boolValue]);
    }
    WrongPairingABI *wrong=[WrongPairingABI new];s=consentStatus(wrong);peer=[s valueForKey:@"target"];
    [s pairingAgent:wrong peerDidRequestPairing:peer type:0 passkey:nil];
    assert([[s valueForKey:@"manualPairing"] boolValue]);
    puts("PASS native consent callback: one exact fresh owned PMIC identity, bounded window, type-0 response, duplicate/foreign/stale/mismatch/PIN/unknown/ABI rejection; no Bluetooth session");
}
static void testForgottenPeer(void) {
    PairingFixture *agent=[PairingFixture new];ConsentStatusFixture *s=consentStatus(agent);
    AddressFixture *central=[s valueForKey:@"central"];BluetoothFixture *bluetooth=[BluetoothFixture new];
    PeerFixture *peer=[s valueForKey:@"target"];
    [s setValue:bluetooth forKey:@"bluetooth"];[s setValue:nil forKey:@"target"];
    [s setValue:@YES forKey:@"identityPaired"]; // stale cache after system Forget
    s.fixtureHidAttached=YES; // an enumerated HID is not native pairing proof
    [s setValue:@NO forKey:@"ownsConnection"];[s setValue:@NO forKey:@"pairingPending"];
    PenConnectionPolicy p={.address=0x123456789abcULL,.sequence=2,.stable=2,.has_identity=1,.was_docked=1};
    setPolicy(s,p);[s tick];assert(central.scans==1&&!bluetooth.profileRequests);
    peer.state=CBPeripheralStateDisconnected;[s setValue:peer forKey:@"target"];
    bluetooth.pairedValue=YES; // stale legacy wrapper must not override the LE agent
    setPolicy(s,p);[s tick];assert(central.connections==1&&!bluetooth.profileRequests);
    peer.state=CBPeripheralStateConnected;
    [s centralManager:(id)central didConnectPeripheral:(id)peer];assert(agent.pairRequests==1);
    [s pairingAgent:agent peerDidRequestPairing:peer type:0 passkey:nil];assert(agent.responses==1);
    [s centralManager:(id)central didFailToConnectPeripheral:(id)peer error:[NSError errorWithDomain:@"fixture" code:1 userInfo:nil]];
    assert(![s valueForKey:@"target"] && ![[s valueForKey:@"ownsConnection"] boolValue]);
    p=(PenConnectionPolicy){.address=0x123456789abcULL,.stable=2,.has_identity=1,.was_docked=1,.deadline_ms=nowMs()+30000};
    setPolicy(s,p);unsigned scans=central.scans;[s tick];assert(central.scans==scans+1);
    for(unsigned i=1;i<=32;++i) {
        agent=[PairingFixture new];s=consentStatus(agent);peer=[s valueForKey:@"target"];
        uint64_t address=((uint64_t)i<<32)|(0x1020304u*i);
        NSMutableDictionary *snapshot=[s.snapshot mutableCopy];snapshot[@"PenMacHigh"]=@(address>>32);snapshot[@"PenMacLow"]=@(address&0xffffffffu);s.snapshot=snapshot;
        [s setValue:@(address) forKey:@"targetAddress"];
        [[s valueForKey:@"central"] setValue:addressText(address) forKey:@"value"];
        p=(PenConnectionPolicy){.address=address,.deadline_ms=nowMs()+30000,.stable=2,.has_identity=1};setPolicy(s,p);
        [s pairingAgent:agent peerDidRequestPairing:peer type:0 passkey:nil];assert(agent.responses==1);
    }
    // Forgotten while undocked must never scan, connect, or request pairing.
    agent=[PairingFixture new];s=consentStatus(agent);
    central=[s valueForKey:@"central"];bluetooth=[BluetoothFixture new];
    peer=[s valueForKey:@"target"];
    NSMutableDictionary *undocked=[s.snapshot mutableCopy];undocked[@"Hall3"]=@1;undocked[@"Hall4"]=@1;s.snapshot=undocked;
    [s setValue:bluetooth forKey:@"bluetooth"];[s setValue:nil forKey:@"target"];
    [s setValue:@YES forKey:@"identityPaired"]; // stale cache after system Forget
    s.fixtureHidAttached=NO;bluetooth.pairedValue=NO;
    [s setValue:@NO forKey:@"ownsConnection"];[s setValue:@NO forKey:@"pairingPending"];
    p=(PenConnectionPolicy){.address=0x123456789abcULL,.sequence=2,.stable=2,.has_identity=1,.was_docked=0};
    setPolicy(s,p);[s tick];
    assert(central.scans==0 && central.connections==0 && agent.pairRequests==0 && ![[s valueForKey:@"identityPaired"] boolValue]);
    // Even if BLE link connects while undocked, didConnectPeripheral must refuse to initiate pairing.
    [s setValue:peer forKey:@"target"];[s setValue:@YES forKey:@"ownsConnection"];
    [s centralManager:(id)central didConnectPeripheral:(id)peer];
    assert(agent.pairRequests==0 && ![[s valueForKey:@"pairingPending"] boolValue]);
    puts("PASS actual forgot-peer tick/connect/pair callback: stale cache cannot request old profile; undocked forget never pairs; fresh arbitrary docked PMIC identities receive native type-0 consent; no Bluetooth session");
}
static void testDockNoticeParsing(void) {
    NSDictionary *d=@{@"Version":@1,@"ValidMask":@((1u<<5)|(1u<<6)),@"Sequence":@1,@"SampleTimeMs":@1000,@"Hall3":@0,@"Hall4":@1};
    PenDockInput in=dockNoticeInput(d,1000);assert(in.valid && in.docked);
    assert(!dockNoticeBattery(d,1000)); // no invented battery, no BLE address required
    NSMutableDictionary *m=[d mutableCopy];m[@"Soc"]=@255;m[@"ValidMask"]=@((1u<<4)|(1u<<5)|(1u<<6));assert(!dockNoticeBattery(m,1000));
    m[@"Soc"]=@0;assert([dockNoticeBattery(m,1000) isEqual:@0]);
    m[@"Soc"]=@100;assert([dockNoticeBattery(m,1000) isEqual:@100]);
    assert(!dockNoticeBattery(m,7000));m[@"Hall3"]=@2;assert(!dockNoticeInput(m,1000).valid);
    m[@"Hall3"]=@1;assert(!dockNoticeInput(m,1000).docked);
    m[@"Hall3"]=@"0";assert(!dockNoticeInput(m,1000).valid);
    puts("PASS dock snapshot: physical Hall fields independent of BLE identity, battery zero/unknown/stale/type bounds");
}
static void testLowLatencyAndBleBattery(void) {
    assert(lowLatencyMethodCompatible([AddressFixture class]));
    assert(!lowLatencyMethodCompatible([NSObject class]));
    assert(!lowLatencyMethodCompatible([WrongLatencyABI class]));

    PairingFixture *agent = [PairingFixture new];
    agent.paired = YES;
    ConsentStatusFixture *s = consentStatus(agent);
    [s setValue:@YES forKey:@"disablePowerSourcePublish"];
    [s setValue:@NO forKey:@"pairingPending"];
    AddressFixture *central = [s valueForKey:@"central"];
    PeerFixture *peer = [s valueForKey:@"target"];
    peer.state = CBPeripheralStateConnected;

    // Connected + already paired -> requests Low-Fixed (-8) once and discovers 180F Battery Service.
    [s centralManager:(CBCentralManager *)central didConnectPeripheral:(CBPeripheral *)peer];
    assert(central.latencyRequests == 1 && central.lastDesiredLatency == kShengPenConnectionLatencyLowFixed);
    assert(peer.discoverServicesCalls == 1 && peer.delegate == s);

    // Fast parameters (15 ms, latency 0): marks fast and does not schedule a second request.
    [s centralManager:(CBCentralManager *)central didUpdateConnectionParameters:(CBPeripheral *)peer
             interval:@15.0 latency:@0 supervisionTimeout:@720];
    assert(![[s valueForKey:@"slowPenConnection"] boolValue]);
    assert(central.latencyRequests == 1);

    // Slow parameters (45 ms, latency 0): marks slow; manual second call caps at 2 attempts.
    [s centralManager:(CBCentralManager *)central didUpdateConnectionParameters:(CBPeripheral *)peer
             interval:@45.0 latency:@0 supervisionTimeout:@720];
    assert([[s valueForKey:@"slowPenConnection"] boolValue]);
    [s requestPenLowLatency];
    assert(central.latencyRequests == 2);
    [s requestPenLowLatency]; // capped at 2
    assert(central.latencyRequests == 2);

    // BLE 180F/2A19 notification updates live battery even when undocked.
    BleBatteryCharFixture *ch = [BleBatteryCharFixture new];
    ch.UUID = [CBUUID UUIDWithString:kShengPenBatteryLevelUUID];
    const uint8_t pct84 = 84;
    ch.value = [NSData dataWithBytes:&pct84 length:1];
    [s peripheral:(CBPeripheral *)peer didUpdateValueForCharacteristic:(CBCharacteristic *)ch error:nil];
    assert([[s valueForKey:@"bleBatteryPercent"] integerValue] == 84);

    // Invalid >100 or wrong-length 2A19 notifications are ignored.
    const uint8_t pctBad = 150;
    ch.value = [NSData dataWithBytes:&pctBad length:1];
    [s peripheral:(CBPeripheral *)peer didUpdateValueForCharacteristic:(CBCharacteristic *)ch error:nil];
    assert([[s valueForKey:@"bleBatteryPercent"] integerValue] == 84);
    const uint8_t pctTwo[2] = {50, 0};
    ch.value = [NSData dataWithBytes:pctTwo length:2];
    [s peripheral:(CBPeripheral *)peer didUpdateValueForCharacteristic:(CBCharacteristic *)ch error:nil];
    assert([[s valueForKey:@"bleBatteryPercent"] integerValue] == 84);

    // Unified resolution & IOPowerSources dictionary payload.
    PenBatteryState undocked = resolvedBattery(@{}, NO, NO, YES, 84);
    assert(undocked.has_percent && undocked.percent == 84 && undocked.charging == 0 && undocked.from_ble == 1);
    NSDictionary *details = accessoryPowerDetails(peer.identifier.UUIDString, undocked);
    assert([details[@"Type"] isEqual:@"Accessory Source"]);
    assert([details[@"Accessory Category"] isEqual:@"Pencil"]);
    assert([details[@"Current Capacity"] isEqual:@84]);
    assert([details[@"Power Source State"] isEqual:@"Battery Power"]);
    assert([details[@"Is Charging"] isEqual:@NO]);

    // Disconnect / stopSession resets low-latency count, BLE battery, delegate, and advances generation.
    const NSUInteger prevGen = [[s valueForKey:@"penLinkGeneration"] unsignedIntegerValue];
    [s stopSession];
    assert([[s valueForKey:@"lowLatencyRequests"] unsignedIntValue] == 0);
    assert([[s valueForKey:@"bleBatteryPercent"] integerValue] == -1);
    assert([[s valueForKey:@"penLinkGeneration"] unsignedIntegerValue] == prevGen + 1);
    assert(peer.delegate == nil);

    puts("PASS BLE low-latency (-8) & unified 180F/2A19 battery: ABI check, parameter tracking, retry cap, GATT parse, IOPowerSources payload, reset");
}
int main(void) {
    @autoreleasepool {testDockNoticeParsing();}
    @autoreleasepool {testLowLatencyAndBleBattery();}
    @autoreleasepool {
        ConsentStatusFixture *idle=[ConsentStatusFixture new];
        [idle setValue:[NSObject new] forKey:@"item"];
        [idle setValue:@(nowMs()+5000) forKey:@"nextPollMs"];
        [idle tick]; // A hidden idle tick must return before any Bluetooth fixture exists.
        puts("PASS hidden idle scheduler skips connection/registry/UI work until its deadline");
    }
 @autoreleasepool {
    testForgottenPeer();
    NSDictionary *health=@{@"version":@1,@"running":@YES,@"sampled_ms":@10000,@"last_report_ms":@9900,
        @"reports":@12,@"pressure":@8191,@"buttons":@3,@"devices":@2,@"input_result":@0,@"bridge_error":@0};
    assert(validatedPressureSnapshot(health,10000).count);
    assert(!validatedPressureSnapshot(health,9999).count && !validatedPressureSnapshot(health,15001).count);
    for(NSString *key in health) {
        NSMutableDictionary *bad=[health mutableCopy];[bad removeObjectForKey:key];
        assert(!validatedPressureSnapshot(bad,10000).count);
        bad=[health mutableCopy];bad[key]=@"1";assert(!validatedPressureSnapshot(bad,10000).count);
    }
    for(NSDictionary *change in @[@{@"version":@2},@{@"pressure":@8192},@{@"pressure":@(-1)},
        @{@"buttons":@8},@{@"running":@2},@{@"last_report_ms":@10001},@{@"input_access":@3},@{@"input_access":@"0"}]) {
        NSMutableDictionary *bad=[health mutableCopy];[bad addEntriesFromDictionary:change];
        assert(!validatedPressureSnapshot(bad,10000).count);
    }
    puts("PASS health schema: fresh bounded numeric telemetry, missing/type/range/future/stale rejection; no service or Bluetooth started");
    assert(!connectionInput(@{}).valid);
    NSDictionary *d=@{@"Version":@1,@"ValidMask":@511,@"PenMacLow":@0x56789abc,@"PenMacHigh":@0x1234,
        @"Hall3":@0,@"Hall4":@1,@"PlaceError":@0,@"SampleTimeMs":@1000,@"Sequence":@1};
    PenConnectionInput in=connectionInput(d);
    assert(in.valid && in.docked && in.address==0x123456789abcULL && in.sampled_ms==1000);
    assert([addressText(in.address) isEqualToString:@"12:34:56:78:9A:BC"]);
    assert([normalizedAddress(@"12-34-56-78-9a-bc") isEqualToString:addressText(in.address)]);
    assert([normalizedAddress(@"Public 12:34:56:78:9a:bc") isEqualToString:addressText(in.address)]);
    assert(!normalizedAddress(@"Random 12:34:56:78:9A:BC"));
    for (NSString *bad in @[@"public 12:34:56:78:9A:BC", @"Public  12:34:56:78:9A:BC", @"Public 12:34:56:78:9A:BC ",
        @"Unknown 12:34:56:78:9A:BC", @"Public 12:34:56:78:9A:BZ", @"Public 123456789ABC"])
        assert(!normalizedAddress(bad));
    assert(!normalizedAddress(@"123456789abc") && !normalizedAddress(@"12:34:56:78:9G:BC") && !normalizedAddress(@[]));
    const uint8_t octets[] = {0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc};
    const uint8_t reversed[] = {0xbc, 0x9a, 0x78, 0x56, 0x34, 0x12};
    const uint8_t other[] = {0x12, 0x34, 0x56, 0x78, 0x9a, 0xbd};
    NSData *addressData = [NSData dataWithBytes:octets length:sizeof octets];
    NSData *reversedData = [NSData dataWithBytes:reversed length:sizeof reversed];
    assert([normalizedAddress(addressData) isEqualToString:addressText(in.address)]);
    assert([normalizedAddress([addressData mutableCopy]) isEqualToString:addressText(in.address)]);
    assert([normalizedAddress(reversedData) isEqualToString:@"BC:9A:78:56:34:12"]);
    assert(![normalizedAddress(reversedData) isEqualToString:addressText(in.address)]);
    for (NSUInteger length = 0; length <= 32; ++length) {
        if (length != 6) assert(!normalizedAddress([NSMutableData dataWithLength:length]));
    }
    assert(!normalizedAddress([@"12:34:56:78:9A:BC" dataUsingEncoding:NSUTF8StringEncoding]));
    assert(!normalizedAddress([NSNull null]));
    PenStatus *status = [PenStatus new];
    [status setValue:@YES forKey:@"automatic"];
    [status setValue:@(in.address) forKey:@"targetAddress"];
    AddressFixture *fixture = [AddressFixture new];
    CBPeripheral *peripheral = (CBPeripheral *)[NSObject new];
    NSDictionary *advertisement = @{CBAdvertisementDataIsConnectable:@YES,
        CBAdvertisementDataServiceUUIDsKey:@[[CBUUID UUIDWithString:@"1812"]]};
    fixture.value = @"Public 12:34:56:78:9A:BD";
    [status centralManager:(CBCentralManager *)fixture didDiscoverPeripheral:peripheral advertisementData:advertisement RSSI:@-50];
    assert(![status valueForKey:@"target"]);
    fixture.value = @"Random 12:34:56:78:9A:BC";
    [status centralManager:(CBCentralManager *)fixture didDiscoverPeripheral:peripheral advertisementData:advertisement RSSI:@-50];
    assert(![status valueForKey:@"target"]);
    fixture.value = @"Public 12:34:56:78:9A:BC";
    [status centralManager:(CBCentralManager *)fixture didDiscoverPeripheral:peripheral advertisementData:advertisement RSSI:@-50];
    assert([status valueForKey:@"target"] == peripheral);
    assert([[status valueForKey:@"matchingDiscoveries"] unsignedIntValue] == 1);
    [status setValue:nil forKey:@"target"];
    for (NSData *bad in @[[NSData dataWithBytes:other length:sizeof other], reversedData,
        [NSData dataWithBytes:octets length:5], [NSMutableData dataWithLength:7]]) {
        fixture.value = bad;
        [status centralManager:(CBCentralManager *)fixture didDiscoverPeripheral:peripheral advertisementData:advertisement RSSI:@-50];
        assert(![status valueForKey:@"target"]);
    }
    fixture.value = addressData;
    [status centralManager:(CBCentralManager *)fixture didDiscoverPeripheral:peripheral advertisementData:advertisement RSSI:@-50];
    assert([status valueForKey:@"target"] == peripheral);
    assert([[status valueForKey:@"matchingDiscoveries"] unsignedIntValue] == 2);
    NSMutableDictionary *m=[d mutableCopy];[m removeObjectForKey:@"PenMacHigh"];assert(!connectionInput(m).valid);
    m=[d mutableCopy];m[@"Hall3"]=@"0";assert(connectionInput(m).valid && !connectionInput(m).docked);
    m=[d mutableCopy];m[@"Hall4"]=@2;assert(connectionInput(m).valid && !connectionInput(m).docked);
    m=[d mutableCopy];[m removeObjectForKey:@"Hall3"];assert(connectionInput(m).valid && !connectionInput(m).docked);
    m=[d mutableCopy];m[@"PlaceError"]=@1;assert(!connectionInput(m).docked);
    m=[d mutableCopy];m[@"Hall3"]=@1;assert(!connectionInput(m).docked);
    m=[d mutableCopy];m[@"Version"]=@2;assert(!connectionInput(m).valid);
    assert(nowMs()>0);
    testConsent();
    assert(!checkMethod([NSObject class],"missingSelectorForPen","@",NULL));
    assert(!checkMethod([NSObject class],"description","B",NULL));
    puts("PASS native parsing: schema, placement, bare/public/six-byte identity, exact byte order, wrong-length/neighbor/random rejection, actual discovery callback and ABI; no Bluetooth session");
} }
