/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Frozen native-endian local socket ABI. No pointers or hardware commands.
 * GET_INFO is additive. Old providers return ENOPROTOOPT. Unknown feature
 * bits are ignored. A new layout needs a separate option. */
#ifndef UNIXNU_FINGERPRINT_ABI_H
#define UNIXNU_FINGERPRINT_ABI_H
#include <stdint.h>
#define UNIXNU_FP_CONTROL "org.unixnu.fingerprint"
#define UNIXNU_FP_PROVIDER "UniXNUFingerprintProvider"
#define UNIXNU_FP_ENDPOINT "FingerprintControl"
#define UNIXNU_FP_GET_STATUS_V1 1
#define UNIXNU_FP_GET_INFO 8
#define UNIXNU_FP_INFO_VERSION 1u

#define UNIXNU_FP_CAP_MANAGED_INIT (1u << 0)
#define UNIXNU_FP_CAP_KEY_SYNC     (1u << 1)
#define UNIXNU_FP_CAP_WAIT_TOUCH   (1u << 2)
#define UNIXNU_FP_CAP_SLEEP        (1u << 3)

#define UNIXNU_FP_STATE_POWERED    (1u << 0)
#define UNIXNU_FP_STATE_KEY_READY  (1u << 1)
#define UNIXNU_FP_STATE_SLEEPING   (1u << 2)
#define UNIXNU_FP_STATE_FW_MISSING (1u << 3)

#define UNIXNU_FP_STATE_FW_REJECTED (1u << 4)
#define UNIXNU_FP_STATE_DEVICE_ERROR (1u << 5)

enum {
    UnixnuFpIdle = 0,
    UnixnuFpInitializing = 1,
    UnixnuFpReady = 2,
    UnixnuFpFailed = 3
};

typedef struct {
    uint32_t version;
    uint32_t size;
    uint32_t capabilities;
    uint32_t state;
    uint32_t init_state;
    int32_t init_error; /* provider diagnostic, meaningful only on failure */
    int32_t key_error;  /* errno from last sync attempt, zero if none */
    uint32_t max_wait_ms;
} UnixnuFpInfo;

/* Existing v1 status, including legacy provider diagnostics. */
typedef struct {
    uint32_t version;
    int32_t stage;
    int32_t qsee_stage;
    uint32_t powered;
    uint32_t reset_count;
    uint32_t irq_level;
    uint32_t irq_edges;
    uint32_t last_error;
    int32_t qsee_err;
    uint32_t qsee_res;
    uint32_t qsee_ta_obj;
    uint32_t qsee_fw_bytes;
    int32_t ta_ver_rc;
    int32_t ta_sensor_rc;
    uint32_t cmd_buf_bytes;
    uint32_t reserved;
    char ta_ver[48];
} UnixnuFpStatusV1;

typedef char UnixnuFpInfoSizeCheck[sizeof(UnixnuFpInfo) == 32 ? 1 : -1];
typedef char UnixnuFpV1SizeCheck[sizeof(UnixnuFpStatusV1) == 112 ? 1 : -1];

/* Operation channel. Each privileged socket owns at most one operation.
 * Import encrypted bytes, consume events, export any updated blob, then
 * cancel or close. No templates, images or hardware handles in events. */
#define UNIXNU_FP_CAP_IDENTIFY (1u << 4)
#define UNIXNU_FP_CAP_ENROLL   (1u << 5)
#define UNIXNU_FP_CAP_MANAGE   (1u << 6)
/* Optional enrollment authorization. The privileged storage service supplies
 * an owner secret and an opaque provider record. Only an empty database may
 * request initial provisioning. No raw provider commands or tokens. */
#define UNIXNU_FP_CAP_OWNER_AUTH (1u << 7)
#define UNIXNU_FP_OPEN_ENROLL 14
#define UNIXNU_FP_OWNER_RECORD 15
/* Asynchronous maintenance on an idle privileged socket, no payload.
 * Existing clients need no changes. Poll GET_INFO for readiness. */
#define UNIXNU_FP_CAP_RENEW (1u << 8)
#define UNIXNU_FP_RENEW 16
/* Enrolled and Deleted carry the validated post-edit count and IDs in
 * the existing event. Consume only after durable export. No match rights. */
#define UNIXNU_FP_CAP_EDIT_CATALOG (1u << 9)
/* Read a uint32_t matched ID once, on the original privileged connection
 * after completing any export. Local evidence only, never an Apple credential. */
#define UNIXNU_FP_CAP_TAKE_MATCH (1u << 10)
#define UNIXNU_FP_TAKE_MATCH 17
#define UNIXNU_FP_OPEN   9
#define UNIXNU_FP_CANCEL 10
#define UNIXNU_FP_IMPORT 11
#define UNIXNU_FP_NEXT   12
#define UNIXNU_FP_EXPORT 13
#define UNIXNU_FP_MAX_BLOB (8u * 1024u * 1024u)
#define UNIXNU_FP_MAX_IDS 16u

enum { UnixnuFpIdentify = 1, UnixnuFpEnroll, UnixnuFpList, UnixnuFpDelete };
enum { UnixnuFpWaiting, UnixnuFpProgress, UnixnuFpRetry, UnixnuFpLifted,
       UnixnuFpMatched, UnixnuFpNoMatch, UnixnuFpEnrolled, UnixnuFpListed, UnixnuFpDeleted };
typedef struct {
    uint32_t operation, timeout_ms, fid, blob_size;
} UnixnuFpRequest;
typedef struct {
    uint32_t length;
    uint8_t bytes[128];
} UnixnuFpOwnerRecord;
typedef struct {
    UnixnuFpRequest request;
    uint8_t secret[32];
    UnixnuFpOwnerRecord record;
} UnixnuFpEnrollment;
typedef char UnixnuFpEnrollSizeCheck[sizeof(UnixnuFpEnrollment) == 180 ? 1 : -1];
typedef struct {
    uint32_t kind, fid, remaining, blob_size, count;
    uint32_t ids[UNIXNU_FP_MAX_IDS];
} UnixnuFpEvent;
typedef struct {
    uint32_t offset, length;
    uint8_t bytes[4064];
} UnixnuFpChunk;
#endif
