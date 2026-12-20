/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Zero-allocation protobuf wire-format encoder/decoder (C11, freestanding <stdint.h>/<stddef.h> only).
 * Ported from SharkyWOA qsh_pb.h for Qualcomm SEE/QSH sensor messages on SM8550 ADSP.
 * Pure integer operations only (no floating-point register usage inside kernel context). */
#ifndef QCOM_QSH_PB_H
#define QCOM_QSH_PB_H

#include <stddef.h>
#include <stdint.h>

#define QSHPB_OK           0
#define QSHPB_END          1
#define QSHPB_E_TRUNC    (-1)
#define QSHPB_E_OVERFLOW (-2)
#define QSHPB_E_BADKEY   (-3)
#define QSHPB_E_BADWIRE  (-4)
#define QSHPB_E_GROUP    (-5)
#define QSHPB_E_LEN      (-6)
#define QSHPB_E_NOSPACE  (-7)
#define QSHPB_E_ARG      (-8)
#define QSHPB_E_WIRETYPE (-9)

#define QSHPB_WT_VARINT 0u
#define QSHPB_WT_I64    1u
#define QSHPB_WT_LEN    2u
#define QSHPB_WT_SGROUP 3u
#define QSHPB_WT_EGROUP 4u
#define QSHPB_WT_I32    5u

#define QSHPB_FIELD_MIN        1u
#define QSHPB_FIELD_MAX        536870911u
#define QSHPB_VARINT_MAX_BYTES 10u

static inline int qshpb_wire_valid(uint32_t wire)
{
    return wire == QSHPB_WT_VARINT || wire == QSHPB_WT_I64 || wire == QSHPB_WT_LEN || wire == QSHPB_WT_I32;
}

typedef struct {
    const uint8_t *buf;
    size_t len;
    size_t pos;
} qshpb_reader;

static inline void qshpb_reader_init(qshpb_reader *r, const uint8_t *buf, size_t len)
{
    r->buf = buf;
    r->len = buf ? len : 0u;
    r->pos = 0u;
}

static inline size_t qshpb_remaining(const qshpb_reader *r)
{
    return (r->pos <= r->len) ? r->len - r->pos : 0u;
}

static inline int qshpb_read_varint(qshpb_reader *r, uint64_t *out)
{
    uint64_t v = 0;
    size_t p;
    unsigned i;
    if (!r || !out || r->pos > r->len) return QSHPB_E_ARG;
    p = r->pos;
    for (i = 0; i < QSHPB_VARINT_MAX_BYTES; i++) {
        uint8_t b;
        if (p >= r->len) return QSHPB_E_TRUNC;
        b = r->buf[p++];
        if (i == QSHPB_VARINT_MAX_BYTES - 1u && b > 0x01u) return QSHPB_E_OVERFLOW;
        v |= (uint64_t)(b & 0x7Fu) << (7u * i);
        if ((b & 0x80u) == 0u) {
            *out = v;
            r->pos = p;
            return QSHPB_OK;
        }
    }
    return QSHPB_E_OVERFLOW;
}

static inline int qshpb_read_key(qshpb_reader *r, uint32_t *field, uint32_t *wire)
{
    qshpb_reader t;
    uint64_t key;
    uint32_t f, w;
    int rc;
    if (!r || !field || !wire) return QSHPB_E_ARG;
    t = *r;
    rc = qshpb_read_varint(&t, &key);
    if (rc != QSHPB_OK) return rc;
    if (key > 0xFFFFFFFFull) return QSHPB_E_BADKEY;
    f = (uint32_t)(key >> 3);
    w = (uint32_t)(key & 7u);
    if (f < QSHPB_FIELD_MIN) return QSHPB_E_BADKEY;
    if (w == QSHPB_WT_SGROUP || w == QSHPB_WT_EGROUP) return QSHPB_E_GROUP;
    if (!qshpb_wire_valid(w)) return QSHPB_E_BADWIRE;
    *field = f;
    *wire = w;
    r->pos = t.pos;
    return QSHPB_OK;
}

static inline int qshpb_next_field(qshpb_reader *r, uint32_t *field, uint32_t *wire)
{
    if (!r) return QSHPB_E_ARG;
    if (r->pos == r->len) return QSHPB_END;
    return qshpb_read_key(r, field, wire);
}

static inline int qshpb_read_fixed32(qshpb_reader *r, uint32_t *out)
{
    const uint8_t *b;
    if (!r || !out || r->pos > r->len) return QSHPB_E_ARG;
    if (qshpb_remaining(r) < 4u) return QSHPB_E_TRUNC;
    b = r->buf + r->pos;
    *out = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
    r->pos += 4u;
    return QSHPB_OK;
}

static inline int qshpb_read_fixed64(qshpb_reader *r, uint64_t *out)
{
    const uint8_t *b;
    uint64_t v = 0;
    unsigned i;
    if (!r || !out || r->pos > r->len) return QSHPB_E_ARG;
    if (qshpb_remaining(r) < 8u) return QSHPB_E_TRUNC;
    b = r->buf + r->pos;
    for (i = 0; i < 8u; i++) v |= (uint64_t)b[i] << (8u * i);
    *out = v;
    r->pos += 8u;
    return QSHPB_OK;
}

static inline int qshpb_read_bytes(qshpb_reader *r, const uint8_t **data, size_t *n)
{
    qshpb_reader t;
    uint64_t l;
    int rc;
    if (!r || !data || !n) return QSHPB_E_ARG;
    t = *r;
    rc = qshpb_read_varint(&t, &l);
    if (rc != QSHPB_OK) return rc;
    if (l > (uint64_t)qshpb_remaining(&t)) return QSHPB_E_LEN;
    *data = t.buf + t.pos;
    *n = (size_t)l;
    r->pos = t.pos + (size_t)l;
    return QSHPB_OK;
}

static inline int qshpb_read_submsg(qshpb_reader *r, qshpb_reader *sub)
{
    const uint8_t *d = NULL;
    size_t n = 0;
    int rc;
    if (!sub) return QSHPB_E_ARG;
    rc = qshpb_read_bytes(r, &d, &n);
    if (rc != QSHPB_OK) return rc;
    sub->buf = d;
    sub->len = n;
    sub->pos = 0u;
    return QSHPB_OK;
}

static inline int qshpb_skip(qshpb_reader *r, uint32_t wire)
{
    uint64_t v64;
    uint32_t v32;
    const uint8_t *d;
    size_t n;
    switch (wire) {
    case QSHPB_WT_VARINT: return qshpb_read_varint(r, &v64);
    case QSHPB_WT_I64:    return qshpb_read_fixed64(r, &v64);
    case QSHPB_WT_LEN:    return qshpb_read_bytes(r, &d, &n);
    case QSHPB_WT_I32:    return qshpb_read_fixed32(r, &v32);
    case QSHPB_WT_SGROUP:
    case QSHPB_WT_EGROUP: return QSHPB_E_GROUP;
    default:              return QSHPB_E_BADWIRE;
    }
}

static inline int qshpb_get_uint64(qshpb_reader *r, uint32_t wire, uint64_t *out)
{
    if (wire != QSHPB_WT_VARINT) return QSHPB_E_WIRETYPE;
    return qshpb_read_varint(r, out);
}

static inline int qshpb_get_fixed32(qshpb_reader *r, uint32_t wire, uint32_t *out)
{
    if (wire != QSHPB_WT_I32) return QSHPB_E_WIRETYPE;
    return qshpb_read_fixed32(r, out);
}

static inline int qshpb_get_fixed64(qshpb_reader *r, uint32_t wire, uint64_t *out)
{
    if (wire != QSHPB_WT_I64) return QSHPB_E_WIRETYPE;
    return qshpb_read_fixed64(r, out);
}

static inline int qshpb_get_bytes(qshpb_reader *r, uint32_t wire, const uint8_t **data, size_t *n)
{
    if (wire != QSHPB_WT_LEN) return QSHPB_E_WIRETYPE;
    return qshpb_read_bytes(r, data, n);
}

static inline int qshpb_get_submsg(qshpb_reader *r, uint32_t wire, qshpb_reader *sub)
{
    if (wire != QSHPB_WT_LEN) return QSHPB_E_WIRETYPE;
    return qshpb_read_submsg(r, sub);
}

/* ---- encoder ---- */
typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t pos;
    int err;
} qshpb_writer;

static inline void qshpb_writer_init(qshpb_writer *w, uint8_t *buf, size_t cap)
{
    w->buf = buf;
    w->cap = buf ? cap : 0u;
    w->pos = 0u;
    w->err = QSHPB_OK;
}

static inline int qshpb_put_raw(qshpb_writer *w, const uint8_t *src, size_t n)
{
    size_t i;
    if (!w) return QSHPB_E_ARG;
    if (w->err != QSHPB_OK) return w->err;
    if (n == 0u) return QSHPB_OK;
    if (!src || w->pos > w->cap) return w->err = QSHPB_E_ARG;
    if (n > w->cap - w->pos) return w->err = QSHPB_E_NOSPACE;
    for (i = 0; i < n; i++) w->buf[w->pos + i] = src[i];
    w->pos += n;
    return QSHPB_OK;
}

static inline size_t qshpb_varint_encode(uint64_t v, uint8_t out[QSHPB_VARINT_MAX_BYTES])
{
    size_t n = 0;
    while (v >= 0x80u) {
        out[n++] = (uint8_t)((v & 0x7Fu) | 0x80u);
        v >>= 7;
    }
    out[n++] = (uint8_t)v;
    return n;
}

static inline int qshpb_write_varint(qshpb_writer *w, uint64_t v)
{
    uint8_t tmp[QSHPB_VARINT_MAX_BYTES];
    size_t n = qshpb_varint_encode(v, tmp);
    return qshpb_put_raw(w, tmp, n);
}

static inline int qshpb_write_key(qshpb_writer *w, uint32_t field, uint32_t wire)
{
    if (!w) return QSHPB_E_ARG;
    if (w->err != QSHPB_OK) return w->err;
    if (field < QSHPB_FIELD_MIN || field > QSHPB_FIELD_MAX || !qshpb_wire_valid(wire)) return w->err = QSHPB_E_ARG;
    return qshpb_write_varint(w, ((uint64_t)field << 3) | wire);
}

static inline int qshpb_write_fixed32(qshpb_writer *w, uint32_t v)
{
    uint8_t b[4];
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
    return qshpb_put_raw(w, b, 4u);
}

static inline int qshpb_write_fixed64(qshpb_writer *w, uint64_t v)
{
    uint8_t b[8];
    unsigned i;
    for (i = 0; i < 8u; i++) b[i] = (uint8_t)(v >> (8u * i));
    return qshpb_put_raw(w, b, 8u);
}

static inline int qshpb__field_begin(qshpb_writer *w, uint32_t field, uint32_t wire, size_t *mark)
{
    if (!w) return QSHPB_E_ARG;
    if (w->err != QSHPB_OK) return w->err;
    *mark = w->pos;
    return qshpb_write_key(w, field, wire);
}

static inline int qshpb__field_end(qshpb_writer *w, size_t mark, int rc)
{
    if (rc != QSHPB_OK) w->pos = mark;
    return rc;
}

static inline int qshpb_put_uint64(qshpb_writer *w, uint32_t field, uint64_t v)
{
    size_t mark = 0;
    int rc = qshpb__field_begin(w, field, QSHPB_WT_VARINT, &mark);
    if (rc == QSHPB_OK) rc = qshpb_write_varint(w, v);
    return w ? qshpb__field_end(w, mark, rc) : rc;
}

static inline int qshpb_put_bool(qshpb_writer *w, uint32_t field, int v)
{
    return qshpb_put_uint64(w, field, v ? 1u : 0u);
}

static inline int qshpb_put_fixed32(qshpb_writer *w, uint32_t field, uint32_t v)
{
    size_t mark = 0;
    int rc = qshpb__field_begin(w, field, QSHPB_WT_I32, &mark);
    if (rc == QSHPB_OK) rc = qshpb_write_fixed32(w, v);
    return w ? qshpb__field_end(w, mark, rc) : rc;
}

static inline int qshpb_put_fixed64(qshpb_writer *w, uint32_t field, uint64_t v)
{
    size_t mark = 0;
    int rc = qshpb__field_begin(w, field, QSHPB_WT_I64, &mark);
    if (rc == QSHPB_OK) rc = qshpb_write_fixed64(w, v);
    return w ? qshpb__field_end(w, mark, rc) : rc;
}

static inline int qshpb_put_bytes(qshpb_writer *w, uint32_t field, const uint8_t *data, size_t n)
{
    size_t mark = 0;
    int rc;
    if (!data && n) {
        if (w && w->err == QSHPB_OK) w->err = QSHPB_E_ARG;
        return QSHPB_E_ARG;
    }
    rc = qshpb__field_begin(w, field, QSHPB_WT_LEN, &mark);
    if (rc == QSHPB_OK) rc = qshpb_write_varint(w, (uint64_t)n);
    if (rc == QSHPB_OK) rc = qshpb_put_raw(w, data, n);
    return w ? qshpb__field_end(w, mark, rc) : rc;
}

static inline int qshpb_submsg_begin(qshpb_writer *w, uint32_t field, size_t *payload_mark)
{
    size_t key_mark = 0;
    int rc;
    if (!payload_mark) {
        if (w && w->err == QSHPB_OK) w->err = QSHPB_E_ARG;
        return QSHPB_E_ARG;
    }
    rc = qshpb__field_begin(w, field, QSHPB_WT_LEN, &key_mark);
    if (rc != QSHPB_OK) return w ? qshpb__field_end(w, key_mark, rc) : rc;
    *payload_mark = w->pos;
    return QSHPB_OK;
}

static inline int qshpb_submsg_end(qshpb_writer *w, size_t payload_mark)
{
    uint8_t tmp[QSHPB_VARINT_MAX_BYTES];
    size_t plen, vs, i;
    if (!w) return QSHPB_E_ARG;
    if (w->err != QSHPB_OK) return w->err;
    if (payload_mark > w->pos || w->pos > w->cap) return w->err = QSHPB_E_ARG;
    plen = w->pos - payload_mark;
    vs = qshpb_varint_encode((uint64_t)plen, tmp);
    if (vs > w->cap - w->pos) return w->err = QSHPB_E_NOSPACE;
    for (i = plen; i > 0; i--) w->buf[payload_mark + vs + i - 1u] = w->buf[payload_mark + i - 1u];
    for (i = 0; i < vs; i++) w->buf[payload_mark + i] = tmp[i];
    w->pos += vs;
    return QSHPB_OK;
}

#endif /* QCOM_QSH_PB_H */
