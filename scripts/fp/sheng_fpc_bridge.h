/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Userland bridge from the Touch ID daemon to the sheng FPC1020 QSEE TA.
 * All TA traffic goes through the existing root-only org.unixnu.fingerprint
 * kernel control interface; template storage and Gatekeeper UID 10001 are
 * shared with the existing Xiaomi Fingerprint service. */
#ifndef SHENG_FPC_BRIDGE_H
#define SHENG_FPC_BRIDGE_H

#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHENG_FPC_MAX_IDENTITIES 5u
#define SHENG_FPC_ENROLL_STEPS   25u

typedef struct {
    int fd;
    int lock_fd;
    char db_path[256];
    int ready;
} sheng_fpc_client;

typedef struct {
    uint32_t fid;
    uint32_t ta_status;
} sheng_fpc_fid;

/* Open the kernel control socket. Does not take the operation lock. */
int sheng_fpc_open(sheng_fpc_client *c, const char *db_path);
void sheng_fpc_close(sheng_fpc_client *c);

/* Same non-blocking lock as sheng-fp-cli / PAM: /var/run/sheng-fp-operation.lock */
int sheng_fpc_lock(sheng_fpc_client *c);
void sheng_fpc_unlock(sheng_fpc_client *c);

/* Initialize the TA once per boot without loading the template database.
 * Used before shallow-sleep finger detection so the DB is loaded only after
 * a real touch. */
int sheng_fpc_prepare_sensor(sheng_fpc_client *c);

/* Load the encrypted template DB into the TA and select group 1. Uses the
 * shared once-per-boot BIO_INIT receipt (/var/run/sheng-fp-bio-state). */
int sheng_fpc_ensure_ready(sheng_fpc_client *c);

int sheng_fpc_cancel(sheng_fpc_client *c);

/* Enrollment (caller holds the operation lock). */
int sheng_fpc_prepare_enroll(sheng_fpc_client *c, int32_t *ta_status);
int sheng_fpc_end_enroll(sheng_fpc_client *c, uint32_t *fid, int32_t *ta_status);

/* Sensor waits. sheng_fpc_wait_touch returns 0 captured, 1 timeout,
 * 2 capture rejected (ta_status set), -1 transport error. */
typedef int (*sheng_fpc_cancel_cb)(void *ctx);
int sheng_fpc_wait_touch(sheng_fpc_client *c, unsigned timeout_ms, int32_t *ta_status);
int sheng_fpc_wait_finger_ex(sheng_fpc_client *c, unsigned timeout_ms, unsigned poll_ms,
                             sheng_fpc_cancel_cb cancelled, void *cancel_ctx,
                             int32_t *ta_status);
int sheng_fpc_capture_image(sheng_fpc_client *c, int32_t *ta_status);
int sheng_fpc_wait_touch_ex(sheng_fpc_client *c, unsigned timeout_ms, unsigned poll_ms,
                            sheng_fpc_cancel_cb cancelled, void *cancel_ctx,
                            int32_t *ta_status);
int sheng_fpc_check_lost(sheng_fpc_client *c, int *lost, int32_t *ta_status);
int sheng_fpc_wait_release(sheng_fpc_client *c, unsigned max_ms);
int sheng_fpc_enroll_step(sheng_fpc_client *c, uint32_t *remaining, int32_t *ta_status);

/* Matching. */
int sheng_fpc_begin_identify(sheng_fpc_client *c, uint32_t *enrolled_count, int32_t *ta_status);
int sheng_fpc_identify(sheng_fpc_client *c, uint32_t *matched_fid, uint32_t *matched,
                       int32_t *ta_status);
int sheng_fpc_identify_update(sheng_fpc_client *c, int *updated);

/* Arm the one-shot AKS BioUnlocked state after a real forUnlock match. */
int sheng_fpc_arm_bio_unlock(sheng_fpc_client *c);

#define SHENG_FPC_ACM_MAX_CTX 256u
typedef struct {
    uint32_t user_id;
    uint8_t identity_uuid[16];
    uint8_t catacomb_uuid[16];
    uint8_t db_hash[32];
    uint8_t keybag_uuid[16];
    uint32_t acm_context_len;
    uint8_t acm_context[SHENG_FPC_ACM_MAX_CTX];
} sheng_fpc_acm_match;

/* Add a BiometryMatched credential to coreauthd's ACM context. */
int sheng_fpc_add_acm_match(sheng_fpc_client *c, const sheng_fpc_acm_match *match);

/* Template listing / deletion. */
int sheng_fpc_list(sheng_fpc_client *c, sheng_fpc_fid *out, uint32_t max, uint32_t *count,
                   int32_t *ta_status);
int sheng_fpc_delete(sheng_fpc_client *c, uint32_t fid, int32_t *ta_status);
int sheng_fpc_save_db(sheng_fpc_client *c);

#ifdef __cplusplus
}
#endif

#endif /* SHENG_FPC_BRIDGE_H */
