/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure C11 freestanding SNS device_orient/accel decoder and 4-way orientation debounce filter.
 * Adapted from the OPPO Pad Mini macOS orientation protocol and kept zero-FP for kernel use. */
#ifndef SHENG_ORIENT_CORE_H
#define SHENG_ORIENT_CORE_H

#include <stddef.h>
#include <stdint.h>
#include "QcomQshAls.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SHENG_ORIENT_MAX_EVENTS 8u
#define SHENG_ORIENT_ACCEL_HZ_BITS 0x41200000u /* 10.0f, integer IEEE-754 bits */

typedef struct {
    int32_t flatAzMaxMilli;  /* 0.82 g: lying flat holds the previous orientation */
    int32_t magMinMilli;     /* 0.70 g: freefall / shake guard */
    int32_t magMaxMilli;     /* 1.35 g: violent shake guard */
    int32_t hystRatioPct;    /* 196: +/-18 deg hysteresis around 45 deg */
    uint32_t dwellMs;        /* 350 ms stable candidate before committing */
    uint32_t lpfNum;         /* IIR alpha numerator / 8 */
    uint8_t swapLr;          /* Android CCW <-> macOS CW landscape axis mapping */
    uint8_t invertUd;
} ShengOrientConfig;

typedef struct {
    ShengOrientConfig cfg;
    int32_t filtX, filtY, filtZ;
    uint8_t hasFilt;
    int32_t currentOrient;   /* -1 unknown, or 0..3 (macOS rotation code) */
    int32_t candOrient;      /* -1 none, or 0..3 */
    uint64_t candSinceMs;
    uint32_t seq;
    uint32_t rejectedFlat;
    uint32_t rejectedShake;
    uint32_t rejectedHyst;
} ShengOrientFilter;

typedef struct {
    uint32_t msg_id;
    uint8_t is_suid;
    uint8_t has_sensor;
    char suid_type[32];
    uint32_t suid_count;
    QshSuid found_suid;
    uint32_t data_count;
    uint32_t data_bits[4];   /* raw IEEE-754 float bits */
    uint32_t accuracy;
    uint32_t error_code;
} ShengOrientEvent;

typedef struct {
    QshSuid src_suid;
    uint32_t count;
    ShengOrientEvent events[SHENG_ORIENT_MAX_EVENTS];
} ShengOrientReport;

static inline void sheng_orient_zero(void *dst, size_t len)
{
    uint8_t *p = (uint8_t *)dst;
    while (len--) *p++ = 0;
}

static inline void sheng_orient_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (len--) *d++ = *s++;
}

static inline int sheng_orient_streq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        if (*a != *b) return 0;
        ++a;
        ++b;
    }
    return *a == *b;
}

/* Convert non-negative/negative finite IEEE-754 binary32 to signed milli-units without FPU. */
static inline int sheng_orient_f32_to_milli(uint32_t bits, int32_t *out)
{
    if (!out) return 0;
    const uint32_t sign = bits >> 31;
    const uint32_t expRaw = (bits >> 23) & 0xFFu;
    const uint32_t frac = bits & 0x7FFFFFu;
    if (expRaw == 0xFFu) return 0; /* NaN / Inf */
    if (expRaw == 0u) { *out = 0; return 1; }
    const int exp = (int)expRaw - 127;
    if (exp < -20) { *out = 0; return 1; }
    if (exp > 20) {
        *out = sign ? -2000000000 : 2000000000;
        return 1;
    }
    uint64_t sig = (uint64_t)(0x800000u | frac) * 1000ull;
    uint64_t mag;
    if (exp >= 23) {
        mag = sig << (unsigned)(exp - 23);
    } else {
        const unsigned rs = (unsigned)(23 - exp);
        const uint64_t round = (rs > 0u) ? (1ull << (rs - 1u)) : 0ull;
        mag = (sig + round) >> rs;
    }
    if (mag > 2000000000ull) mag = 2000000000ull;
    *out = sign ? -(int32_t)mag : (int32_t)mag;
    return 1;
}

/* Map QSH device_orient milli-units (0,1000,2000,3000,4000) to macOS rotation 0..3, -1 if flat/unknown. */
static inline int32_t sheng_orient_map_device_milli(int32_t valMilli, int oneBased, uint8_t swapLr)
{
    if (valMilli < -500) return -1;
    const int32_t v = (valMilli + 500) / 1000;
    int32_t q = -1;
    if (oneBased) {
        if (v >= 1 && v <= 4) q = (v - 1) & 3;
    } else {
        if (v >= 0 && v <= 3) q = v & 3;
    }
    if (q == 1 && swapLr) q = 3;
    else if (q == 3 && swapLr) q = 1;
    return q;
}

static inline void sheng_orient_config_default(ShengOrientConfig *cfg)
{
    if (!cfg) return;
    cfg->flatAzMaxMilli = 8042;
    cfg->magMinMilli = 6865;
    cfg->magMaxMilli = 13239;
    cfg->hystRatioPct = 196;
    cfg->dwellMs = 350u;
    cfg->lpfNum = 4u;
    cfg->swapLr = 1u;
    cfg->invertUd = 0u;
}

static inline void sheng_orient_filter_init(ShengOrientFilter *st)
{
    if (!st) return;
    sheng_orient_zero(st, sizeof(*st));
    sheng_orient_config_default(&st->cfg);
    st->currentOrient = -1;
    st->candOrient = -1;
}

static inline int32_t sheng_orient_abs32(int32_t v)
{
    return v < 0 ? -v : v;
}

/* Returns 1 when a new stable orientation was committed. */
static inline int sheng_orient_filter_update_accel(ShengOrientFilter *st,
                                                   int32_t rawX, int32_t rawY, int32_t rawZ,
                                                   uint64_t nowMs)
{
    if (!st) return 0;
    if (!st->hasFilt) {
        st->filtX = rawX;
        st->filtY = rawY;
        st->filtZ = rawZ;
        st->hasFilt = 1u;
    } else {
        const int32_t a = (int32_t)((st->cfg.lpfNum >= 1u && st->cfg.lpfNum <= 8u) ? st->cfg.lpfNum : 4u);
        st->filtX = (int32_t)(((int64_t)st->filtX * (8 - a) + (int64_t)rawX * a) / 8);
        st->filtY = (int32_t)(((int64_t)st->filtY * (8 - a) + (int64_t)rawY * a) / 8);
        st->filtZ = (int32_t)(((int64_t)st->filtZ * (8 - a) + (int64_t)rawZ * a) / 8);
    }

    const int64_t fx = st->filtX, fy = st->filtY, fz = st->filtZ;
    const int64_t magSq = fx * fx + fy * fy + fz * fz;
    const int64_t minSq = (int64_t)st->cfg.magMinMilli * st->cfg.magMinMilli;
    const int64_t maxSq = (int64_t)st->cfg.magMaxMilli * st->cfg.magMaxMilli;
    if (magSq < minSq || magSq > maxSq) {
        st->candOrient = -1;
        st->rejectedShake++;
        return 0;
    }

    const int32_t azAbs = sheng_orient_abs32(st->filtZ);
    if (azAbs > st->cfg.flatAzMaxMilli) {
        st->candOrient = -1;
        st->rejectedFlat++;
        return 0;
    }

    const int32_t axAbs = sheng_orient_abs32(st->filtX);
    const int32_t ayAbs = sheng_orient_abs32(st->filtY);
    int32_t cand = -1;
    const int32_t ratio = (st->cfg.hystRatioPct >= 100) ? st->cfg.hystRatioPct : 196;
    if (ayAbs >= axAbs) {
        const int32_t q = (st->filtY >= 0) ? (st->cfg.invertUd ? 2 : 0) : (st->cfg.invertUd ? 0 : 2);
        if (q == st->currentOrient) cand = q;
        else if ((int64_t)ayAbs * 100 >= (int64_t)axAbs * ratio) cand = q;
    } else {
        const int32_t q = (st->filtX >= 0) ? (st->cfg.swapLr ? 3 : 1) : (st->cfg.swapLr ? 1 : 3);
        if (q == st->currentOrient) cand = q;
        else if ((int64_t)axAbs * 100 >= (int64_t)ayAbs * ratio) cand = q;
    }

    if (cand < 0) {
        st->candOrient = -1;
        st->rejectedHyst++;
        return 0;
    }
    if (cand == st->currentOrient) {
        st->candOrient = cand;
        return 0;
    }
    if (cand != st->candOrient) {
        st->candOrient = cand;
        st->candSinceMs = nowMs;
        if (st->currentOrient < 0 && st->cfg.dwellMs == 0u) {
            st->currentOrient = cand;
            st->seq++;
            return 1;
        }
        return 0;
    }
    if (nowMs >= st->candSinceMs && (nowMs - st->candSinceMs) >= st->cfg.dwellMs) {
        st->currentOrient = cand;
        st->seq++;
        return 1;
    }
    return 0;
}

static inline int sheng_orient_should_publish_accel(uint32_t source,
                                                    int devActive,
                                                    int devHasValid,
                                                    int32_t pubOrient,
                                                    uint64_t devLastValidMs,
                                                    int32_t accelOrient,
                                                    uint64_t accelCommitMs,
                                                    uint64_t nowMs)
{
    if (accelOrient < 0 || accelOrient > 3) return 0;
    if (accelOrient == pubOrient) return 0;
    if (source == 2u) return 1;
    if (source != 0u) return 0;
    if (!devActive || !devHasValid) return 1;
    if (devLastValidMs >= accelCommitMs) return 0;
    return (nowMs >= accelCommitMs && (nowMs - accelCommitMs) >= 2000ull) ? 1 : 0;
}

static inline int sheng_orient_parse_suid_msg(qshpb_reader *r, QshSuid *out)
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
        } else if (qshpb_skip(r, w) != QSHPB_OK) {
            return -1;
        }
    }
    return rc == QSHPB_END ? 0 : -1;
}

static inline int sheng_orient_parse_suid_payload(const uint8_t *pay, size_t plen, ShengOrientEvent *ev)
{
    qshpb_reader r;
    qshpb_reader_init(&r, pay, plen);
    uint32_t f = 0, w = 0;
    int rc;
    while ((rc = qshpb_next_field(&r, &f, &w)) == QSHPB_OK) {
        if (f == 1u && w == QSHPB_WT_LEN) {
            const uint8_t *dt = NULL;
            size_t dl = 0;
            if (qshpb_get_bytes(&r, w, &dt, &dl) != QSHPB_OK) return -1;
            const size_t cpy = dl < sizeof(ev->suid_type) - 1u ? dl : sizeof(ev->suid_type) - 1u;
            for (size_t i = 0; i < cpy; ++i) ev->suid_type[i] = (char)dt[i];
            ev->suid_type[cpy] = '\0';
        } else if (f == 2u && w == QSHPB_WT_LEN) {
            qshpb_reader sr;
            if (qshpb_get_submsg(&r, w, &sr) != QSHPB_OK) return -1;
            QshSuid cand = {0, 0};
            if (sheng_orient_parse_suid_msg(&sr, &cand) != 0) return -1;
            if (cand.low != 0u || cand.high != 0u) {
                if (ev->suid_count == 0u) ev->found_suid = cand;
                ev->suid_count++;
            }
        } else if (qshpb_skip(&r, w) != QSHPB_OK) {
            return -1;
        }
    }
    return rc == QSHPB_END ? 0 : -1;
}

static inline int sheng_orient_parse_sensor_payload(const uint8_t *pay, size_t plen, ShengOrientEvent *ev)
{
    qshpb_reader r;
    qshpb_reader_init(&r, pay, plen);
    uint32_t f = 0, w = 0;
    int rc;
    while ((rc = qshpb_next_field(&r, &f, &w)) == QSHPB_OK) {
        if (f == 1u && w == QSHPB_WT_LEN) {
            const uint8_t *fp = NULL;
            size_t flen = 0;
            if (qshpb_get_bytes(&r, w, &fp, &flen) != QSHPB_OK) return -1;
            if (flen % 4u != 0u) return -1;
            const size_t cnt = flen / 4u;
            for (size_t k = 0; k < cnt && ev->data_count < 4u; ++k) {
                ev->data_bits[ev->data_count++] = qsh_rd32(fp + k * 4u);
            }
            ev->has_sensor = 1u;
        } else if (f == 1u && w == QSHPB_WT_I32) {
            uint32_t bits = 0;
            if (qshpb_get_fixed32(&r, w, &bits) != QSHPB_OK) return -1;
            if (ev->data_count < 4u) ev->data_bits[ev->data_count++] = bits;
            ev->has_sensor = 1u;
        } else if (f == 2u && w == QSHPB_WT_VARINT) {
            uint64_t status = 0;
            if (qshpb_get_uint64(&r, w, &status) != QSHPB_OK) return -1;
            ev->accuracy = (uint32_t)status;
        } else if (qshpb_skip(&r, w) != QSHPB_OK) {
            return -1;
        }
    }
    return rc == QSHPB_END ? 0 : -1;
}

static inline int sheng_orient_parse_error_payload(const uint8_t *pay, size_t plen, ShengOrientEvent *ev)
{
    qshpb_reader r;
    qshpb_reader_init(&r, pay, plen);
    uint32_t f = 0, w = 0;
    int rc;
    while ((rc = qshpb_next_field(&r, &f, &w)) == QSHPB_OK) {
        if (f == 1u && w == QSHPB_WT_VARINT) {
            uint64_t code = 0;
            if (qshpb_get_uint64(&r, w, &code) != QSHPB_OK) return -1;
            ev->error_code = (uint32_t)code;
        } else if (qshpb_skip(&r, w) != QSHPB_OK) {
            return -1;
        }
    }
    return rc == QSHPB_END ? 0 : -1;
}

static inline int sheng_orient_parse_report(const uint8_t *pb, size_t pb_len, ShengOrientReport *out)
{
    if (!pb || !out) return -1;
    sheng_orient_zero(out, sizeof(*out));
    qshpb_reader r;
    qshpb_reader_init(&r, pb, pb_len);
    uint32_t f = 0, w = 0;
    int rc;
    while ((rc = qshpb_next_field(&r, &f, &w)) == QSHPB_OK) {
        if (f == 1u && w == QSHPB_WT_LEN) {
            qshpb_reader sub;
            if (qshpb_get_submsg(&r, w, &sub) != QSHPB_OK) return -1;
            if (sheng_orient_parse_suid_msg(&sub, &out->src_suid) != 0) return -1;
        } else if (f == 2u && w == QSHPB_WT_LEN) {
            qshpb_reader er;
            if (qshpb_get_submsg(&r, w, &er) != QSHPB_OK) return -1;
            uint32_t ef = 0, ew = 0, msgId = 0;
            const uint8_t *pay = NULL;
            size_t plen = 0;
            int erc;
            while ((erc = qshpb_next_field(&er, &ef, &ew)) == QSHPB_OK) {
                if (ef == 1u && ew == QSHPB_WT_I32) {
                    if (qshpb_get_fixed32(&er, ew, &msgId) != QSHPB_OK) return -1;
                } else if (ef == 3u && ew == QSHPB_WT_LEN) {
                    if (qshpb_get_bytes(&er, ew, &pay, &plen) != QSHPB_OK) return -1;
                } else if (qshpb_skip(&er, ew) != QSHPB_OK) {
                    return -1;
                }
            }
            if (erc != QSHPB_END) return -1;
            if (out->count < SHENG_ORIENT_MAX_EVENTS) {
                ShengOrientEvent *ev = &out->events[out->count++];
                ev->msg_id = msgId;
                if (msgId == QSH_MSGID_SUID_EVENT && pay && plen > 0u) {
                    ev->is_suid = 1u;
                    if (sheng_orient_parse_suid_payload(pay, plen, ev) != 0) return -1;
                } else if (msgId == QSH_MSGID_STD_SENSOR_EVENT && pay && plen > 0u) {
                    if (sheng_orient_parse_sensor_payload(pay, plen, ev) != 0) return -1;
                } else if ((msgId == 129u || msgId == 770u) && pay && plen > 0u) {
                    (void)sheng_orient_parse_error_payload(pay, plen, ev);
                }
            }
        } else if (qshpb_skip(&r, w) != QSHPB_OK) {
            return -1;
        }
    }
    return rc == QSHPB_END ? 0 : -1;
}

#ifdef __cplusplus
}
#endif

#endif /* SHENG_ORIENT_CORE_H */
