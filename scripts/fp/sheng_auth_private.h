/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Private BiometricKit / BiometricSupport declarations used by sheng-biometricd.
 * Selectors and properties verified against the macOS 27.3 (26C5035r) dyld shared cache. */
#ifndef SHENG_AUTH_PRIVATE_H
#define SHENG_AUTH_PRIVATE_H

#ifdef __OBJC__
#import <Foundation/Foundation.h>
#endif
#include <dispatch/dispatch.h>
#include <notify.h>
#include <os/log.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

/* BiometricKit statusMessage codes (same meanings as BiometricKitUI's name table). */
enum {
    SHENG_BK_STATUS_FINGER_ON           = 63u,
    SHENG_BK_STATUS_FINGER_OFF          = 64u,
    SHENG_BK_STATUS_SCAN_TOO_SHORT      = 78u,
    SHENG_BK_STATUS_CAPTURE_PARTIAL     = 86u,
    SHENG_BK_STATUS_IMAGE_DIRTY         = 87u,
    SHENG_BK_STATUS_ENROLL_PROGRESS     = 100u,
};

/* Device lockout state flags returned by performGetSKSLockStateCommand. */
enum {
    SHENG_BK_SESSION_UNAVAILABLE        = SHENG_SKS_UNAVAILABLE,
    SHENG_BK_LOCKOUT_PASSCODE           = SHENG_SKS_PASSCODE_LOCKOUT,
    SHENG_BK_LOCKOUT_BIO                = SHENG_SKS_BIO_LOCKOUT,
    SHENG_BK_SESSION_AVAILABLE          = SHENG_SKS_UNLOCK_AVAILABLE,
    SHENG_BK_LOCKOUT_BEFORE_FIRST       = SHENG_SKS_BEFORE_FIRST,
    SHENG_BK_SESSION_APPLE_PAY          = SHENG_SKS_APPLE_PAY,
};

#include "sheng_auth_policy.h"

#ifdef __OBJC__
@interface NSXPCListener (ShengPrivate)
- (void)_setQueue:(dispatch_queue_t)queue;
@end

@class BiometricKitAccessory;

@interface BiometricKitIdentity : NSObject <NSSecureCoding, NSCopying>
+ (instancetype)biometricKitIdentity;
@property (nonatomic, strong) NSUUID *uuid;
@property (nonatomic, assign) uint32_t userID;
@property (nonatomic, assign) int type;
@property (nonatomic, assign) int attribute;
@property (nonatomic, assign) int entity;
@property (nonatomic, assign) int flags;
@property (nonatomic, copy) NSString *name;
@property (nonatomic, strong) NSDate *creationTime;
@property (nonatomic, assign) int64_t matchCount;
@property (nonatomic, assign) int64_t matchCountContinuous;
@property (nonatomic, assign) int64_t updateCount;
@property (nonatomic, strong) BiometricKitAccessory *accessory;
@end

@interface BiometricKitXPCExportedClientObject : NSObject
- (void)enrollResult:(BiometricKitIdentity *)identity details:(NSDictionary *)details;
- (void)matchResult:(BiometricKitIdentity *)identity details:(NSDictionary *)details;
- (void)statusMessage:(uint32_t)message;
@end

@interface BiometricOperation : NSObject
@property (nonatomic, readonly) int type;
@property (nonatomic, assign) int status;
@property (nonatomic, strong) BiometricKitXPCExportedClientObject *client;
- (uint32_t)cancelledMessage;
@end

@interface BiometricEnrollOperation : BiometricOperation
@property (nonatomic, assign) uint32_t userID;
@end

@interface BiometricMatchOperation : BiometricOperation
@property (nonatomic, assign) uint32_t userID;
@property (nonatomic, strong) NSData *selectedIdentitiesBlob;
@property (nonatomic, assign) BOOL forUnlock;
@property (nonatomic, assign) BOOL forCredentialSet;
@property (nonatomic, assign) BOOL forPreArm;
@property (nonatomic, assign) BOOL stopOnSuccess;
@property (nonatomic, assign) BOOL noBioLockout;
@property (nonatomic, assign) uint32_t noBioLockoutUserID;
@property (nonatomic, strong) NSData *noBioLockoutAuthData;
@property (nonatomic, assign) uint32_t useCase;
@property (nonatomic, strong) NSData *acmContext;
@end

@interface BiometricPresenceDetectOperation : BiometricOperation
@end

@interface UserProtectedConfig : NSObject
@property (nonatomic, assign) int unlockEnabled;
@property (nonatomic, assign) int identificationEnabled;
@property (nonatomic, assign) int loginEnabled;
@property (nonatomic, assign) int applePayEnabled;
@property (nonatomic, assign) int attentionDetectionEnabled;
@property (nonatomic, assign) int periocularMatchEnabled;
@end

@interface SystemProtectedConfig : NSObject
@property (nonatomic, assign) int biometryEnabled;
@property (nonatomic, assign) int unlockEnabled;
@property (nonatomic, assign) int identificationEnabled;
@property (nonatomic, assign) int loginEnabled;
@property (nonatomic, assign) int unlockTokenMaxLifetime;
@property (nonatomic, assign) int bioMatchLifespan;
@property (nonatomic, assign) int passcodeInputLifespan;
@property (nonatomic, assign) int periocularMatchEnabled;
@end

@interface BKCatacomb : NSObject
+ (instancetype)catacombWithDir:(NSString *)directory;
@property (nonatomic, readonly) NSString *catacombDir;
@end

@interface CatacombComponent : NSObject
+ (instancetype)masterComponent;
+ (instancetype)componentForUserID:(uint32_t)uid;
@property (nonatomic, readonly) uint32_t userID;
@end

@interface BiometricKitXPCServer : NSObject <NSXPCListenerDelegate>
- (dispatch_queue_t)cmdDispatchQueue;
- (NSArray<BiometricOperation *> *)activeBioOpsQueue;
- (NSArray *)bioOpsQueue;
- (BiometricOperation *)runningBioOp;
- (int)initMatchOperation:(BiometricMatchOperation *)op
                   filter:(NSDictionary *)filter
                  options:(NSDictionary *)options
                   client:(id)client;
- (int)updateIdentity:(BiometricKitIdentity *)identity
           withOptions:(NSDictionary *)options
            withClient:(id)client;
- (BKCatacomb *)catacomb;
- (NSRecursiveLock *)catacombLock;
- (int)readCatacombState;
- (int)checkCatacombForUser:(uint32_t)uid;
- (int)syncTemplateListForUser:(uint32_t)uid;
- (int)loadCatacombForUser:(uint32_t)uid;
- (void)clearTemplateList;
- (void)clearTemplateListForUser:(uint32_t)uid;
- (int)saveCatacombForComponents:(NSArray<CatacombComponent *> *)components;
- (int)cacheAccessories;
- (NSString *)catacombFileNameForComponent:(CatacombComponent *)component;
- (NSArray *)identities;
- (NSArray *)identitiesOfUser:(uint32_t)uid;
- (uint64_t)identitiesCount;
- (BiometricKitIdentity *)getIdentityObjectByUserID:(uint32_t)uid UUID:(NSUUID *)uuid;
- (void)addIdentityObject:(BiometricKitIdentity *)identity;
- (void)removeIdentityObject:(BiometricKitIdentity *)identity;
- (int)updatePropertiesOfIdentities;
- (int)saveCatacombForIdentity:(BiometricKitIdentity *)identity;
- (void)setTemplatesAtBoot:(BOOL)val;
- (void)updateEnrollmentChangedNotification:(BOOL)enrolled;
- (void)postGeneralLockoutStateNotification;
- (BOOL)getEnabledForUnlock;
- (void)sendStatusMessage:(uint32_t)message toClient:(BiometricKitXPCExportedClientObject *)client;
- (void)switchToNextBioOperation:(BOOL)stopCurrent;
- (int)performGetIdentitiesListCommand:(uint32_t)uid outBuffer:(NSMutableData *)buf;
- (int)performEnrollCommand:(BiometricEnrollOperation *)op;
- (int)performMatchCommand:(BiometricMatchOperation *)op;
- (int)performPresenceDetectCommand:(BiometricPresenceDetectOperation *)op;
- (int)performCancelCommand;
- (NSData *)pullAlignmentData;
- (int)enrollContinue;
@end
#endif /* __OBJC__ */

struct sheng_sep_ident {
    uint32_t uid;
    uint8_t uuid[16];
} __attribute__((packed));

struct sheng_identity_record {
    struct sheng_sep_ident ident;
    uint32_t flags;
    uint8_t reserved[16];
} __attribute__((packed));

struct sheng_catacomb_state {
    uint32_t uid;
    uint32_t state;
} __attribute__((packed));

struct sheng_last_match_event {
    uint64_t time_ms;
    uint8_t result;
    uint8_t pad[3];
    struct sheng_sep_ident ident;
} __attribute__((packed));

struct sheng_daemon_info {
    uint32_t version;
    uint32_t status;
    uint32_t max_templates;
    uint64_t sensor_id;
    uint8_t flags[3];
} __attribute__((packed));

#ifdef __OBJC__
/* selectedIdentitiesBlob is: uint32_t count + struct sheng_sep_ident[count]. */
static inline bool sheng_selected_blob_allows(NSData *blob, uint32_t uid, NSUUID *uuid)
{
    if (blob == nil || uuid == nil) return true;
    uint8_t uuidBytes[16];
    [uuid getUUIDBytes:uuidBytes];
    const uint8_t *bytes = (const uint8_t *)blob.bytes;
    size_t len = blob.length;
    if (len < sizeof(uint32_t) + sizeof(struct sheng_sep_ident)) return true;
    uint32_t hdr = 0;
    memcpy(&hdr, bytes, sizeof(hdr));
    size_t max_entries = (len - sizeof(uint32_t)) / sizeof(struct sheng_sep_ident);
    size_t count = hdr < max_entries ? (size_t)hdr : max_entries;
    if (count == 0) return true;
    for (size_t i = 0; i < count; i++) {
        struct sheng_sep_ident rec;
        memcpy(&rec, bytes + sizeof(uint32_t) + i * sizeof(rec), sizeof(rec));
        if ((rec.uid == uid || rec.uid == 0xffffffffu) && memcmp(rec.uuid, uuidBytes, 16) == 0)
            return true;
    }
    return false;
}
#endif

#endif /* SHENG_AUTH_PRIVATE_H */
