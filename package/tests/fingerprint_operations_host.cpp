// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the actual session implementation with a deterministic command transport.
#include <cassert>
#include <initializer_list>
#define IOLog(...) ((void)0)
#include <cerrno>
#include "../ShengFingerprint.h"
struct FpCtlClient { bool legacy; };
static uint8_t memory[4096];
static struct {
    ShengFpState state;
    uint32_t appController;
    struct { void *va; unsigned size; } qseeCmd;
    int cmdLock, sleeping;
} gFp;
#include "../FingerprintRecovery.h"
static FpRecovery recovery{};
static uint32_t controller = 4;
static unsigned failCmd, calls, delayMs;
static uint64_t clockMs;
static bool added, ignoreDelete;
static unsigned updateFlag, afterUpdate, catalogDelay, exportDelay;
static bool updating;
static unsigned templates, matched, balance, irq, returnedId = 7;
static uint64_t nowMs() { return clockMs; }
static int hwIrqRead(void *, uint32_t *v) { *v = irq; return 0; }
static void syncStats() {}
static void IOLockLock(int) {}
static void IOLockUnlock(int) {}
static int sendTaCmdLocked(uint32_t, int32_t &status)
{
    unsigned target = sheng_fp_get_le32(memory), cmd = sheng_fp_get_le32(memory + 4);
    ++calls;
    if (target == SHENG_FP_TA_TARGET_BIO && cmd == SHENG_FP_TA_BIO_IDENTIFY) clockMs += delayMs;
    if (failCmd && failCmd == ((target << 8) | cmd)) {
        recovery.invalidate(gFp.state, controller, failCmd, FpRecovery::defunct, clockMs);
        return -3;
    }
    status = 0;
    if (target == SHENG_FP_TA_TARGET_SENSOR && cmd == SHENG_FP_TA_SENSOR_CHECK_LOST) status = 1;
    if (target == SHENG_FP_TA_TARGET_DB) {
        if (cmd == 6) { clockMs += exportDelay; sheng_fp_put_le32(memory + 20, 4070); }
        if (cmd == 14) balance = sheng_fp_get_le32(memory + 28);
        if (cmd == 16 || cmd == 17) {
            balance -= sheng_fp_get_le32(memory + 20);
            status = balance;
        }
    } else if (target == SHENG_FP_TA_TARGET_BIO) {
        if (cmd == SHENG_FP_TA_BIO_IDENTIFY_UPDATE) {
            sheng_fp_put_le32(memory + 16, updateFlag);
            updating = updateFlag == 1;
        }
        if (cmd == 8 && updating) {
            updating = false;
            clockMs += catalogDelay;
            sheng_fp_put_le32(memory + 16, afterUpdate == 1 ? 1 : 2);
            sheng_fp_put_le32(memory + 24, 9);
            sheng_fp_put_le32(memory + 28, afterUpdate == 2 ? 42 : afterUpdate == 3 ? 9 : 7);
        } else if (cmd == 8) {
            sheng_fp_put_le32(memory + 16, templates);
            sheng_fp_put_le32(memory + 24, added ? 8 : 7);
            sheng_fp_put_le32(memory + 28, 9);
        }
        if (cmd == SHENG_FP_TA_BIO_IDENTIFY) {
            sheng_fp_put_le32(memory + 48, matched);
            sheng_fp_put_le32(memory + 56, returnedId);
        }
        if (cmd == SHENG_FP_TA_BIO_END_ENROLL) {
            added = true; ++templates; sheng_fp_put_le32(memory + 16, 8);
        }
        if (cmd == SHENG_FP_TA_BIO_DELETE_FP && !ignoreDelete) --templates;
    }
    return 0;
}
#include <cstdlib>
static void *IOMallocData(size_t n) { return malloc(n); }
static void IOFreeData(void *p, size_t) { free(p); }
static void zeroSensitive(void *p, size_t n) { memset(p, 0, n); }
static unsigned authorizations;
static int sendKmCmdLocked(const uint8_t *, uint32_t, uint8_t *, uint32_t, uint32_t &) {
    ++authorizations;
    return -1;
}
#include "../FingerprintOperations.h"

int main()
{
    gFp.cmdLock = 1;
    gFp.appController = 4;
    gFp.qseeCmd = {memory, sizeof memory};
    gFp.state.bio_state = ShengFpBioReady;
    FpCtlClient a{}, b{};
    UnixnuFpRequest req = {UnixnuFpEnroll, 1000, 0, 0};
    UnixnuFpEvent ev{};
    UnixnuFpChunk chunk{};
    auto open = [&]{return dispatchSession(&a, UNIXNU_FP_OPEN, &req);};
    auto next = [&]{return dispatchSession(&a, UNIXNU_FP_NEXT, &ev);};
    auto cancel = [&]{assert(!dispatchSession(&a, UNIXNU_FP_CANCEL, nullptr));};
    assert(open() == EACCES);
    gFp.state.auth_key_synced = 1;
    UnixnuFpEnrollment input{};
    input.request = req;
    input.request.blob_size = 6;
    assert(dispatchSession(&a, UNIXNU_FP_OPEN_ENROLL, &input) == EINVAL && !session.owner);
    input.record.length = 129;
    assert(dispatchSession(&a, UNIXNU_FP_OPEN_ENROLL, &input) == EINVAL);
    input.record.length = 32;
    input.secret[0] = 98;
    auto managed = [&]{return dispatchSession(&a, UNIXNU_FP_OPEN_ENROLL, &input);};
    assert(!managed() && !authorizations);
    cancel();
    assert(!session.pending.secret[0] && !session.pending.record.length);
    assert(!managed());
    clockMs += 30001;
    assert(next() == ETIMEDOUT && !session.pending.secret[0] && !authorizations);
    uint8_t response[64] = {0}, hat[69] = {};
    uint8_t fields[] = {0xa7,4,7,11,0,12,1,13,2,14,1,15,3,16,0x58,32};
    memcpy(response + 8, fields, sizeof fields);
    response[4] = sizeof fields + 32;
    assert(!FpOwner::parse(response, sizeof response, nullptr, 7, hat));
    assert(FpOwner::parse(response, sizeof response, nullptr, 8, hat) == EACCES);
    assert(FpOwner::parse(response, sizeof response - 9, nullptr, 7, hat) == EPROTO);
    assert(!open() && !claimLegacy(&b));
    assert(dispatchSession(&b, UNIXNU_FP_OPEN, &req) == EBUSY);
    assert(dispatchSession(&b, UNIXNU_FP_CANCEL, nullptr) == ECANCELED);
    assert(!next() && !ev.kind);
    clockMs += 1001;
    assert(next() == ETIMEDOUT && !session.owner);
    // Reload the unchanged owner database after the aborted enrollment.
    added = false; templates = 0;
    irq = 1;
    auto capture = [&]{
        assert(!next() && session.phase == Capture);
        clockMs += 60;
        return next();
    };
    assert(!open() && !next() && !capture() && ev.kind == UnixnuFpEnrolled && ev.fid == 8);
    assert(ev.count == 1 && ev.ids[0] == 8 && !ev.ids[1]);
    assert(!dispatchSession(&a, UNIXNU_FP_EXPORT, &chunk) && chunk.length == 4064);
    assert(!dispatchSession(&a, UNIXNU_FP_EXPORT, &chunk) && chunk.length == 6 && !balance);
    cancel();
    req.blob_size = 6;
    added = false;
    templates = matched = 1;
    assert(!open() && dispatchSession(&a, UNIXNU_FP_IMPORT, &chunk) == EINVAL);
    assert(!session.owner && !session.transfer);
    chunk.offset = 0;
    auto load = [&]{
        assert(!open() && !dispatchSession(&a, UNIXNU_FP_IMPORT, &chunk));
        return next();
    };
    assert(!load() && capture() == EEXIST);
    assert(!managed() && !dispatchSession(&a, UNIXNU_FP_IMPORT, &chunk) && !next());
    assert(capture() == EEXIST && !authorizations && !session.pending.secret[0]);
    matched = 0;
    assert(!managed() && !dispatchSession(&a, UNIXNU_FP_IMPORT, &chunk) && !next());
    assert(!capture() && session.phase == Lift && !authorizations);
    assert(!next() && session.phase == Settle && !authorizations);
    clockMs += 150;
    assert(!next() && session.phase == Renew && !authorizations && session.snapshot);
    assert(!next() && !authorizations);
    auto restore = [&] {
        clockMs += 110;
        assert(recovery.start(clockMs, false));
        gFp.appController = 5;
        gFp.state.bio_state = ShengFpBioReady;
        gFp.state.auth_key_synced = 1;
        gFp.state.qsee_stage = ShengFpQseeBioReady;
        recovery.retired = 0;
        recovery.finish(true, clockMs);
        edited = false;
    };
    restore();
    assert(next() == EIO && authorizations == 1 && !session.pending.secret[0] && !session.owner);
    assert(!session.snapshot);
    edited = true;
    clockMs += 1000;
    req.operation = UnixnuFpIdentify;
    assert(!load() && session.phase == Renew);
    restore();
    added = true;
    assert(next() == EPROTO && !session.owner && !session.snapshot);
    added = false;
    assert(!recovery.budgetUsed && !recovery.switching);
    recovery = {};
    matched = 1;
    req.operation = UnixnuFpIdentify;
    assert(!load() && !capture() && ev.kind == UnixnuFpMatched && ev.fid == 7);
    cancel();
    uint32_t id = 0;
    auto take = [&]{ return dispatchSession(&a, UNIXNU_FP_TAKE_MATCH, &id); };
    assert(take() == ECANCELED && !id);
    assert(!load() && !capture());
    assert(dispatchSession(&b, UNIXNU_FP_TAKE_MATCH, &id) == ECANCELED && !id);
    assert(!take() && id == ev.fid);
    id = 0;
    assert(take() == EACCES && !id && !session.owner);
    assert(!load() && !capture());
    clockMs += 5000;
    assert(take() == ETIMEDOUT && !id);
    assert(!load() && !capture());
    gFp.sleeping = 1;
    assert(take() == ECANCELED && !session.owner && !id);
    gFp.sleeping = 0;
    returnedId = 0;
    assert(!load() && !capture() && ev.kind == UnixnuFpMatched && ev.fid == 7);
    cancel();
    templates = 2;
    assert(!load() && capture() == EPROTO);
    // The owner set may be reordered but cannot shrink, change or repeat.
    returnedId = 7;
    updateFlag = 1;
    assert(!load() && !capture() && ev.kind == UnixnuFpMatched && ev.fid == 7 && ev.blob_size == 4070);
    assert(take() == EACCES && !id);
    assert(!load() && !capture());
    UnixnuFpChunk out{};
    assert(!dispatchSession(&a, UNIXNU_FP_EXPORT, &out) && out.length == 4064);
    assert(!dispatchSession(&a, UNIXNU_FP_EXPORT, &out) && out.length == 6);
    assert(!take() && id == 7);
    cancel();
    for (afterUpdate = 1; afterUpdate <= 3; ++afterUpdate) {
        assert(!load() && capture() == EPROTO && !session.owner);
        assert(ev.kind != UnixnuFpMatched && !ev.fid && !ev.blob_size);
    }
    afterUpdate = 0;
    catalogDelay = 1100;
    assert(!load() && capture() == ETIMEDOUT && !session.owner && !ev.fid && !ev.blob_size);
    catalogDelay = 0;
    exportDelay = 1100;
    assert(!load() && capture() == ETIMEDOUT && !session.owner && !session.transfer);
    assert(ev.kind != UnixnuFpMatched && !ev.fid && !ev.blob_size);
    exportDelay = 0;
    updateFlag = 2;
    assert(!load() && capture() == EPROTO && !ev.fid && !ev.blob_size);
    updateFlag = 0;
    templates = 1;
    returnedId = 42;
    assert(!load() && capture() == EPROTO);
    matched = 2;
    assert(!load() && !capture() && ev.kind == UnixnuFpNoMatch && !ev.fid);
    cancel();
    // Expiry during a synchronous trusted call must not publish a match.
    matched = 1; returnedId = 7;
    delayMs = 1100;
    assert(!load() && capture() == ETIMEDOUT && !session.owner);
    delayMs = 0;
    // Real dispatch, simulated dead controller. An update failure also
    // invalidates the match. No cleanup commands or operation replay.
    for (unsigned command : {0xb04u, 0xb05u}) {
        failCmd = command;
        assert(!load() && capture() == EIO && !session.owner && !controller);
        assert(ev.kind != UnixnuFpMatched && !gFp.state.auth_key_synced);
        UnixnuFpInfo info{};
        sheng_fp_fill_info(&gFp.state, 0, &info);
        assert(info.init_state == UnixnuFpFailed && (info.state & UNIXNU_FP_STATE_DEVICE_ERROR));
        unsigned before = calls;
        assert(open() == ENXIO && !claimLegacy(&b) && before == calls);
        assert(!recovery.start(clockMs, false) && !recovery.start(clockMs + 100, true));
        clockMs += 100;
        assert(recovery.start(clockMs, false) && recovery.retired);
        assert(!recovery.start(clockMs, false));
        recovery.retired = 0;
        controller = 5;
        gFp.state.bio_state = ShengFpBioReady;
        gFp.state.auth_key_synced = 1;
        gFp.state.qsee_stage = ShengFpQseeBioReady;
        recovery.finish(true, clockMs);
        failCmd = 0;
        assert(next() == ECANCELED && before == calls);
        assert(!load() && !capture() && ev.kind == UnixnuFpMatched);
        cancel();
    }
    assert(recovery.completed == 2 && recovery.firstCommand == 0xb04);
    FpRecovery limit = recovery;
    auto state = gFp.state;
    uint32_t obj = 6;
    limit.invalidate(state, obj, 0xb04, FpRecovery::defunct, clockMs);
    assert(!limit.start(clockMs + 500, false) && limit.phase == FpRecovery::Offline);
    req.operation = UnixnuFpDelete;
    req.fid = 8;
    assert(load() == ENOENT);
    req.fid = 7;
    ignoreDelete = true;
    assert(load() == EPROTO && !session.owner);
    assert(!ev.count && !ev.ids[0]);
    ignoreDelete = false;
    templates = 2;
    req.fid = 9;
    assert(!load() && ev.kind == UnixnuFpDeleted && ev.fid == 9);
    assert(ev.count == 1 && ev.ids[0] == 7 && !ev.ids[1]);
    cancel();
    req.fid = 7;
    assert(!load() && ev.kind == UnixnuFpDeleted && ev.blob_size == 4070);
    assert(!ev.count && !ev.ids[0]);
    cancel();
    assert(claimLegacy(&b) && open() == EBUSY);
}
