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

/* ---- Mock platform/QRTR shims for ShengAls.c ---- */
extern volatile int32_t native_als_stats[16];
extern volatile uint32_t native_als_ev_stats[16];
extern char native_als_pkt_log[640];
extern int sheng_als_enabled(void);
extern void sheng_als_attach(void);
extern void sheng_als_notify_manual(int32_t nits_16_16);
extern void sheng_als_notify_display(int active);

static uint32_t gBootAls;
static uint32_t gBootOrient;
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

int sheng_als_hid_active(void) { return gHidActive; }

void sheng_als_hid_report_lux(uint32_t mlux)
{
    gHidReports++;
    gLastHidMlux = mlux;
}

int PE_parse_boot_argn(const char *name, void *ptr, int max_arg)
{
    if (strcmp(name, "als") == 0 && max_arg == (int)sizeof(uint32_t)) {
        memcpy(ptr, &gBootAls, sizeof gBootAls);
        return 1;
    }
    if (strcmp(name, "orient") == 0 && max_arg == (int)sizeof(uint32_t)) {
        memcpy(ptr, &gBootOrient, sizeof gBootOrient);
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
    CHECK(gTxCount == 1u && decode_last_tx_msgid() == QSH_MSGID_SUID_REQ);
    size_t n = build_suid_event_pb(pb, sizeof pb, "ambient_light", als);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gTxCount == 2u && decode_last_tx_msgid() == QSH_MSGID_STD_ON_CHANGE_CFG);
    n = build_als_event_pb(pb, sizeof pb, als, f32_bits(150.0f), 1);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(native_als_stats[6] == 1 && native_als_stats[8] == 150000 && native_als_stats[10] == 140);
    CHECK(gBlUpdates == 0u);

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
    CHECK(gTxCount == 2u && native_als_stats[12] == 1 && gBlUpdates == 1u);

    /* Duplicate NEW_SERVER for the same node:port must not restart the stream */
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x10u);
    CHECK(gTxCount == 2u && native_als_stats[1] == 6);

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
    CHECK(gTxCount == 1u && decode_last_tx_msgid() == QSH_MSGID_SUID_REQ);
    n = build_suid_event_pb(pb, sizeof pb, "ambient_light", als);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gTxCount == 2u && decode_last_tx_msgid() == QSH_MSGID_STD_ON_CHANGE_CFG && native_als_stats[1] == 5);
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
    gHidActive = 1; gHidReports = 0; gLastHidMlux = 0; gNowMs = 1000u;
    qcom_qrtr_init(&gQrtr, 1u, mock_qrtr_send, NULL);
    sheng_als_attach();
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x10u);
    n = build_suid_event_pb(pb, sizeof pb, "ambient_light", als);
    feed_ind_pb(5u, 0x10u, pb, n);
    n = build_als_event_pb(pb, sizeof pb, als, f32_bits(320.75f), 1);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gHidReports == 1u && gLastHidMlux == 320750u && gBlUpdates == 0u);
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
    CHECK(gTxCount == 1u);
    const QshSuid zero = {0u, 0u};
    n = build_suid_event_pb(pb, sizeof pb, "ambient_light", zero);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gTxCount == 1u && native_als_stats[1] == 3);
    CHECK(strstr(native_als_pkt_log, "768:") != NULL);

    n = build_suid_event_pb(pb, sizeof pb, "ambient_light", als);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gTxCount == 2u && decode_last_tx_msgid() == QSH_MSGID_STD_ON_CHANGE_CFG);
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

static void test_orientation(void);

int main(void)
{
    test_pb_edge_cases();
    test_f32_to_millilux();
    test_controller_behavior();
    test_lifecycle();
    test_als_hid_core();
    test_orientation();
    printf("PASS qsh_als: %u checks\n", gChecks);
    return 0;
}


static int gLastOrientDeg = -1;
static int gLastOrientStage = 0;
static unsigned gOrientPubCount;
static int gDbgX, gDbgY, gDbgZ;
static int gDbgSamples = -1, gDbgAccEn = -1;
static unsigned gDbgCalls;

void sheng_vkbd_publish_orient(int deg, int stage)
{
    gLastOrientDeg = deg;
    gLastOrientStage = stage;
    gOrientPubCount++;
}

void sheng_vkbd_set_orient_stage(int stage)
{
    gLastOrientStage = stage;
}

void sheng_vkbd_set_orient_debug(int x, int y, int z, int samples, int accEn)
{
    gDbgX = x;
    gDbgY = y;
    gDbgZ = z;
    gDbgSamples = samples;
    gDbgAccEn = accEn;
    gDbgCalls++;
}

static uint32_t build_accel_floats_pb(uint8_t *out, size_t cap, QshSuid src, const float *vals, unsigned nfloats)
{
    uint8_t inner[64];
    qshpb_writer iw, w;
    size_t m1 = 0, m2 = 0;
    qshpb_writer_init(&iw, inner, sizeof inner);
    qshpb_put_bytes(&iw, 1u, (const uint8_t *)vals, nfloats * 4u);
    qshpb_writer_init(&w, out, cap);
    qshpb_submsg_begin(&w, 1u, &m1);
    qshpb_put_fixed64(&w, 1u, src.low);
    qshpb_put_fixed64(&w, 2u, src.high);
    qshpb_submsg_end(&w, m1);
    qshpb_submsg_begin(&w, 2u, &m2);
    qshpb_put_fixed32(&w, 1u, QSH_MSGID_STD_SENSOR_EVENT);
    qshpb_put_bytes(&w, 3u, inner, iw.pos);
    qshpb_submsg_end(&w, m2);
    CHECK(iw.err == QSHPB_OK);
    CHECK(w.err == QSHPB_OK);
    return (uint32_t)w.pos;
}

static uint32_t build_accel_xyz_pb(uint8_t *out, size_t cap, QshSuid src, float x, float y, float z)
{
    const float xyz[3] = { x, y, z };
    return build_accel_floats_pb(out, cap, src, xyz, 3u);
}

static uint32_t build_accel_batch_pb(uint8_t *out, size_t cap, QshSuid src, const float samples[][3], unsigned count)
{
    uint8_t inner[64];
    float xyz[3];
    qshpb_writer iw, w;
    size_t m1 = 0, m2 = 0;
    qshpb_writer_init(&w, out, cap);
    qshpb_submsg_begin(&w, 1u, &m1);
    qshpb_put_fixed64(&w, 1u, src.low);
    qshpb_put_fixed64(&w, 2u, src.high);
    qshpb_submsg_end(&w, m1);
    for (unsigned i = 0; i < count; ++i) {
        xyz[0] = samples[i][0];
        xyz[1] = samples[i][1];
        xyz[2] = samples[i][2];
        qshpb_writer_init(&iw, inner, sizeof inner);
        qshpb_put_bytes(&iw, 1u, (const uint8_t *)xyz, 12u);
        qshpb_submsg_begin(&w, 2u, &m2);
        qshpb_put_fixed32(&w, 1u, QSH_MSGID_STD_SENSOR_EVENT);
        qshpb_put_bytes(&w, 3u, inner, iw.pos);
        qshpb_submsg_end(&w, m2);
        CHECK(iw.err == QSHPB_OK);
    }
    CHECK(w.err == QSHPB_OK);
    return (uint32_t)w.pos;
}

static void feed_accel(const QshSuid *acc, float x, float y, float z)
{
    uint8_t pb[256];
    uint32_t n = build_accel_xyz_pb(pb, sizeof pb, *acc, x, y, z);
    feed_ind_pb(5u, 0x10u, pb, n);
}

static void orient_session_begin(uint64_t nowStart, const QshSuid *acc)
{
    uint8_t pb[256];
    gBootAls = 2u;
    gBootOrient = 1u;
    gNowMs = nowStart;
    qcom_qrtr_init(&gQrtr, 1u, mock_qrtr_send, NULL);
    sheng_als_attach();
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 5u, 0x10u, 0x10u);
    uint32_t n = build_suid_event_pb(pb, sizeof pb, "accel", *acc);
    feed_ind_pb(5u, 0x10u, pb, n);
}

static void test_orientation(void)
{
    uint8_t pb[256];
    const QshSuid acc = {0x3333u, 0x4444u};
    const QshSuid dev = {0x1111u, 0x2222u};

    /* orient=0 keeps QRTR TX identical to legacy ALS (one ambient_light lookup) */
    gBootAls = 2u; gBootOrient = 0u; gTxCount = 0; gNowMs = 1000u;
    qcom_qrtr_init(&gQrtr, 1u, mock_qrtr_send, NULL);
    sheng_als_attach();
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 5u, 0x10u, 0x10u);
    CHECK(gTxCount == 1u && decode_last_tx_msgid() == QSH_MSGID_SUID_REQ);

    /* orient=1: ALS lookup + accel lookup only ("device_orient" is never requested) */
    gBootOrient = 1u; gTxCount = 0; gOrientPubCount = 0; gLastOrientDeg = -1; gLastOrientStage = 0;
    gDbgSamples = -1; gDbgAccEn = -1; gDbgCalls = 0;
    qcom_qrtr_init(&gQrtr, 1u, mock_qrtr_send, NULL);
    sheng_als_attach();
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 5u, 0x10u, 0x10u);
    CHECK(gTxCount == 2u && decode_last_tx_msgid() == QSH_MSGID_SUID_REQ);
    CHECK(gLastOrientStage == 10 && gDbgAccEn == 0 && gDbgSamples == 0);

    /* A "device_orient" SUID response is ignored: no config request and no publish */
    uint32_t n = build_suid_event_pb(pb, sizeof pb, "device_orient", dev);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gTxCount == 2u && gOrientPubCount == 0u);

    /* "accel" SUID response enables the 10 Hz stream (sensor_cfg_ex) */
    n = build_suid_event_pb(pb, sizeof pb, "accel", acc);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gTxCount == 3u && decode_last_tx_msgid() == QSH_MSGID_STD_SENSOR_CFG);
    CHECK(gLastOrientStage == 21 && gDbgAccEn == 1);

    /* m/s^2 input: y=+9.8 -> q1 (deg 90); first commit needs 400 ms or 5 consistent samples */
    for (unsigned i = 0; i < 4u; ++i) {
        gNowMs = 1000u + i * 100u;
        feed_accel(&acc, 0.0f, 9.8f, 0.0f);
    }
    CHECK(gOrientPubCount == 0u);
    gNowMs = 1400u;
    feed_accel(&acc, 0.0f, 9.8f, 0.0f);
    CHECK(gOrientPubCount == 1u && gLastOrientDeg == 90 && gLastOrientStage == 41);

    /* debug properties refresh ~4 Hz (never on every event) */
    gNowMs = 1700u;
    feed_accel(&acc, 0.0f, 9.8f, 0.0f);
    CHECK(gDbgSamples == 6 && gDbgAccEn == 1);
    CHECK(gDbgX > -400 && gDbgX < 400 && gDbgY > 9000 && gDbgY < 10500 && gDbgZ > -400 && gDbgZ < 400);

    /* same orientation does not republish */
    gNowMs = 1800u;
    feed_accel(&acc, 0.0f, 9.8f, 0.0f);
    CHECK(gOrientPubCount == 1u);

    /* change to q2 (+X, deg 180): filter settles equality first, then 350 ms dwell */
    gNowMs = 2000u; feed_accel(&acc, 9.8f, 0.0f, 0.0f);   /* tie -> q0 */
    gNowMs = 2100u; feed_accel(&acc, 9.8f, 0.0f, 0.0f);   /* q2 candidate starts */
    gNowMs = 2200u; feed_accel(&acc, 9.8f, 0.0f, 0.0f);
    gNowMs = 2300u; feed_accel(&acc, 9.8f, 0.0f, 0.0f);
    gNowMs = 2400u; feed_accel(&acc, 9.8f, 0.0f, 0.0f);   /* 300 ms -> not yet */
    CHECK(gOrientPubCount == 1u);
    gNowMs = 2500u; feed_accel(&acc, 9.8f, 0.0f, 0.0f);   /* 400 ms -> commit q2 */
    CHECK(gOrientPubCount == 2u && gLastOrientDeg == 0 && gLastOrientStage == 41);

    /* candidate q0 (-X): rejected magnitude and hysteresis samples must not reset the dwell timer */
    gNowMs = 2600u; feed_accel(&acc, -9.8f, 0.0f, 0.0f);  /* filter passes through 0 -> rejected */
    gNowMs = 2700u; feed_accel(&acc, -9.8f, 0.0f, 0.0f);  /* filtered magnitude still low -> rejected */
    gNowMs = 2800u; feed_accel(&acc, -8.0f, 9.0f, 0.0f);  /* q1 but dom/oth < 1.96 -> rejected by hysteresis */
    gNowMs = 2900u; feed_accel(&acc, -9.8f, 0.0f, 0.0f);  /* q1 candidate starts at 2900 */
    gNowMs = 3000u; feed_accel(&acc, -9.8f, 0.0f, 0.0f);  /* 100 ms, count 2 */
    gNowMs = 3100u; feed_accel(&acc, -9.8f, 0.0f, 0.0f);  /* 200 ms, count 3 */
    gNowMs = 3200u; feed_accel(&acc, -9.8f, 0.0f, 0.0f);  /* 300 ms, count 4 -> not yet */
    CHECK(gOrientPubCount == 2u);
    gNowMs = 3300u; feed_accel(&acc, -9.8f, 0.0f, 0.0f);  /* 400 ms from 2900 -> commit q2 (deg 180) */
    CHECK(gOrientPubCount == 3u && gLastOrientDeg == 180 && gLastOrientStage == 41);

    /* flat deadzone (|z| > 8042) holds the committed orientation */
    const unsigned pubBeforeFlat = gOrientPubCount;
    for (unsigned i = 0; i < 10u; ++i) {
        gNowMs = 3500u + i * 100u;
        feed_accel(&acc, 0.0f, 0.0f, 9.8f);
    }
    CHECK(gOrientPubCount == pubBeforeFlat && gLastOrientDeg == 180);

    /* g-unit session: 1.0f is auto-detected and scaled to milli-m/s^2 */
    gOrientPubCount = 0; gLastOrientDeg = -1; gLastOrientStage = 0; gTxCount = 0;
    gDbgSamples = -1; gDbgAccEn = -1; gDbgCalls = 0;
    orient_session_begin(5000u, &acc);
    CHECK(gTxCount == 3u);
    for (unsigned i = 0; i < 4u; ++i) {
        gNowMs = 5000u + i * 100u;
        feed_accel(&acc, 0.0f, 1.0f, 0.0f);
    }
    CHECK(gOrientPubCount == 0u);
    gNowMs = 5400u;
    feed_accel(&acc, 0.0f, 1.0f, 0.0f);
    CHECK(gOrientPubCount == 1u && gLastOrientDeg == 90 && gLastOrientStage == 41);
    gNowMs = 5700u;
    feed_accel(&acc, 0.0f, 1.0f, 0.0f);
    CHECK(gDbgSamples == 6 && gDbgAccEn == 1);
    CHECK(gDbgY > 9000 && gDbgY < 10500 && gDbgX > -400 && gDbgX < 400 && gDbgZ > -400 && gDbgZ < 400);

    /* flat z=1g in g-units also holds */
    const unsigned pubBeforeFlatG = gOrientPubCount;
    for (unsigned i = 0; i < 10u; ++i) {
        gNowMs = 5800u + i * 100u;
        feed_accel(&acc, 0.0f, 0.0f, 1.0f);
    }
    CHECK(gOrientPubCount == pubBeforeFlatG && gLastOrientDeg == 90);

    /* fresh session: 2 + 3 batched accel events in single indications; dwell fallback commits at 5 samples (clock fixed) */
    gOrientPubCount = 0; gLastOrientDeg = -1; gLastOrientStage = 0; gTxCount = 0;
    gNowMs = 8000u;
    qcom_qrtr_init(&gQrtr, 1u, mock_qrtr_send, NULL);
    sheng_als_attach();
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 5u, 0x10u, 0x10u);
    n = build_suid_event_pb(pb, sizeof pb, "accel", acc);
    feed_ind_pb(5u, 0x10u, pb, n);
    const float two[2][3] = { {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f} };
    const float three[3][3] = { {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f} };
    n = build_accel_batch_pb(pb, sizeof pb, acc, two, 2u);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gOrientPubCount == 0u);
    n = build_accel_batch_pb(pb, sizeof pb, acc, three, 3u);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gOrientPubCount == 1u && gLastOrientDeg == 90 && gLastOrientStage == 41);

    /* multi-sample payload: the first three floats of each event select the quadrant */
    const float two_samples[6] = { 9.8f, 0.0f, 0.0f, 0.0f, 9.8f, 0.0f };
    for (unsigned i = 0; i < 5u; ++i) {
        gNowMs = 8100u + i * 100u;
        n = build_accel_floats_pb(pb, sizeof pb, acc, two_samples, 6u);
        feed_ind_pb(5u, 0x10u, pb, n);
    }
    CHECK(gOrientPubCount == 1u);
    gNowMs = 8600u;
    n = build_accel_floats_pb(pb, sizeof pb, acc, two_samples, 6u);
    feed_ind_pb(5u, 0x10u, pb, n);
    CHECK(gOrientPubCount == 2u && gLastOrientDeg == 0);

    gBootOrient = 0u;
}
