/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan test for QcomQshPb.h, QcomQshAls.h, QcomQrtr service hook, and ShengAls.c. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "QcomQrtr.h"
#include "QcomQshAls.h"
#include "ShengAlsHidCore.h"

static unsigned gChecks;
#define CHECK(v) do { \
    ++gChecks; \
    if (!(v)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #v); exit(1); } \
} while (0)

static double bits_to_double(uint64_t bits)
{
    double value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static double double_abs(double value) { return value < 0.0 ? -value : value; }

/* ---- Mock platform/QRTR shims for ShengAls.c ---- */
extern volatile int32_t native_als_stats[16];
extern volatile uint32_t native_als_ev_stats[16];
extern char native_als_pkt_log[640];
extern volatile int32_t native_als_cct_stats[16];
extern volatile uint32_t native_als_cct_bits[8];
extern volatile int32_t native_als_cct_milli[8];
extern int sheng_als_enabled(void);
extern void sheng_als_attach(void);
extern void sheng_als_notify_manual(int32_t nits_16_16);
extern void sheng_als_notify_display(int active);

static uint32_t gBootAls;
static uint64_t gNowMs;
static QcomQrtr gQrtr;
static uint8_t gLastTx[512];
static uint32_t gLastTxLen;
static unsigned gTxCount;
static unsigned gBlUpdates;
static int32_t gLastBlNits;
static int gHidActive;
static unsigned gHidReports;
static uint32_t gLastHidMlux;
static unsigned gHidCctReports;
static uint32_t gLastHidKelvin;

int sheng_als_hid_active(void) { return gHidActive; }

void sheng_als_hid_report_lux(uint32_t mlux)
{
    gHidReports++;
    gLastHidMlux = mlux;
}

void sheng_als_hid_report_cct(uint32_t kelvin)
{
    gHidCctReports++;
    gLastHidKelvin = kelvin;
}

int PE_parse_boot_argn(const char *name, void *ptr, int max_arg)
{
    if (strcmp(name, "als") == 0 && max_arg == (int)sizeof(uint32_t)) {
        memcpy(ptr, &gBootAls, sizeof gBootAls);
        return 1;
    }
    return 0;
}

uint64_t sheng_als_now_ms(void) { return gNowMs; }

void sheng_backlight_set_als(int32_t nits_16_16)
{
    gBlUpdates++;
    gLastBlNits = nits_16_16;
}

static int mock_qrtr_send(void *ctx, const uint8_t *pkt, uint32_t len)
{
    (void)ctx;
    CHECK(len <= sizeof gLastTx);
    memcpy(gLastTx, pkt, len);
    gLastTxLen = len;
    gTxCount++;
    return 0;
}

int sheng_qrtr_register_port(uint32_t service, uint32_t instance, uint32_t port, QcomQrtrReceive receive, void *context)
{
    return qcom_qrtr_add_service(&gQrtr, service, instance, port, receive, context);
}

int sheng_qrtr_send_data(uint32_t from_port, uint32_t node, uint32_t port, const uint8_t *data, uint32_t length)
{
    return qcom_qrtr_send_data(&gQrtr, from_port, node, port, data, length);
}

void sheng_qrtr_set_service_hook(QcomQrtrServiceEvent hook, void *context)
{
    qcom_qrtr_set_service_hook(&gQrtr, hook, context);
}

/* ---- Helpers to synthesize QRTR / QMI / protobuf packets from ADSP ---- */
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t f32_bits(float f)
{
    union { float f; uint32_t u; } c;
    c.f = f;
    return c.u;
}

static void feed_ctrl(uint32_t type, uint32_t svc, uint32_t inst, uint32_t node, uint32_t port)
{
    uint8_t pkt[32 + 20];
    memset(pkt, 0, sizeof pkt);
    wr32(pkt + 0, 1u);
    wr32(pkt + 4, type);
    wr32(pkt + 8, node);
    wr32(pkt + 12, QCOM_QRTR_PORT_CTRL);
    wr32(pkt + 20, 20u);
    wr32(pkt + 24, 1u);
    wr32(pkt + 28, QCOM_QRTR_PORT_CTRL);
    wr32(pkt + 32, type);
    wr32(pkt + 36, svc);
    wr32(pkt + 40, inst);
    wr32(pkt + 44, node);
    wr32(pkt + 48, port);
    CHECK(qcom_qrtr_receive(&gQrtr, pkt, sizeof pkt) == 0);
}

static void feed_ind_pb(uint32_t src_node, uint32_t src_port, const uint8_t *pb, size_t pb_len)
{
    uint8_t qmi[256];
    uint16_t tlv2_len = (uint16_t)(2u + pb_len);
    uint16_t msg_len = (uint16_t)(3u + 8u + 3u + tlv2_len);
    qmi[0] = QSH_QMI_TYPE_IND;
    qsh_wr16(qmi + 1, 1u);
    qsh_wr16(qmi + 3, QSH_SNS_CLIENT_REPORT_IND);
    qsh_wr16(qmi + 5, msg_len);
    qmi[7] = 0x01u;
    qsh_wr16(qmi + 8, 8u);
    wr32(qmi + 10, 0x11223344u);
    wr32(qmi + 14, 0x55667788u);
    qmi[18] = 0x02u;
    qsh_wr16(qmi + 19, tlv2_len);
    qsh_wr16(qmi + 21, (uint16_t)pb_len);
    memcpy(qmi + 23, pb, pb_len);

    uint32_t qlen = (uint32_t)(7u + msg_len);
    uint32_t padded = (qlen + 3u) & ~3u;
    uint8_t pkt[32 + 256];
    memset(pkt, 0, 32 + padded);
    wr32(pkt + 0, 1u);
    wr32(pkt + 4, QCOM_QRTR_DATA);
    wr32(pkt + 8, src_node);
    wr32(pkt + 12, src_port);
    wr32(pkt + 20, qlen);
    wr32(pkt + 24, 1u);
    wr32(pkt + 28, 0x4001u);
    memcpy(pkt + 32, qmi, qlen);
    CHECK(qcom_qrtr_receive(&gQrtr, pkt, 32u + padded) == 0);
}

static size_t build_suid_event_pb(uint8_t *out, size_t cap, const char *dt, QshSuid found)
{
    uint8_t inner[64];
    qshpb_writer iw;
    size_t sm = 0;
    qshpb_writer_init(&iw, inner, sizeof inner);
    qshpb_put_bytes(&iw, 1u, (const uint8_t *)dt, strlen(dt));
    qshpb_submsg_begin(&iw, 2u, &sm);
    qshpb_put_fixed64(&iw, 1u, found.low);
    qshpb_put_fixed64(&iw, 2u, found.high);
    qshpb_submsg_end(&iw, sm);
    CHECK(iw.err == QSHPB_OK);

    qshpb_writer w;
    size_t m1 = 0, m2 = 0;
    qshpb_writer_init(&w, out, cap);
    qshpb_submsg_begin(&w, 1u, &m1);
    qshpb_put_fixed64(&w, 1u, QSH_SUID_LOOKUP_LOW);
    qshpb_put_fixed64(&w, 2u, QSH_SUID_LOOKUP_HIGH);
    qshpb_submsg_end(&w, m1);
    qshpb_submsg_begin(&w, 2u, &m2);
    qshpb_put_fixed32(&w, 1u, QSH_MSGID_SUID_EVENT);
    qshpb_put_bytes(&w, 3u, inner, iw.pos);
    qshpb_submsg_end(&w, m2);
    CHECK(w.err == QSHPB_OK);
    return w.pos;
}

static size_t build_als_event_pb(uint8_t *out, size_t cap, QshSuid src, uint32_t lux_bits, int packed)
{
    uint8_t inner[32];
    qshpb_writer iw;
    qshpb_writer_init(&iw, inner, sizeof inner);
    if (packed) {
        uint8_t fp[4];
        wr32(fp, lux_bits);
        qshpb_put_bytes(&iw, 1u, fp, 4u);
    } else {
        qshpb_put_fixed32(&iw, 1u, lux_bits);
    }
    qshpb_put_uint64(&iw, 2u, 3u);
    CHECK(iw.err == QSHPB_OK);

    qshpb_writer w;
    size_t m1 = 0, m2 = 0;
    qshpb_writer_init(&w, out, cap);
    qshpb_submsg_begin(&w, 1u, &m1);
    qshpb_put_fixed64(&w, 1u, src.low);
    qshpb_put_fixed64(&w, 2u, src.high);
    qshpb_submsg_end(&w, m1);
    qshpb_submsg_begin(&w, 2u, &m2);
    qshpb_put_fixed32(&w, 1u, QSH_MSGID_STD_SENSOR_EVENT);
    qshpb_put_bytes(&w, 3u, inner, iw.pos);
    qshpb_submsg_end(&w, m2);
    CHECK(w.err == QSHPB_OK);
    return w.pos;
}

static size_t build_cct_event_pb(uint8_t *out, size_t cap, QshSuid src, uint32_t kelvin_bits)
{
    uint8_t inner[64];
    uint8_t fp[4];
    qshpb_writer iw;
    qshpb_writer_init(&iw, inner, sizeof inner);
    wr32(fp, kelvin_bits);
    qshpb_put_bytes(&iw, 1u, fp, sizeof fp);
    qshpb_put_uint64(&iw, 2u, 3u);
    CHECK(iw.err == QSHPB_OK);

    qshpb_writer w;
    size_t m1 = 0, m2 = 0;
    qshpb_writer_init(&w, out, cap);
    qshpb_submsg_begin(&w, 1u, &m1);
    qshpb_put_fixed64(&w, 1u, src.low);
    qshpb_put_fixed64(&w, 2u, src.high);
    qshpb_submsg_end(&w, m1);
    qshpb_submsg_begin(&w, 2u, &m2);
    qshpb_put_fixed32(&w, 1u, QSH_MSGID_STD_SENSOR_EVENT);
    qshpb_put_bytes(&w, 3u, inner, iw.pos);
    qshpb_submsg_end(&w, m2);
    CHECK(w.err == QSHPB_OK);
    return w.pos;
}

static uint32_t decode_last_tx_msgid(void)
{
    CHECK(gLastTxLen > 32u + 12u);
    const uint8_t *qmi = gLastTx + 32u;
    CHECK(qmi[0] == QSH_QMI_TYPE_REQ);
    CHECK(qsh_rd16(qmi + 3) == QSH_SNS_CLIENT_REQ_MSG);
    uint16_t pb_len = qsh_rd16(qmi + 10);
    const uint8_t *pb = qmi + 12u;
    qshpb_reader r;
    qshpb_reader_init(&r, pb, pb_len);
    uint32_t f = 0, w = 0, msg_id = 0;
    while (qshpb_next_field(&r, &f, &w) == QSHPB_OK) {
        if (f == 2u) {
            CHECK(w == QSHPB_WT_I32);
            CHECK(qshpb_get_fixed32(&r, w, &msg_id) == QSHPB_OK);
        } else {
            CHECK(qshpb_skip(&r, w) == QSHPB_OK);
        }
    }
    return msg_id;
}

static void test_pb_edge_cases(void)
{
    /* Reject deprecated group, bad wire, overflow varint, truncated len */
    uint8_t bad_group[] = { (1u << 3) | QSHPB_WT_SGROUP };
    qshpb_reader r;
    uint32_t f = 0, w = 0;
    qshpb_reader_init(&r, bad_group, sizeof bad_group);
    CHECK(qshpb_next_field(&r, &f, &w) == QSHPB_E_GROUP && r.pos == 0u);

    uint8_t bad_wire[] = { (1u << 3) | 6u };
    qshpb_reader_init(&r, bad_wire, sizeof bad_wire);
    CHECK(qshpb_next_field(&r, &f, &w) == QSHPB_E_BADWIRE && r.pos == 0u);

    uint8_t overflow_varint[] = {0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x02};
    uint64_t out = 0;
    qshpb_reader_init(&r, overflow_varint, sizeof overflow_varint);
    CHECK(qshpb_read_varint(&r, &out) == QSHPB_E_OVERFLOW && r.pos == 0u);

    uint8_t trunc_bytes[] = { 0x05, 0x01, 0x02 };
    const uint8_t *d = NULL;
    size_t dn = 0;
    qshpb_reader_init(&r, trunc_bytes, sizeof trunc_bytes);
    CHECK(qshpb_read_bytes(&r, &d, &dn) == QSHPB_E_LEN && r.pos == 0u);
}

static void test_f32_to_millilux(void)
{
    uint32_t mlux = 0;
    CHECK(qsh_f32_bits_to_millilux(f32_bits(0.0f), &mlux) && mlux == 0u);
    CHECK(qsh_f32_bits_to_millilux(f32_bits(-0.0f), &mlux) && mlux == 0u);
    CHECK(qsh_f32_bits_to_millilux(f32_bits(0.5f), &mlux) && mlux == 500u);
    CHECK(qsh_f32_bits_to_millilux(f32_bits(1.0f), &mlux) && mlux == 1000u);
    CHECK(qsh_f32_bits_to_millilux(f32_bits(10.0f), &mlux) && mlux == 10000u);
    CHECK(qsh_f32_bits_to_millilux(f32_bits(140.5f), &mlux) && mlux == 140500u);
    CHECK(qsh_f32_bits_to_millilux(f32_bits(100000.0f), &mlux) && mlux == 100000000u);
    CHECK(qsh_f32_bits_to_millilux(f32_bits(200000.0f), &mlux) && mlux == SHENG_ALS_MAX_MILLILUX);
    CHECK(!qsh_f32_bits_to_millilux(f32_bits(-1.0f), &mlux));
    CHECK(!qsh_f32_bits_to_millilux(0x7FC00000u, &mlux)); /* NaN */
    CHECK(!qsh_f32_bits_to_millilux(0x7F800000u, &mlux)); /* +Inf */
}

static void test_controller_behavior(void)
{
    ShengAlsController c;
    sheng_als_ctrl_init(&c);
    /* Curve monotonicity */
    uint32_t prev = 0;
    const uint32_t pts[] = {0u, 1000u, 10000u, 50000u, 150000u, 500000u, 2000000u, 10000000u, 50000000u};
    for (unsigned i = 0; i < sizeof(pts)/sizeof(pts[0]); ++i) {
        uint32_t y = sheng_als_curve_mnits(pts[i]);
        CHECK(y >= prev && y >= SHENG_ALS_MIN_MILLINITS && y <= 500000u);
        prev = y;
    }
    int32_t out = 0;
    CHECK(sheng_als_ctrl_sample(&c, 150000u, 1000u, &out));
    CHECK(out == (int32_t)((140000ull << 16) / 1000u));

    /* Tiny lux jitter suppressed by hysteresis */
    CHECK(!sheng_als_ctrl_sample(&c, 155000u, 2000u, &out));

    /* Brightening converges faster than dimming */
    ShengAlsController up, dn;
    sheng_als_ctrl_init(&up);
    sheng_als_ctrl_init(&dn);
    CHECK(sheng_als_ctrl_sample(&up, 0u, 0u, &out));
    CHECK(sheng_als_ctrl_sample(&dn, 10000000u, 0u, &out));
    (void)sheng_als_ctrl_sample(&up, 10000000u, 1000u, &out);
    (void)sheng_als_ctrl_sample(&dn, 0u, 1000u, &out);
    const uint32_t up_step = up.smoothed_mnits - SHENG_ALS_MIN_MILLINITS;
    const uint32_t dn_step = 500000u - dn.smoothed_mnits;
    CHECK(up_step > dn_step * 3u);

    /* Manual override pauses updates for 5 minutes */
    sheng_als_ctrl_manual(&c, 250 << 16, 10000u);
    CHECK(!sheng_als_ctrl_sample(&c, 10000000u, 20000u, &out));
    CHECK(sheng_als_ctrl_sample(&c, 10000000u, 10000u + SHENG_ALS_OVERRIDE_PAUSE_MS + 1u, &out));
}

static void test_lifecycle(void)
{
    const QshSuid als = {0x1122334455667788ULL, 0x99AABBCCDDEEFF00ULL};
    const QshSuid cct = {0x2233445566778899ULL, 0xAABBCCDDEEFF0011ULL};
    uint8_t pb[160];

    /* als=0: completely inert */
    gBootAls = 0u; gTxCount = 0; gBlUpdates = 0;
    qcom_qrtr_init(&gQrtr, 1u, mock_qrtr_send, NULL);
    sheng_als_attach();
    CHECK(!sheng_als_enabled() && gQrtr.local_count == 0u && gQrtr.service_hook == NULL);
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x10u);
    CHECK(gTxCount == 0u && gBlUpdates == 0u);

    /* als=1: observe-only never writes backlight */
    gBootAls = 1u; gTxCount = 0; gBlUpdates = 0; gNowMs = 1000u;
    qcom_qrtr_init(&gQrtr, 1u, mock_qrtr_send, NULL);
    sheng_als_attach();
    CHECK(sheng_als_enabled());
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x10u);
    CHECK(gTxCount == 2u && decode_last_tx_msgid() == QSH_MSGID_SUID_REQ);
    size_t n = build_suid_event_pb(pb, sizeof pb, "ambient_light", als);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gTxCount == 3u && decode_last_tx_msgid() == QSH_MSGID_STD_ON_CHANGE_CFG);
    n = build_als_event_pb(pb, sizeof pb, als, f32_bits(150.0f), 1);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(native_als_stats[6] == 1 && native_als_stats[8] == 150000 && native_als_stats[10] == 140);
    CHECK(gBlUpdates == 0u);

    /* Front CCT sensor: SUID lookup, enable, and Kelvin data[0] event */
    n = build_suid_event_pb(pb, sizeof pb, "cct_front", cct);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gTxCount == 4u && decode_last_tx_msgid() == QSH_MSGID_STD_ON_CHANGE_CFG);
    CHECK(native_als_cct_stats[0] == 4 && native_als_cct_stats[1] == (int32_t)(uint32_t)cct.low &&
          native_als_cct_stats[2] == (int32_t)(uint32_t)cct.high);
    const uint32_t cct_bits = f32_bits(6382.0f);
    const unsigned hid_reports_before = gHidReports;
    const unsigned hid_cct_before = gHidCctReports;
    n = build_cct_event_pb(pb, sizeof pb, cct, cct_bits);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(native_als_cct_stats[0] == 5 && native_als_cct_stats[3] == 1 && native_als_cct_stats[5] == 1);
    CHECK(native_als_cct_stats[6] == 1 && native_als_cct_bits[0] == cct_bits &&
          native_als_cct_bits[1] == 0u);
    CHECK(native_als_cct_milli[0] == 6382000 && native_als_cct_stats[10] == 6382000 &&
          native_als_cct_stats[11] == 6382);
    CHECK(gHidCctReports == hid_cct_before + 1u && gLastHidKelvin == 6382u);
    CHECK(native_als_stats[6] == 1 && gHidReports == hid_reports_before && gBlUpdates == 0u);

    /* als=2: closed-loop writes backlight, display-off disables on ADSP thread, BYE resets */
    gBootAls = 2u; gTxCount = 0; gBlUpdates = 0; gLastBlNits = 0; gNowMs = 1000u;
    qcom_qrtr_init(&gQrtr, 1u, mock_qrtr_send, NULL);
    sheng_als_attach();
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x10u);
    n = build_suid_event_pb(pb, sizeof pb, "ambient_light", als);
    feed_ind_pb(5u, 0x10u, pb, n);
    n = build_als_event_pb(pb, sizeof pb, als, f32_bits(500.0f), 0); /* unpacked */
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gBlUpdates == 1u && gLastBlNits == (int32_t)((240000ull << 16) / 1000u));

    /* Display off suppresses backlight updates without tearing down NO_WAKEUP stream */
    sheng_als_notify_display(0);
    n = build_als_event_pb(pb, sizeof pb, als, f32_bits(10.0f), 1);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gTxCount == 3u && native_als_stats[12] == 1 && gBlUpdates == 1u);

    /* Duplicate NEW_SERVER for the same node:port must not restart the stream */
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x10u);
    CHECK(gTxCount == 3u && native_als_stats[1] == 6);

    /* NaN sample increments parse errors; display-on resumes updates immediately */
    sheng_als_notify_display(1);
    n = build_als_event_pb(pb, sizeof pb, als, 0x7FC00000u, 1);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(native_als_stats[5] == 1);
    n = build_als_event_pb(pb, sizeof pb, als, f32_bits(10000.0f), 1);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gBlUpdates == 2u && gLastBlNits > (int32_t)((240000ull << 16) / 1000u));

    /* DEL_SERVER resets stage cleanly */
    feed_ctrl(QCOM_QRTR_DEL_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x10u);
    CHECK(native_als_stats[1] == 1 && native_als_stats[2] == -1);

    /* SUID_EVENT arriving while display is off must still enable ON_CHANGE_CFG (NO_WAKEUP) */
    gBootAls = 2u; gTxCount = 0; gBlUpdates = 0; gLastBlNits = 0; gNowMs = 1000u;
    qcom_qrtr_init(&gQrtr, 1u, mock_qrtr_send, NULL);
    sheng_als_attach();
    sheng_als_notify_display(0);
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x10u);
    CHECK(gTxCount == 2u && decode_last_tx_msgid() == QSH_MSGID_SUID_REQ);
    n = build_suid_event_pb(pb, sizeof pb, "ambient_light", als);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gTxCount == 3u && decode_last_tx_msgid() == QSH_MSGID_STD_ON_CHANGE_CFG && native_als_stats[1] == 5);
    const int32_t sup_before = native_als_stats[12];
    n = build_als_event_pb(pb, sizeof pb, als, f32_bits(150.0f), 1);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(native_als_stats[12] == sup_before + 1 && gBlUpdates == 0u);
    sheng_als_notify_display(1);
    n = build_als_event_pb(pb, sizeof pb, als, f32_bits(150.0f), 1);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gBlUpdates == 1u && gLastBlNits == (int32_t)((140000ull << 16) / 1000u));
    /* macOS native CoreBrightness mode (sheng_als_hid_active == 1):
     * ShengAls forwards hardware millilux to the IOHIDEventService and never competes with
     * CoreBrightness by writing AppleARMBacklight directly. */
    gBootAls = 2u; gTxCount = 0; gBlUpdates = 0; gLastBlNits = 0;
    gHidActive = 1; gHidReports = 0; gLastHidMlux = 0;
    gHidCctReports = 0; gLastHidKelvin = 0; gNowMs = 1000u;
    qcom_qrtr_init(&gQrtr, 1u, mock_qrtr_send, NULL);
    sheng_als_attach();
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x10u);
    n = build_suid_event_pb(pb, sizeof pb, "ambient_light", als);
    feed_ind_pb(5u, 0x10u, pb, n);
    n = build_als_event_pb(pb, sizeof pb, als, f32_bits(320.75f), 1);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gHidReports == 1u && gLastHidMlux == 320750u && gBlUpdates == 0u);
    n = build_suid_event_pb(pb, sizeof pb, "cct_front", cct);
    feed_ind_pb(5u, 0x10u, pb, n);
    n = build_cct_event_pb(pb, sizeof pb, cct, f32_bits(5000.0f));
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gHidCctReports == 1u && gLastHidKelvin == 5000u && gBlUpdates == 0u);
    gHidActive = 0;

    /* QMI RESP error extraction, error event decoding, and SUID mismatch telemetry */
    uint8_t qresp[14];
    qresp[0] = QSH_QMI_TYPE_RESP;
    qsh_wr16(qresp + 1, 1u);
    qsh_wr16(qresp + 3, QSH_SNS_CLIENT_REQ_MSG);
    qsh_wr16(qresp + 5, 7u);
    qresp[7] = 0x02u;
    qsh_wr16(qresp + 8, 4u);
    qsh_wr16(qresp + 10, 1u);   /* FAILURE */
    qsh_wr16(qresp + 12, 48u);  /* ERR_INTERNAL */
    uint32_t rerr = 0u;
    CHECK(qsh_qmi_extract_resp_err(qresp, sizeof qresp, &rerr) == 0 && rerr == ((1u << 16) | 48u));
    uint8_t rpkt[32 + sizeof qresp];
    memset(rpkt, 0, sizeof rpkt);
    wr32(rpkt + 0, 1u);
    wr32(rpkt + 4, QCOM_QRTR_DATA);
    wr32(rpkt + 8, 5u);
    wr32(rpkt + 12, 0x10u);
    wr32(rpkt + 20, (uint32_t)sizeof qresp);
    wr32(rpkt + 24, 1u);
    wr32(rpkt + 28, 0x4001u);
    memcpy(rpkt + 32, qresp, sizeof qresp);
    CHECK(qcom_qrtr_receive(&gQrtr, rpkt, sizeof rpkt) == 0);
    CHECK(native_als_ev_stats[0] == 1u && native_als_ev_stats[1] == ((1u << 16) | 48u));

    /* Error event (msg_id 129) records error code and msg_id ring */
    uint8_t epay[8];
    qshpb_writer ew;
    qshpb_writer_init(&ew, epay, sizeof epay);
    qshpb_put_uint64(&ew, 1u, 7u);
    size_t em1 = 0, em2 = 0;
    qshpb_writer w;
    qshpb_writer_init(&w, pb, sizeof pb);
    qshpb_submsg_begin(&w, 1u, &em1);
    qshpb_put_fixed64(&w, 1u, als.low);
    qshpb_put_fixed64(&w, 2u, als.high);
    qshpb_submsg_end(&w, em1);
    qshpb_submsg_begin(&w, 2u, &em2);
    qshpb_put_fixed32(&w, 1u, 129u);
    qshpb_put_bytes(&w, 3u, epay, ew.pos);
    qshpb_submsg_end(&w, em2);
    CHECK(w.err == QSHPB_OK);
    feed_ind_pb(5u, 0x10u, pb, w.pos);
    CHECK(native_als_ev_stats[7] == 7u && native_als_ev_stats[6] >= 3u);

    /* Mismatched src_suid on STD_SENSOR_EVENT increments mismatch counter without accepting sample */
    const QshSuid other = {0xDEADBEEF12345678ULL, 0xCAFEBABE87654321ULL};
    const int32_t smp_before = native_als_stats[6];
    n = build_als_event_pb(pb, sizeof pb, other, f32_bits(50.0f), 1);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(native_als_stats[6] == smp_before && native_als_ev_stats[5] == 1u);

    /* SUID_EVENT with leading {0,0} prefers subsequent non-zero SUID */
    uint8_t spay[80];
    qshpb_writer sw;
    size_t sm0 = 0, sm1 = 0;
    qshpb_writer_init(&sw, spay, sizeof spay);
    qshpb_put_bytes(&sw, 1u, (const uint8_t *)"ambient_light", 13u);
    qshpb_submsg_begin(&sw, 2u, &sm0);
    qshpb_put_fixed64(&sw, 1u, 0u);
    qshpb_put_fixed64(&sw, 2u, 0u);
    qshpb_submsg_end(&sw, sm0);
    qshpb_submsg_begin(&sw, 2u, &sm1);
    qshpb_put_fixed64(&sw, 1u, als.low);
    qshpb_put_fixed64(&sw, 2u, als.high);
    qshpb_submsg_end(&sw, sm1);
    qshpb_writer_init(&w, pb, sizeof pb);
    qshpb_submsg_begin(&w, 2u, &em2);
    qshpb_put_fixed32(&w, 1u, QSH_MSGID_SUID_EVENT);
    qshpb_put_bytes(&w, 3u, spay, sw.pos);
    qshpb_submsg_end(&w, em2);
    QshEventParsed ev;
    CHECK(qsh_pb_parse_client_event(pb, w.pos, &ev) == 0);
    CHECK(ev.has_suid_resp && ev.suid_count == 2u && qsh_suid_eq(ev.found_suid, als));

    /* SUID_EVENT carrying only {0,0} must not advance stage to enabled */
    gBootAls = 2u; gTxCount = 0;
    qcom_qrtr_init(&gQrtr, 1u, mock_qrtr_send, NULL);
    sheng_als_attach();
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x10u);
    CHECK(gTxCount == 2u);
    const QshSuid zero = {0u, 0u};
    n = build_suid_event_pb(pb, sizeof pb, "ambient_light", zero);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gTxCount == 2u && native_als_stats[1] == 3);
    CHECK(strstr(native_als_pkt_log, "768:") != NULL);

    n = build_suid_event_pb(pb, sizeof pb, "ambient_light", als);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gTxCount == 3u && decode_last_tx_msgid() == QSH_MSGID_STD_ON_CHANGE_CFG);
}

static void test_als_hid_core(void)
{
    /* Millilux to integer lux rounding and saturation */
    CHECK(sheng_als_mlux_to_lux(0u) == 0u);
    CHECK(sheng_als_mlux_to_lux(499u) == 0u);
    CHECK(sheng_als_mlux_to_lux(500u) == 1u);
    CHECK(sheng_als_mlux_to_lux(1499u) == 1u);
    CHECK(sheng_als_mlux_to_lux(1500u) == 2u);
    CHECK(sheng_als_mlux_to_lux(320750u) == 321u);
    CHECK(sheng_als_mlux_to_lux(SHENG_ALS_MAX_MILLILUX) == SHENG_ALS_HID_MAX_LUX);
    CHECK(sheng_als_mlux_to_lux(0xffffffffu) == SHENG_ALS_HID_MAX_LUX);

    /* ReportInterval clamping */
    CHECK(sheng_als_clamp_report_interval_us(0u) == SHENG_ALS_HID_DEFAULT_INTERVAL_US);
    CHECK(sheng_als_clamp_report_interval_us(1000u) == SHENG_ALS_HID_MIN_INTERVAL_US);
    CHECK(sheng_als_clamp_report_interval_us(100000u) == 100000u);
    CHECK(sheng_als_clamp_report_interval_us(99999999u) == SHENG_ALS_HID_MAX_INTERVAL_US);

    /* Dispatch filter: first sample, change detection, interval gating, wrap safety */
    ShengAlsHidFilter f;
    sheng_als_hid_filter_init(&f, 250000u);
    CHECK(sheng_als_hid_filter_accept(&f, 100u, 1000u) == 1);
    CHECK(sheng_als_hid_filter_accept(&f, 100u, 1100u) == 0);
    CHECK(sheng_als_hid_filter_accept(&f, 101u, 1100u) == 1);
    CHECK(sheng_als_hid_filter_accept(&f, 101u, 1349u) == 0);
    CHECK(sheng_als_hid_filter_accept(&f, 101u, 1350u) == 1);
    CHECK(sheng_als_hid_filter_accept(&f, 101u, 100u) == 1); /* clock rollback accepted */
    sheng_als_hid_filter_set_interval(&f, 50000u);
    CHECK(f.report_interval_us == 50000u);
    CHECK(sheng_als_hid_filter_accept(&f, 101u, 149u) == 0);
    CHECK(sheng_als_hid_filter_accept(&f, 101u, 150u) == 1);

    /* Color dispatch filter: lux/kelvin changes and interval gating */
    sheng_als_hid_filter_init(&f, 250000u);
    CHECK(f.has_kelvin == 0u && f.last_kelvin == 0u);
    CHECK(sheng_als_hid_filter_accept_color(&f, 100u, 5000u, 1000u) == 1);
    CHECK(sheng_als_hid_filter_accept_color(&f, 100u, 5030u, 1100u) == 0);
    CHECK(sheng_als_hid_filter_accept_color(&f, 100u, 5040u, 1100u) == 1);
    CHECK(sheng_als_hid_filter_accept_color(&f, 100u, 5040u, 1349u) == 0);
    CHECK(sheng_als_hid_filter_accept_color(&f, 100u, 5040u, 1350u) == 1);
    CHECK(sheng_als_hid_filter_accept_color(&f, 101u, 5040u, 1350u) == 1);
    /* A first CCT sample after a lux-only event must emit. */
    sheng_als_hid_filter_init(&f, 250000u);
    CHECK(sheng_als_hid_filter_accept_color(&f, 50u, 0u, 1000u) == 1);
    CHECK(sheng_als_hid_filter_accept_color(&f, 50u, 4000u, 1001u) == 1);

    /* Public IOHID field/color-space ABI constants */
    CHECK(SHENG_ALS_HID_COLOR_SPACE_XYZ == 1u);
    CHECK(SHENG_ALS_HID_FIELD_AMBIENT_BASE == 0x000c0000u);
    CHECK(SHENG_ALS_HID_FIELD_AMBIENT_COLOR_SPACE == 0x000c0006u);
    CHECK(SHENG_ALS_HID_FIELD_AMBIENT_COLOR_TEMPERATURE == 0x000c000au);
    CHECK(SHENG_ALS_HID_FIELD_AMBIENT_ILLUMINANCE == 0x000c000bu);

    /* Integer binary64 encoding and Planckian locus XYZ */
    CHECK(sheng_als_ratio_to_double_bits(0u, 1u) == 0u);
    CHECK(double_abs(bits_to_double(sheng_als_ratio_to_double_bits(1u, 1000u)) - 0.001) < 1e-15);
    CHECK(double_abs(bits_to_double(sheng_als_kelvin_to_double_bits(6382u)) - 6382.0) < 1e-9);
    uint64_t xyz[3];
    uint64_t zero_xyz[3] = {1u, 1u, 1u};
    CHECK(sheng_als_kelvin_mlux_to_xyz_bits(0u, 150000u, zero_xyz) == 0);
    CHECK(zero_xyz[0] == 0u && zero_xyz[1] == 0u && zero_xyz[2] == 0u);
    CHECK(sheng_als_kelvin_mlux_to_xyz_bits(6382u, 150000u, xyz) == 1);
    const double sample_x = bits_to_double(xyz[0]);
    const double sample_y = bits_to_double(xyz[1]);
    const double sample_z = bits_to_double(xyz[2]);
    CHECK(double_abs(sample_y - 150.0) < 1e-9);
    CHECK(sample_x > 0.0 && sample_z > 0.0 && sample_x + sample_y + sample_z > sample_y);
    {
        static const uint32_t kelvins[] = {1000u, 2500u, 4000u, 6382u, 8000u, 15000u};
        static const uint32_t mluxes[] = {1u, 150000u, 100000000u};
        for (unsigned i = 0u; i < sizeof(kelvins) / sizeof(kelvins[0]); ++i) {
            for (unsigned j = 0u; j < sizeof(mluxes) / sizeof(mluxes[0]); ++j) {
                uint64_t bits[3];
                CHECK(sheng_als_kelvin_mlux_to_xyz_bits(kelvins[i], mluxes[j], bits) == 1);
                const double t = (double)kelvins[i];
                const double u = (0.860117757 + 1.54118254e-4 * t + 1.28641212e-7 * t * t) /
                                 (1.0 + 8.42420235e-4 * t + 7.08145163e-7 * t * t);
                const double v = (0.317398726 + 4.22806245e-5 * t + 4.20481691e-8 * t * t) /
                                 (1.0 - 2.89741816e-5 * t + 1.61456053e-7 * t * t);
                const double lux = (double)mluxes[j] / 1000.0;
                const double ref[3] = {
                    lux * 1.5 * u / v,
                    lux,
                    lux * (4.0 - u - 10.0 * v) / (2.0 * v),
                };
                for (unsigned k = 0u; k < 3u; ++k) {
                    const double got = bits_to_double(bits[k]);
                    const double rel = double_abs(got - ref[k]) / (double_abs(ref[k]) + 1e-300);
                    CHECK(rel < 5e-4);
                }
            }
        }
        /* Out-of-range Kelvin is clamped and mlux zero produces valid zero XYZ. */
        uint64_t high[3], clamped[3], zero_lux[3];
        CHECK(sheng_als_kelvin_mlux_to_xyz_bits(20000u, 150000u, high) == 1);
        CHECK(sheng_als_kelvin_mlux_to_xyz_bits(15000u, 150000u, clamped) == 1);
        CHECK(high[0] == clamped[0] && high[1] == clamped[1] && high[2] == clamped[2]);
        CHECK(sheng_als_kelvin_mlux_to_xyz_bits(5000u, 0u, zero_lux) == 1);
        CHECK(zero_lux[0] == 0u && zero_lux[1] == 0u && zero_lux[2] == 0u);
    }

    /* Built-in display container UUID matches NativeLegacyDisplay/NativeHidInput FNV-1a v5 format */
    char u0[37], u1[37];
    sheng_als_format_container_uuid(0x0123456789abcdefull, u0);
    sheng_als_format_container_uuid(0x0123456789abcdefull, u1);
    CHECK(strlen(u0) == 36u && strcmp(u0, u1) == 0);
    CHECK(u0[8] == '-' && u0[13] == '-' && u0[18] == '-' && u0[23] == '-');
    CHECK(u0[14] == '5');
    CHECK(u0[19] == '8' || u0[19] == '9' || u0[19] == 'A' || u0[19] == 'B');
    char u2[37];
    sheng_als_format_container_uuid(0xfedcba9876543210ull, u2);
    CHECK(strcmp(u0, u2) != 0);
}

int main(void)
{
    test_pb_edge_cases();
    test_f32_to_millilux();
    test_controller_behavior();
    test_lifecycle();
    test_als_hid_core();
    printf("PASS qsh_als: %u checks\n", gChecks);
    return 0;
}
