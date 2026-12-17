// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of the QTEE object invocation codec and callback loop (package/QcomTeeMsg.h) and the SCM function ids (package/QcomScm.h).
// The fake QTEE is the session's smc: it decodes the inbound message itself and answers by script, with results or a callback request.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../QcomScm.h"
#include "../QcomTeeMsg.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

static uint32_t get32(const uint8_t *p, uint32_t off) {uint32_t v; memcpy(&v, p + off, 4); return v;}
static void put32(uint8_t *p, uint32_t off, uint32_t v) {memcpy(p + off, &v, 4);}
static int all_zero(const uint8_t *p, size_t n) {for (size_t i = 0; i < n; ++i) if (p[i]) return 0; return 1;}

struct fake;
typedef int step_fn(struct fake *f, int cb_rsp, uint64_t *type, int64_t *result);
typedef int32_t dispatch_fn(struct fake *f, struct qtee_callback *cb);
struct fake {
    _Alignas(8) uint8_t in[512];
    _Alignas(8) uint8_t out[512];
    struct qtee_session s;
    step_fn *step;
    dispatch_fn *on_dispatch;
    unsigned calls, dispatched;
    int32_t mode;            /* per-test knob */
    uint32_t seen[4];        /* what the fake QTEE read back from the callback response */
};

static int fake_smc(void *ctx, int cb_rsp, uint64_t *type, int64_t *result)
{
    struct fake *f = ctx;
    int rc = f->step(f, cb_rsp, type, result);
    ++f->calls;
    return rc;
}

static int32_t fake_dispatch(void *ctx, struct qtee_callback *cb)
{
    struct fake *f = ctx;
    ++f->dispatched;
    return f->on_dispatch ? f->on_dispatch(f, cb) : 0;
}

static void fake_init(struct fake *f, step_fn *step, dispatch_fn *on_dispatch)
{
    memset(f, 0, sizeof *f);
    f->s = (struct qtee_session){.in = f->in, .out = f->out, .in_size = sizeof f->in, .out_size = sizeof f->out, .ctx = f,
                                 .smc = fake_smc, .dispatch = fake_dispatch};
    f->step = step;
    f->on_dispatch = on_dispatch;
}

static void fn_ids(void)
{
    CHECK(qcom_scm_fn_call(0, QCOM_SCM_OWNER_TRUSTED_OS, 6, 2) == 0x72000602u);
    CHECK(qcom_scm_fn_call(0, QCOM_SCM_OWNER_TRUSTED_OS, 6, 1) == 0x72000601u);
    CHECK(qcom_scm_fn_call(1, QCOM_SCM_OWNER_SIP, 6, 1) == 0xc2000601u);
    CHECK(qcom_scm_fn_call(0, QCOM_SCM_OWNER_SIP, 0x0c, 0x1c) == 0x42000c1cu);
    CHECK(qcom_scm_fn_call(0, QCOM_SCM_OWNER_SIP, 0x0c, 0x1e) == 0x42000c1eu);
    CHECK(qcom_scm_fn_call(1, QCOM_SCM_OWNER_SIP, 0x24, 3) == 0xc2002403u);
    CHECK(qcom_scm_fn_call(0, QCOM_SCM_OWNER_SIP, 0x24, 2) == 0x42002402u);
    CHECK(qcom_scm_args4(4, QCOM_SCM_RW, QCOM_SCM_VAL, QCOM_SCM_RW, QCOM_SCM_VAL) == 0x224u);
    CHECK(qcom_scm_args4(2, QCOM_SCM_RW, QCOM_SCM_VAL, QCOM_SCM_VAL, QCOM_SCM_VAL) == 0x22u);
    CHECK(qcom_scm_fn(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_INIT_IMAGE) == qcom_scm_fn_call(0, QCOM_SCM_OWNER_SIP, 2, 1));
}

/* The loader's op 1 shape: two input buffers, one output buffer, one output object. */
static uint8_t ib0[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
static uint8_t ib1[8] = {0xa0, 0xa1, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7};
static uint8_t ob[256];
static void loader_args(struct qtee_arg a[4])
{
    a[0] = (struct qtee_arg){QteeIB, ib0, sizeof ib0, 0};
    a[1] = (struct qtee_arg){QteeIB, ib1, sizeof ib1, 0};
    a[2] = (struct qtee_arg){QteeOB, ob, sizeof ob, 0};
    a[3] = (struct qtee_arg){QteeOO, NULL, 0, 0};
}

static void invoke_layout(void)
{
    _Alignas(8) uint8_t in[512];
    struct qtee_arg a[4];
    loader_args(a);
    memset(in, 0xee, sizeof in);
    CHECK(qtee_build_invoke(in, sizeof in, 0x22, 1, a, 4) == 0);
    CHECK(get32(in, 0) == 0x22 && get32(in, 4) == 1 && get32(in, 8) == 0x1012);
    CHECK(get32(in, 12) == 48 && get32(in, 16) == 10);
    CHECK(get32(in, 20) == 48 + 16 && get32(in, 24) == 8);
    CHECK(get32(in, 28) == 64 + 8 && get32(in, 32) == 256);
    CHECK(memcmp(in + 48, ib0, sizeof ib0) == 0 && memcmp(in + 64, ib1, sizeof ib1) == 0);
    /* 72 + 256 bytes are needed. */
    CHECK(qtee_build_invoke(in, 72 + 256, 0x22, 1, a, 4) == 0);
    CHECK(qtee_build_invoke(in, 72 + 255, 0x22, 1, a, 4) == -7);
    CHECK(qtee_build_invoke(in, 40, 0x22, 1, a, 4) == -7);
    /* Input objects land in their slots. */
    struct qtee_arg io[2] = {{QteeIO, NULL, 0, 0x80000007u}, {QteeOO, NULL, 0, 0}};
    CHECK(qtee_build_invoke(in, sizeof in, 3, 0, io, 2) == 0);
    CHECK(get32(in, 8) == 0x1100 && get32(in, 12) == 0x80000007u);
    /* Order IB*, OB*, IO*, OO* and the per-type counts are enforced. */
    struct qtee_arg bad[4];
    loader_args(bad);
    bad[1] = a[2], bad[2] = a[1];
    CHECK(qtee_build_invoke(in, sizeof in, 0x22, 1, bad, 4) == -22);
    loader_args(bad);
    bad[3].type = 4;
    CHECK(qtee_build_invoke(in, sizeof in, 0x22, 1, bad, 4) == -22);
    struct qtee_arg many[QTEE_MAX_ARGS + 1];
    for (unsigned i = 0; i < QTEE_MAX_ARGS + 1; ++i) many[i] = (struct qtee_arg){QteeOO, NULL, 0, 0};
    CHECK(qtee_build_invoke(in, sizeof in, 1, 0, many, QTEE_MAX_ARGS + 1) == -22);
    CHECK(qtee_build_invoke(in, sizeof in, 1, 0, many, 16) == -22);   /* 16 OO do not fit a 4-bit count */
    CHECK(qtee_build_invoke(in, sizeof in, 1, 0, many, 15) == 0 && get32(in, 8) == 0xf000);
}

/* Decodes the loader message the way QTEE would and answers with 11 bytes in the OB and object 0x1234. */
static int loader_step(struct fake *f, int cb_rsp, uint64_t *type, int64_t *result)
{
    CHECK(!cb_rsp && f->calls == 0);
    const uint8_t *in = f->in;
    CHECK(get32(in, 0) == 0x22 && get32(in, 4) == 1);
    uint32_t counts = get32(in, 8);
    unsigned nib = counts & 0xf, nob = counts >> 4 & 0xf, nio = counts >> 8 & 0xf, noo = counts >> 12 & 0xf;
    CHECK(nib == 2 && nob == 1 && nio == 0 && noo == 1);
    uint32_t o0 = get32(in, 12), s0 = get32(in, 16), o1 = get32(in, 20), s1 = get32(in, 24);
    CHECK(o0 + s0 <= sizeof f->in && o1 + s1 <= sizeof f->in);
    CHECK(s0 == sizeof ib0 && memcmp(in + o0, ib0, s0) == 0 && s1 == sizeof ib1 && memcmp(in + o1, ib1, s1) == 0);
    uint32_t oob = get32(in, 28), sob = get32(in, 32);
    CHECK(sob == sizeof ob && oob + sob <= sizeof f->in);
    if (f->mode == 0) {
        memcpy(f->in + oob, "hello world", 11);
        put32(f->in, 32, 11);
    } else {
        put32(f->in, 32, sob + 1);   /* claims more than the room it was given */
    }
    put32(f->in, 36, 0x1234);
    *type = 0;
    *result = 0;
    return 0;
}

static void results_read_back(void)
{
    static struct fake f;
    struct qtee_arg a[4];
    int32_t result = -1;
    fake_init(&f, loader_step, NULL);
    loader_args(a);
    memset(ob, 0, sizeof ob);
    CHECK(qtee_invoke(&f.s, 0x22, 1, a, 4, &result) == 0);
    CHECK(result == 0 && f.calls == 1 && f.s.invokes == 1 && f.s.callbacks == 0 && f.dispatched == 0);
    CHECK(a[2].size == 11 && memcmp(ob, "hello world", 11) == 0 && a[3].object == 0x1234);

    /* A reported OB size above the room given is refused and nothing is copied. */
    loader_args(a);
    CHECK(qtee_build_invoke(f.in, sizeof f.in, 0x22, 1, a, 4) == 0);
    put32(f.in, 32, 257);
    CHECK(qtee_read_invoke(f.in, sizeof f.in, a, 4) != 0 && a[2].size == 256);
    /* An offset that wraps around 32 bits, or a payload past the buffer. */
    put32(f.in, 28, 0xfffffff8u), put32(f.in, 32, 16);
    CHECK(qtee_read_invoke(f.in, sizeof f.in, a, 4) != 0 && a[2].size == 256);
    put32(f.in, 28, 500), put32(f.in, 32, 16);
    CHECK(qtee_read_invoke(f.in, sizeof f.in, a, 4) != 0 && a[2].size == 256);
    put32(f.in, 28, 496), put32(f.in, 32, 16);
    CHECK(qtee_read_invoke(f.in, sizeof f.in, a, 4) == 0 && a[2].size == 16);
    /* The counts word in the response is not read back, as Linux does: the slots follow args. */
    loader_args(a);
    put32(f.in, 8, 0x1102), put32(f.in, 32, 5);
    CHECK(qtee_read_invoke(f.in, sizeof f.in, a, 4) == 0 && a[2].size == 5);

    /* Through the loop, a bad response turns into UNAVAIL. */
    fake_init(&f, loader_step, NULL);
    f.mode = 1;
    loader_args(a);
    CHECK(qtee_invoke(&f.s, 0x22, 1, a, 4, &result) == 0 && result == QTEE_ERR_UNAVAIL && a[2].size == 256);
}

static const uint8_t mapping[20] = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19,
                                    0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f, 0x20, 0x21, 0x22, 0x23};

/* A callback on 0x80000000 op 0: OB 20 at 40, IO 0x80000002, OO; the async release of one object follows at 64. */
static void put_callback(uint8_t *out)
{
    put32(out, 0, 0x55555555u);
    put32(out, 4, QTEE_OBJ_LOCAL);
    put32(out, 8, 0);
    put32(out, 12, 0x1110);
    put32(out, 16, 40), put32(out, 20, 20);
    put32(out, 24, 0x80000002u), put32(out, 28, 0);
    put32(out, 32, 0xdeadbeefu), put32(out, 36, 0);
    memset(out + 40, 0xcc, 24);
    put32(out, 64, 0x00010002u), put32(out, 68, QTEE_OP_RELEASE), put32(out, 72, 1), put32(out, 76, 0x80000005u);
}

static int callback_step(struct fake *f, int cb_rsp, uint64_t *type, int64_t *result)
{
    if (f->calls == 0) {
        CHECK(!cb_rsp && get32(f->in, 0) == QTEE_OBJ_ROOT && get32(f->in, 4) == 9 && get32(f->in, 8) == 0);
        put_callback(f->out);
        *type = QTEE_RESULT_CALLBACK;
        *result = 0;
        return 0;
    }
    CHECK(cb_rsp && f->calls == 1);
    f->seen[0] = get32(f->out, 0);
    f->seen[1] = get32(f->out, 20);
    f->seen[2] = get32(f->out, 32);
    f->seen[3] = memcmp(f->out + 40, mapping, f->seen[1] <= 20 ? f->seen[1] : 20) == 0;
    CHECK(get32(f->out, 16) == 40 && get32(f->out, 24) == 0x80000002u);   /* offsets and inputs stay */
    CHECK(all_zero(f->out + 64, sizeof f->out - 64));                    /* the async tail was drained */
    *type = 0;
    *result = 0;
    return 0;
}

/* What dispatch returns and what QTEE must see, as Linux's qcomtee_msg_set_result maps it. */
static const int32_t dispatch_codes[][2] = {
    {-12, QTEE_ERR_KMEM}, {-19, QTEE_ERR_DEFUNCT}, {-28, QTEE_ERR_BUSY}, {-16, QTEE_ERR_BUSY}, {-9, QTEE_ERR_UNAVAIL},
    {-22, QTEE_ERR_UNAVAIL}, {-5, QTEE_ERR_ERROR}, {-1, QTEE_ERR_ERROR}, {9, 9}, {0, 0},
};

static int32_t callback_dispatch(struct fake *f, struct qtee_callback *cb)
{
    CHECK(cb->cxt == QTEE_OBJ_LOCAL && cb->op == 0 && cb->n == 3);
    CHECK(cb->args[0].type == QteeOB && cb->args[0].buf == f->out + 40 && cb->args[0].size == 20);
    CHECK(cb->args[1].type == QteeIO && cb->args[1].object == 0x80000002u);
    CHECK(cb->args[2].type == QteeOO);
    switch (f->mode) {
    case 0: memcpy(cb->args[0].buf, mapping, 20); cb->args[2].object = cb->args[1].object; return 0;
    case 1: memcpy(cb->args[0].buf, mapping, 12); cb->args[0].size = 12; cb->args[2].object = 0x80000009u; return 0;
    case 2: cb->args[0].size = 21; return 0;   /* claims more than the room QTEE gave */
    default: return dispatch_codes[f->mode - 3][0];
    }
}

static void callback_round_trip(void)
{
    static struct fake f;
    int32_t result = -1;
    fake_init(&f, callback_step, callback_dispatch);
    CHECK(qtee_invoke(&f.s, QTEE_OBJ_ROOT, 9, NULL, 0, &result) == 0);
    CHECK(result == 0 && f.calls == 2 && f.dispatched == 1);
    CHECK(f.s.invokes == 1 && f.s.callbacks == 1 && f.s.releases == 1);
    CHECK(f.seen[0] == 0 && f.seen[1] == 20 && f.seen[2] == 0x80000002u && f.seen[3]);
    CHECK(all_zero(f.out + 64, sizeof f.out - 64));
    /* The record: header words as QTEE sent them, the first IO id, the OO id written back, the answer. */
    CHECK(f.s.log[0].cxt == QTEE_OBJ_LOCAL && f.s.log[0].op == 0 && f.s.log[0].counts == 0x1110);
    CHECK(f.s.log[0].io == 0x80000002u && f.s.log[0].oo == 0x80000002u && f.s.log[0].answer == 0 && f.s.log[0].ob == 20);
    CHECK(f.s.log[1].cxt == 0 && f.s.log[1].counts == 0 && f.s.log[1].answer == 0);

    /* A shorter OB and another OO. */
    fake_init(&f, callback_step, callback_dispatch);
    f.mode = 1;
    CHECK(qtee_invoke(&f.s, QTEE_OBJ_ROOT, 9, NULL, 0, &result) == 0 && result == 0);
    CHECK(f.seen[0] == 0 && f.seen[1] == 12 && f.seen[2] == 0x80000009u && f.seen[3]);
    CHECK(f.s.log[0].oo == 0x80000009u && f.s.log[0].answer == 0 && f.s.log[0].ob == 20);   /* the size QTEE gave, not the answer's */

    /* The OB size never grows past what QTEE gave: the answer becomes UNAVAIL and the size stays. */
    fake_init(&f, callback_step, callback_dispatch);
    f.mode = 2;
    CHECK(qtee_invoke(&f.s, QTEE_OBJ_ROOT, 9, NULL, 0, &result) == 0 && result == 0);
    CHECK(f.seen[0] == (uint32_t)QTEE_ERR_UNAVAIL && f.seen[1] == 20 && f.seen[2] == 0xdeadbeefu);
    CHECK(f.s.log[0].oo == 0xdeadbeefu && f.s.log[0].answer == QTEE_ERR_UNAVAIL);   /* the OO slot as QTEE left it */

    /* Dispatch results as Linux maps them: each transport error to its QTEE code, others to ERROR, positives as they are. */
    for (unsigned i = 0; i < sizeof dispatch_codes / sizeof dispatch_codes[0]; ++i) {
        fake_init(&f, callback_step, callback_dispatch);
        f.mode = 3 + (int32_t)i;
        CHECK(qtee_invoke(&f.s, QTEE_OBJ_ROOT, 9, NULL, 0, &result) == 0 && result == 0);
        CHECK(f.seen[0] == (uint32_t)dispatch_codes[i][1] && f.seen[1] == 20 && f.dispatched == 1);
        CHECK(f.s.log[0].answer == dispatch_codes[i][1]);
    }
}

/* A callback with an input buffer: IB 10 at 40, OB 20 at 56, OO; the async tail starts at 16 + 8 * 3 + 16 + 24 = 80. */
static const uint8_t ib_payload[10] = {0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a};

static int ib_callback_step(struct fake *f, int cb_rsp, uint64_t *type, int64_t *result)
{
    uint8_t *out = f->out;
    *result = 0;
    if (f->calls == 0) {
        put32(out, 0, 0x55555555u), put32(out, 4, 0x80000003u), put32(out, 8, 4), put32(out, 12, 0x1011);
        put32(out, 16, 40), put32(out, 20, sizeof ib_payload);
        put32(out, 24, 56), put32(out, 28, 20);
        put32(out, 32, 0xdeadbeefu), put32(out, 36, 0);
        memcpy(out + 40, ib_payload, sizeof ib_payload);
        memset(out + 56, 0xcc, 24);
        put32(out, 80, 0x00010002u), put32(out, 84, QTEE_OP_RELEASE), put32(out, 88, 2);
        put32(out, 92, 0x80000010u), put32(out, 96, 0x80000011u);
        *type = QTEE_RESULT_CALLBACK;
        return 0;
    }
    CHECK(cb_rsp && f->calls == 1);
    CHECK(get32(out, 0) == 0 && get32(out, 16) == 40 && get32(out, 20) == sizeof ib_payload);   /* the IB slot stays */
    CHECK(get32(out, 24) == 56 && get32(out, 28) == 6 && get32(out, 32) == 0x80000004u);         /* OB size, OO id */
    CHECK(memcmp(out + 40, ib_payload, sizeof ib_payload) == 0 && memcmp(out + 56, "abcdef", 6) == 0);
    CHECK(all_zero(out + 80, sizeof f->out - 80));
    *type = 0;
    return 0;
}

static int32_t ib_dispatch(struct fake *f, struct qtee_callback *cb)
{
    CHECK(cb->cxt == 0x80000003u && cb->op == 4 && cb->n == 3);
    CHECK(cb->args[0].type == QteeIB && cb->args[0].buf == f->out + 40 && cb->args[0].size == sizeof ib_payload);
    CHECK(memcmp(cb->args[0].buf, ib_payload, sizeof ib_payload) == 0);
    CHECK(cb->args[1].type == QteeOB && cb->args[1].buf == f->out + 56 && cb->args[1].size == 20);
    CHECK(cb->args[2].type == QteeOO);
    memcpy(cb->args[1].buf, "abcdef", 6);
    cb->args[1].size = 6;
    cb->args[2].object = 0x80000004u;
    return 0;
}

static void callback_with_input_buffer(void)
{
    static struct fake f;
    int32_t result = -1;
    fake_init(&f, ib_callback_step, ib_dispatch);
    CHECK(qtee_invoke(&f.s, QTEE_OBJ_ROOT, 9, NULL, 0, &result) == 0 && result == 0);
    CHECK(f.calls == 2 && f.dispatched == 1 && f.s.callbacks == 1 && f.s.releases == 2);
}

/* Callbacks the loop answers itself: RELEASE, RETAIN (with transport bits above the op), and anything on an object it does not host. */
static int release_step(struct fake *f, int cb_rsp, uint64_t *type, int64_t *result)
{
    uint8_t *out = f->out;
    CHECK(cb_rsp == (f->calls > 0));
    if (f->calls > 0) f->seen[f->calls - 1] = get32(out, 0);
    *type = QTEE_RESULT_CALLBACK;
    *result = 0;
    memset(out, 0, 64);
    put32(out, 0, 0x55555555u);
    put32(out, 12, 0x0011);   /* IB and OB arguments that are never parsed */
    put32(out, 16, 0xfffffff8u), put32(out, 20, 0x10);
    switch (f->calls) {
    case 0: put32(out, 4, 0x80000001u), put32(out, 8, QTEE_OP_RELEASE); break;
    case 1: put32(out, 4, 0x80000001u), put32(out, 8, 0x00010000u | QTEE_OP_RETAIN); break;
    case 2: put32(out, 4, 5), put32(out, 8, QTEE_OP_RELEASE); break;   /* a QTEE object: refused */
    case 3: put32(out, 4, QTEE_OBJ_NULL), put32(out, 8, 0); break;      /* NULL: refused */
    default: *type = 0; break;
    }
    return 0;
}

static void release_and_retain_answered_here(void)
{
    static struct fake f;
    int32_t result = -1;
    fake_init(&f, release_step, NULL);
    CHECK(qtee_invoke(&f.s, QTEE_OBJ_ROOT, 9, NULL, 0, &result) == 0 && result == 0);
    CHECK(f.dispatched == 0 && f.calls == 5 && f.s.callbacks == 4 && f.s.releases == 1);
    CHECK(f.seen[0] == 0 && f.seen[1] == 0);
    CHECK(f.seen[2] == (uint32_t)QTEE_ERR_UNAVAIL && f.seen[3] == (uint32_t)QTEE_ERR_UNAVAIL);
    /* Records keep the op word with its transport bits; these callbacks carry no objects. */
    CHECK(f.s.log[0].cxt == 0x80000001u && f.s.log[0].op == QTEE_OP_RELEASE && f.s.log[0].answer == 0);
    CHECK(f.s.log[1].op == (0x00010000u | QTEE_OP_RETAIN) && f.s.log[1].counts == 0x0011 && f.s.log[1].answer == 0);
    CHECK(f.s.log[1].ob == 0);   /* the OB slot of these messages is zero */
    CHECK(f.s.log[2].cxt == 5 && f.s.log[2].answer == QTEE_ERR_UNAVAIL && f.s.log[3].cxt == QTEE_OBJ_NULL);
    CHECK(f.s.log[3].answer == QTEE_ERR_UNAVAIL && f.s.log[3].io == 0 && f.s.log[3].oo == 0 && f.s.log[4].cxt == 0);
}

/* A callback whose argument table runs past the outbound buffer: the record has the header words (counts with its bits above the four
 * counts) and the answer, and no object ids. */
static int wide_step(struct fake *f, int cb_rsp, uint64_t *type, int64_t *result)
{
    *result = 0;
    if (f->calls == 0) {
        put_callback(f->out);
        put32(f->out, 12, 0x7f00ff00u);   /* 30 objects: 16 + 240 > 128 */
        *type = QTEE_RESULT_CALLBACK;
    } else {
        CHECK(cb_rsp);
        *type = 0;
    }
    return 0;
}

static void records_without_the_table(void)
{
    static struct fake f;
    int32_t result = -1;
    fake_init(&f, wide_step, NULL);
    f.s.out_size = 128;
    CHECK(qtee_invoke(&f.s, QTEE_OBJ_ROOT, 9, NULL, 0, &result) == 0 && result == 0 && f.dispatched == 0);
    CHECK(f.s.log[0].cxt == QTEE_OBJ_LOCAL && f.s.log[0].op == 0 && f.s.log[0].counts == 0x7f00ff00u);
    CHECK(f.s.log[0].io == 0 && f.s.log[0].oo == 0 && f.s.log[0].ob == 0 && f.s.log[0].answer == QTEE_ERR_UNAVAIL);
}

static void callback_args_refused(void)
{
    _Alignas(8) uint8_t out[512];
    struct qtee_callback cb;
    memset(out, 0, sizeof out);
    put_callback(out);
    CHECK(qtee_parse_callback(out, sizeof out, &cb) == 0 && cb.n == 3);
    CHECK(qtee_parse_callback(out, 32, &cb) != 0);           /* the argument table runs past the buffer */
    CHECK(qtee_parse_callback(out, 8, &cb) != 0);            /* no room for the header */
    put32(out, 16, 500);                                     /* 500 + 20 > 512 */
    CHECK(qtee_parse_callback(out, sizeof out, &cb) != 0);
    put32(out, 16, 0xfffffff8u), put32(out, 20, 0x10);       /* wraps to 8 in 32 bits */
    CHECK(qtee_parse_callback(out, sizeof out, &cb) != 0);
    put32(out, 16, 492), put32(out, 20, 20);                 /* exactly at the end */
    CHECK(qtee_parse_callback(out, sizeof out, &cb) == 0 && cb.args[0].buf == out + 492);
    put32(out, 12, 0x2f00);                                  /* 17 objects: only the count is wrong */
    CHECK(qtee_parse_callback(out, sizeof out, &cb) != 0);
    put32(out, 12, 0xff00);                                  /* 30 objects */
    CHECK(qtee_parse_callback(out, sizeof out, &cb) != 0);
    put32(out, 12, 0xf100);                                  /* 16 objects fit */
    CHECK(qtee_parse_callback(out, sizeof out, &cb) == 0 && cb.n == 16 && cb.args[15].type == QteeOO);
    put32(out, 12, 0xffff);                                  /* 60 arguments */
    CHECK(qtee_parse_callback(out, sizeof out, &cb) != 0);
    put32(out, 12, 0x0000);                                  /* none is fine */
    CHECK(qtee_parse_callback(out, sizeof out, &cb) == 0 && cb.n == 0);
    put32(out, 8, 0x00020007u);
    CHECK(qtee_parse_callback(out, sizeof out, &cb) == 0 && cb.op == 7);   /* the transport bits are dropped */
}

static int refused_step(struct fake *f, int cb_rsp, uint64_t *type, int64_t *result)
{
    if (f->calls == 0) {
        put_callback(f->out);
        if (f->mode == 0) put32(f->out, 16, 0xfffffff8u), put32(f->out, 20, 0x10);
        else put32(f->out, 12, 0x2f00);                      /* 17 objects */
        *type = QTEE_RESULT_CALLBACK;
    } else {
        CHECK(cb_rsp);
        f->seen[0] = get32(f->out, 0);
        f->seen[1] = get32(f->out, 20);
        *type = 0;
    }
    *result = 0;
    return 0;
}

static void callback_refused_in_the_loop(void)
{
    static struct fake f;
    int32_t result = -1;
    for (int mode = 0; mode < 2; ++mode) {
        fake_init(&f, refused_step, NULL);
        f.mode = mode;
        CHECK(qtee_invoke(&f.s, QTEE_OBJ_ROOT, 9, NULL, 0, &result) == 0 && result == 0);
        CHECK(f.dispatched == 0 && f.s.callbacks == 1 && f.seen[0] == (uint32_t)QTEE_ERR_UNAVAIL && f.seen[1] == (mode ? 20u : 0x10u));
    }
}

static void async_releases_drained(void)
{
    _Alignas(8) uint8_t out[512];
    memset(out, 0, sizeof out);
    put32(out, 0, 0x00010002u), put32(out, 4, QTEE_OP_RELEASE), put32(out, 8, 2), put32(out, 12, 0x80000003u), put32(out, 16, 0x80000004u);
    put32(out, 24, 0x00010000u), put32(out, 28, QTEE_OP_RELEASE), put32(out, 32, 1), put32(out, 36, 0x80000006u);
    CHECK(qtee_drain_async(out, sizeof out, 0) == 3 && all_zero(out, sizeof out));
    /* A major version other than 1 stops the scan; the tail is still cleared. */
    put32(out, 0, 0x00020000u), put32(out, 4, QTEE_OP_RELEASE), put32(out, 8, 2);
    CHECK(qtee_drain_async(out, sizeof out, 0) == 0 && all_zero(out, sizeof out));
    /* An unknown op stops the scan. */
    put32(out, 0, 0x00010002u), put32(out, 4, 7), put32(out, 8, 2);
    CHECK(qtee_drain_async(out, sizeof out, 0) == 0 && all_zero(out, sizeof out));
    /* A count that would run past the buffer is not read. */
    put32(out, 0, 0x00010002u), put32(out, 4, QTEE_OP_RELEASE), put32(out, 8, 0x40000001u);
    CHECK(qtee_drain_async(out, sizeof out, 0) == 0 && all_zero(out, sizeof out));
    put32(out, 496, 0x00010002u), put32(out, 500, QTEE_OP_RELEASE), put32(out, 504, 2);   /* 12 + 8 > 16 left */
    put32(out, 0, 0x00010002u), put32(out, 4, QTEE_OP_RELEASE), put32(out, 8, 0);         /* empty releases step 16 */
    for (uint32_t at = 16; at < 496; at += 16) put32(out, at, 0x00010002u), put32(out, at + 4, QTEE_OP_RELEASE);
    CHECK(qtee_drain_async(out, sizeof out, 0) == 0 && all_zero(out, sizeof out));

    /* Answering a callback: the tail starts after the callback message and its payloads, which stay. */
    put_callback(out);
    put32(out, 72, 2), put32(out, 80, 0x80000008u);
    CHECK(qtee_drain_async(out, sizeof out, 1) == 2);
    CHECK(all_zero(out + 64, sizeof out - 64) && get32(out, 4) == QTEE_OBJ_LOCAL && out[40] == 0xcc && out[63] == 0xcc);
    /* Payloads that claim more than the buffer leave no tail: nothing is read or cleared. */
    put_callback(out);
    put32(out, 20, 480);
    CHECK(qtee_drain_async(out, sizeof out, 1) == 0 && get32(out, 64) == 0x00010002u);
    put32(out, 20, 0xfffffff0u);
    CHECK(qtee_drain_async(out, sizeof out, 1) == 0 && get32(out, 64) == 0x00010002u);
    put32(out, 12, 0xffff);
    CHECK(qtee_drain_async(out, 64, 1) == 0 && get32(out, 60) == 0xcccccccc);
}

static int error_step(struct fake *f, int cb_rsp, uint64_t *type, int64_t *result)
{
    (void)cb_rsp;
    if ((int)f->calls < f->mode) {
        put_callback(f->out);
        *type = QTEE_RESULT_CALLBACK;
        *result = 0;
        return 0;
    }
    return -5;
}

static int retain_forever_step(struct fake *f, int cb_rsp, uint64_t *type, int64_t *result)
{
    CHECK(cb_rsp == (f->calls > 0));
    put32(f->out, 0, 0), put32(f->out, 4, 0x80000001u), put32(f->out, 8, QTEE_OP_RETAIN), put32(f->out, 12, 0);
    *type = QTEE_RESULT_CALLBACK;
    *result = 0;
    return 0;
}

static void scm_errors_stop_the_loop(void)
{
    static struct fake f;
    int32_t result = 77;
    fake_init(&f, error_step, NULL);
    CHECK(qtee_invoke(&f.s, QTEE_OBJ_ROOT, 9, NULL, 0, &result) == -5 && f.calls == 1 && result == 77);
    fake_init(&f, error_step, NULL);
    f.mode = 1;   /* fails on the callback response */
    CHECK(qtee_invoke(&f.s, QTEE_OBJ_ROOT, 9, NULL, 0, &result) == -5 && f.calls == 2 && f.dispatched == 1);
    CHECK(f.s.log[0].cxt == QTEE_OBJ_LOCAL && f.s.log[0].answer == 0);
    /* A QTEE that never stops calling back is cut off. */
    fake_init(&f, retain_forever_step, NULL);
    CHECK(qtee_invoke(&f.s, QTEE_OBJ_ROOT, 9, NULL, 0, &result) == QTEE_ERR_TOO_MANY_CALLBACKS);
    CHECK(f.s.callbacks == QTEE_MAX_CALLBACKS && f.calls == QTEE_MAX_CALLBACKS + 1);
    CHECK(QTEE_CALLBACK_LOG == 8 && sizeof f.s.log / sizeof f.s.log[0] == QTEE_CALLBACK_LOG && f.step == retain_forever_step);
    for (unsigned i = 0; i < QTEE_CALLBACK_LOG; ++i)
        CHECK(f.s.log[i].cxt == 0x80000001u && f.s.log[i].op == QTEE_OP_RETAIN && f.s.log[i].answer == 0);
    /* Buffers too small for a callback header, or a message that does not fit, never reach the smc. */
    fake_init(&f, error_step, NULL);
    f.s.out_size = 8;
    CHECK(qtee_invoke(&f.s, QTEE_OBJ_ROOT, 9, NULL, 0, &result) == -22 && f.calls == 0);
    struct qtee_arg a[4];
    loader_args(a);
    fake_init(&f, error_step, NULL);
    f.s.in_size = 64;
    CHECK(qtee_invoke(&f.s, 0x22, 1, a, 4, &result) == -7 && f.calls == 0);
}

int main(void)
{
    fn_ids();
    invoke_layout();
    results_read_back();
    callback_round_trip();
    callback_with_input_buffer();
    release_and_retain_answered_here();
    records_without_the_table();
    callback_args_refused();
    callback_refused_in_the_loop();
    async_releases_drained();
    scm_errors_stop_the_loop();
    printf("checks %u\n", checks);
    return 0;
}
