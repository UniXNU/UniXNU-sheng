/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure C11, zero-allocation, integer-only QMI SNS_CLIENT_SVC (400) + QSH protobuf codec
 * and auto-brightness controller for SM8550 ADSP ambient light sensor (ambient_light).
 * Wire protocol follows Qualcomm SEE/QSH protobuf definitions. No floating-point instructions used. */
#ifndef QCOM_QSH_ALS_H
#define QCOM_QSH_ALS_H

#include <stddef.h>
#include <stdint.h>
#include "QcomQshPb.h"

#ifdef __cplusplus
extern "C" {
#endif

/* QMI SNS_CLIENT_SVC_V01 constants */
#define QSH_QMI_TYPE_REQ                0u
#define QSH_QMI_TYPE_RESP               2u
#define QSH_QMI_TYPE_IND                4u

#define QSH_SNS_CLIENT_SVC_ID           400u  /* 0x0190 */
#define QSH_SNS_CLIENT_REQ_MSG          0x0020u
#define QSH_SNS_CLIENT_REPORT_IND       0x0021u
#define QSH_SNS_CLIENT_JUMBO_IND        0x0022u

/* QSH / SEE message IDs */
#define QSH_SUID_LOOKUP_LOW             0xABABABABABABABABULL
#define QSH_SUID_LOOKUP_HIGH            0xABABABABABABABABULL
#define QSH_MSGID_STD_ATTR_REQ          1u
#define QSH_MSGID_STD_FLUSH_REQ         2u
#define QSH_MSGID_CLIENT_DISABLE_REQ    10u
#define QSH_MSGID_SUID_REQ              512u
#define QSH_MSGID_SUID_EVENT            768u
#define QSH_MSGID_STD_SENSOR_CFG        513u
#define QSH_MSGID_STD_ON_CHANGE_CFG     514u
#define QSH_MSGID_DEVICE_ORIENT_EVENT   776u
#define QSH_MSGID_STD_SENSOR_EVENT      1025u

#define QSH_CLIENT_PROC_SSC             0u
#define QSH_CLIENT_PROC_APSS            1u
#define QSH_DELIVERY_WAKEUP             0u
#define QSH_DELIVERY_NO_WAKEUP          1u

/* Auto-brightness curve bounds matching AppleARMBacklight.cpp (sheng minimum DBV 100) */
#define SHENG_ALS_MIN_MILLINITS         1355u       /* kMacMarketingTable[0] = 0x00015ae1 */
#define SHENG_ALS_MAX_NITS              500u
#define SHENG_ALS_MAX_MILLILUX          100000000u  /* 100,000 lux */
#define SHENG_ALS_OVERRIDE_PAUSE_MS     300000u     /* 5 min pause after manual slider change */

typedef struct {
    uint64_t low;
    uint64_t high;
} QshSuid;

static inline uint16_t qsh_rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t qsh_rd32(const uint8_t *p)
{
    return (uint32_t)qsh_rd16(p) | ((uint32_t)qsh_rd16(p + 2) << 16);
}

static inline void qsh_wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static inline int qsh_suid_eq(QshSuid a, QshSuid b)
{
    return a.low == b.low && a.high == b.high;
}

/* Convert IEEE-754 binary32 bits to non-negative millilux without FP instructions.
 * Returns 1 on valid finite non-negative input (clamped to [0, 100000000]), 0 on negative/NaN/Inf. */
static inline int qsh_f32_bits_to_millilux(uint32_t bits, uint32_t *out_mlux)
{
    const uint32_t sign = bits >> 31;
    const uint32_t exp = (bits >> 23) & 0xFFu;
    const uint32_t frac = bits & 0x7FFFFFu;
    if (!out_mlux) return 0;
    if (exp == 0xFFu) return 0;                  /* NaN or Inf */
    if (exp == 0u && frac == 0u) { *out_mlux = 0u; return 1; }  /* +/- 0.0 */
    if (sign) return 0;                          /* reject negative lux */
    if (exp == 0u) { *out_mlux = 0u; return 1; } /* subnormal < 1.2e-38 -> 0 mlux */

    const int e = (int)exp - 127;
    if (e < -10) { *out_mlux = 0u; return 1; }   /* < 0.001 lux */
    if (e >= 17) { *out_mlux = SHENG_ALS_MAX_MILLILUX; return 1; } /* >= 131072 lux */

    /* value = (2^23 + frac) * 2^(e - 23); millilux = value * 1000 */
    uint64_t sig = (uint64_t)(0x800000u | frac) * 1000ull;
    const int shift = e - 23;
    uint64_t mlux;
    if (shift >= 0) {
        mlux = sig << (unsigned)shift;
    } else {
        const unsigned rs = (unsigned)(-shift);
        if (rs >= 64u) mlux = 0u;
        else {
            const uint64_t round = 1ull << (rs - 1u);
            mlux = (sig + round) >> rs;
        }
    }
    if (mlux > SHENG_ALS_MAX_MILLILUX) mlux = SHENG_ALS_MAX_MILLILUX;
    *out_mlux = (uint32_t)mlux;
    return 1;
}

/* Convert signed IEEE-754 binary32 bits to signed milli-units (e.g. m/s^2 -> milli-m/s^2) without FP instructions.
 * Clamps to [-100000, 100000]. Returns 1 on valid finite input, 0 on NaN/Inf. */
static inline int qsh_f32_bits_to_milli(uint32_t bits, int32_t *out_milli)
{
    const uint32_t sign = bits >> 31;
    const uint32_t exp = (bits >> 23) & 0xFFu;
    const uint32_t frac = bits & 0x7FFFFFu;
    if (!out_milli) return 0;
    if (exp == 0xFFu) return 0;
    if (exp == 0u) { *out_milli = 0; return 1; }
    const int e = (int)exp - 127;
    if (e < -10) { *out_milli = 0; return 1; }
    if (e >= 7) { *out_milli = sign ? -100000 : 100000; return 1; }
    uint64_t sig = (uint64_t)(0x800000u | frac) * 1000ull;
    const int shift = e - 23;
    uint64_t mag;
    if (shift >= 0) {
        mag = sig << (unsigned)shift;
    } else {
        const unsigned rs = (unsigned)(-shift);
        if (rs >= 64u) mag = 0u;
        else mag = (sig + (1ull << (rs - 1u))) >> rs;
    }
    if (mag > 100000ull) mag = 100000ull;
    *out_milli = sign ? -(int32_t)mag : (int32_t)mag;
    return 1;
}

/* Encode sns_client_request_msg with explicit processor and delivery enums. */
static inline size_t qsh_pb_encode_client_req_ex(uint8_t *out, size_t cap,
                                                 QshSuid suid, uint32_t msg_id,
                                                 uint32_t client_proc, uint32_t delivery,
                                                 const uint8_t *inner_payload, size_t inner_len)
{
    qshpb_writer w;
    size_t m1 = 0, m3 = 0, m4 = 0;
    qshpb_writer_init(&w, out, cap);

    qshpb_submsg_begin(&w, 1u, &m1);
    qshpb_put_fixed64(&w, 1u, suid.low);
    qshpb_put_fixed64(&w, 2u, suid.high);
    qshpb_submsg_end(&w, m1);

    /* field 2: fixed32 msg_id (I32 wire type per sns_client.proto) */
    qshpb_put_fixed32(&w, 2u, msg_id);

    /* field 3: suspend_config { client_proc_type, delivery_type } */
    qshpb_submsg_begin(&w, 3u, &m3);
    qshpb_put_uint64(&w, 1u, client_proc);
    qshpb_put_uint64(&w, 2u, delivery);
    qshpb_submsg_end(&w, m3);

    /* field 4: sns_std_request { bytes payload = 2; } */
    qshpb_submsg_begin(&w, 4u, &m4);
    if (inner_payload && inner_len > 0u) {
        qshpb_put_bytes(&w, 2u, inner_payload, inner_len);
    }
    qshpb_submsg_end(&w, m4);

    return (w.err == QSHPB_OK) ? w.pos : 0u;
}

/* Encode sns_client_request_msg (fixed32 msg_id + suspend_config + sns_std_request). */
static inline size_t qsh_pb_encode_client_req(uint8_t *out, size_t cap,
                                              QshSuid suid, uint32_t msg_id,
                                              const uint8_t *inner_payload, size_t inner_len)
{
    return qsh_pb_encode_client_req_ex(out, cap, suid, msg_id,
                                       QSH_CLIENT_PROC_SSC, QSH_DELIVERY_NO_WAKEUP,
                                       inner_payload, inner_len);
}

static inline size_t qsh_pb_encode_suid_lookup_ex(uint8_t *out, size_t cap, const char *data_type,
                                                  int default_only, uint32_t client_proc, uint32_t delivery)
{
    uint8_t inner[64];
    qshpb_writer iw;
    size_t slen = 0;
    QshSuid s = {QSH_SUID_LOOKUP_LOW, QSH_SUID_LOOKUP_HIGH};
    while (data_type && data_type[slen]) slen++;
    qshpb_writer_init(&iw, inner, sizeof inner);
    qshpb_put_bytes(&iw, 1u, (const uint8_t *)data_type, slen);
    qshpb_put_bool(&iw, 2u, 0); /* register_updates = false */
    qshpb_put_bool(&iw, 3u, default_only ? 1 : 0);
    if (iw.err != QSHPB_OK) return 0u;
    return qsh_pb_encode_client_req_ex(out, cap, s, QSH_MSGID_SUID_REQ, client_proc, delivery, inner, iw.pos);
}

static inline size_t qsh_pb_encode_suid_lookup(uint8_t *out, size_t cap, const char *data_type)
{
    return qsh_pb_encode_suid_lookup_ex(out, cap, data_type, 1, QSH_CLIENT_PROC_SSC, QSH_DELIVERY_NO_WAKEUP);
}

static inline size_t qsh_pb_encode_sensor_cfg_ex(uint8_t *out, size_t cap, QshSuid sensor_suid,
                                                 uint32_t sample_rate_f32_bits,
                                                 uint32_t client_proc, uint32_t delivery)
{
    uint8_t inner[16];
    qshpb_writer iw;
    qshpb_writer_init(&iw, inner, sizeof inner);
    qshpb_put_fixed32(&iw, 1u, sample_rate_f32_bits); /* float sample_rate = 1 */
    if (iw.err != QSHPB_OK) return 0u;
    return qsh_pb_encode_client_req_ex(out, cap, sensor_suid, QSH_MSGID_STD_SENSOR_CFG,
                                       client_proc, delivery, inner, iw.pos);
}

static inline size_t qsh_pb_encode_on_change_enable(uint8_t *out, size_t cap, QshSuid sensor_suid)
{
    return qsh_pb_encode_client_req(out, cap, sensor_suid, QSH_MSGID_STD_ON_CHANGE_CFG, NULL, 0u);
}

static inline size_t qsh_pb_encode_client_disable(uint8_t *out, size_t cap, QshSuid sensor_suid)
{
    return qsh_pb_encode_client_req(out, cap, sensor_suid, QSH_MSGID_CLIENT_DISABLE_REQ, NULL, 0u);
}

/* Wrap serialized sns_client_request_msg in QMI SNS_CLIENT_REQ_V01 (0x0020) TLV 0x01. */
static inline size_t qsh_qmi_encode_sns_req(uint8_t *out, size_t cap, uint16_t txn_id,
                                            const uint8_t *pb, uint16_t pb_len)
{
    uint16_t tlv_val_len = (uint16_t)(2u + pb_len);
    uint16_t msg_len = (uint16_t)(3u + tlv_val_len);
    if (!out || !pb || pb_len > 0xFFFAu || cap < (size_t)(7u + msg_len)) return 0u;
    out[0] = QSH_QMI_TYPE_REQ;
    qsh_wr16(out + 1, txn_id);
    qsh_wr16(out + 3, QSH_SNS_CLIENT_REQ_MSG);
    qsh_wr16(out + 5, msg_len);
    out[7] = 0x01u;
    qsh_wr16(out + 8, tlv_val_len);
    qsh_wr16(out + 10, pb_len);
    for (uint16_t i = 0; i < pb_len; i++) out[12u + i] = pb[i];
    return (size_t)(7u + msg_len);
}

/* Extract protobuf payload from QMI SNS_CLIENT_REPORT_IND (0x0021) or JUMBO_IND (0x0022). */
static inline int qsh_qmi_extract_ind_pb(const uint8_t *qmi, size_t qmi_len,
                                         uint64_t *client_id_out,
                                         const uint8_t **pb_out, size_t *pb_len_out)
{
    if (!qmi || qmi_len < 7u || !pb_out || !pb_len_out) return -1;
    uint8_t type = qmi[0];
    uint16_t msg_id = qsh_rd16(qmi + 3);
    uint16_t msg_len = qsh_rd16(qmi + 5);
    if (type != QSH_QMI_TYPE_IND) return -2;
    if (msg_id != QSH_SNS_CLIENT_REPORT_IND && msg_id != QSH_SNS_CLIENT_JUMBO_IND) return -3;
    if (7u + (size_t)msg_len > qmi_len) return -4;

    size_t pos = 7u, end = 7u + (size_t)msg_len;
    int found_pb = 0;
    while (pos + 3u <= end) {
        uint8_t tag = qmi[pos];
        uint16_t len = qsh_rd16(qmi + pos + 1);
        pos += 3u;
        if (pos + len > end) return -5;
        if (tag == 0x01u && len == 8u && client_id_out) {
            uint64_t lo = qsh_rd32(qmi + pos);
            uint64_t hi = qsh_rd32(qmi + pos + 4);
            *client_id_out = lo | (hi << 32);
        } else if (tag == 0x02u && len >= 2u) {
            uint16_t arr_len = qsh_rd16(qmi + pos);
            if ((size_t)arr_len + 2u <= (size_t)len) {
                *pb_out = qmi + pos + 2u;
                *pb_len_out = arr_len;
                found_pb = 1;
            }
        }
        pos += len;
    }
    return found_pb ? 0 : -6;
}

/* Extract QMI result TLV (0x02: uint16 result, uint16 error) from SNS_CLIENT_RESP.
 * Returns 0 and writes (result << 16) | error into *out_res_err when TLV 0x02 is found. */
static inline int qsh_qmi_extract_resp_err(const uint8_t *qmi, size_t qmi_len, uint32_t *out_res_err)
{
    if (!qmi || qmi_len < 7u || qmi[0] != QSH_QMI_TYPE_RESP) return -1;
    const uint16_t msg_len = qsh_rd16(qmi + 5);
    if (7u + (size_t)msg_len > qmi_len) return -2;
    size_t pos = 7u, end = 7u + (size_t)msg_len;
    while (pos + 3u <= end) {
        const uint8_t tag = qmi[pos];
        const uint16_t len = qsh_rd16(qmi + pos + 1);
        pos += 3u;
        if (pos + len > end) return -3;
        if (tag == 0x02u && len == 4u) {
            const uint16_t res = qsh_rd16(qmi + pos);
            const uint16_t err = qsh_rd16(qmi + pos + 2);
            if (out_res_err) *out_res_err = ((uint32_t)res << 16) | (uint32_t)err;
            return 0;
        }
        pos += len;
    }
    return -4;
}

typedef struct {
    QshSuid src_suid;
    int has_suid_resp;
    char suid_data_type[32];
    QshSuid found_suid;
    int has_sensor_data;
    uint32_t data_count;
    uint32_t data_bits[4]; /* raw IEEE-754 float bits */
    uint32_t accuracy;
    uint32_t suid_count;
    uint32_t ev_count;
    uint32_t ev_msg_ids[8];
    uint32_t ev_plens[8];
    uint8_t  ev_pay[8][16];
    uint32_t last_msg_id;
    uint32_t error_code;
    int has_orient_event;
    int32_t orient_state;
} QshEventParsed;

static inline int qsh_pb_parse_suid_msg(qshpb_reader *r, QshSuid *out)
{
    uint32_t f = 0, w = 0;
    int rc;
    out->low = 0;
    out->high = 0;
    while ((rc = qshpb_next_field(r, &f, &w)) == QSHPB_OK) {
        if (f == 1u && w == QSHPB_WT_I64) {
            if (qshpb_get_fixed64(r, w, &out->low) != QSHPB_OK) return -1;
        } else if (f == 2u && w == QSHPB_WT_I64) {
            if (qshpb_get_fixed64(r, w, &out->high) != QSHPB_OK) return -1;
        } else {
            if (qshpb_skip(r, w) != QSHPB_OK) return -1;
        }
    }
    return (rc == QSHPB_END) ? 0 : -1;
}

static inline int qsh_pb_parse_client_event(const uint8_t *pb, size_t pb_len, QshEventParsed *out)
{
    if (!pb || !out) return -1;
    for (size_t i = 0; i < sizeof(*out); i++) ((uint8_t *)out)[i] = 0;
    qshpb_reader r;
    qshpb_reader_init(&r, pb, pb_len);
    uint32_t f = 0, w = 0;
    int rc;
    while ((rc = qshpb_next_field(&r, &f, &w)) == QSHPB_OK) {
        if (f == 1u && w == QSHPB_WT_LEN) {
            qshpb_reader sub;
            if (qshpb_get_submsg(&r, w, &sub) != QSHPB_OK) return -1;
            if (qsh_pb_parse_suid_msg(&sub, &out->src_suid) != 0) return -1;
        } else if (f == 2u && w == QSHPB_WT_LEN) {
            qshpb_reader ev;
            if (qshpb_get_submsg(&r, w, &ev) != QSHPB_OK) return -1;
            uint32_t ef = 0, ew = 0, msg_id = 0;
            const uint8_t *pay = NULL;
            size_t plen = 0;
            while ((rc = qshpb_next_field(&ev, &ef, &ew)) == QSHPB_OK) {
                if (ef == 1u && ew == QSHPB_WT_I32) {
                    if (qshpb_get_fixed32(&ev, ew, &msg_id) != QSHPB_OK) return -1;
                } else if (ef == 3u && ew == QSHPB_WT_LEN) {
                    if (qshpb_get_bytes(&ev, ew, &pay, &plen) != QSHPB_OK) return -1;
                } else {
                    if (qshpb_skip(&ev, ew) != QSHPB_OK) return -1;
                }
            }
            if (rc != QSHPB_END) return -1;
            out->last_msg_id = msg_id;
            if (out->ev_count < 8u) {
                out->ev_msg_ids[out->ev_count] = msg_id;
                out->ev_plens[out->ev_count] = (uint32_t)plen;
                if (pay && plen > 0u) {
                    const size_t cpy = plen < 16u ? plen : 16u;
                    for (size_t k = 0; k < cpy; k++) out->ev_pay[out->ev_count][k] = pay[k];
                }
            }
            out->ev_count++;
            if (msg_id == QSH_MSGID_SUID_EVENT && pay && plen > 0u) {
                qshpb_reader sr;
                qshpb_reader_init(&sr, pay, plen);
                uint32_t sf = 0, sw = 0;
                while ((rc = qshpb_next_field(&sr, &sf, &sw)) == QSHPB_OK) {
                    if (sf == 1u && sw == QSHPB_WT_LEN) {
                        const uint8_t *dt = NULL;
                        size_t dlen = 0;
                        if (qshpb_get_bytes(&sr, sw, &dt, &dlen) != QSHPB_OK) return -1;
                        size_t cpy = dlen < sizeof(out->suid_data_type) - 1u ? dlen : sizeof(out->suid_data_type) - 1u;
                        for (size_t k = 0; k < cpy; k++) out->suid_data_type[k] = (char)dt[k];
                        out->suid_data_type[cpy] = 0;
                    } else if (sf == 2u && sw == QSHPB_WT_LEN) {
                        qshpb_reader ssub;
                        QshSuid cand = {0, 0};
                        if (qshpb_get_submsg(&sr, sw, &ssub) != QSHPB_OK) return -1;
                        if (qsh_pb_parse_suid_msg(&ssub, &cand) != 0) return -1;
                        out->suid_count++;
                        if (!out->has_suid_resp ||
                            ((out->found_suid.low == 0u && out->found_suid.high == 0u) &&
                             (cand.low != 0u || cand.high != 0u))) {
                            out->found_suid = cand;
                            out->has_suid_resp = 1;
                        }
                    } else {
                        if (qshpb_skip(&sr, sw) != QSHPB_OK) return -1;
                    }
                }
                if (rc != QSHPB_END) return -1;
            } else if ((msg_id == 129u || msg_id == 770u) && pay && plen > 0u) {
                qshpb_reader er;
                qshpb_reader_init(&er, pay, plen);
                uint32_t erf = 0, erw = 0;
                while ((rc = qshpb_next_field(&er, &erf, &erw)) == QSHPB_OK) {
                    if (erf == 1u && erw == QSHPB_WT_VARINT) {
                        uint64_t code = 0;
                        if (qshpb_get_uint64(&er, erw, &code) != QSHPB_OK) return -1;
                        out->error_code = (uint32_t)code;
                    } else {
                        if (qshpb_skip(&er, erw) != QSHPB_OK) return -1;
                    }
                }
                if (rc != QSHPB_END) return -1;
            } else if (msg_id == QSH_MSGID_DEVICE_ORIENT_EVENT && pay && plen > 0u) {
                qshpb_reader ordr;
                qshpb_reader_init(&ordr, pay, plen);
                uint32_t of = 0, ow = 0;
                while ((rc = qshpb_next_field(&ordr, &of, &ow)) == QSHPB_OK) {
                    if (of == 1u && ow == QSHPB_WT_VARINT) {
                        uint64_t sv = 0;
                        if (qshpb_get_uint64(&ordr, ow, &sv) != QSHPB_OK) return -1;
                        out->orient_state = (int32_t)sv;
                        out->has_orient_event = 1;
                    } else {
                        if (qshpb_skip(&ordr, ow) != QSHPB_OK) return -1;
                    }
                }
                if (rc != QSHPB_END) return -1;
            } else if (msg_id == QSH_MSGID_STD_SENSOR_EVENT && pay && plen > 0u) {
                qshpb_reader dr;
                qshpb_reader_init(&dr, pay, plen);
                uint32_t df = 0, dw = 0;
                while ((rc = qshpb_next_field(&dr, &df, &dw)) == QSHPB_OK) {
                    if (df == 1u && dw == QSHPB_WT_LEN) {
                        const uint8_t *fp = NULL;
                        size_t flen = 0;
                        if (qshpb_get_bytes(&dr, dw, &fp, &flen) != QSHPB_OK) return -1;
                        if (flen % 4u != 0u) return -1;
                        size_t cnt = flen / 4u;
                        for (size_t k = 0; k < cnt && out->data_count < 4u; k++) {
                            out->data_bits[out->data_count++] = qsh_rd32(fp + k * 4u);
                        }
                        out->has_sensor_data = 1;
                    } else if (df == 1u && dw == QSHPB_WT_I32) {
                        uint32_t bits = 0;
                        if (qshpb_get_fixed32(&dr, dw, &bits) != QSHPB_OK) return -1;
                        if (out->data_count < 4u) out->data_bits[out->data_count++] = bits;
                        out->has_sensor_data = 1;
                    } else if (df == 2u && dw == QSHPB_WT_VARINT) {
                        uint64_t st = 0;
                        if (qshpb_get_uint64(&dr, dw, &st) != QSHPB_OK) return -1;
                        out->accuracy = (uint32_t)st;
                    } else {
                        if (qshpb_skip(&dr, dw) != QSHPB_OK) return -1;
                    }
                }
                if (rc != QSHPB_END) return -1;
            }
        } else {
            if (qshpb_skip(&r, w) != QSHPB_OK) return -1;
        }
    }
    return (rc == QSHPB_END) ? 0 : -1;
}

/* ---- Auto-brightness controller (integer-only, piecewise linear over lux anchors) ---- */
typedef struct {
    uint8_t initialized;
    uint8_t display_active;
    uint32_t smoothed_mnits;
    uint32_t last_target_mnits;
    int32_t bias_mnits;
    uint64_t override_until_ms;
} ShengAlsController;

static inline void sheng_als_ctrl_init(ShengAlsController *c)
{
    c->initialized = 0;
    c->display_active = 1;
    c->smoothed_mnits = 140000u;
    c->last_target_mnits = 0u;
    c->bias_mnits = 0;
    c->override_until_ms = 0u;
}

static inline uint32_t sheng_als_clamp_mnits(int64_t v)
{
    const int64_t lo = (int64_t)SHENG_ALS_MIN_MILLINITS;
    const int64_t hi = (int64_t)SHENG_ALS_MAX_NITS * 1000LL;
    if (v < lo) return (uint32_t)lo;
    if (v > hi) return (uint32_t)hi;
    return (uint32_t)v;
}

/* Piecewise curve matching sheng panel range [1.355..500] nits across indoor/outdoor lux. */
static inline uint32_t sheng_als_curve_mnits(uint32_t mlux)
{
    static const struct { uint32_t mlux; uint32_t mnits; } kAnchors[] = {
        {       0u, SHENG_ALS_MIN_MILLINITS },
        {   10000u,  30000u },  /*    10 lux ->  30 nits */
        {   50000u,  80000u },  /*    50 lux ->  80 nits */
        {  150000u, 140000u },  /*   150 lux -> 140 nits */
        {  500000u, 240000u },  /*   500 lux -> 240 nits */
        { 2000000u, 360000u },  /*  2000 lux -> 360 nits */
        {10000000u, 500000u },  /* 10000 lux -> 500 nits */
    };
    const unsigned n = (unsigned)(sizeof(kAnchors) / sizeof(kAnchors[0]));
    if (mlux <= kAnchors[0].mlux) return kAnchors[0].mnits;
    for (unsigned i = 1; i < n; ++i) {
        if (mlux <= kAnchors[i].mlux) {
            const uint64_t x0 = kAnchors[i - 1].mlux, x1 = kAnchors[i].mlux;
            const uint64_t y0 = kAnchors[i - 1].mnits, y1 = kAnchors[i].mnits;
            return (uint32_t)(y0 + ((y1 - y0) * (uint64_t)(mlux - x0)) / (x1 - x0));
        }
    }
    return kAnchors[n - 1].mnits;
}

static inline void sheng_als_ctrl_manual(ShengAlsController *c, int32_t nits_16_16, uint64_t now_ms)
{
    if (!c || nits_16_16 <= 0) return;
    const uint32_t req_mnits = sheng_als_clamp_mnits(((int64_t)nits_16_16 * 1000LL) >> 16);
    c->bias_mnits = (int32_t)req_mnits - (int32_t)c->smoothed_mnits;
    c->last_target_mnits = req_mnits;
    c->override_until_ms = now_ms + SHENG_ALS_OVERRIDE_PAUSE_MS;
}

/* Feed one ambient light sample in millilux.
 * Returns 1 and writes *out_nits_16_16 when backlight should update; returns 0 to hold. */
static inline int sheng_als_ctrl_sample(ShengAlsController *c, uint32_t mlux, uint64_t now_ms,
                                        int32_t *out_nits_16_16)
{
    if (!c || !out_nits_16_16) return 0;
    const uint32_t raw_mnits = sheng_als_curve_mnits(mlux);
    if (!c->initialized) {
        c->initialized = 1;
        c->smoothed_mnits = raw_mnits;
    } else if (raw_mnits > c->smoothed_mnits) {
        /* Faster brightening: alpha = 1/4 */
        c->smoothed_mnits += (raw_mnits - c->smoothed_mnits + 3u) / 4u;
    } else if (raw_mnits < c->smoothed_mnits) {
        /* Gentle dimming: alpha = 1/16 */
        c->smoothed_mnits -= (c->smoothed_mnits - raw_mnits + 15u) / 16u;
    }

    if (!c->display_active) return 0;
    if (c->override_until_ms != 0u && now_ms < c->override_until_ms) return 0;

    const uint32_t target = sheng_als_clamp_mnits((int64_t)c->smoothed_mnits + (int64_t)c->bias_mnits);
    int emit = 0;
    if (c->last_target_mnits == 0u) {
        emit = 1;
    } else if (target > c->last_target_mnits) {
        const uint32_t diff = target - c->last_target_mnits;
        const uint32_t thresh = (c->last_target_mnits * 15u) / 100u;
        emit = (diff >= (thresh > 5000u ? thresh : 5000u));
    } else if (target < c->last_target_mnits) {
        const uint32_t diff = c->last_target_mnits - target;
        const uint32_t thresh = (c->last_target_mnits * 20u) / 100u;
        emit = (diff >= (thresh > 5000u ? thresh : 5000u));
    }
    if (!emit) return 0;

    c->last_target_mnits = target;
    *out_nits_16_16 = (int32_t)(((uint64_t)target << 16) / 1000u);
    return 1;
}

#ifdef __cplusplus
}
#endif
#endif /* QCOM_QSH_ALS_H */
