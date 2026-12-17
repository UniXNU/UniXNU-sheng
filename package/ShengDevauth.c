/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The devauth session (ShengDevauth.h): the call sequence into QTEE and the local objects QTEE calls back. Arguments of a callback
 * come checked against the outbound buffer by qtee_invoke; here each op also checks their shape before it touches them. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "ShengDevauth.h"

enum {StepClientEnv = 1, StepListenerService, StepRegister, StepLoader, StepLoad, StepToken};
enum {RootClientEnv = 5, ClientOpen = 0, RegisterListener = 0, LoaderLoadFromBuffer = 1, AppSendRequest = 0};
enum {PrimordialMapRegion = 0, PrimordialYield = 1, PrimordialSleep = 2};
enum {ListenerRequest = 0, ListenerWait = 1};
#define MAPPING_INFO 20u   /* {u64 pa, u64 len, u32 perms}, packed */
#define PERM_RW 6u         /* QTEE's read 4 | write 2 */
#define REQ_LEN 128u
#define DIST_NAME 256u

static uint32_t le32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static void put_le(uint8_t *p, uint64_t v, unsigned n) {for (unsigned i = 0; i < n; ++i) p[i] = (uint8_t)(v >> (8 * i));}

/* The loader's and the 0x2020 command's buffers: file scope, the kernel thread's stack is small. */
static uint8_t request[REQ_LEN], request_out[REQ_LEN], response_out[REQ_LEN], dist_name[DIST_NAME];
static const uint8_t zero_rsp[REQ_LEN];
static const uint8_t app_name[8] = "devauth";   /* 8 bytes with the NUL: the loader is given the size of a pointer */
#define TOKEN_END 24u   /* rsp_out holds the status at [0..3] and the token at [8..23] */
#define PAGE_MASK 0xfffu

/* The listener memory under any of its ids: the registration's, the probe's, or a mapping object handed out. */
static int is_listener_memory(const struct sheng_devauth *d, uint32_t id)
{
    return id == SHENG_DEVAUTH_RPMB_MEM || id == SHENG_DEVAUTH_PROBE_MEM || (id >= SHENG_DEVAUTH_RPMB_MAP && id < d->next_map);
}

/* MAP_REGION (OB mapping info, IO memory object, OO mapping object), YIELD, SLEEP (IB u32 ms). */
static int32_t primordial(struct sheng_devauth *d, struct qtee_callback *cb)
{
    struct qtee_arg *a = cb->args;
    switch (cb->op) {
    case PrimordialMapRegion: {
        /* Only the listener memory maps. As Linux: the mapping info fills the first 20 bytes and the OB keeps the size QTEE gave; the
         * mapping object is the same memory under a fresh id (ENOSPC, which QTEE sees as BUSY, once the ids run out). */
        if (cb->n != 3 || a[0].type != QteeOB || a[0].size < MAPPING_INFO || a[1].type != QteeIO ||
            !is_listener_memory(d, a[1].object) || a[2].type != QteeOO) return -22;
        if (d->next_map >= SHENG_DEVAUTH_MAP_END) {++d->map_refusals; return -28;}
        uint8_t *info = a[0].buf;
        put_le(info, d->rpmb_pa, 8);
        put_le(info + 8, d->rpmb_size, 8);
        put_le(info + 16, PERM_RW, 4);
        a[2].object = d->next_map++;
        return 0;
    }
    case PrimordialYield:
        if (d->sleep_ms) d->sleep_ms(d, 1);
        return 0;
    case PrimordialSleep:
        if (cb->n != 1 || a[0].type != QteeIB || a[0].size < 4) return -22;
        if (d->sleep_ms) d->sleep_ms(d, le32(a[0].buf));
        return 0;
    default:
        return -22;
    }
}

/* IListenerCBO: request(out u32[] embeddedBufOffsets, out u32 is64, out 4 memory objects) serves the request in the listener memory;
 * wait() returns at once, as there is one listener thread. */
static int32_t listener(struct sheng_devauth *d, struct qtee_callback *cb)
{
    struct qtee_arg *a = cb->args;
    if (cb->op == ListenerWait) return 0;
    if (cb->op != ListenerRequest || cb->n != 6 || a[0].type != QteeOB || a[1].type != QteeOB || a[1].size < 4) return -22;
    for (unsigned i = 2; i < 6; ++i)
        if (a[i].type != QteeOO) return -22;
    if (sheng_rpmb_dispatch(&d->storage, d->rpmb, d->rpmb_size, &d->rpmb_stats) != 0) return -22;
    /* No embedded buffers, no memory objects. */
    a[0].size = 0;
    put_le(a[1].buf, 0, 4);
    a[1].size = 4;
    for (unsigned i = 2; i < 6; ++i) a[i].object = QTEE_OBJ_NULL;
    return 0;
}

static int32_t devauth_dispatch(void *ctx, struct qtee_callback *cb)
{
    struct sheng_devauth *d = ctx;
    switch (cb->cxt) {
    case SHENG_DEVAUTH_PRIMORDIAL: return primordial(d, cb);
    case SHENG_DEVAUTH_RPMB_CBO: return listener(d, cb);
    case SHENG_DEVAUTH_PROBE_CBO: return cb->op == ListenerWait ? 0 : -22;   /* waits as the listener does, serves nothing */
    /* The listener memory, its mapping objects and the probe's memory take only RELEASE and RETAIN, which qtee_invoke answers
     * before dispatch; any other op on them is refused, as Linux refuses it. So is any op on an object this side does not host.
     * QTEE sees UNAVAIL. */
    default: return -22;
    }
}

void sheng_devauth_init(struct sheng_devauth *d)
{
    if (!d) return;
    d->qtee.ctx = d, d->qtee.dispatch = devauth_dispatch;
    d->client_env = d->register_obj = d->loader = d->app = QTEE_OBJ_NULL;
    d->stage = DevauthNone, d->failed_step = 0, d->last_result = 0, d->last_scm = 0;
    memset(&d->rpmb_stats, 0, sizeof d->rpmb_stats);
    d->tokens = d->token_failures = 0;
    d->next_map = SHENG_DEVAUTH_RPMB_MAP, d->map_refusals = 0;
    d->probe_tried = 0, d->probe_result = 0, d->probe_scm = 0;
}

static int fail(struct sheng_devauth *d, uint8_t step, int32_t result, int scm, int fatal)
{
    d->failed_step = step, d->last_result = result, d->last_scm = scm;
    if (fatal) d->stage = DevauthFailed;
    return -5;
}

/* One invoke; with out, its last argument is the OO that must come back non-NULL. */
static int step(struct sheng_devauth *d, uint8_t which, uint32_t cxt, uint32_t op, struct qtee_arg *a, unsigned n, uint32_t *out)
{
    int32_t result = 0;
    int err = qtee_invoke(&d->qtee, cxt, op, a, n, &result);
    if (err || result) return fail(d, which, result, err, 1);
    if (out && a[n - 1].object == QTEE_OBJ_NULL) return fail(d, which, 0, 0, 1);
    if (out) *out = a[n - 1].object;
    return 0;
}

/* client_env op 0: IB u32 service id → OO service object. */
static int open_service(struct sheng_devauth *d, uint8_t which, uint32_t id, uint32_t *out)
{
    uint8_t v[4];
    put_le(v, id, 4);
    struct qtee_arg a[2] = {{QteeIB, v, 4, 0}, {QteeOO, NULL, 0, 0}};
    return step(d, which, d->client_env, ClientOpen, a, 2, out);
}

/* After QTEE refused the RPMB listener's registration with a result (ShengDevauth.h): one registration of an unused id. */
static void probe_registration(struct sheng_devauth *d)
{
    uint8_t id[4];
    int32_t result = 0;
    if (d->last_scm || !d->last_result) return;
    put_le(id, SHENG_DEVAUTH_PROBE_LISTENER, 4);
    struct qtee_arg reg[3] = {{QteeIB, id, 4, 0}, {QteeIO, NULL, 0, SHENG_DEVAUTH_PROBE_CBO},
                              {QteeIO, NULL, 0, SHENG_DEVAUTH_PROBE_MEM}};
    d->probe_scm = qtee_invoke(&d->qtee, d->register_obj, RegisterListener, reg, 3, &result);
    d->probe_result = d->probe_scm ? 0 : result;
    d->probe_tried = 1;
}

int sheng_devauth_open(struct sheng_devauth *d)
{
    if (!d || d->qtee.dispatch != devauth_dispatch || d->qtee.ctx != d || d->stage != DevauthNone || !d->rpmb ||
        d->rpmb_size < SHENG_RPMB_BUF_LEN || ((d->rpmb_pa | d->rpmb_size) & PAGE_MASK)) return -22;
    /* A NULL credential gets the kernel's privileged client env. */
    struct qtee_arg env[2] = {{QteeIO, NULL, 0, QTEE_OBJ_NULL}, {QteeOO, NULL, 0, 0}};
    if (step(d, StepClientEnv, QTEE_OBJ_ROOT, RootClientEnv, env, 2, &d->client_env)) return -5;
    d->stage = DevauthClientEnv;
    if (open_service(d, StepListenerService, SHENG_DEVAUTH_CLIENT_REGISTER_LISTENER, &d->register_obj)) return -5;
    uint8_t id[4];
    put_le(id, SHENG_RPMB_LISTENER, 4);
    struct qtee_arg reg[3] = {{QteeIB, id, 4, 0}, {QteeIO, NULL, 0, SHENG_DEVAUTH_RPMB_CBO}, {QteeIO, NULL, 0, SHENG_DEVAUTH_RPMB_MEM}};
    if (step(d, StepRegister, d->register_obj, RegisterListener, reg, 3, NULL)) {
        probe_registration(d);
        return -5;
    }
    d->stage = DevauthListener;
    return 0;
}

int sheng_devauth_load(struct sheng_devauth *d, const uint8_t *elf, uint32_t size)
{
    if (!d || d->stage != DevauthListener || !elf || !size) return -22;
    if (open_service(d, StepLoader, SHENG_DEVAUTH_CLIENT_APP_LOADER, &d->loader)) return -5;
    memset(dist_name, 0, sizeof dist_name);
    /* loadFromBuffer(in elf, in name, out dist_name) → app controller; qtee_build_invoke copies elf, never writes it. */
    struct qtee_arg a[4] = {{QteeIB, (void *)(uintptr_t)elf, size, 0}, {QteeIB, (void *)(uintptr_t)app_name, sizeof app_name, 0},
                            {QteeOB, dist_name, sizeof dist_name, 0}, {QteeOO, NULL, 0, 0}};
    if (step(d, StepLoad, d->loader, LoaderLoadFromBuffer, a, 4, &d->app)) return -5;
    d->stage = DevauthLoaded;
    return 0;
}

void sheng_devauth_request(const uint8_t uid[16], const uint8_t challenge[16], uint8_t req[128])
{
    static const char hex[] = "0123456789ABCDEF";
    if (!uid || !challenge || !req) return;
    memset(req, 0, REQ_LEN);
    put_le(req, 1, 4);
    put_le(req + 4, SHENG_DEVAUTH_OFFLINE_TOKEN, 4);
    for (unsigned i = 0; i < 16; ++i) req[12 + 2 * i] = (uint8_t)hex[uid[i] >> 4], req[13 + 2 * i] = (uint8_t)hex[uid[i] & 0xf];
    memcpy(req + 44, "00000002", 8);   /* key meta */
    memcpy(req + 52, challenge, 16);
}

int sheng_devauth_token(struct sheng_devauth *d, const uint8_t uid[16], const uint8_t challenge[16], uint8_t token[16])
{
    int32_t result = 0;
    uint8_t is64[4];
    int err, ok;
    if (!d || d->stage != DevauthLoaded || !uid || !challenge || !token) return -22;
    sheng_devauth_request(uid, challenge, request);
    memset(request_out, 0, sizeof request_out);
    memset(response_out, 0, sizeof response_out);
    put_le(is64, 1, 4);
    /* sendRequest(in req, in rsp, in embeddedBufOffsets, in is64, out req, out rsp, 4 NULL memory objects) */
    struct qtee_arg a[10] = {
        {QteeIB, request, REQ_LEN, 0}, {QteeIB, (void *)(uintptr_t)zero_rsp, REQ_LEN, 0},
        {QteeIB, NULL, 0, 0}, {QteeIB, is64, 4, 0},
        {QteeOB, request_out, REQ_LEN, 0}, {QteeOB, response_out, REQ_LEN, 0},
        {QteeIO, NULL, 0, QTEE_OBJ_NULL}, {QteeIO, NULL, 0, QTEE_OBJ_NULL},
        {QteeIO, NULL, 0, QTEE_OBJ_NULL}, {QteeIO, NULL, 0, QTEE_OBJ_NULL},
    };
    err = qtee_invoke(&d->qtee, d->app, AppSendRequest, a, 10, &result);
    /* a[5].size is what QTEE reported for rsp_out (qtee_read_invoke sets it after a 0 result). */
    int whole = !err && !result && a[5].size >= TOKEN_END;
    uint32_t status = whole ? le32(response_out) : 0;
    ok = whole && (status == 0 || status == SHENG_DEVAUTH_FS_UNAVAILABLE);
    if (ok) {
        memcpy(token, response_out + 8, 16);
        ++d->tokens;
    } else {
        memset(token, 0, 16);
        ++d->token_failures;
        /* An SMC that failed leaves QTEE in an unknown state; a refused challenge or a short response leaves the application
         * loaded. A short response is recorded with result and scm 0, a refused status as last_result. */
        fail(d, StepToken, result ? result : (int32_t)status, err, err != 0);
    }
    memset(request, 0, sizeof request);
    memset(request_out, 0, sizeof request_out);
    memset(response_out, 0, sizeof response_out);
    if (d->qtee.in) memset(d->qtee.in, 0, d->qtee.in_size);
    return ok ? 0 : -5;
}
