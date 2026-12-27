// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by FingerprintProbe.cpp. Every operation below runs under cmdLock.
// No client pointer survives a control callback. The pending owner input is
// wiped on authorization, disconnect, cancellation, expiry and suspend.
enum FpPhase { Import, Begin, Touch, Capture, Lift, Settle, Renew, Restore, Export, Done };
struct FpSession {
    FpCtlClient *owner;
    UnixnuFpOwnerRecord record;
    UnixnuFpEnrollment pending;
    uint8_t *snapshot;
    uint32_t generation;
    UnixnuFpRequest request;
    FpPhase phase;
    uint64_t deadline, next, matchExpiry;
    uint32_t matchId;
    uint32_t cursor, total, edges;
    bool checking, enrolling, transfer;
    unsigned rejected;
    uint32_t count, ids[UNIXNU_FP_MAX_IDS];
};
static FpSession session;
static unsigned legacyClients;
static bool edited;
static void dropSnapshot()
{
    if (!session.snapshot) return;
    zeroSensitive(session.snapshot, session.request.blob_size);
    IOFreeData(session.snapshot, session.request.blob_size);
    session.snapshot = nullptr;
}
// No template identifiers, images or authentication data in diagnostics.
static uint32_t fpLastCommand, fpLastStatus;

static uint8_t *fpBuffer() { return static_cast<uint8_t *>(gFp.qseeCmd.va); }

static int fpCommand(uint32_t target, uint32_t command, uint32_t parameter = 0,
                     int32_t *result = nullptr)
{
    uint8_t *b = fpBuffer();
    const uint32_t size = sheng_fp_pack_ta_cmd(b, gFp.qseeCmd.size, target, command, 128);
    if (!size) return EIO;
    sheng_fp_put_le32(b + 16, parameter);
    int32_t status = -1;
    int transport = sendTaCmdLocked(size, status);
    fpLastCommand = (target << 8) | command;
    fpLastStatus = (uint32_t)(transport ? transport : status);
    if (transport || status < 0)
        IOLog("[fingerprint] op=%u target=%u cmd=%u transport=%d status=0x%x qres=0x%x\n",
              session.request.operation, target, command, transport, (unsigned)status, gFp.state.qsee_res);
    if (transport) return EIO;
    if (result) *result = status;
    return !result && status ? EIO : 0;
}

#include "FingerprintOwner.h"

static int finishTransfer()
{
    if (!session.transfer) return 0;
    session.transfer = false;
    return fpCommand(SHENG_FP_TA_TARGET_DB, 15);
}

static void closeSession()
{
    if (!recovery.blocked()) (void)finishTransfer();
    // Release an unfinished TA enrollment without committing a new owner file.
    if (!recovery.blocked() && session.enrolling && !gFp.state.qsee_err)
        (void)fpCommand(SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_END_ENROLL);
    dropSnapshot();
    zeroSensitive(&session, sizeof session);
}

static int startTransfer(bool loading, uint32_t size)
{
    if (!size || size > UNIXNU_FP_MAX_BLOB) return EINVAL;
    if (fpCommand(SHENG_FP_TA_TARGET_DB, 15)) return EIO;
    session.transfer = true;
    session.phase = loading ? Import : Export;
    session.cursor = 0;
    session.total = size;
    uint8_t *b = fpBuffer();
    sheng_fp_pack_ta_cmd(b, gFp.qseeCmd.size, SHENG_FP_TA_TARGET_DB, 14, 128);
    sheng_fp_put_le32(b + 24, loading);
    sheng_fp_put_le32(b + 28, size);
    int32_t status = -1;
    return sendTaCmdLocked(128, status) || status ? EIO : 0;
}

static int transferChunk(bool loading, UnixnuFpChunk *chunk, const uint8_t *saved = nullptr)
{
    if (!session.transfer || session.phase != (saved ? Restore : (loading ? Import : Export))) return EINVAL;
    const uint32_t left = session.total - session.cursor;
    const uint32_t n = left < sizeof(chunk->bytes) ? left : sizeof(chunk->bytes);
    if (loading && !saved && (chunk->offset != session.cursor || chunk->length != n)) return EINVAL;
    if (loading && !saved && session.snapshot) memcpy(session.snapshot + session.cursor, chunk->bytes, n);
    uint8_t *b = fpBuffer();
    uint32_t size = n + 32 < 128 ? 128 : n + 32;
    if (!sheng_fp_pack_ta_cmd(b, gFp.qseeCmd.size, SHENG_FP_TA_TARGET_DB,
                               loading ? 17 : 16, size)) return EMSGSIZE;
    sheng_fp_put_le32(b + 20, n);
    if (loading) memcpy(b + 24, saved ? saved + session.cursor : chunk->bytes, n);
    int32_t remaining = -1;
    if (sendTaCmdLocked(size, remaining) || remaining != (int32_t)(left - n)) return EIO;
    if (!loading) {
        memset(chunk, 0, sizeof(*chunk));
        chunk->offset = session.cursor;
        chunk->length = n;
        memcpy(chunk->bytes, b + 24, n);
    }
    session.cursor += n;
    if (!saved) session.deadline = nowMs() + 30000;
    if (n != left) return 0;
    session.phase = loading ? Begin : Done;
    return finishTransfer();
}

static int fpBio(uint32_t cmd, uint32_t arg = 0, int32_t *status = nullptr)
{
    return fpCommand(SHENG_FP_TA_TARGET_BIO, cmd, arg, status);
}

static int publishChange(UnixnuFpEvent &ev)
{
    if (fpCommand(SHENG_FP_TA_TARGET_DB, SHENG_FP_TA_DB_GET_WRAPPED_SIZE)) return EIO;
    ev.blob_size = sheng_fp_get_le32(fpBuffer() + 20);
    session.deadline = nowMs() + 30000;
    return startTransfer(false, ev.blob_size);
}

static int armTouch()
{
    if (!session.enrolling) {
        if (fpBio(SHENG_FP_TA_BIO_BEGIN_IDENTIFY)) return EIO;
    }
    if (fpCommand(SHENG_FP_TA_TARGET_SENSOR, SHENG_FP_TA_SENSOR_WAKEUP_SETUP)) return EIO;
    uint32_t level = 0;
    if (hwIrqRead(&gFp, &level)) return EIO;
    if (sheng_fp_observe_irq(&gFp.state, level, nowMs())) syncStats();
    session.edges = gFp.state.irq_edges;
    session.phase = Touch;
    session.deadline = nowMs() + session.request.timeout_ms;
    return 0;
}

static int beginEnrollment()
{
    // Import and duplicate identification can consume or outlive a previous
    // challenge. Bind a fresh HAT immediately before BEGIN_ENROLL.
    if (session.pending.record.length) {
        UnixnuFpOwnerRecord scratch{};
        int rc = FpOwner::authorize(session.pending, scratch);
        zeroSensitive(&session.pending, sizeof session.pending);
        zeroSensitive(&scratch, sizeof scratch);
        if (rc) return rc;
    }
    if (fpBio(SHENG_FP_TA_BIO_BEGIN_ENROLL)) return EIO;
    edited = true;
    session.enrolling = true;
    return armTouch();
}

static int readIds(uint32_t *ids, uint32_t &count)
{
    if (fpBio(8, UNIXNU_FP_MAX_IDS)) return EIO;
    count = sheng_fp_get_le32(fpBuffer() + 16);
    if (count > UNIXNU_FP_MAX_IDS) return EOVERFLOW;
    for (uint32_t i = 0; i < count; ++i) {
        ids[i] = sheng_fp_get_le32(fpBuffer() + 24 + i * 4);
        if (!ids[i]) return EPROTO;
        for (uint32_t j = 0; j < i; ++j)
            if (ids[i] == ids[j]) return EPROTO;
    }
    return 0;
}

// Controller reloads and adaptive template updates must preserve every
// enrolled identity. readIds rejects duplicates, so ordering is immaterial.
static int verifyIdentitySet()
{
    uint32_t ids[UNIXNU_FP_MAX_IDS], count = 0;
    int rc = readIds(ids, count);
    if (rc) return rc;
    if (count != session.count) return EPROTO;
    for (uint32_t i = 0; i < count; ++i) {
        bool known = false;
        for (uint32_t j = 0; j < count; ++j) known |= ids[i] == session.ids[j];
        if (!known) return EPROTO;
    }
    if (nowMs() >= session.deadline) return ETIMEDOUT;
    return 0;
}

// Verify the exact set delta before releasing the new encrypted database.
static int publishEdit(UnixnuFpEvent &ev)
{
    uint32_t count, ids[UNIXNU_FP_MAX_IDS];
    int rc = readIds(ids, count);
    if (rc) return rc;
    const bool adding = ev.kind == UnixnuFpEnrolled;
    if (adding ? count != session.count + 1 : count + 1 != session.count) return EPROTO;
    for (uint32_t i = 0; i < session.count; ++i) {
        bool found = false;
        for (uint32_t j = 0; j < count; ++j) found |= ids[j] == session.ids[i];
        if (session.ids[i] == ev.fid ? (adding || found) : !found) return EPROTO;
    }
    if (adding) {
        bool found = false;
        for (uint32_t i = 0; i < count; ++i) found |= ids[i] == ev.fid;
        if (!found) return EPROTO;
    }
    rc = publishChange(ev);
    if (rc) return rc;
    // The IDs and wrapped data belong to this same exclusive session.
    ev.count = count;
    memcpy(ev.ids, ids, count * sizeof(ids[0]));
    return 0;
}

// This provider can reject BEGIN_ENROLL after a nonmatching identification
// until its controller is recreated. Keep the duplicate check, but cross the
// mode boundary with only the exact encrypted input and the owner ID set.
// No sensor sample, match or write operation is replayed.
static int changeMode()
{
    if (!session.snapshot || recovery.blocked() || legacyClients) return EBUSY;
    // A planned handoff is not a fault. Keep the fault budget available.
    if (recovery.lastSwitch && nowMs() - recovery.lastSwitch < 1000) return EBUSY;
    recovery.lastSwitch = nowMs();
    recovery.switching = true;
    session.phase = Renew;
    session.generation = recovery.completed;
    recovery.invalidate(gFp.state, gFp.appController, 0, (uint32_t)-ECANCELED, nowMs());
    return 0;
}

static int resumeMode()
{
    if (session.phase == Renew) {
        if (recovery.phase == FpRecovery::Offline) return EIO;
        if (recovery.blocked()) return 0;
        if (recovery.completed != session.generation + 1 || !session.snapshot ||
            gFp.state.bio_state != ShengFpBioReady) return EIO;
        int rc = startTransfer(true, session.request.blob_size);
        if (rc) return rc;
        session.phase = Restore;
    }
    for (unsigned i = 0; i < 8 && session.phase == Restore; ++i) {
        int rc = transferChunk(true, nullptr, session.snapshot);
        if (rc) return rc;
    }
    if (session.phase == Restore) return 0;
    dropSnapshot();
    if (fpBio(20, 1)) return EIO;
    int rc = verifyIdentitySet();
    if (rc) return rc;
    return session.request.operation == UnixnuFpIdentify ? armTouch() : beginEnrollment();
}

static int beginOperation(UnixnuFpEvent &ev)
{
    const auto &req = session.request;
    if (fpBio(20, 1)) return EIO;
    int rc = readIds(session.ids, session.count);
    if (rc) return rc;
    const uint32_t count = session.count;
    if (!req.blob_size && count) return EBUSY;
    if (req.operation == UnixnuFpIdentify) {
        if (!count) return ENOENT;
        return session.snapshot ? changeMode() : armTouch();
    }
    if (req.operation == UnixnuFpList) {
        ev.kind = UnixnuFpListed;
        ev.count = count;
        memcpy(ev.ids, session.ids, count * sizeof(uint32_t));
        session.phase = Done;
        return 0;
    }
    if (req.operation == UnixnuFpDelete) {
        bool found = false;
        for (uint32_t i = 0; i < count; ++i)
            if (session.ids[i] == req.fid) found = true;
        if (!found) return ENOENT;
        edited = true;
        if (fpBio(SHENG_FP_TA_BIO_DELETE_FP, req.fid)) return EIO;
        ev.kind = UnixnuFpDeleted;
        ev.fid = req.fid;
        return publishEdit(ev);
    }
    if (req.operation == UnixnuFpEnroll) {
        if (count >= UNIXNU_FP_MAX_IDS) return ENOSPC;
        if (!count) return beginEnrollment();
        session.checking = true;
    } else if (!count) return ENOENT;
    return armTouch();
}

static int stepOperation(UnixnuFpEvent &ev)
{
    if (session.phase == Renew || session.phase == Restore) return resumeMode();
    if (session.phase == Begin) return beginOperation(ev);
    int32_t status = -1;
    if (session.phase == Lift) {
        if (fpCommand(SHENG_FP_TA_TARGET_SENSOR, SHENG_FP_TA_SENSOR_CHECK_LOST, 0, &status)
            || (status != 0 && status != 1)) return EIO;
        if (status == 1) {
            bool retry = session.request.operation == UnixnuFpIdentify || session.checking;
            if (!retry) ev.kind = UnixnuFpLifted;
            session.phase = Settle;
            session.next = nowMs() + 150;
            if (!retry) session.deadline = nowMs() + session.request.timeout_ms;
        }
        return 0;
    }
    if (session.phase == Settle) {
        if (nowMs() < session.next) return 0;
        const bool identify = session.request.operation == UnixnuFpIdentify || session.checking;
        const uint64_t deadline = session.deadline;
        if (!session.enrolling && !identify && session.snapshot) return changeMode();
        int rc = session.enrolling || identify ? armTouch() : beginEnrollment();
        if (identify) session.deadline = deadline;
        return rc;
    }
    if (session.phase == Touch) {
        uint32_t level = 0;
        if (hwIrqRead(&gFp, &level)) return EIO;
        if (sheng_fp_observe_irq(&gFp.state, level, nowMs())) syncStats();
        if (!level && session.edges == gFp.state.irq_edges) return 0;
        // Allow the finger to settle without sleeping under the command lock.
        session.phase = Capture;
        session.next = nowMs() + 60;
        return 0;
    }
    if (session.phase != Capture) return EINVAL;
    if (nowMs() < session.next) return 0;
    if (fpCommand(SHENG_FP_TA_TARGET_SENSOR, SHENG_FP_TA_SENSOR_CAPTURE_IMAGE, 0, &status)) return EIO;
    session.phase = Lift;
    if (session.enrolling) session.deadline = nowMs() + session.request.timeout_ms;
    if (status) {
        if (!session.enrolling) return ++session.rejected >= 3 ? EAGAIN : 0;
        ev.kind = UnixnuFpRetry;
        return 0;
    }
    if (session.enrolling) {
        if (fpBio(SHENG_FP_TA_BIO_ENROLL, 0, &status) || status < 0) return EIO;
        ev.remaining = sheng_fp_get_le32(fpBuffer() + 16);
        ev.kind = UnixnuFpProgress;
        if (status || ev.remaining) return 0;
        session.enrolling = false;
        if (fpBio(SHENG_FP_TA_BIO_END_ENROLL)) return EIO;
        ev.fid = sheng_fp_get_le32(fpBuffer() + 16);
        if (!ev.fid) return EIO;
        ev.kind = UnixnuFpEnrolled;
        return publishEdit(ev);
    }
    if (nowMs() >= session.deadline) return ETIMEDOUT;
    if (fpBio(SHENG_FP_TA_BIO_IDENTIFY, 0, &status)) return EIO;
    if (nowMs() >= session.deadline) return ETIMEDOUT;
    if ((uint32_t)status == 0xf11fc064u && ++session.rejected < 3) return 0;
    if (status) return EIO;
    uint32_t matched = sheng_fp_get_le32(fpBuffer() + 48);
    if (matched > 2) return EIO;
    if (session.checking) {
        if (matched == 1) return EEXIST;
        session.checking = false;
        ev.kind = UnixnuFpRetry;
        return 0;
    }
    session.phase = Done;
    ev.kind = UnixnuFpNoMatch;
    if (matched != 1) return 0;
    uint32_t fid = sheng_fp_get_le32(fpBuffer() + 56);
    // A missing ID is unambiguous only for a single enrolled identity.
    if (!fid && session.count == 1) fid = session.ids[0];
    bool known = false;
    for (uint32_t i = 0; i < session.count; ++i)
        if (fid && fid == session.ids[i]) known = true;
    if (!known) return EPROTO;
    if (fpBio(SHENG_FP_TA_BIO_IDENTIFY_UPDATE)) return EIO;
    if (nowMs() >= session.deadline) return ETIMEDOUT;
    const uint32_t changed = sheng_fp_get_le32(fpBuffer() + 16);
    if (changed > 1) return EPROTO;
    if (changed) {
        int rc = verifyIdentitySet();
        if (rc) return rc;
        const uint64_t matchDeadline = session.deadline;
        rc = publishChange(ev);
        if (rc || nowMs() >= matchDeadline) {
            ev.blob_size = 0;
            return rc ? rc : ETIMEDOUT;
        }
    }
    ev.fid = fid;
    ev.kind = UnixnuFpMatched;
    // Transfer deadlines slide with each chunk. A match must not.
    session.matchId = fid;
    session.matchExpiry = nowMs() + 5000;
    return 0;
}

static int sessionControl(FpCtlClient *client, int opt, void *data)
{
    if (!client) return EINVAL;
    if (opt == UNIXNU_FP_OPEN || opt == UNIXNU_FP_OPEN_ENROLL) {
        if (recovery.blocked()) return ENXIO;
        if (session.owner || legacyClients > (client->legacy ? 1u : 0u)) return EBUSY;
        UnixnuFpRequest req;
        memcpy(&req, data, sizeof req);
        if (!unixnu_fp_valid_request(&req)) return EINVAL;
        if (gFp.state.bio_state != ShengFpBioReady || !fpBuffer() || gFp.qseeCmd.size < 4096) return ENXIO;
        if (req.operation == UnixnuFpEnroll && !gFp.state.auth_key_synced) return EACCES;
        if (opt == UNIXNU_FP_OPEN_ENROLL) {
            if (req.operation != UnixnuFpEnroll) return EINVAL;
            auto *input = static_cast<UnixnuFpEnrollment *>(data);
            if (input->record.length) {
                if (input->record.length < 32 || input->record.length > sizeof input->record.bytes)
                    return EINVAL;
                memcpy(&session.pending, input, sizeof session.pending);
            } else {
                // First-time provisioning must return the opaque record before
                // the client can begin. There is no duplicate check on an empty DB.
                int rc = FpOwner::authorize(*input, session.record);
                if (rc) { zeroSensitive(&session.record, sizeof session.record); return rc; }
            }
        }
        session.owner = client;
        session.request = req;
        session.deadline = nowMs() + 30000;
        session.phase = Begin;
        if (req.blob_size && !client->legacy && (opt == UNIXNU_FP_OPEN_ENROLL ||
                (edited && req.operation == UnixnuFpIdentify))) {
            session.snapshot = static_cast<uint8_t *>(IOMallocData(req.blob_size));
            if (!session.snapshot) return ENOMEM;
        }
        if (req.blob_size) return startTransfer(true, req.blob_size);
        return 0;
    }
    if (session.owner != client) return ECANCELED;
    if (opt == UNIXNU_FP_CANCEL) { closeSession(); return 0; }
    if (opt == UNIXNU_FP_OWNER_RECORD) {
        if (!session.record.length) return EINVAL;
        memcpy(data, &session.record, sizeof session.record);
        zeroSensitive(&session.record, sizeof session.record);
        return 0;
    }
    if (opt == UNIXNU_FP_TAKE_MATCH) {
        if (session.request.operation != UnixnuFpIdentify || session.phase != Done ||
            session.transfer || !session.matchId) return EACCES;
        if (nowMs() >= session.matchExpiry) return ETIMEDOUT;
        memcpy(data, &session.matchId, sizeof session.matchId);
        session.matchId = 0;
        return 0;
    }
    if (session.record.length) return EINVAL;
    if (opt == UNIXNU_FP_NEXT) {
        auto *ev = static_cast<UnixnuFpEvent *>(data);
        memset(ev, 0, sizeof(*ev));
        return stepOperation(*ev);
    }
    return transferChunk(opt == UNIXNU_FP_IMPORT, static_cast<UnixnuFpChunk *>(data));
}

static void expireSession()
{
    if (session.owner && nowMs() >= session.deadline) closeSession();
}

static int dispatchSession(void *unit, int opt, void *data)
{
    if (!gFp.cmdLock) return ENXIO;
    IOLockLock(gFp.cmdLock);
    auto *client = static_cast<FpCtlClient *>(unit);
    bool expired = session.owner && session.owner == client && nowMs() >= session.deadline;
    expireSession();
    int rc = expired ? ETIMEDOUT : __atomic_load_n(&gFp.sleeping, __ATOMIC_ACQUIRE)
        ? ECANCELED : sessionControl(client, opt, data);
    const bool opening = opt == UNIXNU_FP_OPEN || opt == UNIXNU_FP_OPEN_ENROLL;
    if (rc && session.owner == client && !(opening && rc == EBUSY)) closeSession();
    IOLockUnlock(gFp.cmdLock);
    return rc;
}

// An active legacy command stream retains its old semantics until socket close.
static bool claimLegacy(void *unit)
{
    if (!unit || !gFp.cmdLock) return false;
    auto *client = static_cast<FpCtlClient *>(unit);
    IOLockLock(gFp.cmdLock);
    bool allowed = !session.owner && !recovery.blocked();
    if (allowed && !client->legacy) { client->legacy = true; ++legacyClients; }
    IOLockUnlock(gFp.cmdLock);
    return allowed;
}
