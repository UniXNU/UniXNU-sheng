/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Freestanding C11 TFTP-over-QRTR server (service 4096 / 0x1000) for SM8550 ADSP
 * remote filesystem access (sensor_pd / audio_pd). Zero polling, host-testable. */
#ifndef QCOM_TFTP_QRTR_H
#define QCOM_TFTP_QRTR_H

#include <stdint.h>
#include <stddef.h>
#include "QcomQrtr.h"

#define QCOM_TFTP_SVC_ID       4096u
#define QCOM_TFTP_LISTEN_PORT0 0x2000u /* inst 0 = MPSS */
#define QCOM_TFTP_LISTEN_PORT1 0x2010u /* inst 1 = ADSP */
#define QCOM_TFTP_LISTEN_PORT2 0x2020u /* inst 2 = SLPI/SENSORS */
#define QCOM_TFTP_LISTEN_PORT3 0x2030u /* inst 3 = CDSP */
#define QCOM_TFTP_LISTEN_PORT  QCOM_TFTP_LISTEN_PORT0
#define QCOM_TFTP_PORT_MIN     0x2040u
#define QCOM_TFTP_PORT_MAX     0x2047u
#define QCOM_TFTP_MAX_SESSIONS 8u
#define QCOM_TFTP_MAX_FILE_SZ  (256u * 1024u)
#define QCOM_TFTP_MAX_BLKSIZE  512u

typedef int  (*QcomTftpReadCb)(void *ctx, const char *req_path, uint8_t **out_buf, uint32_t *out_len);
typedef int  (*QcomTftpWriteCb)(void *ctx, const char *req_path, const uint8_t *buf, uint32_t len);
typedef void (*QcomTftpFreeCb)(void *ctx, uint8_t *buf);
typedef void (*QcomTftpLogCb)(void *ctx, const char *op, const char *path, uint32_t a, uint32_t b);

typedef struct {
    uint8_t   active;
    uint8_t   is_write;
    uint8_t   done;
    uint8_t   _pad;
    uint32_t  local_port;
    uint32_t  peer_node;
    uint32_t  peer_port;
    uint32_t  blksize;
    uint32_t  data_len;
    uint32_t  data_cap;
    uint8_t  *data;
    char      path[160];
} QcomTftpSession;

typedef struct {
    QcomQrtr       *qrtr;
    QcomTftpReadCb  read_cb;
    QcomTftpWriteCb write_cb;
    QcomTftpFreeCb  free_cb;
    QcomTftpLogCb   log_cb;
    void           *cb_ctx;
    uint32_t        rrq_count;
    uint32_t        wrq_count;
    uint32_t        served_count;
    uint32_t        enoent_count;
    QcomTftpSession sess[QCOM_TFTP_MAX_SESSIONS];
} QcomTftpServer;

static inline void qcom_tftp_init(QcomTftpServer *s, QcomQrtr *q,
                                  QcomTftpReadCb read_cb, QcomTftpFreeCb free_cb,
                                  QcomTftpLogCb log_cb, void *cb_ctx)
{
    for (size_t i = 0; i < sizeof(*s); ++i) ((uint8_t *)s)[i] = 0;
    s->qrtr = q;
    s->read_cb = read_cb;
    s->free_cb = free_cb;
    s->log_cb = log_cb;
    s->cb_ctx = cb_ctx;
    for (uint32_t i = 0; i < QCOM_TFTP_MAX_SESSIONS; ++i) {
        s->sess[i].local_port = QCOM_TFTP_PORT_MIN + i;
    }
}

static inline void qcom_tftp_set_write_cb(QcomTftpServer *s, QcomTftpWriteCb write_cb)
{
    if (s) s->write_cb = write_cb;
}

static inline void qcom_tftp_close_session(QcomTftpServer *s, QcomTftpSession *ss)
{
    if (ss->data && s->free_cb) s->free_cb(s->cb_ctx, ss->data);
    ss->data = NULL;
    ss->data_len = 0;
    ss->data_cap = 0;
    ss->active = 0;
    ss->done = 0;
    ss->is_write = 0;
    ss->path[0] = 0;
}

static inline void qcom_tftp_shutdown(QcomTftpServer *s)
{
    for (uint32_t i = 0; i < QCOM_TFTP_MAX_SESSIONS; ++i) {
        if (s->sess[i].active) qcom_tftp_close_session(s, &s->sess[i]);
    }
}

static inline int qcom_tftp_strieq(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (ca != cb) return 0;
        ++a; ++b;
    }
    return (*a == 0 && *b == 0);
}

static inline uint32_t qcom_tftp_parse_u32(const char *p)
{
    uint32_t v = 0;
    while (*p >= '0' && *p <= '9') {
        v = v * 10u + (uint32_t)(*p - '0');
        ++p;
    }
    return v;
}

static inline uint32_t qcom_tftp_fmt_u32(char *dst, uint32_t v)
{
    char tmp[16];
    uint32_t n = 0;
    if (v == 0u) { dst[0] = '0'; dst[1] = 0; return 1u; }
    while (v && n < 15u) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    for (uint32_t i = 0; i < n; ++i) dst[i] = tmp[n - 1u - i];
    dst[n] = 0;
    return n;
}

static inline void qcom_tftp_send_error(QcomTftpServer *s, uint32_t from_port,
                                        uint32_t dst_node, uint32_t dst_port,
                                        uint16_t code, const char *msg)
{
    uint8_t pkt[96];
    pkt[0] = 0; pkt[1] = 5;
    pkt[2] = (uint8_t)(code >> 8); pkt[3] = (uint8_t)(code & 0xffu);
    uint32_t n = 0;
    while (msg && msg[n] && n < 80u) { pkt[4u + n] = (uint8_t)msg[n]; ++n; }
    pkt[4u + n] = 0;
    (void)qcom_qrtr_send_data(s->qrtr, from_port, dst_node, dst_port, pkt, 5u + n);
}

static inline void qcom_tftp_send_ack(QcomTftpServer *s, uint32_t from_port,
                                      uint32_t dst_node, uint32_t dst_port, uint16_t blk)
{
    uint8_t pkt[4];
    pkt[0] = 0; pkt[1] = 4;
    pkt[2] = (uint8_t)(blk >> 8); pkt[3] = (uint8_t)(blk & 0xffu);
    (void)qcom_qrtr_send_data(s->qrtr, from_port, dst_node, dst_port, pkt, 4u);
}

static inline void qcom_tftp_send_data(QcomTftpServer *s, QcomTftpSession *ss, uint16_t blk)
{
    uint8_t pkt[4u + QCOM_TFTP_MAX_BLKSIZE];
    const uint32_t off = (uint32_t)(blk - 1u) * ss->blksize;
    const uint32_t rem = (off < ss->data_len) ? (ss->data_len - off) : 0u;
    const uint32_t len = (rem > ss->blksize) ? ss->blksize : rem;
    pkt[0] = 0; pkt[1] = 3;
    pkt[2] = (uint8_t)(blk >> 8); pkt[3] = (uint8_t)(blk & 0xffu);
    for (uint32_t i = 0; i < len; ++i) pkt[4u + i] = ss->data[off + i];
    (void)qcom_qrtr_send_data(s->qrtr, ss->local_port, ss->peer_node, ss->peer_port, pkt, 4u + len);
    if (len < ss->blksize) ss->done = 1u;
}

static inline uint32_t qcom_tftp_append_kv(uint8_t *buf, uint32_t pos, uint32_t cap,
                                           const char *k, const char *v)
{
    uint32_t kl = 0, vl = 0;
    while (k[kl]) ++kl;
    while (v[vl]) ++vl;
    if (pos + kl + 1u + vl + 1u > cap) return pos;
    for (uint32_t i = 0; i < kl; ++i) buf[pos++] = (uint8_t)k[i];
    buf[pos++] = 0;
    for (uint32_t i = 0; i < vl; ++i) buf[pos++] = (uint8_t)v[i];
    buf[pos++] = 0;
    return pos;
}

static inline void qcom_tftp_on_packet(QcomTftpServer *s, uint32_t dst_port,
                                       uint32_t src_node, uint32_t src_port,
                                       const uint8_t *data, uint32_t len)
{
    if (!s || !s->qrtr || !data || len < 2u) return;
    const uint16_t op = (uint16_t)(((uint16_t)data[0] << 8) | data[1]);

    const int is_listen = (dst_port >= QCOM_TFTP_LISTEN_PORT0 && dst_port < QCOM_TFTP_PORT_MIN);
    if (is_listen && (op == 1u || op == 2u)) {
        /* Parse NUL-terminated strings strictly within [2, len). */
        const char *parts[16];
        uint32_t nparts = 0;
        uint32_t pos = 2u;
        while (pos < len && nparts < 16u) {
            uint32_t start = pos;
            while (pos < len && data[pos] != 0) ++pos;
            if (pos >= len) break; /* unterminated string */
            parts[nparts++] = (const char *)(data + start);
            ++pos;
        }
        if (nparts == 0u) return;
        const char *fname = parts[0];

        QcomTftpSession *ss = NULL;
        for (uint32_t i = 0; i < QCOM_TFTP_MAX_SESSIONS; ++i) {
            if (!s->sess[i].active) { ss = &s->sess[i]; break; }
        }
        if (!ss) {
            for (uint32_t i = 0; i < QCOM_TFTP_MAX_SESSIONS; ++i) {
                if (s->sess[i].done) { qcom_tftp_close_session(s, &s->sess[i]); ss = &s->sess[i]; break; }
            }
        }
        if (!ss) {
            qcom_tftp_close_session(s, &s->sess[0]);
            ss = &s->sess[0];
        }

        if (op == 1u) {
            s->rrq_count++;
            uint8_t *fbuf = NULL;
            uint32_t flen = 0;
            const int ok = (s->read_cb && s->read_cb(s->cb_ctx, fname, &fbuf, &flen) == 0);
            if (!ok) {
                s->enoent_count++;
                if (s->log_cb) s->log_cb(s->cb_ctx, "RRQ_MISS", fname, src_node, src_port);
                qcom_tftp_send_error(s, ss->local_port, src_node, src_port, 1u, "File not found");
                return;
            }
            s->served_count++;
            ss->active = 1u;
            ss->is_write = 0u;
            ss->done = 0u;
            ss->peer_node = src_node;
            ss->peer_port = src_port;
            ss->blksize = 512u;
            ss->data = fbuf;
            ss->data_len = flen;

            uint8_t oack[192];
            oack[0] = 0; oack[1] = 6;
            uint32_t opos = 2u;
            int has_oack = 0;
            for (uint32_t i = 2u; i + 1u < nparts; i += 2u) {
                const char *k = parts[i], *v = parts[i + 1u];
                if (qcom_tftp_strieq(k, "blksize")) {
                    uint32_t req = qcom_tftp_parse_u32(v);
                    if (req < 64u) req = 64u;
                    if (req > QCOM_TFTP_MAX_BLKSIZE) req = QCOM_TFTP_MAX_BLKSIZE;
                    ss->blksize = req;
                    char nb[16]; qcom_tftp_fmt_u32(nb, ss->blksize);
                    opos = qcom_tftp_append_kv(oack, opos, sizeof(oack), "blksize", nb);
                    has_oack = 1;
                } else if (qcom_tftp_strieq(k, "tsize")) {
                    char nb[16]; qcom_tftp_fmt_u32(nb, flen);
                    opos = qcom_tftp_append_kv(oack, opos, sizeof(oack), "tsize", nb);
                    has_oack = 1;
                } else if (qcom_tftp_strieq(k, "rsize")) {
                    char nb[16]; qcom_tftp_fmt_u32(nb, flen);
                    opos = qcom_tftp_append_kv(oack, opos, sizeof(oack), "rsize", nb);
                    has_oack = 1;
                } else if (qcom_tftp_strieq(k, "wsize")) {
                    opos = qcom_tftp_append_kv(oack, opos, sizeof(oack), "wsize", "1");
                    has_oack = 1;
                }
            }
            if (s->log_cb) s->log_cb(s->cb_ctx, "RRQ_HIT", fname, flen, ss->blksize);
            if (has_oack) {
                (void)qcom_qrtr_send_data(s->qrtr, ss->local_port, src_node, src_port, oack, opos);
            } else {
                qcom_tftp_send_data(s, ss, 1u);
            }
        } else {
            s->wrq_count++;
            ss->active = 1u;
            ss->is_write = 1u;
            ss->done = 0u;
            ss->peer_node = src_node;
            ss->peer_port = src_port;
            ss->blksize = 512u;
            ss->data = NULL;
            ss->data_len = 0;
            ss->data_cap = 0;
            size_t fn = 0;
            while (fname[fn] && fn + 1u < sizeof(ss->path)) { ss->path[fn] = fname[fn]; ++fn; }
            ss->path[fn] = 0;
            uint8_t oack[128];
            oack[0] = 0; oack[1] = 6;
            uint32_t opos = 2u;
            int has_oack = 0;
            for (uint32_t i = 2u; i + 1u < nparts; i += 2u) {
                if (qcom_tftp_strieq(parts[i], "blksize")) {
                    uint32_t req = qcom_tftp_parse_u32(parts[i + 1u]);
                    if (req < 64u) req = 64u;
                    if (req > QCOM_TFTP_MAX_BLKSIZE) req = QCOM_TFTP_MAX_BLKSIZE;
                    ss->blksize = req;
                    char nb[16]; qcom_tftp_fmt_u32(nb, ss->blksize);
                    opos = qcom_tftp_append_kv(oack, opos, sizeof(oack), "blksize", nb);
                    has_oack = 1;
                } else if (qcom_tftp_strieq(parts[i], "wsize")) {
                    opos = qcom_tftp_append_kv(oack, opos, sizeof(oack), "wsize", "1");
                    has_oack = 1;
                }
            }
            if (s->log_cb) s->log_cb(s->cb_ctx, "WRQ", fname, src_node, src_port);
            if (has_oack) {
                (void)qcom_qrtr_send_data(s->qrtr, ss->local_port, src_node, src_port, oack, opos);
            } else {
                qcom_tftp_send_ack(s, ss->local_port, src_node, src_port, 0u);
            }
        }
        return;
    }

    if (dst_port >= QCOM_TFTP_PORT_MIN && dst_port <= QCOM_TFTP_PORT_MAX) {
        QcomTftpSession *ss = &s->sess[dst_port - QCOM_TFTP_PORT_MIN];
        if (!ss->active) return;
        if (op == 4u && !ss->is_write && len >= 4u) {
            const uint16_t ack_blk = (uint16_t)(((uint16_t)data[2] << 8) | data[3]);
            if (ss->done) {
                qcom_tftp_close_session(s, ss);
            } else {
                qcom_tftp_send_data(s, ss, (uint16_t)(ack_blk + 1u));
            }
        } else if (op == 3u && ss->is_write && len >= 4u) {
            const uint16_t blk = (uint16_t)(((uint16_t)data[2] << 8) | data[3]);
            const uint32_t dlen = len - 4u;
            qcom_tftp_send_ack(s, ss->local_port, ss->peer_node, ss->peer_port, blk);
            if (dlen < ss->blksize) {
                if (s->write_cb && ss->path[0]) {
                    (void)s->write_cb(s->cb_ctx, ss->path, ss->data, ss->data_len);
                }
                qcom_tftp_close_session(s, ss);
            }
        } else if (op == 5u) {
            qcom_tftp_close_session(s, ss);
        }
    }
}

#endif /* QCOM_TFTP_QRTR_H */
