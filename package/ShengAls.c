/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Opt-in SM8550 ADSP QSH Ambient Light Sensor (ALS) + hardware gravity Auto-Rotation client over QRTR.
 * Controlled by boot-arg als=0|1|2 (default 0, completely disabled):
 *   als=0  disabled (zero QRTR port registration, zero ADSP traffic, servloc unchanged)
 *   als=1  observe-only (subscribes to ambient_light, logs lux & target nits, never writes backlight)
 *   als=2  closed-loop (drives AppleARMBacklight via sheng_backlight_set_als with EMA/hysteresis/override)
 *
 * Orientation ("accel" 10 Hz SSC NO_WAKEUP) is multiplexed onto the same SNS_CLIENT_SVC QRTR session
 * (port 0x4001) when als != 0 and orient != 0 (macOS uses als=2, orient=1 by default). Publishes
 * calibrated rotation degrees (0/90/180/270) through ShengVkbdDevice and kern.unixnu_orient, and
 * pauses accel streaming automatically when display turns off or Rotation Lock sets orient_enable=0. */
#include <stddef.h>
#include <stdint.h>
#include "QcomQrtr.h"
#include "QcomQshAls.h"

#if defined(__APPLE__)
#define SHENG_ALS_WEAK __attribute__((weak_import))
#else
#define SHENG_ALS_WEAK __attribute__((weak))
#endif

/* [0] mode (0 off, 1 observe, 2 active), [1] stage (0 idle, 1 hooked, 2 svc400 seen, 3 suid req sent,
 *     4 suid found, 5 enabled, 6 streaming, <0 error), [2] remote node, [3] remote port,
 * [4] rx indications, [5] parse errors, [6] samples accepted, [7] tx requests,
 * [8] last millilux, [9] smoothed millinits, [10] last target nits, [11] backlight updates applied,
 * [12] suppressed samples (display off), [13] manual overrides, [14] display active, [15] tx errors. */
volatile int32_t native_als_stats[16];
/* [0] qmi resp count, [1] last qmi resp (result<<16|error), [2] als_suid.low lo32,
 * [3] als_suid.high lo32, [4] last ind src_suid.low lo32, [5] suid mismatch count,
 * [6] total sub-events seen, [7] last error event code, [8..15] ring of last 8 msg_ids. */
volatile uint32_t native_als_ev_stats[16];
char native_als_pkt_log[640];
static uint32_t gAlsPktPos;
static uint32_t gAlsPktCount;

/* [0] mode, [1] stage (10 svc up, 21 accel enabled, 41 published), [2] stream_active,
 * [3] quadrant (-1 unknown, 0..3 -> 0/90/180/270 deg), [4] filtX, [5] filtY, [6] filtZ (milli-m/s^2),
 * [7] samples accepted, [8] errors. */
volatile int32_t native_orient_stats[9];

extern int PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg) SHENG_ALS_WEAK;
extern int sheng_qrtr_register_port(uint32_t service, uint32_t instance, uint32_t port, QcomQrtrReceive receive, void *context);
extern int sheng_qrtr_send_data(uint32_t from_port, uint32_t node, uint32_t port, const uint8_t *data, uint32_t length);
extern void sheng_qrtr_set_service_hook(QcomQrtrServiceEvent hook, void *context);
extern void sheng_backlight_set_als(int32_t nits_16_16) SHENG_ALS_WEAK;
extern uint64_t sheng_als_now_ms(void) SHENG_ALS_WEAK;
extern int sheng_als_hid_active(void) SHENG_ALS_WEAK;
extern void sheng_als_hid_report_lux(uint32_t mlux) SHENG_ALS_WEAK;
extern void sheng_vkbd_publish_orient(int deg, int stage) SHENG_ALS_WEAK;
extern void sheng_vkbd_set_orient_stage(int stage) SHENG_ALS_WEAK;
extern void sheng_vkbd_set_orient_debug(int xMilli, int yMilli, int zMilli, int samplesLo, int accEnabled) SHENG_ALS_WEAK;

#define SHENG_ALS_CLIENT_PORT 0x4001u
#define SHENG_ALS_DATA_TYPE   "ambient_light"

typedef struct {
    uint32_t mode;
    uint32_t remote_node;
    uint32_t remote_port;
    uint16_t txn;
    uint8_t svc_up;
    uint8_t suid_req_sent;
    uint8_t has_suid;
    uint8_t sensor_enabled;
    QshSuid als_suid;
    ShengAlsController ctrl;
    volatile uint32_t display_active;
    volatile uint32_t manual_seq;
    volatile int32_t manual_nits;
    uint32_t seen_manual_seq;
} ShengAlsState;

static ShengAlsState gAls;

static void pkt_put_ch(char c)
{
    if (gAlsPktPos + 1u < sizeof(native_als_pkt_log)) {
        native_als_pkt_log[gAlsPktPos++] = c;
        native_als_pkt_log[gAlsPktPos] = '\0';
    }
}

static void pkt_put_dec(uint32_t v)
{
    char tmp[12];
    unsigned n = 0;
    if (v == 0u) { pkt_put_ch('0'); return; }
    while (v > 0u && n < sizeof tmp) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (n > 0u) pkt_put_ch(tmp[--n]);
}

static void pkt_put_hex32(uint32_t v)
{
    static const char hex[] = "0123456789abcdef";
    for (int i = 28; i >= 0; i -= 4) pkt_put_ch(hex[(v >> i) & 0xfu]);
}

static void pkt_put_hex_bytes(const uint8_t *p, uint32_t n)
{
    static const char hex[] = "0123456789abcdef";
    for (uint32_t i = 0; i < n; i++) {
        pkt_put_ch(hex[p[i] >> 4]);
        pkt_put_ch(hex[p[i] & 0xfu]);
    }
}

static void pkt_log_event(uint32_t msg_id, uint32_t src_lo, uint32_t plen, const uint8_t *pay)
{
    if (gAlsPktCount >= 16u || gAlsPktPos + 48u >= sizeof(native_als_pkt_log)) return;
    if (gAlsPktCount > 0u) pkt_put_ch(' ');
    pkt_put_dec(msg_id);
    pkt_put_ch(':');
    pkt_put_hex32(src_lo);
    pkt_put_ch(':');
    pkt_put_dec(plen);
    pkt_put_ch(':');
    const uint32_t cpy = plen < 12u ? plen : 12u;
    pkt_put_hex_bytes(pay, cpy);
    gAlsPktCount++;
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *b) {
        if (*a != *b) return 0;
        ++a;
        ++b;
    }
    return *a == *b;
}

static uint64_t now_ms(void)
{
    return &sheng_als_now_ms ? sheng_als_now_ms() : 0u;
}

static int send_pb(const uint8_t *pb, size_t pb_len)
{
    uint8_t qmi[384];
    if (!gAls.svc_up || !pb || !pb_len || pb_len > 360u) return -1;
    const size_t qlen = qsh_qmi_encode_sns_req(qmi, sizeof qmi, ++gAls.txn, pb, (uint16_t)pb_len);
    if (!qlen) {
        native_als_stats[15]++;
        return -1;
    }
    if (sheng_qrtr_send_data(SHENG_ALS_CLIENT_PORT, gAls.remote_node, gAls.remote_port, qmi, (uint32_t)qlen) != 0) {
        native_als_stats[15]++;
        return -1;
    }
    native_als_stats[7]++;
    return 0;
}

static void send_suid_lookup(void)
{
    uint8_t pb[160] = {0};
    const size_t n = qsh_pb_encode_suid_lookup(pb, sizeof pb, SHENG_ALS_DATA_TYPE);
    if (!n || send_pb(pb, n) != 0) {
        native_als_stats[1] = -3;
        return;
    }
    gAls.suid_req_sent = 1;
    native_als_stats[1] = 3;
}

static void send_enable(void)
{
    uint8_t pb[128] = {0};
    if (!gAls.svc_up || !gAls.has_suid || gAls.sensor_enabled) return;
    const size_t n = qsh_pb_encode_on_change_enable(pb, sizeof pb, gAls.als_suid);
    if (!n || send_pb(pb, n) != 0) {
        native_als_stats[1] = -5;
        return;
    }
    gAls.sensor_enabled = 1;
    native_als_stats[1] = 5;
}

/* Orientation sensor client multiplexed onto the same SNS_CLIENT_SVC session and QRTR port as ALS.
 * Single source of truth: the 10 Hz "accel" stream over QSH_CLIENT_PROC_SSC / QSH_DELIVERY_NO_WAKEUP.
 * Pure integer filter: unit-robust gravity normalization (g or m/s^2), 4/8 low-pass, flat and
 * magnitude gates, quadrant hysteresis (196%) and a 350 ms dwell. Publishes macOS rotation degrees
 * (0/90/180/270) through ShengVkbdDevice and kern.unixnu_orient. */

/* Calibrated on sheng native landscape (3048x2032): ay>=ax -> q1(fy>=0)/q3(fy<0), ax>ay -> q0(fx>=0)/q2(fx<0). */
#define ORIENT_MAG_G_LO           800
#define ORIENT_MAG_G_HI           1200
#define ORIENT_MAG_MS2_LO         6865
#define ORIENT_MAG_MS2_HI         13239
#define ORIENT_G_TO_MS2_NUM       9807LL
#define ORIENT_G_TO_MS2_DEN       1000LL
#define ORIENT_FLAT_Z_MAX         8042
#define ORIENT_DWELL_CHANGE_MS    350u
#define ORIENT_DWELL_FIRST_MS     400u
#define ORIENT_DWELL_FIRST_CNT    5u
#define ORIENT_DWELL_FALLBACK_CNT 4u
#define ORIENT_DEBUG_PERIOD_MS    250u

typedef struct {
    uint8_t enabled;
    uint8_t has_acc_suid, acc_enabled;
    volatile uint32_t want_stream;
    QshSuid acc_suid;
    int32_t filtX, filtY, filtZ;
    uint8_t hasFilt;
    int curQ, candQ, lastPubQ, lastStage;
    uint32_t candCount;
    uint32_t samples;
    uint64_t candSinceMs, lastDebugMs;
} OrientState;
static OrientState gOrient;

static int orient_dtype_eq(const char *dt, size_t dlen, const char *want)
{
    size_t i = 0;
    if (!dt || !want) return 0;
    while (want[i]) {
        if (i >= dlen || dt[i] != want[i]) return 0;
        i++;
    }
    return i == dlen;
}

static int orient_suid_same(QshSuid a, QshSuid b)
{
    return a.low == b.low && a.high == b.high;
}

/* IEEE-754 float32 bits -> signed integer milli-units (pure integer, no FPU in kernel hot path). */
static int32_t orient_f32_milli(uint32_t bits)
{
    const int sign = (int)(bits >> 31);
    const int exp = (int)((bits >> 23) & 0xffu);
    const uint32_t mant = bits & 0x7fffffu;
    if (exp == 0 || exp == 255) return 0;
    int64_t m = (int64_t)(mant | 0x800000u) * 1000LL;
    const int sh = exp - 127 - 23;
    if (sh >= 0) {
        if (sh > 40) m = 1000000000LL; else m <<= sh;
    } else {
        m >>= (sh < -63 ? 63 : -sh);
    }
    if (sign) m = -m;
    if (m > 100000000LL) m = 100000000LL;
    if (m < -100000000LL) m = -100000000LL;
    return (int32_t)m;
}

/* Floor of the integer square root (no division, no libcall). */
static uint64_t orient_isqrt64(uint64_t n)
{
    uint64_t res = 0;
    uint64_t bit = 1ull << 62;
    while (bit > n) bit >>= 2;
    while (bit != 0u) {
        if (n >= res + bit) {
            n -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

static void orient_publish_stage(int stage)
{
    if (gOrient.lastStage == stage) return;
    gOrient.lastStage = stage;
    native_orient_stats[1] = stage;
    if (&sheng_vkbd_set_orient_stage) sheng_vkbd_set_orient_stage(stage);
}

/* Debug properties are throttled to ~4 Hz and never call messageClients or touch ShengOrient/Seq. */
static void orient_debug_publish(int force)
{
    const uint64_t t = now_ms();
    if (!force) {
        if (t == 0u) {
            if ((gOrient.samples % 4u) != 1u) return;
        } else if (gOrient.lastDebugMs != 0u && t - gOrient.lastDebugMs < ORIENT_DEBUG_PERIOD_MS) {
            return;
        }
    }
    gOrient.lastDebugMs = t;
    native_orient_stats[4] = gOrient.filtX;
    native_orient_stats[5] = gOrient.filtY;
    native_orient_stats[6] = gOrient.filtZ;
    native_orient_stats[7] = (int32_t)gOrient.samples;
    if (&sheng_vkbd_set_orient_debug) {
        sheng_vkbd_set_orient_debug(gOrient.filtX, gOrient.filtY, gOrient.filtZ,
                                    (int)gOrient.samples, gOrient.acc_enabled ? 1 : 0);
    }
}

static void orient_apply_stream(void)
{
    uint8_t epb[160] = {0};
    if (!gOrient.enabled || !gAls.svc_up || !gOrient.has_acc_suid) return;
    const int should_run = (__atomic_load_n(&gOrient.want_stream, __ATOMIC_ACQUIRE) != 0u) &&
                           (__atomic_load_n(&gAls.display_active, __ATOMIC_ACQUIRE) != 0u);
    if (should_run) {
        if (!gOrient.acc_enabled) {
            /* 10.0f = 0x41200000 IEEE-754 bits, SSC, no-wakeup delivery. */
            const size_t n = qsh_pb_encode_sensor_cfg_ex(epb, sizeof epb, gOrient.acc_suid, 0x41200000u,
                                                         QSH_CLIENT_PROC_SSC, QSH_DELIVERY_NO_WAKEUP);
            if (n && send_pb(epb, n) == 0) {
                gOrient.acc_enabled = 1u;
            } else {
                native_orient_stats[8]++;
            }
        }
    } else if (gOrient.acc_enabled) {
        const size_t n = qsh_pb_encode_client_disable(epb, sizeof epb, gOrient.acc_suid);
        if (n) (void)send_pb(epb, n);
        gOrient.acc_enabled = 0u;
    }
    native_orient_stats[2] = gOrient.acc_enabled ? 1 : 0;
    orient_publish_stage(gOrient.acc_enabled ? 21 : 23);
    orient_debug_publish(1);
}

static int orient_accel_sample(int32_t x, int32_t y, int32_t z)
{
    const uint64_t t = now_ms();
    gOrient.samples++;
    int64_t sx = x, sy = y, sz = z;
    const int64_t raw2 = sx * sx + sy * sy + sz * sz;
    const int64_t mag0 = (int64_t)orient_isqrt64((uint64_t)raw2);
    if (mag0 >= ORIENT_MAG_G_LO && mag0 <= ORIENT_MAG_G_HI) {
        /* g units reported as milli-g: convert to milli-m/s^2. */
        sx = sx * ORIENT_G_TO_MS2_NUM / ORIENT_G_TO_MS2_DEN;
        sy = sy * ORIENT_G_TO_MS2_NUM / ORIENT_G_TO_MS2_DEN;
        sz = sz * ORIENT_G_TO_MS2_NUM / ORIENT_G_TO_MS2_DEN;
    } else if (mag0 < ORIENT_MAG_MS2_LO || mag0 > ORIENT_MAG_MS2_HI) {
        orient_debug_publish(0);
        return -1;
    }
    if (!gOrient.hasFilt) {
        gOrient.filtX = (int32_t)sx;
        gOrient.filtY = (int32_t)sy;
        gOrient.filtZ = (int32_t)sz;
        gOrient.hasFilt = 1u;
    } else {
        gOrient.filtX = (int32_t)(((int64_t)gOrient.filtX * 4 + sx * 4) / 8);
        gOrient.filtY = (int32_t)(((int64_t)gOrient.filtY * 4 + sy * 4) / 8);
        gOrient.filtZ = (int32_t)(((int64_t)gOrient.filtZ * 4 + sz * 4) / 8);
    }
    orient_debug_publish(0);

    const int64_t fx = gOrient.filtX, fy = gOrient.filtY, fz = gOrient.filtZ;
    const int64_t mag2 = fx * fx + fy * fy + fz * fz;
    if (mag2 < (int64_t)ORIENT_MAG_MS2_LO * ORIENT_MAG_MS2_LO ||
        mag2 > (int64_t)ORIENT_MAG_MS2_HI * ORIENT_MAG_MS2_HI) return -1;
    const int64_t az = fz < 0 ? -fz : fz;
    if (az > ORIENT_FLAT_Z_MAX) return -1; /* lying flat: hold current orientation */

    const int64_t ax = fx < 0 ? -fx : fx;
    const int64_t ay = fy < 0 ? -fy : fy;
    int q;
    int64_t dom, oth;
    if (ay >= ax) {
        q = fy >= 0 ? 1 : 3;
        dom = ay; oth = ax;
    } else {
        q = fx >= 0 ? 0 : 2;
        dom = ax; oth = ay;
    }
    if (gOrient.curQ >= 0 && q != gOrient.curQ && dom * 100 < oth * 196) return -1;

    if (q != gOrient.candQ) {
        gOrient.candQ = q;
        gOrient.candSinceMs = t;
        gOrient.candCount = 1u;
    } else if (gOrient.candCount < 1000000u) {
        gOrient.candCount++;
    }

    int dwellOk;
    if (gOrient.curQ < 0) {
        dwellOk = (gOrient.candCount >= ORIENT_DWELL_FIRST_CNT) ||
                  (t != gOrient.candSinceMs && t - gOrient.candSinceMs >= ORIENT_DWELL_FIRST_MS);
    } else {
        dwellOk = (t != gOrient.candSinceMs && t - gOrient.candSinceMs >= ORIENT_DWELL_CHANGE_MS) ||
                  (t == gOrient.candSinceMs && gOrient.candCount >= ORIENT_DWELL_FALLBACK_CNT);
    }
    if (!dwellOk) return -1;
    gOrient.curQ = q;
    native_orient_stats[3] = q;
    if (gOrient.lastPubQ == q) return -1;
    gOrient.lastPubQ = q;
    gOrient.lastStage = 41;
    native_orient_stats[1] = 41;
    if (&sheng_vkbd_publish_orient) sheng_vkbd_publish_orient((q & 3) * 90, 41);
    return q;
}

static void orient_send_suid_lookups(void)
{
    uint8_t pb[160] = {0};
    size_t n;
    if (!gOrient.enabled || !gAls.svc_up) return;
    n = qsh_pb_encode_suid_lookup(pb, sizeof pb, "accel");
    if (n) (void)send_pb(pb, n);
}

static void orient_on_service_up(void)
{
    if (!gOrient.enabled) return;
    gOrient.has_acc_suid = 0u;
    gOrient.acc_enabled = 0u;
    gOrient.acc_suid = (QshSuid){0u, 0u};
    native_orient_stats[2] = 0;
    orient_debug_publish(1);
    orient_send_suid_lookups();
    orient_publish_stage(10);
}

static void orient_on_service_down(void)
{
    if (!gOrient.enabled) return;
    gOrient.has_acc_suid = 0u;
    gOrient.acc_enabled = 0u;
    gOrient.acc_suid = (QshSuid){0u, 0u};
    native_orient_stats[2] = 0;
    orient_debug_publish(1);
    orient_publish_stage(9);
}

/* Self-contained walker over SNS_CLIENT_IND_MSG pb: handles per-event SUID + payload pairs so
 * batched indications from different sensors never clobber ALS data_bits. Only "accel" is used
 * for orientation; each STD_SENSOR_EVENT uses the first three floats (x/y/z) of its data field. */
static void orient_scan_indication(const uint8_t *pb, size_t pb_len)
{
    if (!gOrient.enabled || !pb || !pb_len) return;
    qshpb_reader r = {0};
    qshpb_reader_init(&r, pb, pb_len);
    uint32_t f = 0, w = 0;
    int rc;
    QshSuid cur_suid = {0u, 0u};

    while ((rc = qshpb_next_field(&r, &f, &w)) == QSHPB_OK) {
        if (f == 1u && w == QSHPB_WT_LEN) {
            qshpb_reader sub = {0};
            if (qshpb_get_submsg(&r, w, &sub) != QSHPB_OK) continue;
            QshSuid s = {0u, 0u};
            if (qsh_pb_parse_suid_msg(&sub, &s) == 0) cur_suid = s;
        } else if (f == 2u && w == QSHPB_WT_LEN) {
            qshpb_reader sub = {0};
            if (qshpb_get_submsg(&r, w, &sub) != QSHPB_OK) continue;
            uint32_t ef = 0, ew = 0, msg_id = 0;
            const uint8_t *pay = NULL;
            size_t plen = 0;
            int erc;
            while ((erc = qshpb_next_field(&sub, &ef, &ew)) == QSHPB_OK) {
                if (ef == 1u && ew == QSHPB_WT_I32) {
                    uint32_t v = 0;
                    if (qshpb_get_fixed32(&sub, ew, &v) != QSHPB_OK) break;
                    msg_id = v;
                } else if (ef == 3u && ew == QSHPB_WT_LEN) {
                    if (qshpb_get_bytes(&sub, ew, &pay, &plen) != QSHPB_OK) break;
                } else {
                    if (qshpb_skip(&sub, ew) != QSHPB_OK) break;
                }
            }
            if (erc != QSHPB_END || !pay || !plen) continue;

            if (msg_id == QSH_MSGID_SUID_EVENT) {
                qshpb_reader sr = {0};
                qshpb_reader_init(&sr, pay, plen);
                uint32_t sf = 0, sw = 0;
                const char *dt = NULL;
                size_t dlen = 0;
                QshSuid cand = {0u, 0u};
                int gotSuid = 0, src;
                while ((src = qshpb_next_field(&sr, &sf, &sw)) == QSHPB_OK) {
                    if (sf == 1u && sw == QSHPB_WT_LEN) {
                        if (qshpb_get_bytes(&sr, sw, (const uint8_t **)&dt, &dlen) != QSHPB_OK) break;
                    } else if (sf == 2u && sw == QSHPB_WT_LEN) {
                        qshpb_reader ssub = {0};
                        if (qshpb_get_submsg(&sr, sw, &ssub) != QSHPB_OK) continue;
                        QshSuid c2 = {0u, 0u};
                        if (qsh_pb_parse_suid_msg(&ssub, &c2) != 0) continue;
                        if (!gotSuid && (c2.low != 0u || c2.high != 0u)) { cand = c2; gotSuid = 1; }
                    } else {
                        if (qshpb_skip(&sr, sw) != QSHPB_OK) break;
                    }
                }
                if (src != QSHPB_END || !gotSuid || !dt) continue;
                if (orient_dtype_eq(dt, dlen, "accel")) {
                    gOrient.acc_suid = cand;
                    gOrient.has_acc_suid = 1u;
                    orient_apply_stream();
                }
            } else if (msg_id == QSH_MSGID_STD_SENSOR_EVENT) {
                if (!gOrient.has_acc_suid || !orient_suid_same(cur_suid, gOrient.acc_suid)) continue;
                uint32_t bits[3] = {0u, 0u, 0u};
                uint32_t nbits = 0;
                qshpb_reader dr = {0};
                qshpb_reader_init(&dr, pay, plen);
                uint32_t df = 0, dw = 0;
                int drc;
                while ((drc = qshpb_next_field(&dr, &df, &dw)) == QSHPB_OK) {
                    if (df == 1u && dw == QSHPB_WT_LEN) {
                        const uint8_t *fp = NULL;
                        size_t flen = 0;
                        if (qshpb_get_bytes(&dr, dw, &fp, &flen) != QSHPB_OK) break;
                        if (fp && flen % 4u == 0u) {
                            const size_t cnt = flen / 4u;
                            for (size_t k = 0; k < cnt && nbits < 3u; ++k) bits[nbits++] = qsh_rd32(fp + k * 4u);
                        }
                    } else if (df == 1u && dw == QSHPB_WT_I32) {
                        uint32_t v = 0;
                        if (qshpb_get_fixed32(&dr, dw, &v) != QSHPB_OK) break;
                        if (nbits < 3u) bits[nbits++] = v;
                    } else {
                        if (qshpb_skip(&dr, dw) != QSHPB_OK) break;
                    }
                }
                if (drc != QSHPB_END || nbits < 3u) continue;
                (void)orient_accel_sample(orient_f32_milli(bits[0]),
                                          orient_f32_milli(bits[1]),
                                          orient_f32_milli(bits[2]));
            }
        } else {
            if (qshpb_skip(&r, w) != QSHPB_OK) break;
        }
    }
}

static void als_receive(void *ctx, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from_port,
                        const uint8_t *data, uint32_t length)
{
    (void)ctx;
    (void)q;
    (void)port;
    (void)node;
    (void)from_port;
    if (!gAls.mode || !data || !length) return;
    if (data[0] == QSH_QMI_TYPE_RESP) {
        uint32_t res_err = 0;
        native_als_ev_stats[0] = native_als_ev_stats[0] + 1u;
        if (qsh_qmi_extract_resp_err(data, length, &res_err) == 0) {
            native_als_ev_stats[1] = res_err;
        }
        return;
    }
    if (data[0] != QSH_QMI_TYPE_IND) return;

    const uint8_t *pb = NULL;
    size_t pb_len = 0;
    uint64_t client_id = 0;
    if (qsh_qmi_extract_ind_pb(data, length, &client_id, &pb, &pb_len) != 0) {
        native_als_stats[5]++;
        return;
    }
    native_als_stats[4]++;
    orient_scan_indication(pb, pb_len);

    QshEventParsed ev = {0};
    if (qsh_pb_parse_client_event(pb, pb_len, &ev) != 0) {
        native_als_stats[5]++;
        return;
    }
    native_als_ev_stats[4] = (uint32_t)ev.src_suid.low;
    if (ev.error_code) native_als_ev_stats[7] = ev.error_code;
    const uint32_t rec = ev.ev_count < 8u ? ev.ev_count : 8u;
    for (uint32_t i = 0; i < rec; i++) {
        const uint32_t seq = native_als_ev_stats[6];
        native_als_ev_stats[8u + (seq & 7u)] = ev.ev_msg_ids[i];
        native_als_ev_stats[6] = seq + 1u;
        pkt_log_event(ev.ev_msg_ids[i], (uint32_t)ev.src_suid.low, ev.ev_plens[i], ev.ev_pay[i]);
    }

    const uint32_t mseq = __atomic_load_n(&gAls.manual_seq, __ATOMIC_ACQUIRE);
    if (mseq != gAls.seen_manual_seq) {
        gAls.seen_manual_seq = mseq;
        const int32_t mn = __atomic_load_n(&gAls.manual_nits, __ATOMIC_RELAXED);
        sheng_als_ctrl_manual(&gAls.ctrl, mn, now_ms());
    }

    const int active = __atomic_load_n(&gAls.display_active, __ATOMIC_ACQUIRE) != 0u;
    gAls.ctrl.display_active = (uint8_t)active;

    if (ev.has_suid_resp && str_eq(ev.suid_data_type, SHENG_ALS_DATA_TYPE)) {
        native_als_ev_stats[2] = (uint32_t)ev.found_suid.low;
        native_als_ev_stats[3] = (uint32_t)ev.found_suid.high;
        if (ev.found_suid.low == 0u && ev.found_suid.high == 0u) return;
        gAls.als_suid = ev.found_suid;
        gAls.has_suid = 1;
        native_als_stats[1] = 4;
        send_enable();
        return;
    }

    if (ev.has_sensor_data && ev.data_count >= 1u && gAls.has_suid && !qsh_suid_eq(ev.src_suid, gAls.als_suid)) {
        native_als_ev_stats[5] = native_als_ev_stats[5] + 1u;
        return;
    }
    if (ev.has_sensor_data && ev.data_count >= 1u && gAls.has_suid && qsh_suid_eq(ev.src_suid, gAls.als_suid)) {
        if (!active) {
            native_als_stats[12]++;
            return;
        }
        uint32_t mlux = 0;
        if (!qsh_f32_bits_to_millilux(ev.data_bits[0], &mlux)) {
            native_als_stats[5]++;
            return;
        }
        native_als_stats[1] = 6;
        native_als_stats[6]++;
        native_als_stats[8] = (int32_t)mlux;

        if (&sheng_als_hid_report_lux) sheng_als_hid_report_lux(mlux);

        int32_t target_16_16 = 0;
        const int update = sheng_als_ctrl_sample(&gAls.ctrl, mlux, now_ms(), &target_16_16);
        native_als_stats[9] = (int32_t)gAls.ctrl.smoothed_mnits;
        const int hid_owned = (&sheng_als_hid_active && sheng_als_hid_active());
        if (update) {
            native_als_stats[10] = (int32_t)((uint32_t)target_16_16 >> 16);
            if (gAls.mode == 2u && !hid_owned && &sheng_backlight_set_als && gAls.ctrl.display_active) {
                sheng_backlight_set_als(target_16_16);
                native_als_stats[11]++;
            }
        }
    }
}

static void als_service_event(void *ctx, QcomQrtr *q, uint32_t service, uint32_t instance,
                              uint32_t node, uint32_t port, int added)
{
    (void)ctx;
    (void)q;
    (void)instance;
    if (!gAls.mode || service != QSH_SNS_CLIENT_SVC_ID) return;
    if (!added) {
        gAls.svc_up = 0;
        gAls.suid_req_sent = 0;
        gAls.has_suid = 0;
        gAls.sensor_enabled = 0;
        native_als_stats[1] = 1;
        native_als_stats[2] = -1;
        native_als_stats[3] = -1;
        orient_on_service_down();
        return;
    }
    if (gAls.svc_up && gAls.remote_node == node && gAls.remote_port == port) return;
    gAls.remote_node = node;
    gAls.remote_port = port;
    gAls.svc_up = 1;
    gAls.suid_req_sent = 0;
    gAls.has_suid = 0;
    gAls.sensor_enabled = 0;
    native_als_stats[1] = 2;
    native_als_stats[2] = (int32_t)node;
    native_als_stats[3] = (int32_t)port;
    send_suid_lookup();
    orient_on_service_up();
}

int sheng_als_enabled(void)
{
    return gAls.mode != 0u;
}

int sheng_orient_enabled(void)
{
    return gOrient.enabled != 0u;
}

int sheng_orient_control(int set, int enable)
{
    if (!gOrient.enabled) return -1;
    if (!set) return (int)__atomic_load_n(&gOrient.want_stream, __ATOMIC_ACQUIRE);
    __atomic_store_n(&gOrient.want_stream, enable ? 1u : 0u, __ATOMIC_RELEASE);
    orient_apply_stream();
    return 0;
}

void sheng_als_notify_manual(int32_t nits_16_16)
{
    if (!__atomic_load_n(&gAls.mode, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&gAls.manual_nits, nits_16_16, __ATOMIC_RELAXED);
    __atomic_add_fetch(&gAls.manual_seq, 1u, __ATOMIC_RELEASE);
    native_als_stats[13]++;
}

void sheng_als_notify_display(int active)
{
    if (!__atomic_load_n(&gAls.mode, __ATOMIC_ACQUIRE)) return;
    const uint32_t next = active ? 1u : 0u;
    __atomic_store_n(&gAls.display_active, next, __ATOMIC_RELEASE);
    native_als_stats[14] = (int32_t)next;
    orient_apply_stream();
}

void sheng_als_attach(void)
{
    uint32_t mode = 0u;
    if (&PE_parse_boot_argn) PE_parse_boot_argn("als", &mode, (int)sizeof mode);
    if (mode > 2u) mode = 0u;
    gAls = (ShengAlsState){0};
    gAls.mode = mode;
    gOrient = (OrientState){0};
    gOrient.curQ = -1;
    gOrient.candQ = -1;
    gOrient.lastPubQ = -1;
    gOrient.lastStage = -1;
    gOrient.want_stream = 1u;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    uint32_t omode = 1u;
#else
    uint32_t omode = 0u;
#endif
    if (&PE_parse_boot_argn) PE_parse_boot_argn("orient", &omode, (int)sizeof omode);
    gOrient.enabled = (mode != 0u && omode != 0u) ? 1u : 0u;
    gAls.display_active = 1u;
    sheng_als_ctrl_init(&gAls.ctrl);
    native_als_stats[0] = (int32_t)mode;
    native_als_stats[2] = -1;
    native_als_stats[3] = -1;
    native_als_stats[14] = 1;
    for (unsigned i = 0; i < 16u; ++i) native_als_ev_stats[i] = 0u;
    for (unsigned i = 0; i < 9u; ++i) native_orient_stats[i] = 0;
    native_orient_stats[0] = (int32_t)gOrient.enabled;
    native_orient_stats[3] = -1;
    gAlsPktPos = 0u;
    gAlsPktCount = 0u;
    native_als_pkt_log[0] = '\0';
    if (!mode) return;

    if (sheng_qrtr_register_port(0u, 0u, SHENG_ALS_CLIENT_PORT, als_receive, NULL) != 0) {
        native_als_stats[1] = -1;
        gAls.mode = 0u;
        return;
    }
    sheng_qrtr_set_service_hook(als_service_event, NULL);
    native_als_stats[1] = 1;
}
