/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The keyboard cover's offline token from the tablet's own devauth trusted application. One session drives QTEE through qtee_invoke:
 * the kernel's privileged client env (ROOT op 5 with a NULL credential), the RPMB listener (0x2000) registered with its shared memory,
 * the QSEECom-compatible app loader (service 122) loading devauth from a buffer, then the application's command 0x2020 once per
 * challenge. While QTEE runs it calls back into the local objects this session hosts: the primordial object (map the listener memory,
 * yield, sleep), the RPMB listener (serve a request with sheng_rpmb_dispatch), and the listener memory and its mapping objects, which
 * take only RELEASE and RETAIN (any other op on them is refused, as Linux refuses it). Every object sent to QTEE has an id of its own,
 * as Linux gives each object it sends a fresh id. Plain C shared by the kernel and the host tests; the SMC, the shared
 * memory and the storage belong to the caller. Not re-entrant: the 0x2020 buffers and
 * the RPMB dispatcher's cache are file-scope, so one session on one thread (the devauth thread). */
#ifndef SHENG_DEVAUTH_H
#define SHENG_DEVAUTH_H
#include <stdint.h>
#include "QcomTeeMsg.h"
#include "ShengRpmb.h"

#define SHENG_DEVAUTH_PRIMORDIAL 0x80000000u
#define SHENG_DEVAUTH_RPMB_CBO 0x80000001u
#define SHENG_DEVAUTH_RPMB_MEM 0x80000002u
/* The listener memory's mapping objects, the OO of each MAP_REGION answer: the same memory under a fresh id, the first one this, the
 * next ones counting up below SHENG_DEVAUTH_MAP_END, as Linux qcomtee gives every object it sends QTEE a fresh id
 * (qcomtee_update_msg). Sending the memory object's id back, as cd28 did, is not proven wrong: it was one difference from Linux where
 * QTEE refused the registration with 1 after one callback. */
#define SHENG_DEVAUTH_RPMB_MAP 0x80000003u
#define SHENG_DEVAUTH_MAP_END 0x80000100u
/* The probe registration (sheng_devauth_open): an unused listener id, with a callback object and the same memory under ids of
 * their own. The probe's callback object answers wait and serves no request. */
#define SHENG_DEVAUTH_PROBE_LISTENER 0x2fffu
#define SHENG_DEVAUTH_PROBE_CBO 0x80000101u
#define SHENG_DEVAUTH_PROBE_MEM 0x80000102u
#define SHENG_DEVAUTH_CLIENT_REGISTER_LISTENER 87u
#define SHENG_DEVAUTH_CLIENT_APP_LOADER 122u
#define SHENG_DEVAUTH_OFFLINE_TOKEN 0x2020u
#define SHENG_DEVAUTH_FS_UNAVAILABLE 0xaa00000du
enum sheng_devauth_stage {DevauthNone, DevauthClientEnv, DevauthListener, DevauthLoaded, DevauthFailed};
struct sheng_devauth {
    struct qtee_session qtee;                 /* in/out buffers, smc set by the caller; dispatch set by sheng_devauth_init */
    struct sheng_rpmb_storage storage;
    uint8_t *rpmb; uint32_t rpmb_size; uint64_t rpmb_pa;     /* the listener's shared memory (>= SHENG_RPMB_BUF_LEN) */
    void (*sleep_ms)(void *ctx, uint32_t ms);                /* primordial SLEEP / YIELD */
    uint32_t client_env, register_obj, loader, app;
    uint8_t stage;
    int32_t last_result; int last_scm;        /* what the failing step got */
    uint8_t failed_step;
    struct sheng_rpmb_stats rpmb_stats;
    uint32_t tokens, token_failures;
    uint32_t next_map;                        /* the next mapping object id */
    uint32_t map_refusals;                    /* MAP_REGION answers refused because the mapping ids ran out (never reclaimed) */
    uint8_t probe_tried; int32_t probe_result; int probe_scm;   /* the probe registration: tried, QTEE's result, qtee_invoke's error */
};

/* Sets qtee.dispatch and qtee.ctx = d (so smc and sleep_ms are called with d) and clears the session state: objects, stage, the
 * failure record, rpmb_stats, the token counters, the mapping ids and the probe. The caller's fields (qtee buffers and smc,
 * storage, rpmb*, sleep_ms) stay, before or after. sleep_ms may be NULL: YIELD and SLEEP then return at once. It releases no QTEE
 * object: the client env, the listener registration and the application of an earlier session stay in QTEE, so a second session
 * needs a fresh QTEE (registering listener 0x2000 again would be refused). */
void sheng_devauth_init(struct sheng_devauth *d);

/* Each step below returns 0, -22 when called out of order (open needs DevauthNone, load DevauthListener, token DevauthLoaded) or with
 * bad arguments (open also needs rpmb, and rpmb_pa and rpmb_size page-aligned), which changes nothing, or -5 when QTEE refused:
 * failed_step (1 client_env, 2 open listener service, 3 register, 4 open loader, 5 load, 6 token), last_result (QTEE's result, or the
 * application's status for 6) and last_scm (qtee_invoke's error) say how.
 * Success with a NULL object where one is due, or a token response shorter than 24 bytes, fails with result and scm 0.
 * When QTEE refuses the registration with a result (not an SMC failure), open registers SHENG_DEVAUTH_PROBE_LISTENER once and keeps
 * what came back in probe_*: QTEE taking it says listener 0x2000 itself is refused (registered already, by firmware before this
 * kernel, say). The same refusal points at the registration path, or at the memory: QTEE may still hold it, mapped, from the refused
 * attempt (it releases what it was given in its own time; qtee.releases counts what it released). Diagnostic only: the session
 * stays failed with step 3's record. A failure moves the stage to DevauthFailed, except a token that QTEE or the application
 * refused or answered short: the application stays loaded and takes the next challenge. */
int sheng_devauth_open(struct sheng_devauth *d);                                   /* ROOT op 5 → client_env; listener registration */
int sheng_devauth_load(struct sheng_devauth *d, const uint8_t *elf, uint32_t size); /* loader op 1 → app */
/* token is rsp_out[8..23] when QTEE's result is 0, QTEE reports at least 24 bytes of rsp_out, and the status le32(rsp_out[0..3]) is 0
 * or SHENG_DEVAUTH_FS_UNAVAILABLE (the application found no file system listener to keep the uid in; the token is still good);
 * otherwise zeroed. The uid goes only into the request; the request buffers and qtee.in are wiped after the invoke. */
int sheng_devauth_token(struct sheng_devauth *d, const uint8_t uid[16], const uint8_t challenge[16], uint8_t token[16]);
/* exposed for the test: the 128-byte 0x2020 request */
void sheng_devauth_request(const uint8_t uid[16], const uint8_t challenge[16], uint8_t req[128]);

#endif
