/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The QTEE object invocation codec and callback loop (QcomTeeMsg.h). Every offset, size and count read from a buffer QTEE writes is
 * checked against that buffer's size in 64-bit arithmetic before it is used. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "QcomTeeMsg.h"

#define INVOKE_HDR 12u     /* cxt, op, counts */
#define CALLBACK_HDR 16u   /* result, cxt, op, counts */
#define RELEASE_HDR 12u    /* async release: version, op, count, then count ids */

static uint32_t rd32(const uint8_t *p) {uint32_t v; memcpy(&v, p, 4); return v;}
static void wr32(uint8_t *p, uint32_t v) {memcpy(p, &v, 4);}
static uint64_t align8(uint64_t v) {return (v + 7) & ~(uint64_t)7;}
static unsigned count_of(uint32_t counts, unsigned type) {return counts >> (4 * type) & 0xf;}
static int is_buffer(unsigned type) {return type == QteeIB || type == QteeOB;}

/* The type of argument i under counts. */
static unsigned type_at(uint32_t counts, unsigned i)
{
    unsigned t = 0;
    while (t < QteeOO && i >= count_of(counts, t)) i -= count_of(counts, t++);
    return t;
}

/* counts for args in the order IB*, OB*, IO*, OO*, at most 15 of a type; buffers with room need a pointer. */
static int encode_counts(const struct qtee_arg *args, unsigned n, uint32_t *counts)
{
    unsigned per[4] = {0, 0, 0, 0}, last = QteeIB;
    if (n > QTEE_MAX_ARGS || (n && !args)) return -22;
    for (unsigned i = 0; i < n; ++i) {
        unsigned t = args[i].type;
        if (t > QteeOO || t < last || ++per[t] > 15 || (is_buffer(t) && args[i].size && !args[i].buf)) return -22;
        last = t;
    }
    *counts = per[0] | per[1] << 4 | per[2] << 8 | per[3] << 12;
    return 0;
}

int qtee_build_invoke(uint8_t *in, uint32_t in_size, uint32_t cxt, uint32_t op, const struct qtee_arg *args, unsigned n)
{
    uint32_t counts;
    uint64_t at;
    if (!in || encode_counts(args, n, &counts)) return -22;
    if (INVOKE_HDR + 8u * n > in_size) return -7;
    at = align8(INVOKE_HDR + 8u * n);
    for (unsigned i = 0; i < n; ++i)
        if (is_buffer(args[i].type)) at += align8(args[i].size);
    if (at > in_size) return -7;
    at = align8(INVOKE_HDR + 8u * n);
    for (unsigned i = 0; i < n; ++i) {
        uint8_t *slot = in + INVOKE_HDR + 8u * i;
        uint32_t w0 = 0, w1 = 0;
        if (is_buffer(args[i].type)) {
            w0 = (uint32_t)at, w1 = args[i].size;
            if (args[i].type == QteeIB && w1) memcpy(in + at, args[i].buf, w1);
            at += align8(w1);
        } else if (args[i].type == QteeIO) {
            w0 = args[i].object;
        }
        wr32(slot, w0), wr32(slot + 4, w1);
    }
    wr32(in, cxt), wr32(in + 4, op), wr32(in + 8, counts);
    return 0;
}

int qtee_read_invoke(const uint8_t *in, uint32_t in_size, struct qtee_arg *args, unsigned n)
{
    uint32_t counts, word[QTEE_MAX_ARGS][2];   /* each slot is read once: what is checked is what is used */
    if (!in || encode_counts(args, n, &counts) || INVOKE_HDR + 8u * n > in_size) return -22;
    for (unsigned i = 0; i < n; ++i) {
        word[i][0] = rd32(in + INVOKE_HDR + 8u * i), word[i][1] = rd32(in + INVOKE_HDR + 8u * i + 4);
        if (args[i].type == QteeOB && (word[i][1] > args[i].size || (uint64_t)word[i][0] + word[i][1] > in_size)) return -22;
    }
    for (unsigned i = 0; i < n; ++i) {
        if (args[i].type == QteeOB) {
            if (word[i][1]) memcpy(args[i].buf, in + word[i][0], word[i][1]);
            args[i].size = word[i][1];
        } else if (args[i].type == QteeOO) {
            args[i].object = word[i][0];
        }
    }
    return 0;
}

/* The argument count of the callback in out when its header and argument table fit, else -1. Bits above the four counts are
 * ignored, as QTEE's other clients do. */
static int callback_args(const uint8_t *out, uint32_t out_size, uint32_t *counts)
{
    unsigned n;
    if (!out || out_size < CALLBACK_HDR) return -1;
    *counts = rd32(out + 12) & 0xffff;
    n = count_of(*counts, QteeIB) + count_of(*counts, QteeOB) + count_of(*counts, QteeIO) + count_of(*counts, QteeOO);
    return CALLBACK_HDR + 8u * n > out_size ? -1 : (int)n;
}

int qtee_parse_callback(uint8_t *out, uint32_t out_size, struct qtee_callback *cb)
{
    uint32_t counts;
    int n = callback_args(out, out_size, &counts);
    if (!cb || n < 0 || (unsigned)n > QTEE_MAX_ARGS) return -22;
    for (unsigned i = 0; i < (unsigned)n; ++i) {
        const uint8_t *slot = out + CALLBACK_HDR + 8u * i;
        struct qtee_arg *a = &cb->args[i];
        *a = (struct qtee_arg){(uint8_t)type_at(counts, i), NULL, 0, 0};
        if (is_buffer(a->type)) {
            uint32_t off = rd32(slot), size = rd32(slot + 4);
            if ((uint64_t)off + size > out_size) return -22;
            a->buf = out + off, a->size = size;
        } else if (a->type == QteeIO) {
            a->object = rd32(slot);
        }
    }
    cb->cxt = rd32(out + 4), cb->op = rd32(out + 8) & 0xffff, cb->n = (unsigned)n;
    return 0;
}

int qtee_finish_callback(uint8_t *out, uint32_t out_size, const struct qtee_callback *cb, int32_t result)
{
    uint32_t counts;
    int n;
    if (!out || out_size < CALLBACK_HDR) return -22;
    if (result == 0) {
        n = callback_args(out, out_size, &counts);
        if (!cb || n < 0 || (unsigned)n > QTEE_MAX_ARGS || (unsigned)n != cb->n) goto refuse;
        for (unsigned i = 0; i < cb->n; ++i)
            if (cb->args[i].type != type_at(counts, i) ||
                (cb->args[i].type == QteeOB && cb->args[i].size > rd32(out + CALLBACK_HDR + 8u * i + 4))) goto refuse;
        for (unsigned i = 0; i < cb->n; ++i) {
            uint8_t *slot = out + CALLBACK_HDR + 8u * i;
            if (cb->args[i].type == QteeOB) wr32(slot + 4, cb->args[i].size);
            else if (cb->args[i].type == QteeOO) wr32(slot, cb->args[i].object);
        }
    }
    wr32(out, (uint32_t)result);
    return 0;
refuse:
    wr32(out, (uint32_t)QTEE_ERR_UNAVAIL);
    return -22;
}

unsigned qtee_drain_async(uint8_t *out, uint32_t out_size, int answering_callback)
{
    uint64_t start = 0, at;
    unsigned released = 0;
    if (!out) return 0;
    if (answering_callback) {
        uint32_t counts;
        int n = callback_args(out, out_size, &counts);
        if (n < 0) return 0;
        start = CALLBACK_HDR + 8u * (unsigned)n;
        for (unsigned i = 0; i < count_of(counts, QteeIB) + count_of(counts, QteeOB); ++i)
            start += align8(rd32(out + CALLBACK_HDR + 8u * i + 4));
        if (start > out_size) return 0;
    }
    for (at = start; at + RELEASE_HDR <= out_size;) {
        const uint8_t *m = out + at;
        uint32_t count;
        /* Version 0 marks unused space; major version 1 is the only one; release is the only op. */
        if (rd32(m) >> 16 != 1 || rd32(m + 4) != QTEE_OP_RELEASE) break;
        count = rd32(m + 8);
        if (count > (out_size - at - RELEASE_HDR) / 4) break;
        released += count;
        at += align8(RELEASE_HDR + 4ull * count);
    }
    memset(out + start, 0, (size_t)(out_size - start));
    return released;
}

/* QTEE's code for a callback result, as Linux's qcomtee_msg_set_result maps it: 0 and positives (user-defined errors) pass, negative
 * errno values are transport errors. */
static int32_t callback_result(int32_t r)
{
    switch (r) {
    case -12: return QTEE_ERR_KMEM;                 /* ENOMEM */
    case -19: return QTEE_ERR_DEFUNCT;              /* ENODEV */
    case -28: case -16: return QTEE_ERR_BUSY;       /* ENOSPC, EBUSY */
    case -9: case -22: return QTEE_ERR_UNAVAIL;     /* EBADF, EINVAL */
    default: return r < 0 ? QTEE_ERR_ERROR : r;
    }
}

static void answer_callback(struct qtee_session *s, struct qtee_callback *cb)
{
    uint32_t cxt = rd32(s->out + 4), op = rd32(s->out + 8) & 0xffff;
    int32_t r = -22;   /* refused as Linux refuses it: EINVAL, which QTEE sees as UNAVAIL */
    if (!(cxt & QTEE_OBJ_LOCAL)) {
        /* NULL or an object QTEE hosts: not ours to run. */
    } else if (op == QTEE_OP_RELEASE || op == QTEE_OP_RETAIN) {
        s->releases += op == QTEE_OP_RELEASE;
        r = 0;
    } else if (qtee_parse_callback(s->out, s->out_size, cb) == 0) {
        cb->cxt = cxt, cb->op = op;   /* the values checked above */
        r = s->dispatch ? s->dispatch(s->ctx, cb) : -22;
        qtee_finish_callback(s->out, s->out_size, cb, callback_result(r));
        return;
    }
    wr32(s->out, (uint32_t)callback_result(r));
}

/* The size of the first OB of the callback in s->out, before it is answered; 0 without one or when the argument table does not fit. */
static uint32_t first_ob_size(const struct qtee_session *s)
{
    uint32_t counts;
    if (callback_args(s->out, s->out_size, &counts) < 0 || !count_of(counts, QteeOB)) return 0;
    return rd32(s->out + CALLBACK_HDR + 8u * count_of(counts, QteeIB) + 4);
}

/* The record of the callback in s->out once its answer is written (QcomTeeMsg.h); ob is first_ob_size from before the answer. */
static void record_callback(const struct qtee_session *s, struct qtee_callback_record *r, uint32_t ob)
{
    const uint8_t *out = s->out;
    uint32_t counts;
    *r = (struct qtee_callback_record){rd32(out + 4), rd32(out + 8), rd32(out + 12), ob, 0, 0, (int32_t)rd32(out)};
    if (callback_args(out, s->out_size, &counts) < 0) return;
    unsigned io_at = count_of(counts, QteeIB) + count_of(counts, QteeOB), oo_at = io_at + count_of(counts, QteeIO);
    if (count_of(counts, QteeIO)) r->io = rd32(out + CALLBACK_HDR + 8u * io_at);
    if (count_of(counts, QteeOO)) r->oo = rd32(out + CALLBACK_HDR + 8u * oo_at);
}

int qtee_invoke(struct qtee_session *s, uint32_t cxt, uint32_t op, struct qtee_arg *args, unsigned n, int32_t *result)
{
    struct qtee_callback cb;
    uint64_t type = 0;
    int64_t res = 0;
    int err;
    if (!s || !s->smc || !result || !s->out || s->out_size < CALLBACK_HDR) return -22;
    err = qtee_build_invoke(s->in, s->in_size, cxt, op, args, n);
    if (err) return err;
    /* QTEE reads unused outbound space as no async messages. */
    memset(s->out, 0, s->out_size);
    ++s->invokes;
    for (unsigned answered = 0;; ++answered) {
        err = s->smc(s->ctx, answered > 0, &type, &res);
        if (err) return err;
        if (type != QTEE_RESULT_CALLBACK) break;
        if (answered == QTEE_MAX_CALLBACKS) return QTEE_ERR_TOO_MANY_CALLBACKS;
        ++s->callbacks;
        s->releases += qtee_drain_async(s->out, s->out_size, 1);
        const uint32_t ob = first_ob_size(s);
        answer_callback(s, &cb);
        if (s->callbacks - 1u < QTEE_CALLBACK_LOG) record_callback(s, &s->log[s->callbacks - 1u], ob);
    }
    s->releases += qtee_drain_async(s->out, s->out_size, 0);
    *result = (int32_t)res;
    if (*result == 0 && qtee_read_invoke(s->in, s->in_size, args, n)) *result = QTEE_ERR_UNAVAIL;
    return 0;
}
