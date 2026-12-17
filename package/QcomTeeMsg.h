/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The Qualcomm TEE (QTEE) object invocation transport. An invocation of a QTEE object goes in the inbound buffer as
 * {u32 cxt, op, counts; args[n]}; QTEE asks this side to run a callback through the outbound buffer as {u32 result, cxt, op, counts;
 * args[n]}; asynchronous messages (object releases) share the outbound buffer's unused tail. counts holds four 4-bit counts,
 * IB | OB << 4 | IO << 8 | OO << 12, and the args come in that order. A buffer arg is {u32 offset, size} into its own message, with
 * payloads 8-byte aligned after the argument table; an object arg is {u32 id}. Plain C shared by the kernel and the host tests: the
 * SMC itself, physical addresses and cache maintenance belong to the session's smc. */
#ifndef QCOM_TEE_MSG_H
#define QCOM_TEE_MSG_H
#include <stddef.h>
#include <stdint.h>

#define QTEE_OBJ_NULL 0u
#define QTEE_OBJ_ROOT 1u
#define QTEE_OBJ_LOCAL 0x80000000u        /* the NS bit: objects this side hosts */
#define QTEE_OP_RELEASE 0xffffu
#define QTEE_OP_RETAIN 0xfffeu
#define QTEE_RESULT_CALLBACK 3u           /* response type: the out buffer holds a callback request */
#define QTEE_MAX_ARGS 16u
#define QTEE_MAX_CALLBACKS 1024u          /* callbacks answered in one invocation before the loop gives up */
#define QTEE_ERR_TOO_MANY_CALLBACKS (-62) /* qtee_invoke's return after QTEE_MAX_CALLBACKS callbacks */
/* Results in QTEE's codes, as written back for a callback. */
#define QTEE_ERR_ERROR 1                  /* non-specific error */
#define QTEE_ERR_DEFUNCT (-90)            /* the object no longer exists */
#define QTEE_ERR_UNAVAIL (-96)            /* the request could not be processed */
#define QTEE_ERR_KMEM (-97)               /* out of memory on this side */
#define QTEE_ERR_BUSY (-99)               /* the object is busy */

enum qtee_arg_type {QteeIB, QteeOB, QteeIO, QteeOO};
struct qtee_arg {uint8_t type; void *buf; uint32_t size; uint32_t object;};   /* OB: size in = room, out = bytes written; OO: object out */

/* Lays an invocation into in (args ordered IB*, OB*, IO*, OO*; returns 0, or -22 for bad order/count, -7 if it does not fit). */
int qtee_build_invoke(uint8_t *in, uint32_t in_size, uint32_t cxt, uint32_t op, const struct qtee_arg *args, unsigned n);
/* After success: copies each OB back (size from the message, never above the room given) and each OO object id. The slots are read
 * in the layout of args; the counts word in the message is not read back. Returns 0, or -22 with args untouched when args are
 * invalid, an OB size is above its room or a buffer lies outside in. */
int qtee_read_invoke(const uint8_t *in, uint32_t in_size, struct qtee_arg *args, unsigned n);

/* A callback request in out: validates counts and every buffer arg against out_size; fills args (buf points into out). op loses the
 * transport bits (op & 0xffff). Returns 0 or -22. */
struct qtee_callback {uint32_t cxt, op; unsigned n; struct qtee_arg args[QTEE_MAX_ARGS];};
int qtee_parse_callback(uint8_t *out, uint32_t out_size, struct qtee_callback *cb);
/* Writes result, the OB sizes (each <= the size QTEE gave) and the OO ids back into the callback message; sizes and ids only when
 * result is 0. If cb does not fit the message, writes QTEE_ERR_UNAVAIL instead, leaves the args alone and returns -22. */
int qtee_finish_callback(uint8_t *out, uint32_t out_size, const struct qtee_callback *cb, int32_t result);
/* Scans the async messages (from 0 when not answering a callback, else after the callback message) and zeroes that tail; returns
 * how many object releases it read. A callback message that leaves no tail inside out is not touched. */
unsigned qtee_drain_async(uint8_t *out, uint32_t out_size, int answering_callback);

/* A callback as QTEE sent it and what went back, for diagnostics: the cxt, op and counts words as they came (transport bits kept), the
 * size of the first OB as QTEE gave it (before the answer), the id in the first IO slot and in the first OO slot after the answer (each
 * 0 when the message has none, or its argument table runs past the outbound buffer), and the result word written back. */
#define QTEE_CALLBACK_LOG 8u
struct qtee_callback_record {uint32_t cxt, op, counts, ob, io, oo; int32_t answer;};

/* The transport and the local objects, injected so the loop runs on the host. smc: 0 = INVOKE, 1 = CB_RSP; returns 0 and the
 * response type and result, or a negative SCM error. dispatch: a callback on a local object; returns the result to send back. */
struct qtee_session {
    uint8_t *in, *out; uint32_t in_size, out_size;
    void *ctx;
    int (*smc)(void *ctx, int callback_response, uint64_t *type, int64_t *result);
    int32_t (*dispatch)(void *ctx, struct qtee_callback *cb);
    uint32_t invokes, callbacks, releases;   /* counters; releases counts async releases and RELEASE callbacks */
    struct qtee_callback_record log[QTEE_CALLBACK_LOG];   /* the session's first callbacks, in order (callbacks says how many) */
};
/* Invokes cxt.op and answers every callback until QTEE returns; *result is QTEE's result (0 success). Returns 0 or the SCM error.
 * Callbacks on objects without QTEE_OBJ_LOCAL or with bad args are refused as -22, which goes back as QTEE_ERR_UNAVAIL; RELEASE and
 * RETAIN are answered with 0 here. dispatch's result goes back as Linux's qcomtee_msg_set_result maps it: 0 and positives as they
 * are, -12 KMEM, -19 DEFUNCT, -28 and -16 BUSY, -9 and -22 UNAVAIL, any other negative ERROR. A response whose outputs do not fit
 * args sets *result to QTEE_ERR_UNAVAIL. Also returns -22 for a session without buffers, the codes of qtee_build_invoke, and
 * QTEE_ERR_TOO_MANY_CALLBACKS after QTEE_MAX_CALLBACKS callbacks: QTEE is then left waiting for a callback response, so the session
 * must not be used again. dispatch must not invoke through the same session: the loop owns its buffers until it returns. */
int qtee_invoke(struct qtee_session *s, uint32_t cxt, uint32_t op, struct qtee_arg *args, unsigned n, int32_t *result);

#endif
