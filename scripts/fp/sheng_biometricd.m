/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* sheng-biometricd: Touch ID (Mesa) BiometricKit XPC server backed by the
 * sheng FPC1020 QSEE TA control channel (org.unixnu.fingerprint).
 *
 * Runs in place of Apple's biometrickitd on sheng (macOS 27.3 does not load
 * the iOS libBKDM%lu.dylib plugin modules). Subclasses BiometricSupport's
 * BiometricKitXPCServer and serves the com.apple.biometrickitd Mach service. */
#import <Foundation/Foundation.h>
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <IOKit/IOKitLib.h>
#import <objc/runtime.h>
#include <CommonCrypto/CommonDigest.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <os/log.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "sheng_auth_alignment.h"
#include "sheng_auth_policy.h"
#include "sheng_auth_private.h"
#include "sheng_fpc_bridge.h"
#include "ShengFingerprint.h"

#define SHENG_TOUCHID_DIR        "/private/var/db/sheng-touchid"
#define SHENG_TOUCHID_CATACOMB   "/private/var/db/sheng-touchid/catacomb"
#define SHENG_TOUCHID_CFG        "/private/var/db/sheng-touchid/protected_config.plist"
#define SHENG_FPC_DB_PATH        "/var/db/sheng-fp/db.bin"
#define SHENG_FP_OWNER_UID_FILE  "/var/db/sheng-fp/owner_uid"
#define SHENG_TOUCHID_UID_FALLBACK 501u

static os_log_t gLog;
#define TLOG(fmt, ...) os_log_info(gLog, fmt, ##__VA_ARGS__)
#define TERR(fmt, ...) os_log_error(gLog, fmt, ##__VA_ARGS__)
#define TRACE(fmt, ...) do { fprintf(stderr, "[sheng-touchid] " fmt "\n", ##__VA_ARGS__); fflush(stderr); } while (0)

/* ---- FPC session serialization (cooperative with sheng-fp-cli/PAM flock) ---- */
static sheng_fpc_client gFpc;
static pthread_mutex_t gFpcMu;
static BOOL gFpcSessionActive;
static pthread_t gFpcOwner;
static __thread int gTlsSessionDepth;

static void fpc_mutex_init_once(void)
{
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&gFpcMu, &attr);
    pthread_mutexattr_destroy(&attr);
}

static int fpc_session_begin(void)
{
    if (gFpc.fd < 0) return ENODEV;
    pthread_mutex_lock(&gFpcMu);
    if (gTlsSessionDepth > 0) {
        gTlsSessionDepth++;
        pthread_mutex_unlock(&gFpcMu);
        return 0;
    }
    for (int attempt = 0; attempt < 40; attempt++) {
        if (!gFpcSessionActive) {
            if (sheng_fpc_lock(&gFpc) != 0) {
                pthread_mutex_unlock(&gFpcMu);
                return EBUSY;
            }
            gFpcSessionActive = YES;
            gFpcOwner = pthread_self();
            gTlsSessionDepth = 1;
            pthread_mutex_unlock(&gFpcMu);
            return 0;
        }
        /* Our own cancelled worker may still be winding down; give it a moment.
         * A session owned by another thread is always our own long operation. */
        pthread_mutex_unlock(&gFpcMu);
        usleep(50000);
        pthread_mutex_lock(&gFpcMu);
    }
    pthread_mutex_unlock(&gFpcMu);
    return EBUSY;
}

static void fpc_session_end(void)
{
    pthread_mutex_lock(&gFpcMu);
    if (gTlsSessionDepth > 0) {
        gTlsSessionDepth--;
        if (gTlsSessionDepth == 0 && gFpcSessionActive && pthread_equal(gFpcOwner, pthread_self())) {
            sheng_fpc_unlock(&gFpc);
            gFpcSessionActive = NO;
        }
    }
    pthread_mutex_unlock(&gFpcMu);
}

static uint32_t sheng_owner_uid(void)
{
    int fd = open(SHENG_FP_OWNER_UID_FILE, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return SHENG_TOUCHID_UID_FALLBACK;
    struct stat st;
    char buf[32];
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 077) != 0) {
        close(fd);
        return SHENG_TOUCHID_UID_FALLBACK;
    }
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return SHENG_TOUCHID_UID_FALLBACK;
    buf[n] = 0;
    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(buf, &end, 10);
    if (errno || end == buf || v == 0 || v > 0xfffffffeUL) return SHENG_TOUCHID_UID_FALLBACK;
    return (uint32_t)v;
}

static pthread_mutex_t gDisplayLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gDisplayCond = PTHREAD_COND_INITIALIZER;
static BOOL gDisplayAsleep = NO;
static BOOL gSystemAsleep = NO;
static BOOL gDeepWakePending = NO;
static uint64_t gSystemSleepEpoch = 0;

static BOOL sheng_display_read_asleep_from_system(void)
{
    CGDirectDisplayID display = CGMainDisplayID();
    if (display == 0) return NO;
    return CGDisplayIsAsleep(display) ? YES : NO;
}

static void sheng_display_broadcast_waiters(void)
{
    pthread_mutex_lock(&gDisplayLock);
    pthread_cond_broadcast(&gDisplayCond);
    pthread_mutex_unlock(&gDisplayLock);
}

static void sheng_display_set_asleep(BOOL asleep)
{
    BOOL changed = NO;
    pthread_mutex_lock(&gDisplayLock);
    changed = (gDisplayAsleep != asleep);
    gDisplayAsleep = asleep;
    if (!asleep && !gSystemAsleep) gDeepWakePending = NO;
    pthread_cond_broadcast(&gDisplayCond);
    pthread_mutex_unlock(&gDisplayLock);
    if (changed) TLOG("display state event asleep=%d", asleep ? 1 : 0);
}

static void sheng_display_sync_state(void)
{
    BOOL asleep = sheng_display_read_asleep_from_system();
    pthread_mutex_lock(&gDisplayLock);
    gDisplayAsleep = asleep;
    if (!asleep && !gSystemAsleep) gDeepWakePending = NO;
    pthread_cond_broadcast(&gDisplayCond);
    pthread_mutex_unlock(&gDisplayLock);
    TLOG("display initial asleep=%d", asleep ? 1 : 0);
}

static void sheng_system_will_sleep(void)
{
    uint64_t epoch = 0;
    pthread_mutex_lock(&gDisplayLock);
    gDisplayAsleep = YES;
    gSystemAsleep = YES;
    gDeepWakePending = YES;
    gSystemSleepEpoch++;
    epoch = gSystemSleepEpoch;
    pthread_cond_broadcast(&gDisplayCond);
    pthread_mutex_unlock(&gDisplayLock);
    TLOG("system sleep event epoch=%llu", (unsigned long long)epoch);
}

static void sheng_system_did_wake(void)
{
    BOOL asleep = sheng_display_read_asleep_from_system();
    pthread_mutex_lock(&gDisplayLock);
    gSystemAsleep = NO;
    gDisplayAsleep = asleep;
    if (!asleep) gDeepWakePending = NO;
    pthread_cond_broadcast(&gDisplayCond);
    pthread_mutex_unlock(&gDisplayLock);
    TLOG("system wake event display_asleep=%d", asleep ? 1 : 0);
}

static bool sheng_display_is_asleep(void)
{
    pthread_mutex_lock(&gDisplayLock);
    BOOL asleep = gDisplayAsleep;
    pthread_mutex_unlock(&gDisplayLock);
    return asleep ? true : false;
}

static BOOL sheng_system_is_asleep(void)
{
    pthread_mutex_lock(&gDisplayLock);
    BOOL asleep = gSystemAsleep;
    pthread_mutex_unlock(&gDisplayLock);
    return asleep;
}

static BOOL sheng_deep_wake_pending(void)
{
    pthread_mutex_lock(&gDisplayLock);
    BOOL pending = gDeepWakePending;
    pthread_mutex_unlock(&gDisplayLock);
    return pending;
}

static uint64_t sheng_system_sleep_epoch(void)
{
    pthread_mutex_lock(&gDisplayLock);
    uint64_t epoch = gSystemSleepEpoch;
    pthread_mutex_unlock(&gDisplayLock);
    return epoch;
}

static BOOL sheng_prewake_allowed(void)
{
    pthread_mutex_lock(&gDisplayLock);
    BOOL allowed = gDisplayAsleep && !gSystemAsleep && !gDeepWakePending;
    pthread_mutex_unlock(&gDisplayLock);
    return allowed;
}

static BOOL sheng_display_wait_until_awake(uint64_t seq, _Atomic uint64_t *activeSeq)
{
    pthread_mutex_lock(&gDisplayLock);
    while ((gDisplayAsleep || gSystemAsleep || gDeepWakePending) &&
           atomic_load(activeSeq) == seq)
        pthread_cond_wait(&gDisplayCond, &gDisplayLock);
    BOOL awake = (!gDisplayAsleep && !gSystemAsleep && !gDeepWakePending &&
                  atomic_load(activeSeq) == seq);
    pthread_mutex_unlock(&gDisplayLock);
    return awake;
}

static BOOL sheng_wait_deep_wake_display(uint64_t seq, uint32_t uid, _Atomic uint64_t *activeSeq)
{
    TLOG("match waiting display uid=%u", uid);
    if (!sheng_display_wait_until_awake(seq, activeSeq)) return NO;
    TLOG("match display awake uid=%u", uid);
    return YES;
}

struct sheng_wait_cancel_ctx {
    _Atomic uint64_t *seq;
    uint64_t expected;
    BOOL watchDisplay;
};

static int sheng_prewake_cancel_cb(void *ctx)
{
    struct sheng_wait_cancel_ctx *c = (struct sheng_wait_cancel_ctx *)ctx;
    if (!c || !c->seq) return 1;
    if (atomic_load(c->seq) != c->expected) return 1;
    return sheng_prewake_allowed() ? 0 : 1;
}

static int sheng_awake_cancel_cb(void *ctx)
{
    struct sheng_wait_cancel_ctx *c = (struct sheng_wait_cancel_ctx *)ctx;
    if (!c || !c->seq) return 1;
    if (atomic_load(c->seq) != c->expected) return 1;
    if (c->watchDisplay &&
        (sheng_display_is_asleep() || sheng_system_is_asleep() || sheng_deep_wake_pending()))
        return 1;
    return 0;
}

/* While shallow asleep a matched result is held as pending. It is only
 * released when the display wakes with the same finger still on the sensor. */
static int sheng_hold_pending_match(sheng_fpc_client *c, uint64_t seq,
                                    _Atomic uint64_t *activeSeq, uint64_t epoch)
{
    pthread_mutex_lock(&gDisplayLock);
    while (atomic_load(activeSeq) == seq && gDisplayAsleep && !gSystemAsleep &&
           !gDeepWakePending && gSystemSleepEpoch == epoch) {
        pthread_cond_wait(&gDisplayCond, &gDisplayLock);
    }
    BOOL valid = (atomic_load(activeSeq) == seq) && !gDisplayAsleep && !gSystemAsleep &&
                 !gDeepWakePending && (gSystemSleepEpoch == epoch);
    pthread_mutex_unlock(&gDisplayLock);
    if (!valid) return 0;
    int lost = 0;
    if (sheng_fpc_check_lost(c, &lost, NULL) != 0) return 0;
    return lost == 0 ? 1 : 0;
}

/* ---- AppleKeyStore state query helpers (selector 7 flags + selector 17 DER state) ---- */
struct sheng_aks_readout {
    bool ok;
    uint32_t flags;
    uint32_t sls;
    uint64_t backoff;
};

static bool der_read_tlv(const uint8_t *buf, size_t len, size_t *pos, uint8_t *tag, size_t *vlen)
{
    if (*pos >= len) return false;
    uint8_t t = buf[(*pos)++];
    if (*pos >= len) return false;
    uint8_t l = buf[(*pos)++];
    size_t n = 0;
    if (l < 0x80u) {
        n = l;
    } else if (l == 0x81u) {
        if (*pos + 1 > len) return false;
        n = buf[(*pos)++];
    } else if (l == 0x82u) {
        if (*pos + 2 > len) return false;
        n = ((size_t)buf[*pos] << 8) | buf[*pos + 1];
        *pos += 2;
    } else {
        return false;
    }
    if (*pos + n > len) return false;
    *tag = t;
    *vlen = n;
    return true;
}

static bool der_int_positive(const uint8_t *buf, size_t len, uint64_t *out)
{
    if (!out || len == 0 || len > 8) return false;
    if (buf[0] & 0x80u) return false;
    uint64_t v = 0;
    for (size_t i = 0; i < len; i++) v = (v << 8) | buf[i];
    *out = v;
    return true;
}

static bool sheng_aks_parse_state_der(const uint8_t *der, size_t len, uint32_t *sls,
                                      uint32_t *ss, uint64_t *sb, uint32_t *sfa)
{
    size_t pos = 0;
    uint8_t tag = 0;
    size_t vlen = 0;
    if (!der_read_tlv(der, len, &pos, &tag, &vlen) || tag != 0x31u || pos + vlen > len) return false;
    size_t end = pos + vlen;
    while (pos < end) {
        uint8_t etag = 0;
        size_t elen = 0;
        if (!der_read_tlv(der, end, &pos, &etag, &elen) || etag != 0x30u) return false;
        size_t eend = pos + elen;
        uint8_t ktag = 0;
        size_t klen = 0;
        if (!der_read_tlv(der, eend, &pos, &ktag, &klen) || ktag != 0x0cu) return false;
        const uint8_t *key = der + pos;
        pos += klen;
        uint8_t vtag = 0;
        size_t vlen2 = 0;
        if (!der_read_tlv(der, eend, &pos, &vtag, &vlen2) || vtag != 0x02u) return false;
        uint64_t val = 0;
        if (key[0] == 's' && klen <= 4 && der_int_positive(der + pos, vlen2, &val)) {
            if (klen == 2 && key[1] == 's' && ss) *ss = (uint32_t)val;
            else if (klen == 3 && key[1] == 'l' && key[2] == 's' && sls) *sls = (uint32_t)val;
            else if (klen == 2 && key[1] == 'b' && sb) *sb = val;
            else if (klen == 3 && key[1] == 'f' && key[2] == 'a' && sfa) *sfa = (uint32_t)val;
        }
        pos = eend;
    }
    return pos == end;
}

static struct sheng_aks_readout sheng_aks_query(void)
{
    struct sheng_aks_readout out;
    memset(&out, 0, sizeof(out));
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleKeyStore"));
    if (svc == IO_OBJECT_NULL) return out;
    io_connect_t conn = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS || conn == IO_OBJECT_NULL) return out;

    uint64_t in_scalar = 0;
    uint64_t out_scalar = 0;
    uint32_t out_cnt = 1;
    kr = IOConnectCallScalarMethod(conn, 7u, &in_scalar, 1, &out_scalar, &out_cnt);
    if (kr == KERN_SUCCESS && out_cnt >= 1) {
        out.ok = true;
        out.flags = (uint32_t)out_scalar;
    }

    uint8_t der[512];
    size_t der_len = sizeof(der);
    kr = IOConnectCallStructMethod(conn, 17u, NULL, 0, der, &der_len);
    if (kr == KERN_SUCCESS && der_len > 0 && der_len <= sizeof(der)) {
        uint32_t sls = 0, ss = 0, sfa = 0;
        uint64_t sb = 0;
        if (sheng_aks_parse_state_der(der, der_len, &sls, &ss, &sb, &sfa)) {
            out.sls = sls;
            out.backoff = sb;
        }
    }
    IOServiceClose(conn);
    return out;
}

static int sheng_aks_bag_uuid(uint8_t out[16])
{
    if (!out) return -1;
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleKeyStore"));
    if (svc == IO_OBJECT_NULL) return -1;
    io_connect_t conn = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS || conn == IO_OBJECT_NULL) return -1;
    uint64_t in_scalar = 0;
    uint8_t uuid[16];
    size_t uuid_len = sizeof(uuid);
    kr = IOConnectCallMethod(conn, 23u, &in_scalar, 1, NULL, 0, NULL, NULL, uuid, &uuid_len);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS || uuid_len != sizeof(uuid)) return -1;
    memcpy(out, uuid, sizeof(uuid));
    return 0;
}

@interface ShengBiometricServer : BiometricKitXPCServer {
    dispatch_queue_t _hwQueue;
    pthread_mutex_t _alignLock;
    uint8_t _alignBuf[SHENG_ALIGN_BYTES];
    _Atomic uint64_t _activeSeq;
    __weak BiometricOperation *_currentOp;
    __weak BiometricMatchOperation *_extendEnrollOp;
    uint32_t _bioFailCount;
    BOOL _bioLockedOut;
    int _userUnlockEnabled;
    int _userIdentEnabled;
    int _userLoginEnabled;
    int _userApplePayEnabled;
    int _sysBiometryEnabled;
    int _sysUnlockEnabled;
    int _sysIdentEnabled;
    int _sysLoginEnabled;
    int _sysUnlockLifetime;
    dispatch_queue_t _lockoutQueue;
    BOOL _lockoutWatchActive;
    NSUUID *_catacombUUID;
    BOOL _hasPersistedCatacombUUID;
    uint8_t _persistedCatacombUUID[16];
    uint32_t _userCatalogFlags;
    BOOL _loadingUserCatalog;
    int _catalogStartupError;
    BKCatacomb *_shengCatacomb;
    struct sheng_last_match_event _lastMatch;
}
- (instancetype)init;
- (void)shutdown;
- (uint32_t)shengUserID;
- (int)verifyMesaCatalog;
- (int)verifyMesaCatalogAfterLoadIntoEmptyList:(BOOL)wasEmpty;
- (int)performGetIdentitiesListCommand:(uint32_t)uid outBuffer:(NSMutableData *)buf;
@end

@implementation ShengBiometricServer

- (BKCatacomb *)catacomb
{
    return _shengCatacomb ?: [super catacomb];
}

- (void)loadPersistedConfig
{
    _userUnlockEnabled = 1;
    _userIdentEnabled = 1;
    _userLoginEnabled = 1;
    _userApplePayEnabled = 1;
    _sysBiometryEnabled = 1;
    _sysUnlockEnabled = 1;
    _sysIdentEnabled = 1;
    _sysLoginEnabled = 1;
    _sysUnlockLifetime = 30;
    _catacombUUID = [NSUUID UUID];
    _hasPersistedCatacombUUID = NO;
    memset(_persistedCatacombUUID, 0, sizeof(_persistedCatacombUUID));

    NSDictionary *dict = [NSDictionary dictionaryWithContentsOfFile:@SHENG_TOUCHID_CFG];
    if (![dict isKindOfClass:[NSDictionary class]]) return;
    NSNumber *v;
    if ((v = dict[@"userUnlock"]) != nil) _userUnlockEnabled = v.intValue;
    if ((v = dict[@"userIdent"]) != nil) _userIdentEnabled = v.intValue;
    if ((v = dict[@"userLogin"]) != nil) _userLoginEnabled = v.intValue;
    if ((v = dict[@"userPay"]) != nil) _userApplePayEnabled = v.intValue;
    if ((v = dict[@"sysBio"]) != nil) _sysBiometryEnabled = v.intValue;
    if ((v = dict[@"sysUnlock"]) != nil) _sysUnlockEnabled = v.intValue;
    if ((v = dict[@"sysIdent"]) != nil) _sysIdentEnabled = v.intValue;
    if ((v = dict[@"sysLogin"]) != nil) _sysLoginEnabled = v.intValue;
    if ((v = dict[@"sysLifetime"]) != nil) _sysUnlockLifetime = v.intValue;
    NSString *uuidStr = dict[@"catacombUUID"];
    if ([uuidStr isKindOfClass:[NSString class]]) {
        NSUUID *u = [[NSUUID alloc] initWithUUIDString:uuidStr];
        if (u != nil) {
            _catacombUUID = u;
            [_catacombUUID getUUIDBytes:_persistedCatacombUUID];
            _hasPersistedCatacombUUID = YES;
        }
    }
}

- (void)savePersistedConfig
{
    (void)mkdir(SHENG_TOUCHID_DIR, 0700);
    NSDictionary *dict = @{
        @"userUnlock": @(_userUnlockEnabled),
        @"userIdent": @(_userIdentEnabled),
        @"userLogin": @(_userLoginEnabled),
        @"userPay": @(_userApplePayEnabled),
        @"sysBio": @(_sysBiometryEnabled),
        @"sysUnlock": @(_sysUnlockEnabled),
        @"sysIdent": @(_sysIdentEnabled),
        @"sysLogin": @(_sysLoginEnabled),
        @"sysLifetime": @(_sysUnlockLifetime),
        @"catacombUUID": _catacombUUID.UUIDString ?: @"",
    };
    if ([dict writeToFile:@SHENG_TOUCHID_CFG atomically:YES]) {
        chmod(SHENG_TOUCHID_CFG, 0600);
        if (_catacombUUID != nil) {
            [_catacombUUID getUUIDBytes:_persistedCatacombUUID];
            _hasPersistedCatacombUUID = YES;
        }
    }
}

- (void)syncPersistedCatacombUUIDIfNeeded
{
    if (_catacombUUID == nil) return;
    uint8_t cur[16] = {0};
    [_catacombUUID getUUIDBytes:cur];
    if (sheng_catacomb_uuid_needs_persist(_hasPersistedCatacombUUID, _persistedCatacombUUID, cur)) {
        [self savePersistedConfig];
    }
}

- (uint32_t)shengUserID
{
    return sheng_owner_uid();
}

- (int)verifyMesaCatalog
{
    if (_catalogStartupError) return _catalogStartupError;
    int lock_rc = fpc_session_begin();
    if (lock_rc) return lock_rc;
    sheng_fpc_fid fids[SHENG_MAX_IDENTITIES];
    uint32_t fid_count = 0;
    int32_t ta_status = -1;
    int rc = sheng_fpc_list(&gFpc, fids, SHENG_MAX_IDENTITIES, &fid_count, &ta_status);
    fpc_session_end();
    if (rc != 0) return rc == -2 ? ESTALE : (errno ?: EIO);

    uint32_t uid = [self shengUserID];
    NSRecursiveLock *lock = [self catacombLock];
    [lock lock];
    NSArray *idents = [super identitiesOfUser:uid];
    uint64_t total = [super identitiesCount];
    int result = 0;
    if (total != idents.count || idents.count != fid_count) result = ESTALE;
    for (BiometricKitIdentity *obj in idents) {
        if (result) break;
        if (obj.userID != uid) { result = ESTALE; break; }
        BOOL found = NO;
        for (uint32_t i = 0; i < fid_count; i++) {
            if ((uint32_t)obj.entity == fids[i].fid) { found = YES; break; }
        }
        if (!found) result = ESTALE;
    }
    [lock unlock];
    return result;
}

- (int)verifyMesaCatalogAfterLoadIntoEmptyList:(BOOL)wasEmpty
{
    if (_catalogStartupError) return _catalogStartupError;
    if (wasEmpty) {
        int lock_rc = fpc_session_begin();
        if (lock_rc) return lock_rc;
        sheng_fpc_fid fids[SHENG_MAX_IDENTITIES];
        uint32_t fid_count = 0;
        int32_t ta_status = -1;
        int lrc = sheng_fpc_list(&gFpc, fids, SHENG_MAX_IDENTITIES, &fid_count, &ta_status);
        fpc_session_end();
        if (lrc == 0 && fid_count == 0 && [super identitiesCount] > 0) {
            [super clearTemplateListForUser:[self shengUserID]];
        }
    }
    return [self verifyMesaCatalog];
}

- (int)syncTemplateListForUser:(uint32_t)uid
{
    NSRecursiveLock *lock = [self catacombLock];
    [lock lock];
    int rc = [self verifyMesaCatalog];
    if (!rc) rc = [super syncTemplateListForUser:uid];
    [lock unlock];
    return rc;
}

- (int)catalogFileStatus:(CatacombComponent *)component
{
    if (!component) return EINVAL;
    NSString *dir = [self catacomb].catacombDir;
    NSString *name = [self catacombFileNameForComponent:component];
    if (!dir.length || !name.length) return EINVAL;
    NSString *path = [dir stringByAppendingPathComponent:name];
    struct stat st;
    if (lstat(path.fileSystemRepresentation, &st) != 0) return errno;
    return S_ISREG(st.st_mode) && st.st_size > 0 ? 0 : EIO;
}

/* First run with templates already present in the shared FPC TA database
 * (for example enrolled through Xiaomi Fingerprint.app before Touch ID was
 * enabled): adopt each hardware fingerprint index as a BiometricKit identity so
 * the existing templates can be matched and removed from System Settings. */
- (void)adoptUncataloguedTemplatesForUser:(uint32_t)uid
{
    if ([super identitiesCount] != 0) return;
    if (fpc_session_begin() != 0) return;
    sheng_fpc_fid fids[SHENG_MAX_IDENTITIES];
    uint32_t count = 0;
    int32_t ta_status = -1;
    int rc = sheng_fpc_list(&gFpc, fids, SHENG_MAX_IDENTITIES, &count, &ta_status);
    fpc_session_end();
    if (rc != 0 || count == 0) return;
    NSMutableArray<BiometricKitIdentity *> *adopted = [NSMutableArray array];
    for (uint32_t i = 0; i < count; i++) {
        BiometricKitIdentity *ident = [BiometricKitIdentity biometricKitIdentity];
        if (!ident) ident = [[BiometricKitIdentity alloc] init];
        ident.uuid = [NSUUID UUID];
        ident.userID = uid;
        ident.type = 1;
        ident.attribute = 0;
        ident.entity = (int)fids[i].fid;
        ident.name = [self nextDefaultFingerNameForUser:uid];
        ident.creationTime = [NSDate date];
        [super addIdentityObject:ident];
        [adopted addObject:ident];
    }
    for (BiometricKitIdentity *ident in adopted) {
        int save_rc = [self saveCatacombForIdentity:ident];
        if (save_rc) TERR("adopt template fid=%d save failed rc=%d", ident.entity, save_rc);
    }
    TLOG("adopted %u existing FPC template(s) into Touch ID catalog", count);
}

- (int)prepareMesaCatalog
{
    int rc = [self cacheAccessories];
    if (rc) return rc;
    uint32_t uid = [self shengUserID];
    int userFile = [self catalogFileStatus:[CatacombComponent componentForUserID:uid]];
    if (userFile == 0) {
        rc = [self catalogFileStatus:[CatacombComponent masterComponent]];
        if (!rc) rc = [self readCatacombState];
        if (!rc) rc = [self checkCatacombForUser:uid];
    } else if (userFile != ENOENT) {
        return userFile;
    }
    if (!rc) [self adoptUncataloguedTemplatesForUser:uid];
    if (!rc) rc = [self verifyMesaCatalog];
    if (!rc && [self identitiesCount]) rc = [self updatePropertiesOfIdentities];
    if (!rc) [self setTemplatesAtBoot:[self identitiesCount] != 0];
    return rc;
}

- (uint64_t)identitiesCount
{
    NSRecursiveLock *lock = [self catacombLock];
    [lock lock];
    uint64_t count = [super identitiesCount];
    [lock unlock];
    return count;
}

- (NSArray *)identitiesOfUser:(uint32_t)uid
{
    NSRecursiveLock *lock = [self catacombLock];
    [lock lock];
    NSArray *identities = [super identitiesOfUser:uid];
    [lock unlock];
    return identities;
}

- (int)performGetCatacombStateCommand:(NSMutableData *)buf
{
    if (buf == nil) return EINVAL;
    [buf setLength:0];
    CatacombComponent *master = [CatacombComponent masterComponent];
    CatacombComponent *user = [CatacombComponent componentForUserID:[self shengUserID]];
    if (!master || !user) return EIO;
    for (CatacombComponent *component in @[master, user]) {
        int rc = [self catalogFileStatus:component];
        if (rc == ENOENT) continue;
        if (rc) { [buf setLength:0]; return rc; }
        struct sheng_catacomb_state st = {.uid = component.userID, .state = SHENG_CATALOG_PRESENT};
        if (component == user) {
            NSRecursiveLock *lock = [self catacombLock];
            [lock lock];
            st.state |= _userCatalogFlags;
            [lock unlock];
        }
        [buf appendBytes:&st length:sizeof(st)];
    }
    return 0;
}

- (int)loadCatacombForUser:(uint32_t)uid
{
    NSRecursiveLock *lock = [self catacombLock];
    [lock lock];
    if (_catalogStartupError || (_userCatalogFlags & SHENG_CATALOG_DIRTY)) {
        [lock unlock];
        return _catalogStartupError ?: EBUSY;
    }
    BOOL wasEmpty = [super identitiesCount] == 0;
    if (!wasEmpty) {
        int current = [self verifyMesaCatalog];
        if (current) {
            [lock unlock];
            return current;
        }
    }
    _loadingUserCatalog = YES;
    int rc = [super loadCatacombForUser:uid];
    _loadingUserCatalog = NO;
    if (uid == [self shengUserID]) {
        _userCatalogFlags &= ~SHENG_CATALOG_LOADED;
        if (!rc) rc = [self verifyMesaCatalogAfterLoadIntoEmptyList:wasEmpty];
        if (rc == 0) {
            _userCatalogFlags |= SHENG_CATALOG_LOADED;
            rc = [self readCatacombState];
            if (rc != 0) _userCatalogFlags &= ~SHENG_CATALOG_LOADED;
        }
    }
    [lock unlock];
    return rc;
}

- (void)clearTemplateList
{
    NSRecursiveLock *lock = [self catacombLock];
    [lock lock];
    [super clearTemplateList];
    _userCatalogFlags = sheng_catalog_flags_on_clear(_userCatalogFlags);
    [lock unlock];
}

- (void)clearTemplateListForUser:(uint32_t)uid
{
    NSRecursiveLock *lock = [self catacombLock];
    [lock lock];
    [super clearTemplateListForUser:uid];
    if (uid == [self shengUserID]) _userCatalogFlags = sheng_catalog_flags_on_clear(_userCatalogFlags);
    [lock unlock];
}

- (void)removeIdentityObject:(BiometricKitIdentity *)identity
{
    NSRecursiveLock *lock = [self catacombLock];
    [lock lock];
    uint64_t before = [super identitiesCount];
    [super removeIdentityObject:identity];
    if (identity.userID == [self shengUserID] && [super identitiesCount] < before) {
        _userCatalogFlags |= SHENG_CATALOG_DIRTY;
    }
    [lock unlock];
}

- (int)saveCatacombForComponents:(NSArray<CatacombComponent *> *)components
{
    if (_catalogStartupError) return _catalogStartupError;
    NSRecursiveLock *lock = [self catacombLock];
    [lock lock];
    CatacombComponent *user = [CatacombComponent componentForUserID:[self shengUserID]];
    BOOL savingUser = components ? [components containsObject:user] : (_userCatalogFlags & SHENG_CATALOG_DIRTY) != 0;
    int rc = savingUser ? [self verifyMesaCatalog] : 0;
    if (!rc) rc = [super saveCatacombForComponents:components];
    if (savingUser && rc == 0) {
        rc = [self catalogFileStatus:user];
        if (rc == 0) {
            _userCatalogFlags = SHENG_CATALOG_LOADED;
            rc = [self readCatacombState];
        }
        if (rc != 0) _userCatalogFlags = SHENG_CATALOG_DIRTY;
    }
    [lock unlock];
    return rc;
}

- (int)publishEnrolledIdentity:(BiometricKitIdentity *)ident
{
    uint32_t uid = [self shengUserID];
    if (!ident.uuid || ident.userID != uid) return EINVAL;
    NSRecursiveLock *lock = [self catacombLock];
    [lock lock];
    if ([super getIdentityObjectByUserID:ident.userID UUID:ident.uuid]) {
        [lock unlock];
        return EEXIST;
    }
    [self addIdentityObject:ident];
    int rc = [self verifyMesaCatalog];
    if (!rc) rc = [self updatePropertiesOfIdentities];
    if (!rc) rc = [self saveCatacombForIdentity:ident];
    if (!rc) rc = [self catalogFileStatus:[CatacombComponent masterComponent]];
    if (!rc) rc = [self catalogFileStatus:[CatacombComponent componentForUserID:ident.userID]];
    if (!rc && ![self getIdentityObjectByUserID:ident.userID UUID:ident.uuid]) rc = ENOENT;
    if (!rc) rc = [self verifyMesaCatalog];
    if (rc) [super removeIdentityObject:ident];
    [lock unlock];
    if (rc) return rc;
    [self syncPersistedCatacombUUIDIfNeeded];
    [self updateEnrollmentChangedNotification:YES];
    return 0;
}

- (int)rollbackFid:(uint32_t)fid
{
    if (_catalogStartupError) return _catalogStartupError;
    int lock_rc = fpc_session_begin();
    if (lock_rc) return lock_rc;
    int32_t ta_status = -1;
    int rc = sheng_fpc_delete(&gFpc, fid, &ta_status);
    fpc_session_end();
    return rc == -2 ? EIO : rc;
}

/* The framework's default updateIdentity replaces or drops the catalog entry when the
 * client-supplied identity has no hardware entity (macOS Settings calls this right after
 * enrollment). Keep the existing identity, preserve its entity/accessory, apply metadata
 * updates in place, and save the catalog. */
- (int)updateIdentity:(BiometricKitIdentity *)incoming
          withOptions:(NSDictionary *)options
           withClient:(id)client
{
    (void)options;
    (void)client;
    if (incoming == nil || incoming.uuid == nil) return EINVAL;
    uint32_t uid = [self shengUserID];
    NSRecursiveLock *lock = [self catacombLock];
    [lock lock];
    BiometricKitIdentity *existing = [super getIdentityObjectByUserID:uid UUID:incoming.uuid];
    if (existing == nil && incoming.userID != 0 && incoming.userID != uid)
        existing = [super getIdentityObjectByUserID:incoming.userID UUID:incoming.uuid];
    int rc = 0;
    if (existing == nil) {
        rc = ENOENT;
    } else {
        const int keepEntity = existing.entity;
        if (incoming.name.length > 0) existing.name = incoming.name;
        if (incoming.creationTime != nil) existing.creationTime = incoming.creationTime;
        if (incoming.type > 0) existing.type = incoming.type;
        existing.attribute = incoming.attribute;
        existing.flags = incoming.flags;
        if (incoming.accessory != nil) existing.accessory = incoming.accessory;
        existing.entity = keepEntity;
        if (incoming.matchCount > existing.matchCount) existing.matchCount = incoming.matchCount;
        if (incoming.matchCountContinuous > existing.matchCountContinuous)
            existing.matchCountContinuous = incoming.matchCountContinuous;
        if (incoming.updateCount > existing.updateCount) existing.updateCount = incoming.updateCount;
        rc = [self saveCatacombForIdentity:existing];
        if (!rc) rc = [self verifyMesaCatalog];
        TLOG("update identity uid=%u entity=%d flags=0x%x rc=%d",
             uid, keepEntity, (unsigned)existing.flags, rc);
        if (rc) TERR("update identity save failed rc=%d entity=%d", rc, keepEntity);
    }
    [lock unlock];
    if (!rc) [self syncPersistedCatacombUUIDIfNeeded];
    return rc;
}

/* ---- device / identity queries ---- */
- (int)performGetDeviceHardwareStateCommand:(uint32_t *)outState
{
    if (_catalogStartupError) return _catalogStartupError;
    if (outState) *outState = 2u;
    return 0;
}

/* Password unlock does not call biometrickitd while the screen is unlocked, so a
 * one-shot query in performGetSKSLockStateCommand misses the keybag-unlocked window.
 * Poll AKS while locked out and clear the software lockout once the keybag reports
 * unlocked-since-boot without the locked bit. */
- (void)pollBioLockoutReset
{
    BOOL active = NO;
    @synchronized (self) { active = _lockoutWatchActive; }
    if (!active) return;
    struct sheng_aks_readout aks = sheng_aks_query();
    if (aks.ok && (aks.flags & SHENG_AKS_FLAG_LOCKED) == 0 &&
        (aks.flags & SHENG_AKS_FLAG_BEEN_UNLOCKED) != 0) {
        BOOL changed = NO;
        @synchronized (self) {
            if (_bioLockedOut || _bioFailCount != 0) {
                _bioLockedOut = NO;
                _bioFailCount = 0;
                changed = YES;
            }
            _lockoutWatchActive = NO;
        }
        if (changed) {
            TLOG("bio lockout cleared after keybag unlock");
            [self postGeneralLockoutStateNotification];
        }
        return;
    }
    if (_lockoutQueue == nil) return;
    __weak ShengBiometricServer *weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(250 * NSEC_PER_MSEC)),
                   _lockoutQueue, ^{
        ShengBiometricServer *strongSelf = weakSelf;
        if (strongSelf != nil) [strongSelf pollBioLockoutReset];
    });
}

- (void)startBioLockoutResetWatch
{
    @synchronized (self) {
        if (_lockoutWatchActive) return;
        _lockoutWatchActive = YES;
    }
    if (_lockoutQueue == nil) return;
    __weak ShengBiometricServer *weakSelf = self;
    dispatch_async(_lockoutQueue, ^{
        ShengBiometricServer *strongSelf = weakSelf;
        if (strongSelf != nil) [strongSelf pollBioLockoutReset];
    });
}

- (int)performGetSKSLockStateCommand:(uint32_t)uid outState:(uint32_t *)outState
{
    (void)uid;
    struct sheng_aks_readout aks = sheng_aks_query();
    BOOL lockedOut = NO;
    @synchronized (self) {
        if (aks.ok && (aks.flags & SHENG_AKS_FLAG_LOCKED) == 0 &&
            (aks.flags & SHENG_AKS_FLAG_BEEN_UNLOCKED) != 0) {
            _bioFailCount = 0;
            _bioLockedOut = NO;
            _lockoutWatchActive = NO;
        }
        lockedOut = _bioLockedOut;
    }
    bool unlockEnabled = _userUnlockEnabled && _sysUnlockEnabled && _sysBiometryEnabled;
    bool applePayEnabled = _userApplePayEnabled && _sysBiometryEnabled;
    uint32_t state = sheng_sks_lockout_state(aks.ok, aks.flags, aks.backoff, lockedOut,
                                             unlockEnabled, applePayEnabled);
    if (outState) *outState = state;
    return 0;
}

- (BOOL)getEnabledForUnlock
{
    struct sheng_aks_readout aks = sheng_aks_query();
    if (aks.ok && (aks.flags & SHENG_AKS_FLAG_NO_PIN) != 0) return NO;
    return (_userUnlockEnabled != 0 && _sysUnlockEnabled != 0 && _sysBiometryEnabled != 0);
}

- (int)performRequestMaxIdentityCountCommand:(uint32_t *)outCount
{
    if (outCount) *outCount = SHENG_MAX_IDENTITIES;
    return 0;
}

- (int)performGetFreeIdentityCountCommand:(uint32_t)uid outCount:(uint32_t *)outCount
{
    if (_catalogStartupError) return _catalogStartupError;
    uint32_t used = (uid == 0xffffffffu) ? (uint32_t)[super identitiesCount]
                                         : (uint32_t)[super identitiesOfUser:uid].count;
    if (outCount) *outCount = used < SHENG_MAX_IDENTITIES ? (SHENG_MAX_IDENTITIES - used) : 0u;
    return 0;
}

- (int)performGetFreeIdentityCountCommand:(uint32_t)uid group:(const void *)group outCount:(uint32_t *)outCount
{
    (void)group;
    return [self performGetFreeIdentityCountCommand:uid outCount:outCount];
}

- (int)performGetTemplatesValidityCommand:(uint32_t)uid isValid:(BOOL *)outValid
{
    (void)uid;
    int rc = [self verifyMesaCatalog];
    if (outValid) *outValid = (rc == 0);
    return rc;
}

- (int)performIsXARTAvailableCommand:(BOOL *)outAvail
{
    if (outAvail) *outAvail = NO;
    return 0;
}

- (int)performGetBiometrickitdInfoCommand:(struct sheng_daemon_info *)info
{
    if (info) {
        memset(info, 0, sizeof(*info));
        info->version = 1u;
        info->status = 0u;
        info->max_templates = SHENG_MAX_IDENTITIES;
        info->sensor_id = 0x1020u;
    }
    return 0;
}

- (int)performGetIdentitiesListCommand:(uint32_t)uid outBuffer:(NSMutableData *)buf
{
    if (buf == nil) return EINVAL;
    [buf setLength:0];
    if (_catalogStartupError) return _catalogStartupError;
    NSArray *idents = (uid == 0xffffffffu) ? [super identities] : [super identitiesOfUser:uid];
    for (BiometricKitIdentity *obj in idents) {
        struct sheng_sep_ident rec;
        memset(&rec, 0, sizeof(rec));
        rec.uid = obj.userID;
        [obj.uuid getUUIDBytes:rec.uuid];
        [buf appendBytes:&rec length:sizeof(rec)];
    }
    return 0;
}

- (int)performGetIdentityRecordsCommand:(NSMutableData *)buf
{
    if (buf == nil) return EINVAL;
    [buf setLength:0];
    if (_catalogStartupError) return _catalogStartupError;
    for (BiometricKitIdentity *obj in [super identities]) {
        struct sheng_identity_record rec;
        memset(&rec, 0, sizeof(rec));
        rec.ident.uid = obj.userID;
        [obj.uuid getUUIDBytes:rec.ident.uuid];
        rec.flags = 1u;
        [buf appendBytes:&rec length:sizeof(rec)];
    }
    return 0;
}

- (int)performGetBioDeviceListCommand:(NSMutableData *)buf
{
    if (buf == nil) return EINVAL;
    /* Match BiometricKitXPCServerMesa's built-in sensor record (44 bytes).
     * BiometricKitXPCServer cacheAccessories uses this list to create the
     * built-in accessory; an empty list leaves connectedAccessories empty. */
    struct {
        uint32_t field0;
        uint8_t uuid0[16];
        uint32_t field14;
        uint8_t uuid18[16];
        uint32_t field28;
    } rec;
    memset(&rec, 0, sizeof(rec));
    rec.field0 = 1u;
    rec.field14 = 1u;
    rec.field28 = 6u;
    [buf setLength:sizeof(rec)];
    memcpy(buf.mutableBytes, &rec, sizeof(rec));
    return 0;
}

- (BiometricKitIdentity *)identityForFid:(uint32_t)fid user:(uint32_t)uid
{
    for (BiometricKitIdentity *obj in [super identitiesOfUser:uid]) {
        if ((uint32_t)obj.entity == fid) return obj;
    }
    return nil;
}

- (int)performRemoveIdentityCommand:(const struct sheng_sep_ident *)ident
{
    uint32_t uid = [self shengUserID];
    if (ident == NULL || ident->uid != uid) return EINVAL;
    NSUUID *uuid = [[NSUUID alloc] initWithUUIDBytes:ident->uuid];
    NSRecursiveLock *lock = [self catacombLock];
    [lock lock];
    int lock_rc = fpc_session_begin();
    if (lock_rc) {
        [lock unlock];
        return lock_rc;
    }
    int rc = [self verifyMesaCatalog];
    BiometricKitIdentity *identObj = [super getIdentityObjectByUserID:ident->uid UUID:uuid];
    if (!rc && (_loadingUserCatalog || identObj == nil)) rc = ESTALE;
    if (!rc) {
        int32_t ta_status = -1;
        int del_rc = sheng_fpc_delete(&gFpc, (uint32_t)identObj.entity, &ta_status);
        if (del_rc == -2) rc = EIO;
        else if (del_rc != 0) rc = errno ?: EIO;
    }
    fpc_session_end();
    [lock unlock];
    return rc;
}

- (int)performRemoveUserDataCommand:(uint32_t)uid
{
    if (uid != [self shengUserID]) return EINVAL;
    NSRecursiveLock *lock = [self catacombLock];
    [lock lock];
    int lock_rc = fpc_session_begin();
    if (lock_rc) {
        [lock unlock];
        return lock_rc;
    }
    int rc = _loadingUserCatalog ? EBUSY : [self verifyMesaCatalog];
    if (!rc) {
        sheng_fpc_fid fids[SHENG_MAX_IDENTITIES];
        uint32_t count = 0;
        int32_t ta_status = -1;
        int lrc = sheng_fpc_list(&gFpc, fids, SHENG_MAX_IDENTITIES, &count, &ta_status);
        if (lrc != 0) {
            rc = lrc == -2 ? EIO : (errno ?: EIO);
        } else {
            for (uint32_t i = 0; i < count; i++) {
                int32_t st = -1;
                int drc = sheng_fpc_delete(&gFpc, fids[i].fid, &st);
                if (drc != 0) { rc = drc == -2 ? EIO : (errno ?: EIO); break; }
            }
        }
    }
    fpc_session_end();
    [lock unlock];
    return rc;
}

- (int)performDropUnlockTokenCommand
{
    return 0;
}

- (int)performForceBioLockoutCommand:(uint32_t)uid
{
    (void)uid;
    @synchronized (self) { _bioLockedOut = YES; }
    [self startBioLockoutResetWatch];
    return 0;
}

- (int)performSaveBioLockoutRecordCommand:(NSMutableData *)buf
{
    if (buf) [buf setLength:0];
    return 0;
}

- (int)performLoadBioLockoutRecordCommand:(NSData *)data
{
    (void)data;
    return 0;
}

- (int)performGetLastMatchEventCommand:(struct sheng_last_match_event *)outEvent
{
    if (outEvent) memcpy(outEvent, &_lastMatch, sizeof(*outEvent));
    return 0;
}

- (NSData *)pullAlignmentData
{
    uint8_t copy[SHENG_ALIGN_BYTES];
    pthread_mutex_lock(&_alignLock);
    memcpy(copy, _alignBuf, sizeof(copy));
    sheng_align_consume(_alignBuf);
    pthread_mutex_unlock(&_alignLock);
    return [NSData dataWithBytes:copy length:sizeof(copy)];
}

- (int)enrollContinue
{
    return 0;
}

/* ---- catacomb protocol responses ---- */
- (int)performGetCatacombGroupStateCommand:(NSMutableData *)buf
{
    if (buf) [buf setLength:0];
    return 0;
}

- (int)performPrepareSaveCatacombCommand:(CatacombComponent *)comp outDataSize:(uint32_t *)outSize
{
    (void)comp;
    if (outSize) *outSize = 16u;
    return 0;
}

- (int)performCompleteSaveCatacombCommand:(CatacombComponent *)comp outBuffer:(NSMutableData *)buf
{
    (void)comp;
    if (buf) {
        uint8_t uuidBytes[16];
        [_catacombUUID getUUIDBytes:uuidBytes];
        [buf setLength:0];
        [buf appendBytes:uuidBytes length:sizeof(uuidBytes)];
    }
    return 0;
}

- (int)performConfirmSaveCatacombCommand:(CatacombComponent *)comp
{
    (void)comp;
    return 0;
}

- (int)performNoCatacombCommand:(uint32_t)uid
{
    (void)uid;
    return 0;
}

- (int)performLoadCatacombCommand:(CatacombComponent *)comp inData:(NSData *)data
{
    (void)comp;
    if (data != nil && data.length == 16) {
        NSUUID *u = [[NSUUID alloc] initWithUUIDBytes:data.bytes];
        if (u != nil) {
            _catacombUUID = u;
            [self syncPersistedCatacombUUIDIfNeeded];
        }
    }
    return 0;
}

- (int)performGetCatacombUUIDCommand:(uint32_t)uid outUUID:(NSUUID **)outUUID
{
    (void)uid;
    if (outUUID) *outUUID = _catacombUUID;
    return 0;
}

- (int)performGetCatacombHashCommand:(uint32_t)uid outHash:(NSData **)outHash
{
    NSMutableData *identBuf = [NSMutableData data];
    int rc = [self performGetIdentitiesListCommand:uid outBuffer:identBuf];
    if (rc) return rc;
    uint8_t digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(identBuf.bytes, (CC_LONG)identBuf.length, digest);
    if (outHash) *outHash = [NSData dataWithBytes:digest length:sizeof(digest)];
    return 0;
}

- (int)performGetProtectedConfigCommand:(uint32_t)uid
                              outSetCfg:(UserProtectedConfig **)outSet
                        outEffectiveCfg:(UserProtectedConfig **)outEff
{
    (void)uid;
    UserProtectedConfig *setCfg = [[UserProtectedConfig alloc] init];
    setCfg.unlockEnabled = _userUnlockEnabled;
    setCfg.identificationEnabled = _userIdentEnabled;
    setCfg.loginEnabled = _userLoginEnabled;
    setCfg.applePayEnabled = _userApplePayEnabled;
    setCfg.attentionDetectionEnabled = 0;
    setCfg.periocularMatchEnabled = 0;

    UserProtectedConfig *effCfg = [[UserProtectedConfig alloc] init];
    effCfg.unlockEnabled = (_userUnlockEnabled && _sysUnlockEnabled && _sysBiometryEnabled) ? 1 : 0;
    effCfg.identificationEnabled = (_userIdentEnabled && _sysIdentEnabled && _sysBiometryEnabled) ? 1 : 0;
    effCfg.loginEnabled = (_userLoginEnabled && _sysLoginEnabled && _sysBiometryEnabled) ? 1 : 0;
    effCfg.applePayEnabled = (_userApplePayEnabled && _sysBiometryEnabled) ? 1 : 0;
    effCfg.attentionDetectionEnabled = 0;
    effCfg.periocularMatchEnabled = 0;
    if (outSet) *outSet = setCfg;
    if (outEff) *outEff = effCfg;
    return 0;
}

- (int)performGetSystemProtectedConfigCommand:(SystemProtectedConfig **)outCfg
{
    SystemProtectedConfig *cfg = [[SystemProtectedConfig alloc] init];
    cfg.biometryEnabled = _sysBiometryEnabled;
    cfg.unlockEnabled = _sysUnlockEnabled;
    cfg.identificationEnabled = _sysIdentEnabled;
    cfg.loginEnabled = _sysLoginEnabled;
    cfg.unlockTokenMaxLifetime = _sysUnlockLifetime;
    cfg.bioMatchLifespan = 30;
    cfg.passcodeInputLifespan = 30;
    cfg.periocularMatchEnabled = 0;
    if (outCfg) *outCfg = cfg;
    return 0;
}

- (int)performSetProtectedConfigCommand:(uint32_t)uid
                                    cfg:(UserProtectedConfig *)cfg
                               authData:(const void *)auth
{
    (void)uid;
    (void)auth;
    if (cfg) {
        if (cfg.unlockEnabled >= 0) _userUnlockEnabled = cfg.unlockEnabled ? 1 : 0;
        if (cfg.identificationEnabled >= 0) _userIdentEnabled = cfg.identificationEnabled ? 1 : 0;
        if (cfg.loginEnabled >= 0) _userLoginEnabled = cfg.loginEnabled ? 1 : 0;
        if (cfg.applePayEnabled >= 0) _userApplePayEnabled = cfg.applePayEnabled ? 1 : 0;
        [self savePersistedConfig];
    }
    return 0;
}

- (int)performSetSystemProtectedConfigCommand:(SystemProtectedConfig *)cfg
                                     authData:(const void *)auth
{
    (void)auth;
    if (cfg) {
        if (cfg.biometryEnabled >= 0) _sysBiometryEnabled = cfg.biometryEnabled ? 1 : 0;
        if (cfg.unlockEnabled >= 0) _sysUnlockEnabled = cfg.unlockEnabled ? 1 : 0;
        if (cfg.identificationEnabled >= 0) _sysIdentEnabled = cfg.identificationEnabled ? 1 : 0;
        if (cfg.loginEnabled >= 0) _sysLoginEnabled = cfg.loginEnabled ? 1 : 0;
        if (cfg.unlockTokenMaxLifetime > 0) _sysUnlockLifetime = cfg.unlockTokenMaxLifetime;
        [self savePersistedConfig];
    }
    return 0;
}

/* ---- operation helpers ---- */
- (NSString *)nextDefaultFingerNameForUser:(uint32_t)uid
{
    NSArray *existing = [super identitiesOfUser:uid];
    for (uint32_t n = 1; n <= SHENG_MAX_IDENTITIES; n++) {
        NSString *cand = [NSString stringWithFormat:@"Finger %u", n];
        BOOL taken = NO;
        for (BiometricKitIdentity *obj in existing) {
            if ([obj.name isEqualToString:cand]) { taken = YES; break; }
        }
        if (!taken) return cand;
    }
    return @"Finger";
}

- (void)finishInterruptedOperation:(BiometricOperation *)op
{
    if (op == nil || [self activeBioOpsQueue].firstObject != op) return;
    if (op.status == 4) {
        uint32_t message = [op cancelledMessage];
        if (message != 0) [self sendStatusMessage:message toClient:op.client];
    }
    [self switchToNextBioOperation:YES];
}

- (void)activateDeviceOperation:(BiometricOperation *)op
{
    BiometricOperation *previous = _currentOp;
    _currentOp = op;
    sheng_display_broadcast_waiters();
    if (previous != nil && previous != op) {
        [self finishInterruptedOperation:previous];
    }
}

- (void)waitForReleaseWithSeq:(uint64_t)seq
{
    for (int i = 0; i < 120; i++) {
        if (atomic_load(&_activeSeq) != seq) return;
        int rc = sheng_fpc_wait_release(&gFpc, 250u);
        if (rc == 0 || atomic_load(&_activeSeq) != seq) return;
    }
}

- (void)waitForReleaseLowPowerWithSeq:(uint64_t)seq
{
    for (int i = 0; i < 120; i++) {
        if (atomic_load(&_activeSeq) != seq || !sheng_prewake_allowed()) return;
        int lost = 0;
        if (sheng_fpc_check_lost(&gFpc, &lost, NULL) == 0 && lost) return;
        usleep(250000);
    }
}

- (int)initMatchOperation:(BiometricMatchOperation *)op
                   filter:(NSDictionary *)filter
                  options:(NSDictionary *)options
                   client:(id)client
{
    BiometricKitIdentity *filterIdent = nil;
    id rawIdent = filter[@"BKFilterIdentity"];
    if ([rawIdent isKindOfClass:[BiometricKitIdentity class]]) {
        filterIdent = (BiometricKitIdentity *)rawIdent;
    } else if ([rawIdent isKindOfClass:[NSArray class]]) {
        id first = [(NSArray *)rawIdent firstObject];
        if ([first isKindOfClass:[BiometricKitIdentity class]]) filterIdent = (BiometricKitIdentity *)first;
    }
    NSNumber *extend = options[@"BKOptionMatchForExtendEnrollment"];
    BOOL isExtend = filterIdent != nil && [extend isKindOfClass:[NSNumber class]] && extend.boolValue;

    NSMutableDictionary *normFilter = filter ? [filter mutableCopy] : [NSMutableDictionary dictionary];
    id rawUid = normFilter[@"BKFilterUserID"];
    if (![rawUid isKindOfClass:[NSNumber class]] || [(NSNumber *)rawUid longLongValue] <= 0) {
        uint32_t uid = (filterIdent != nil && filterIdent.userID != 0) ? filterIdent.userID : [self shengUserID];
        normFilter[@"BKFilterUserID"] = @(uid);
    }
    NSMutableDictionary *normOpts = options ? [options mutableCopy] : [NSMutableDictionary dictionary];
    if (filterIdent != nil && normOpts[@"BKOptionMatchSelectedIdentities"] == nil) {
        normOpts[@"BKOptionMatchSelectedIdentities"] = @[filterIdent];
    }
    int rc = [super initMatchOperation:op filter:normFilter options:normOpts client:client];
    if (rc != 0) return rc;
    if (isExtend && !op.forUnlock && !op.forCredentialSet) {
        op.stopOnSuccess = NO;
        _extendEnrollOp = op;
    } else if (_extendEnrollOp == op) {
        _extendEnrollOp = nil;
    }
    return 0;
}

/* ---- enrollment ---- */
- (int)performEnrollCommand:(BiometricEnrollOperation *)op
{
    if (op == nil) return EINVAL;
    uint32_t defaultUid = [self shengUserID];
    uint32_t uid = op.userID ? op.userID : defaultUid;
    if (uid != defaultUid) return EINVAL;
    if (_catalogStartupError) return _catalogStartupError;

    uint64_t seq = atomic_fetch_add(&_activeSeq, 1) + 1;
    NSUUID *uuid = [NSUUID UUID];
    NSString *fingerName = [self nextDefaultFingerNameForUser:uid];
    [self activateDeviceOperation:op];
    BiometricKitXPCExportedClientObject *client = op.client;
    dispatch_queue_t cmdQ = [self cmdDispatchQueue] ?: dispatch_get_main_queue();
    pthread_mutex_lock(&_alignLock);
    sheng_align_build(_alignBuf, 0, false);
    pthread_mutex_unlock(&_alignLock);

    dispatch_async(_hwQueue, ^{
        if (atomic_load(&_activeSeq) != seq) return;
        int lock_rc = fpc_session_begin();
        int32_t ta_status = -1;
        if (!lock_rc) {
            if (sheng_fpc_ensure_ready(&gFpc) != 0) lock_rc = EIO;
            else if (sheng_fpc_prepare_enroll(&gFpc, &ta_status) != 0) lock_rc = EIO;
            else if (ta_status != 0) lock_rc = EIO;
        }
        if (lock_rc) {
            TERR("enroll setup failed rc=%d ta=%d", lock_rc, ta_status);
            fpc_session_end();
            dispatch_async(cmdQ, ^{
                if (atomic_load(&_activeSeq) == seq) {
                    if (self->_currentOp == op) self->_currentOp = nil;
                    [self sendStatusMessage:SHENG_BK_STATUS_FINGER_OFF toClient:client];
                    [client enrollResult:nil details:nil];
                    [self switchToNextBioOperation:YES];
                }
            });
            return;
        }

        uint32_t alignNodes = 0;
        uint32_t totalSteps = SHENG_FPC_ENROLL_STEPS;
        uint32_t lastRemaining = totalSteps;
        BOOL finished = NO;
        while (atomic_load(&_activeSeq) == seq) {
            int touch_rc = sheng_fpc_wait_touch(&gFpc, 500u, &ta_status);
            if (atomic_load(&_activeSeq) != seq) break;
            if (touch_rc == 1) continue;
            if (touch_rc < 0) {
                TERR("sensor transport error during enroll");
                dispatch_async(cmdQ, ^{
                    if (atomic_load(&_activeSeq) == seq) {
                        if (self->_currentOp == op) self->_currentOp = nil;
                        [self sendStatusMessage:SHENG_BK_STATUS_FINGER_OFF toClient:client];
                        [client enrollResult:nil details:nil];
                        [self switchToNextBioOperation:YES];
                    }
                });
                finished = YES;
                break;
            }

            dispatch_async(cmdQ, ^{
                if (atomic_load(&_activeSeq) == seq)
                    [self sendStatusMessage:SHENG_BK_STATUS_FINGER_ON toClient:client];
            });
            if (touch_rc == 2) {
                dispatch_async(cmdQ, ^{
                    if (atomic_load(&_activeSeq) == seq)
                        [self sendStatusMessage:SHENG_BK_STATUS_CAPTURE_PARTIAL toClient:client];
                });
            } else {
                uint32_t remaining = totalSteps;
                int32_t st = -1;
                if (sheng_fpc_enroll_step(&gFpc, &remaining, &st) != 0) {
                    TERR("enroll step transport error");
                    dispatch_async(cmdQ, ^{
                        if (atomic_load(&_activeSeq) == seq) {
                            if (self->_currentOp == op) self->_currentOp = nil;
                            [self sendStatusMessage:SHENG_BK_STATUS_FINGER_OFF toClient:client];
                            [client enrollResult:nil details:nil];
                            [self switchToNextBioOperation:YES];
                        }
                    });
                    finished = YES;
                    break;
                }
                TLOG("enroll step st=%d remaining=%u last=%u total=%u", st, remaining,
                     lastRemaining, totalSteps);
                BOOL advanced = (remaining <= totalSteps) && (remaining < lastRemaining);
                BOOL accepted = (st >= 0 && remaining <= totalSteps) &&
                                (st == 6 || advanced || remaining == 0);
                if (accepted) {
                    lastRemaining = remaining;
                    if (alignNodes < SHENG_ALIGN_MAX_NODES) alignNodes++;
                    pthread_mutex_lock(&_alignLock);
                    sheng_align_build(_alignBuf, alignNodes, false);
                    pthread_mutex_unlock(&_alignLock);
                    BOOL done = (remaining == 0);
                    if (!done) {
                        uint32_t completed = totalSteps - remaining;
                        uint32_t progress = (completed * 240u) / (totalSteps ? totalSteps : 16u);
                        if (progress < 12u) progress = 12u;
                        if (progress > 245u) progress = 245u;
                        uint32_t msg = SHENG_BK_STATUS_ENROLL_PROGRESS + progress;
                        dispatch_async(cmdQ, ^{
                            if (atomic_load(&_activeSeq) == seq)
                                [self sendStatusMessage:msg toClient:client];
                        });
                    } else {
                        uint32_t fid = 0;
                        int32_t end_st = -1;
                        int erc = sheng_fpc_end_enroll(&gFpc, &fid, &end_st);
                        dispatch_sync(cmdQ, ^{
                            if (atomic_load(&_activeSeq) != seq) {
                                if (erc == 0 && fid != 0) (void)[self rollbackFid:fid];
                                return;
                            }
                            if (self->_currentOp == op) self->_currentOp = nil;
                            BiometricKitIdentity *ident = nil;
                            if (erc == 0 && end_st == 0) {
                                ident = [BiometricKitIdentity biometricKitIdentity];
                                if (!ident) ident = [[BiometricKitIdentity alloc] init];
                                ident.uuid = uuid;
                                ident.userID = uid;
                                ident.type = 1;
                                ident.attribute = 0;
                                ident.entity = (int)fid;
                                ident.name = fingerName;
                                ident.creationTime = [NSDate date];
                                int rc = [self publishEnrolledIdentity:ident];
                                if (rc) {
                                    TERR("enroll catalog publish failed rc=%d fid=%u", rc, fid);
                                    (void)[self rollbackFid:fid];
                                    ident = nil;
                                }
                            } else {
                                TERR("enroll end failed erc=%d ta=%d", erc, end_st);
                            }
                            if (ident) {
                                [self sendStatusMessage:(SHENG_BK_STATUS_ENROLL_PROGRESS + 255u) toClient:client];
                            }
                            [self sendStatusMessage:SHENG_BK_STATUS_FINGER_OFF toClient:client];
                            [client enrollResult:ident details:nil];
                            [self switchToNextBioOperation:YES];
                        });
                        finished = YES;
                        break;
                    }
                } else {
                    uint32_t rej = SHENG_BK_STATUS_CAPTURE_PARTIAL;
                    if (st == -16) rej = SHENG_BK_STATUS_SCAN_TOO_SHORT;
                    else if (st == -2 || st == -5) rej = SHENG_BK_STATUS_IMAGE_DIRTY;
                    dispatch_async(cmdQ, ^{
                        if (atomic_load(&_activeSeq) == seq)
                            [self sendStatusMessage:rej toClient:client];
                    });
                }
            }
            [self waitForReleaseWithSeq:seq];
            dispatch_async(cmdQ, ^{
                if (atomic_load(&_activeSeq) == seq)
                    [self sendStatusMessage:SHENG_BK_STATUS_FINGER_OFF toClient:client];
            });
        }
        (void)finished;
        if (atomic_load(&_activeSeq) == seq) sheng_fpc_cancel(&gFpc);
        fpc_session_end();
    });
    return 0;
}

/* ---- matching ---- */
- (int)performMatchCommand:(BiometricMatchOperation *)op
{
    if (op == nil) return EINVAL;
    uint64_t seq = atomic_fetch_add(&_activeSeq, 1) + 1;
    [self activateDeviceOperation:op];
    uint32_t uid = op.userID ? op.userID : [self shengUserID];
    BOOL forUnlock = op.forUnlock;
    BOOL forCredentialSet = op.forCredentialSet;
    BOOL isExtend = (op == _extendEnrollOp) && !forUnlock && !forCredentialSet;
    BOOL stopOnSuccess = isExtend ? NO : (op.stopOnSuccess || forUnlock || forCredentialSet);
    BOOL noBioLockout = op.noBioLockout;
    NSData *selectedBlob = [op.selectedIdentitiesBlob copy];
    NSData *acmContext = [op.acmContext copy];
    BiometricKitXPCExportedClientObject *client = op.client;
    dispatch_queue_t cmdQ = [self cmdDispatchQueue] ?: dispatch_get_main_queue();

    dispatch_async(_hwQueue, ^{
        if (atomic_load(&_activeSeq) != seq) return;
        int lock_rc = 0;
        uint32_t enrolled = 0;
        int32_t ta_status = -1;
        BOOL session_open = NO;
        BOOL sensor_prepared = NO;
        BOOL identify_begun = NO;
        BOOL begin_failed = NO;

        while (atomic_load(&_activeSeq) == seq) {
            uint64_t epoch = sheng_system_sleep_epoch();
            uint32_t matched_fid = 0, matched = 0;
            int32_t st = -1;
            int irc = -1;

            if (forUnlock && sheng_display_is_asleep()) {
                if (!sheng_prewake_allowed()) {
                    /* Deep sleep: stop all sensor work, wait for the display
                     * wake event, then run normal post-wake identification. */
                    if (session_open) {
                        sheng_fpc_cancel(&gFpc);
                        fpc_session_end();
                        session_open = NO;
                        sensor_prepared = NO;
                        identify_begun = NO;
                    }
                    if (!sheng_wait_deep_wake_display(seq, uid, &_activeSeq)) break;
                    if (atomic_load(&_activeSeq) != seq) break;
                    TLOG("match wake settle uid=%u ms=150", uid);
                    usleep(150000);
                    if (atomic_load(&_activeSeq) != seq) break;
                    continue;
                }

                /* Shallow display sleep: arm the sensor and wait at a low
                 * frequency for a real touch. DB loading and identify begin
                 * happen only after a touch is detected. */
                if (!session_open) {
                    lock_rc = fpc_session_begin();
                    if (lock_rc != 0) {
                        TERR("match session failed rc=%d", lock_rc);
                        begin_failed = YES;
                        break;
                    }
                    session_open = YES;
                }
                if (!sensor_prepared) {
                    if (sheng_fpc_prepare_sensor(&gFpc) != 0) {
                        TERR("match prewake sensor init failed");
                        begin_failed = YES;
                        break;
                    }
                    sensor_prepared = YES;
                }
                struct sheng_wait_cancel_ctx pc = { &_activeSeq, seq, NO };
                int frc = sheng_fpc_wait_finger_ex(&gFpc, 1000u, 250u,
                                                   sheng_prewake_cancel_cb, &pc, &ta_status);
                if (atomic_load(&_activeSeq) != seq) break;
                if (!sheng_prewake_allowed()) continue;
                if (frc == 1) continue;
                if (frc < 0) {
                    TERR("match prewake wait failed st=%d", ta_status);
                    break;
                }

                if (!identify_begun) {
                    int begin_rc = sheng_fpc_begin_identify(&gFpc, &enrolled, &ta_status);
                    if (begin_rc != 0) {
                        TERR("match prewake begin failed rc=%d ta=%d enrolled=%u",
                             begin_rc, ta_status, enrolled);
                        begin_failed = YES;
                        break;
                    }
                    identify_begun = YES;
                }
                dispatch_async(cmdQ, ^{
                    if (atomic_load(&_activeSeq) == seq)
                        [self sendStatusMessage:SHENG_BK_STATUS_FINGER_ON toClient:client];
                });
                int cap_rc = sheng_fpc_capture_image(&gFpc, &ta_status);
                if (atomic_load(&_activeSeq) != seq) break;
                if (cap_rc == 2) {
                    dispatch_async(cmdQ, ^{
                        if (atomic_load(&_activeSeq) == seq)
                            [self sendStatusMessage:SHENG_BK_STATUS_CAPTURE_PARTIAL toClient:client];
                    });
                    [self waitForReleaseLowPowerWithSeq:seq];
                    dispatch_async(cmdQ, ^{
                        if (atomic_load(&_activeSeq) == seq)
                            [self sendStatusMessage:SHENG_BK_STATUS_FINGER_OFF toClient:client];
                    });
                    continue;
                }
                if (cap_rc < 0) break;
                TLOG("match prewake touch uid=%u", uid);
                irc = sheng_fpc_identify(&gFpc, &matched_fid, &matched, &st);
                if (atomic_load(&_activeSeq) != seq) break;
                if (irc == 0 && st == 0) {
                    (void)sheng_fpc_identify_update(&gFpc, NULL);
                    if (matched == 0) {
                        TLOG("match premiss ignored uid=%u fid=%u", uid, matched_fid);
                        [self waitForReleaseLowPowerWithSeq:seq];
                        dispatch_async(cmdQ, ^{
                            if (atomic_load(&_activeSeq) == seq)
                                [self sendStatusMessage:SHENG_BK_STATUS_FINGER_OFF toClient:client];
                        });
                        continue;
                    }
                    if (sheng_display_is_asleep()) {
                        if (!sheng_prewake_allowed()) continue;
                        TLOG("match preheld uid=%u fid=%u", uid, matched_fid);
                        if (!sheng_hold_pending_match(&gFpc, seq, &_activeSeq, epoch)) {
                            TLOG("match preheld dropped uid=%u fid=%u", uid, matched_fid);
                            continue;
                        }
                        TLOG("match preheld released uid=%u fid=%u", uid, matched_fid);
                    }
                } else {
                    TLOG("match prewake error uid=%u irc=%d st=%d", uid, irc, st);
                    [self waitForReleaseLowPowerWithSeq:seq];
                    dispatch_async(cmdQ, ^{
                        if (atomic_load(&_activeSeq) == seq)
                            [self sendStatusMessage:SHENG_BK_STATUS_FINGER_OFF toClient:client];
                    });
                    continue;
                }
            } else {
                /* Display awake: normal event-driven matching. */
                if (!session_open) {
                    lock_rc = fpc_session_begin();
                    if (lock_rc != 0) {
                        TERR("match session failed rc=%d", lock_rc);
                        begin_failed = YES;
                        break;
                    }
                    session_open = YES;
                }
                if (!identify_begun) {
                    int begin_rc = sheng_fpc_begin_identify(&gFpc, &enrolled, &ta_status);
                    if (begin_rc != 0) {
                        TERR("match begin failed rc=%d ta=%d enrolled=%u",
                             begin_rc, ta_status, enrolled);
                        begin_failed = YES;
                        break;
                    }
                    identify_begun = YES;
                }
                struct sheng_wait_cancel_ctx ac = { &_activeSeq, seq, forUnlock };
                int touch_rc = sheng_fpc_wait_touch_ex(&gFpc, 500u, 25u,
                                                       sheng_awake_cancel_cb, &ac, &ta_status);
                if (atomic_load(&_activeSeq) != seq) break;
                if (touch_rc == 1) continue;
                if (touch_rc < 0) break;

                dispatch_async(cmdQ, ^{
                    if (atomic_load(&_activeSeq) == seq)
                        [self sendStatusMessage:SHENG_BK_STATUS_FINGER_ON toClient:client];
                });
                if (touch_rc == 2) {
                    dispatch_async(cmdQ, ^{
                        if (atomic_load(&_activeSeq) == seq)
                            [self sendStatusMessage:SHENG_BK_STATUS_CAPTURE_PARTIAL toClient:client];
                    });
                    if (forUnlock && sheng_display_is_asleep())
                        [self waitForReleaseLowPowerWithSeq:seq];
                    else
                        [self waitForReleaseWithSeq:seq];
                    dispatch_async(cmdQ, ^{
                        if (atomic_load(&_activeSeq) == seq)
                            [self sendStatusMessage:SHENG_BK_STATUS_FINGER_OFF toClient:client];
                    });
                    continue;
                }

                irc = sheng_fpc_identify(&gFpc, &matched_fid, &matched, &st);
                if (atomic_load(&_activeSeq) != seq) break;
                if (irc == 0 && st == 0) {
                    (void)sheng_fpc_identify_update(&gFpc, NULL);
                    if (forUnlock && matched != 0 && sheng_display_is_asleep()) {
                        if (!sheng_prewake_allowed() ||
                            !sheng_hold_pending_match(&gFpc, seq, &_activeSeq, epoch)) {
                            TLOG("match ignored uid=%u fid=%u display_asleep=1", uid, matched_fid);
                            continue;
                        }
                        TLOG("match preheld released uid=%u fid=%u", uid, matched_fid);
                    }
                }
            }

            /* The FPC TA returns a non-zero matched value for one or more matching
             * templates (a finger enrolled twice can yield matched=2); accept any
             * non-zero match and resolve the returned FID in the identity catalog. */
            if (irc == 0 && st == 0 && matched != 0) {
                __block BOOL shouldStop = stopOnSuccess;
                dispatch_sync(cmdQ, ^{
                    if (atomic_load(&_activeSeq) != seq) { shouldStop = YES; return; }
                    BiometricKitIdentity *ident = [self identityForFid:matched_fid user:uid];
                    uint8_t uuidBytes[16];
                    memset(uuidBytes, 0, sizeof(uuidBytes));
                    if (ident.uuid) [ident.uuid getUUIDBytes:uuidBytes];
                    BOOL allowed = (ident != nil) &&
                        sheng_selected_blob_allows(selectedBlob, uid, ident.uuid);
                    if (!allowed) {
                        TLOG("match ignored uid=%u fid=%u identityFound=%d", uid, matched_fid, ident != nil);
                        shouldStop = NO;
                        return;
                    }
                    /* If the display re-entered sleep during matching, do not arm
                     * BioUnlock in the background. */
                    if (forUnlock && sheng_display_is_asleep()) {
                        TLOG("match ignored uid=%u fid=%u display_asleep=1", uid, matched_fid);
                        shouldStop = NO;
                        return;
                    }
                    BOOL credentialAdded = NO;
                    if (acmContext.length > 0) {
                        NSUUID *catacombUUID = nil;
                        NSData *dbHash = nil;
                        int uuidRC = [self performGetCatacombUUIDCommand:uid outUUID:&catacombUUID];
                        int hashRC = [self performGetCatacombHashCommand:uid outHash:&dbHash];
                        sheng_fpc_acm_match acm;
                        memset(&acm, 0, sizeof(acm));
                        int bagRC = sheng_aks_bag_uuid(acm.keybag_uuid);
                        if (acmContext.length <= SHENG_FPC_ACM_MAX_CTX &&
                            uuidRC == 0 && hashRC == 0 && bagRC == 0 &&
                            catacombUUID != nil && dbHash.length == 32) {
                            acm.user_id = uid;
                            acm.acm_context_len = (uint32_t)acmContext.length;
                            memcpy(acm.acm_context, acmContext.bytes, acmContext.length);
                            memcpy(acm.identity_uuid, uuidBytes, sizeof(acm.identity_uuid));
                            [catacombUUID getUUIDBytes:acm.catacomb_uuid];
                            memcpy(acm.db_hash, dbHash.bytes, sizeof(acm.db_hash));
                            credentialAdded = (sheng_fpc_add_acm_match(&gFpc, &acm) == 0);
                            uint8_t hashHead[4] = {0};
                            memcpy(hashHead, dbHash.bytes, sizeof(hashHead));
                            TLOG("match acm uid=%u len=%lu add=%d hash=%02x%02x%02x%02x",
                                 uid, (unsigned long)acmContext.length, credentialAdded ? 1 : 0,
                                 hashHead[0], hashHead[1], hashHead[2], hashHead[3]);
                        } else {
                            TLOG("match acm unavailable uid=%u len=%lu uuidRC=%d hashRC=%d bagRC=%d hashLen=%lu",
                                 uid, (unsigned long)acmContext.length, uuidRC, hashRC, bagRC,
                                 (unsigned long)dbHash.length);
                        }
                    }
                    if (stopOnSuccess) {
                        if (self->_currentOp == op) self->_currentOp = nil;
                        [self sendStatusMessage:SHENG_BK_STATUS_FINGER_OFF toClient:client];
                    }
                    self->_bioFailCount = 0;
                    ident.matchCount += 1;
                    self->_lastMatch.time_ms = (uint64_t)([[NSDate date] timeIntervalSince1970] * 1000.0);
                    self->_lastMatch.result = 1u;
                    self->_lastMatch.ident.uid = uid;
                    memcpy(self->_lastMatch.ident.uuid, uuidBytes, 16);
                    BOOL unlockedNow = NO;
                    if (forUnlock && [self getEnabledForUnlock])
                        unlockedNow = (sheng_fpc_arm_bio_unlock(&gFpc) == 0);
                    uint32_t sks = 0;
                    [self performGetSKSLockStateCommand:uid outState:&sks];
                    TLOG("match ok uid=%u fid=%u matched=%u unlock=%d armed=%d sks=0x%x",
                         uid, matched_fid, matched, forUnlock ? 1 : 0, unlockedNow ? 1 : 0, sks);
                    NSDictionary *details = @{
                        @"BKMatchDetailLockoutState": @(sks),
                        @"BKMatchDetailUnlocked": @(unlockedNow),
                        @"BKMatchDetailCredentialAdded": @(credentialAdded),
                        @"BKMatchDetailResultIgnored": @NO,
                    };
                    [client matchResult:ident details:details];
                    if (stopOnSuccess) [self switchToNextBioOperation:YES];
                });
                if (shouldStop) break;
            } else {
                __block BOOL lockedNow = NO;
                dispatch_sync(cmdQ, ^{
                    if (atomic_load(&_activeSeq) != seq) { lockedNow = YES; return; }
                    if (forUnlock && sheng_display_is_asleep()) {
                        TLOG("match premiss ignored uid=%u irc=%d st=%d matched=%u fid=%u",
                             uid, irc, st, matched, matched_fid);
                        return;
                    }
                    BOOL lockedOutNow = NO;
                    @synchronized (self) {
                        if (!noBioLockout) {
                            self->_bioFailCount++;
                            if (self->_bioFailCount >= 5u) {
                                self->_bioLockedOut = YES;
                                lockedOutNow = YES;
                            }
                        }
                    }
                    if (lockedOutNow) {
                        [self postGeneralLockoutStateNotification];
                        [self startBioLockoutResetWatch];
                    }
                    self->_lastMatch.time_ms = (uint64_t)([[NSDate date] timeIntervalSince1970] * 1000.0);
                    self->_lastMatch.result = 0u;
                    memset(&self->_lastMatch.ident, 0, sizeof(self->_lastMatch.ident));
                    uint32_t sks = 0;
                    [self performGetSKSLockStateCommand:uid outState:&sks];
                    lockedNow = !noBioLockout && sheng_sks_is_locked_out(sks);
                    if (lockedNow) {
                        if (self->_currentOp == op) self->_currentOp = nil;
                        [self sendStatusMessage:SHENG_BK_STATUS_FINGER_OFF toClient:client];
                    }
                    TLOG("match miss uid=%u irc=%d st=%d matched=%u fid=%u fail=%u locked=%d sks=0x%x",
                         uid, irc, st, matched, matched_fid, self->_bioFailCount, lockedNow ? 1 : 0, sks);
                    NSDictionary *details = @{
                        @"BKMatchDetailLockoutState": @(sks),
                        @"BKMatchDetailUnlocked": @NO,
                        @"BKMatchDetailCredentialAdded": @NO,
                        @"BKMatchDetailResultIgnored": @NO,
                    };
                    [client matchResult:nil details:details];
                    if (lockedNow) [self switchToNextBioOperation:YES];
                });
                if (lockedNow) break;
            }
            if (forUnlock && sheng_display_is_asleep())
                [self waitForReleaseLowPowerWithSeq:seq];
            else
                [self waitForReleaseWithSeq:seq];
            dispatch_async(cmdQ, ^{
                if (atomic_load(&_activeSeq) == seq)
                    [self sendStatusMessage:SHENG_BK_STATUS_FINGER_OFF toClient:client];
            });
        }

        if (begin_failed) {
            if (session_open) fpc_session_end();
            dispatch_async(cmdQ, ^{
                if (atomic_load(&_activeSeq) == seq) {
                    if (self->_currentOp == op) self->_currentOp = nil;
                    uint32_t sks = 0;
                    [self performGetSKSLockStateCommand:uid outState:&sks];
                    NSDictionary *details = @{
                        @"BKMatchDetailLockoutState": @(sks),
                        @"BKMatchDetailUnlocked": @NO,
                        @"BKMatchDetailCredentialAdded": @NO,
                        @"BKMatchDetailResultIgnored": @NO,
                    };
                    [client matchResult:nil details:details];
                    [self switchToNextBioOperation:YES];
                }
            });
            return;
        }
        if (atomic_load(&_activeSeq) == seq) sheng_fpc_cancel(&gFpc);
        if (session_open) fpc_session_end();
    });
    return 0;
}

/* ---- presence detect ---- */
- (int)performPresenceDetectCommand:(BiometricPresenceDetectOperation *)op
{
    if (op == nil) return EINVAL;
    uint64_t seq = atomic_fetch_add(&_activeSeq, 1) + 1;
    [self activateDeviceOperation:op];
    BiometricKitXPCExportedClientObject *client = op.client;
    dispatch_queue_t cmdQ = [self cmdDispatchQueue] ?: dispatch_get_main_queue();
    dispatch_async(_hwQueue, ^{
        if (atomic_load(&_activeSeq) != seq) return;
        if (fpc_session_begin() != 0) return;
        while (atomic_load(&_activeSeq) == seq) {
            int32_t st = -1;
            int rc = sheng_fpc_wait_touch(&gFpc, 500u, &st);
            if (atomic_load(&_activeSeq) != seq) break;
            if (rc == 0 || rc == 2) {
                dispatch_async(cmdQ, ^{
                    if (atomic_load(&_activeSeq) == seq) {
                        if (self->_currentOp == op) self->_currentOp = nil;
                        [self sendStatusMessage:SHENG_BK_STATUS_FINGER_ON toClient:client];
                        [self switchToNextBioOperation:YES];
                    }
                });
                break;
            }
            if (rc < 0) break;
        }
        fpc_session_end();
    });
    return 0;
}

- (int)performCancelCommand
{
    atomic_fetch_add(&_activeSeq, 1);
    sheng_display_broadcast_waiters();
    sheng_fpc_cancel(&gFpc);
    BiometricOperation *op = _currentOp;
    if (op != nil && op.status == 4) {
        dispatch_queue_t cmdQ = [self cmdDispatchQueue] ?: dispatch_get_main_queue();
        dispatch_async(cmdQ, ^{
            if (self->_currentOp == op && op.status == 4) {
                self->_currentOp = nil;
                [self finishInterruptedOperation:op];
            }
        });
    }
    return 0;
}

- (BOOL)listener:(NSXPCListener *)listener shouldAcceptNewConnection:(NSXPCConnection *)connection
{
    (void)listener;
    TRACE("XPC connection from pid=%d", connection.processIdentifier);
    return [super listener:listener shouldAcceptNewConnection:connection];
}

- (void)shutdown
{
    atomic_fetch_add(&_activeSeq, 1);
    sheng_display_broadcast_waiters();
    @synchronized (self) { _lockoutWatchActive = NO; }
    _currentOp = nil;
    _extendEnrollOp = nil;
}

- (instancetype)init
{
    self = [super init];
    if (self == nil) return nil;
    pthread_mutex_init(&_alignLock, NULL);
    sheng_align_build(_alignBuf, 0, false);
    atomic_store(&_activeSeq, 0);
    _hwQueue = dispatch_queue_create("org.unixnu.sheng.touchid.hw", DISPATCH_QUEUE_SERIAL);
    _lockoutQueue = dispatch_queue_create("org.unixnu.sheng.touchid.lockout", DISPATCH_QUEUE_SERIAL);
    (void)mkdir(SHENG_TOUCHID_DIR, 0700);
    (void)mkdir(SHENG_TOUCHID_CATACOMB, 0700);
    _shengCatacomb = [BKCatacomb catacombWithDir:@SHENG_TOUCHID_CATACOMB];
    if (_shengCatacomb != nil) {
        Ivar baseCatacomb = class_getInstanceVariable([BiometricKitXPCServer class], "_catacomb");
        if (baseCatacomb != NULL)
            object_setIvarWithStrongDefault(self, baseCatacomb, _shengCatacomb);
    }
    [self loadPersistedConfig];
    _catalogStartupError = [self prepareMesaCatalog];
    if (_catalogStartupError) {
        TERR("catalog initialization failed rc=%d", _catalogStartupError);
        [super clearTemplateListForUser:[self shengUserID]];
    }
    return self;
}

@end

@interface ShengDisplayDelegate : NSObject <NSApplicationDelegate>
@end
@implementation ShengDisplayDelegate
- (void)installObservers
{
    NSNotificationCenter *nc = [[NSWorkspace sharedWorkspace] notificationCenter];
    [nc addObserver:self selector:@selector(screensDidSleep:)
               name:NSWorkspaceScreensDidSleepNotification object:nil];
    [nc addObserver:self selector:@selector(screensDidWake:)
               name:NSWorkspaceScreensDidWakeNotification object:nil];
    [nc addObserver:self selector:@selector(systemWillSleep:)
               name:NSWorkspaceWillSleepNotification object:nil];
    [nc addObserver:self selector:@selector(systemDidWake:)
               name:NSWorkspaceDidWakeNotification object:nil];
}
- (void)applicationDidFinishLaunching:(NSNotification *)notification
{
    (void)notification;
    [self installObservers];
    sheng_display_sync_state();
    TLOG("display event observer ready");
}
- (void)screensDidSleep:(NSNotification *)notification
{
    (void)notification;
    TLOG("display event screens_will_sleep");
    sheng_display_set_asleep(YES);
}
- (void)screensDidWake:(NSNotification *)notification
{
    (void)notification;
    TLOG("display event screens_did_wake");
    sheng_display_set_asleep(NO);
}
- (void)systemWillSleep:(NSNotification *)notification
{
    (void)notification;
    sheng_system_will_sleep();
}
- (void)systemDidWake:(NSNotification *)notification
{
    (void)notification;
    sheng_system_did_wake();
}
@end

static NSXPCListener *gListener = nil;
static ShengBiometricServer *gServer = nil;
static dispatch_queue_t gListenerQueue = nil;
static ShengDisplayDelegate *gDisplayDelegate = nil;

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    @autoreleasepool {
        fpc_mutex_init_once();
        gLog = os_log_create("org.unixnu.sheng.touchid", "daemon");
        TLOG("sheng-biometricd starting uid=%u", geteuid());
        sheng_display_sync_state();

        if (sheng_fpc_open(&gFpc, SHENG_FPC_DB_PATH) != 0) {
            TERR("cannot open %s fingerprint control channel", SHENG_FP_CTL_NAME);
        }
        gServer = [[ShengBiometricServer alloc] init];
        gListener = [[NSXPCListener alloc] initWithMachServiceName:@"com.apple.biometrickitd"];
        if (!gListener || !gServer) {
            TERR("failed to create XPC listener");
            return 1;
        }
        gListenerQueue = dispatch_queue_create("com.apple.biometrickitd.xpcListenerQueue",
                                               DISPATCH_QUEUE_SERIAL);
        [gListener setDelegate:gServer];
        if ([gListener respondsToSelector:@selector(_setQueue:)] && gListenerQueue)
            [gListener _setQueue:gListenerQueue];
        [gListener resume];
        TLOG("Mesa Touch ID XPC listener active on com.apple.biometrickitd");
        TRACE("listener active on com.apple.biometrickitd");

        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        gDisplayDelegate = [[ShengDisplayDelegate alloc] init];
        NSApp.delegate = gDisplayDelegate;
        [NSApp run];
    }
    return 0;
}
