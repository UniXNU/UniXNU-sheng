/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan test for ShengOrientCore.h and the SNS glue in ShengOrient.c. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "QcomQrtr.h"
#include "QcomQshAls.h"
#include "ShengOrientCore.h"

static unsigned gChecks;
#define CHECK(v) do { \
    ++gChecks; \
    if (!(v)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #v); exit(1); } \
} while (0)

extern volatile int32_t native_orient_stats[16];
extern int sheng_orient_enabled(void);
extern void sheng_orient_attach(void);
extern int sheng_orient_get(int32_t *orient_out, uint32_t *seq_out);

/* ---- Mock kernel/QRTR environment ---- */
static uint32_t gBootOrient, gBootSource = 1u, gBootSwap = 1u, gBootInvert;
static int gHasBootSource, gHasBootSwap, gHasBootInvert;
static uint64_t gNowMs;
static QcomQrtrReceive gPortReceive;
static void *gPortContext;
static QcomQrtrServiceEvent gServiceHook;
static void *gServiceContext;
static uint32_t gRegisteredPort;
static uint8_t gTx[8][512];
static uint32_t gTxLen[8];
static unsigned gTxCount;
static unsigned gRegistryUpdates;
static int32_t gRegistryOrient;
static uint32_t gRegistrySeq;

int PE_parse_boot_argn(const char *name, void *ptr, int max_arg)
{
    uint32_t value;
    if (strcmp(name, "orient") == 0) {
        value = gBootOrient;
    } else if (strcmp(name, "orient-source") == 0) {
        if (!gHasBootSource) return 0;
        value = gBootSource;
    } else if (strcmp(name, "orient-swap-lr") == 0) {
        if (!gHasBootSwap) return 0;
        value = gBootSwap;
    } else if (strcmp(name, "orient-invert-ud") == 0) {
        if (!gHasBootInvert) return 0;
        value = gBootInvert;
    } else {
        return 0;
    }
    const size_t copy = (size_t)max_arg < sizeof(value) ? (size_t)max_arg : sizeof(value);
    memcpy(ptr, &value, copy);
    return 1;
}

uint64_t sheng_orient_now_ms(void) { return gNowMs; }

void sheng_orient_registry_update(int32_t orient, uint32_t seq)
{
    gRegistryUpdates++;
    gRegistryOrient = orient;
    gRegistrySeq = seq;
}

int sheng_qrtr_register_port(uint32_t service, uint32_t instance, uint32_t port,
                             QcomQrtrReceive receive, void *context)
{
    (void)service;
    (void)instance;
    gRegisteredPort = port;
    gPortReceive = receive;
    gPortContext = context;
    return 0;
}

int sheng_qrtr_send_data(uint32_t from_port, uint32_t node, uint32_t port,
                         const uint8_t *data, uint32_t length)
{
    (void)from_port;
    (void)node;
    (void)port;
    CHECK(gTxCount < sizeof(gTx) / sizeof(gTx[0]));
    CHECK(length <= sizeof(gTx[0]));
    memcpy(gTx[gTxCount], data, length);
    gTxLen[gTxCount] = length;
    gTxCount++;
    return 0;
}

void sheng_qrtr_set_service_hook(QcomQrtrServiceEvent hook, void *context)
{
    gServiceHook = hook;
    gServiceContext = context;
}

/* ---- Packet builders ---- */
static uint32_t f32_bits(float f)
{
    union { float f; uint32_t u; } c;
    c.f = f;
    return c.u;
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void feed_qmi(const uint8_t *qmi, uint32_t length)
{
    uint8_t padded[512];
    CHECK(length <= sizeof(padded));
    memset(padded, 0, sizeof(padded));
    memcpy(padded, qmi, length);
    CHECK(gPortReceive != NULL);
    gPortReceive(gPortContext, NULL, 0x4002u, 7u, 0x99u, padded, length);
}

static void feed_ind_pb(const uint8_t *pb, size_t pb_len)
{
    uint8_t qmi[384];
    const uint16_t tlv2_len = (uint16_t)(2u + pb_len);
    const uint16_t msg_len = (uint16_t)(3u + 8u + 3u + tlv2_len);
    CHECK(7u + (size_t)msg_len <= sizeof(qmi));
    qmi[0] = QSH_QMI_TYPE_IND;
    wr16(qmi + 1, 1u);
    wr16(qmi + 3, QSH_SNS_CLIENT_REPORT_IND);
    wr16(qmi + 5, msg_len);
    qmi[7] = 0x01u;
    wr16(qmi + 8, 8u);
    wr32(qmi + 10, 0x11223344u);
    wr32(qmi + 14, 0x55667788u);
    qmi[18] = 0x02u;
    wr16(qmi + 19, tlv2_len);
    wr16(qmi + 21, (uint16_t)pb_len);
    memcpy(qmi + 23, pb, pb_len);
    feed_qmi(qmi, (uint32_t)(7u + msg_len));
}

static size_t build_suid_event_pb(uint8_t *out, size_t cap, const char *dt,
                                  uint64_t low, uint64_t high)
{
    uint8_t inner[96];
    qshpb_writer iw;
    qshpb_writer_init(&iw, inner, sizeof(inner));
    CHECK(qshpb_put_bytes(&iw, 1u, (const uint8_t *)dt, strlen(dt)) == QSHPB_OK);
    size_t sm = 0;
    CHECK(qshpb_submsg_begin(&iw, 2u, &sm) == QSHPB_OK);
    CHECK(qshpb_put_fixed64(&iw, 1u, low) == QSHPB_OK);
    CHECK(qshpb_put_fixed64(&iw, 2u, high) == QSHPB_OK);
    CHECK(qshpb_submsg_end(&iw, sm) == QSHPB_OK);
    CHECK(iw.err == QSHPB_OK);

    qshpb_writer w;
    qshpb_writer_init(&w, out, cap);
    size_t m1 = 0, m2 = 0;
    CHECK(qshpb_submsg_begin(&w, 1u, &m1) == QSHPB_OK);
    CHECK(qshpb_put_fixed64(&w, 1u, 0xAAAAAAAAAAAAAAAAULL) == QSHPB_OK);
    CHECK(qshpb_put_fixed64(&w, 2u, 0xBBBBBBBBBBBBBBBBULL) == QSHPB_OK);
    CHECK(qshpb_submsg_end(&w, m1) == QSHPB_OK);
    CHECK(qshpb_submsg_begin(&w, 2u, &m2) == QSHPB_OK);
    CHECK(qshpb_put_fixed32(&w, 1u, QSH_MSGID_SUID_EVENT) == QSHPB_OK);
    CHECK(qshpb_put_bytes(&w, 3u, inner, iw.pos) == QSHPB_OK);
    CHECK(qshpb_submsg_end(&w, m2) == QSHPB_OK);
    CHECK(w.err == QSHPB_OK);
    return w.pos;
}

static size_t build_sensor_event_pb(uint8_t *out, size_t cap, QshSuid src,
                                    const uint32_t *bits, uint32_t count, int packed)
{
    uint8_t inner[64];
    qshpb_writer iw;
    qshpb_writer_init(&iw, inner, sizeof(inner));
    if (packed) {
        uint8_t fp[16];
        CHECK(count <= 4u);
        for (uint32_t i = 0; i < count; ++i) wr32(fp + i * 4u, bits[i]);
        CHECK(qshpb_put_bytes(&iw, 1u, fp, (size_t)count * 4u) == QSHPB_OK);
    } else {
        CHECK(count <= 4u);
        for (uint32_t i = 0; i < count; ++i) CHECK(qshpb_put_fixed32(&iw, 1u, bits[i]) == QSHPB_OK);
    }
    CHECK(qshpb_put_uint64(&iw, 2u, 3u) == QSHPB_OK);
    CHECK(iw.err == QSHPB_OK);

    qshpb_writer w;
    qshpb_writer_init(&w, out, cap);
    size_t m1 = 0, m2 = 0;
    CHECK(qshpb_submsg_begin(&w, 1u, &m1) == QSHPB_OK);
    CHECK(qshpb_put_fixed64(&w, 1u, src.low) == QSHPB_OK);
    CHECK(qshpb_put_fixed64(&w, 2u, src.high) == QSHPB_OK);
    CHECK(qshpb_submsg_end(&w, m1) == QSHPB_OK);
    CHECK(qshpb_submsg_begin(&w, 2u, &m2) == QSHPB_OK);
    CHECK(qshpb_put_fixed32(&w, 1u, QSH_MSGID_STD_SENSOR_EVENT) == QSHPB_OK);
    CHECK(qshpb_put_bytes(&w, 3u, inner, iw.pos) == QSHPB_OK);
    CHECK(qshpb_submsg_end(&w, m2) == QSHPB_OK);
    CHECK(w.err == QSHPB_OK);
    return w.pos;
}

static uint32_t decode_tx_msgid(unsigned index)
{
    CHECK(index < gTxCount);
    const uint8_t *qmi = gTx[index];
    CHECK(gTxLen[index] > 12u);
    CHECK(qmi[0] == QSH_QMI_TYPE_REQ);
    CHECK(qsh_rd16(qmi + 3) == QSH_SNS_CLIENT_REQ_MSG);
    const uint16_t pb_len = qsh_rd16(qmi + 10);
    CHECK(12u + (size_t)pb_len <= gTxLen[index]);
    qshpb_reader r;
    qshpb_reader_init(&r, qmi + 12, pb_len);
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

static int tx_contains_string(unsigned index, const char *needle)
{
    CHECK(index < gTxCount);
    const size_t n = strlen(needle);
    for (uint32_t i = 0; i + n <= gTxLen[index]; ++i) {
        if (memcmp(gTx[index] + i, needle, n) == 0) return 1;
    }
    return 0;
}

static void test_core(void)
{
    ShengOrientConfig cfg;
    sheng_orient_config_default(&cfg);
    CHECK(cfg.flatAzMaxMilli == 8042 && cfg.magMinMilli == 6865 && cfg.magMaxMilli == 13239);
    CHECK(cfg.dwellMs == 350u && cfg.swapLr == 1u && cfg.invertUd == 0u);

    CHECK(sheng_orient_map_device_milli(0, 0, 1) == 0);
    CHECK(sheng_orient_map_device_milli(1000, 0, 1) == 3);
    CHECK(sheng_orient_map_device_milli(2000, 0, 1) == 2);
    CHECK(sheng_orient_map_device_milli(3000, 0, 1) == 1);
    CHECK(sheng_orient_map_device_milli(4000, 0, 1) == -1);
    CHECK(sheng_orient_map_device_milli(-1000, 0, 1) == -1);
    CHECK(sheng_orient_map_device_milli(1000, 1, 0) == 0);

    int32_t milli = 0;
    CHECK(sheng_orient_f32_to_milli(f32_bits(0.0f), &milli) && milli == 0);
    CHECK(sheng_orient_f32_to_milli(f32_bits(1.0f), &milli) && milli == 1000);
    CHECK(sheng_orient_f32_to_milli(f32_bits(-9.8f), &milli) && milli == -9800);
    CHECK(sheng_orient_f32_to_milli(f32_bits(9.8f), &milli) && milli == 9800);
    CHECK(!sheng_orient_f32_to_milli(0x7FC00000u, &milli)); /* NaN */
    CHECK(!sheng_orient_f32_to_milli(0x7F800000u, &milli)); /* +Inf */

    ShengOrientFilter f;
    sheng_orient_filter_init(&f);
    CHECK(f.currentOrient == -1 && !sheng_orient_filter_update_accel(&f, 0, 0, 9800, 100u));
    CHECK(f.rejectedFlat == 1u);
    CHECK(!sheng_orient_filter_update_accel(&f, 0, 9800, 0, 1000u));
    CHECK(!sheng_orient_filter_update_accel(&f, 0, 9800, 0, 1200u));
    CHECK(sheng_orient_filter_update_accel(&f, 0, 9800, 0, 1400u));
    CHECK(f.currentOrient == 0 && f.seq == 1u);
    CHECK(!sheng_orient_filter_update_accel(&f, 0, 9800, 0, 1500u));

    ShengOrientFilter shake;
    sheng_orient_filter_init(&shake);
    CHECK(!sheng_orient_filter_update_accel(&shake, 50000, 0, 0, 1600u));
    CHECK(shake.rejectedShake == 1u && shake.currentOrient == -1);

    ShengOrientFilter fall;
    sheng_orient_filter_init(&fall);
    CHECK(!sheng_orient_filter_update_accel(&fall, 0, 0, 0, 1700u));
    CHECK(fall.rejectedShake == 1u && fall.currentOrient == -1);

    ShengOrientFilter land;
    sheng_orient_filter_init(&land);
    CHECK(!sheng_orient_filter_update_accel(&land, 9800, 0, 0, 2000u));
    CHECK(!sheng_orient_filter_update_accel(&land, 9800, 0, 0, 2200u));
    CHECK(sheng_orient_filter_update_accel(&land, 9800, 0, 0, 2400u));
    CHECK(land.currentOrient == 3 && land.seq == 1u);

    CHECK(sheng_orient_should_publish_accel(2u, 1, 1, 0, 5000, 1, 1000, 1000));
    CHECK(!sheng_orient_should_publish_accel(1u, 1, 1, 0, 5000, 1, 1000, 5000));
    CHECK(!sheng_orient_should_publish_accel(0u, 1, 1, 0, 1000, 1, 1000, 1500));
    CHECK(sheng_orient_should_publish_accel(0u, 1, 1, 0, 900, 1, 1000, 3000));
    CHECK(!sheng_orient_should_publish_accel(0u, 1, 1, 0, 1000, 1, 1000, 3000));
    CHECK(sheng_orient_should_publish_accel(0u, 0, 0, 0, 5000, 1, 0, 0));
}

static void test_parser(void)
{
    uint8_t pb[256];
    QshSuid src = {0x1111222233334444ULL, 0x5555666677778888ULL};
    uint32_t bits[3] = {0, f32_bits(9.8f), 0};
    size_t n = build_sensor_event_pb(pb, sizeof(pb), src, bits, 3u, 1);
    ShengOrientReport rep;
    CHECK(sheng_orient_parse_report(pb, n, &rep) == 0);
    CHECK(rep.count == 1u && rep.src_suid.low == src.low && rep.src_suid.high == src.high);
    CHECK(!rep.events[0].is_suid && rep.events[0].has_sensor);
    CHECK(rep.events[0].msg_id == QSH_MSGID_STD_SENSOR_EVENT);
    CHECK(rep.events[0].data_count == 3u && rep.events[0].data_bits[1] == bits[1]);

    n = build_sensor_event_pb(pb, sizeof(pb), src, bits, 1u, 0);
    CHECK(sheng_orient_parse_report(pb, n, &rep) == 0);
    CHECK(rep.count == 1u && rep.events[0].data_count == 1u && rep.events[0].data_bits[0] == 0u);

    n = build_suid_event_pb(pb, sizeof(pb), "device_orient", 0x123456789ABCDEF0ULL, 0x0FEDCBA987654321ULL);
    CHECK(sheng_orient_parse_report(pb, n, &rep) == 0);
    CHECK(rep.count == 1u && rep.events[0].is_suid);
    CHECK(strcmp(rep.events[0].suid_type, "device_orient") == 0);
    CHECK(rep.events[0].suid_count == 1u);
    CHECK(rep.events[0].found_suid.low == 0x123456789ABCDEF0ULL &&
          rep.events[0].found_suid.high == 0x0FEDCBA987654321ULL);

    CHECK(sheng_orient_parse_report(pb, 3u, &rep) != 0);
}

static void test_glue(void)
{
    uint8_t pb[256];
    const QshSuid dev = {0xA1A2A3A4A5A6A7A8ULL, 0xB1B2B3B4B5B6B7B8ULL};
    const QshSuid acc = {0xC1C2C3C4C5C6C7C8ULL, 0xD1D2D3D4D5D6D7D8ULL};

    gBootOrient = 0;
    sheng_orient_attach();
    CHECK(!sheng_orient_enabled() && gPortReceive == NULL && native_orient_stats[0] == 0);

    gBootOrient = 1u;
    gHasBootSource = gHasBootSwap = gHasBootInvert = 0;
    gNowMs = 0; gTxCount = 0; gRegistryUpdates = 0; gRegisteredPort = 0;
    gPortReceive = NULL; gServiceHook = NULL;
    sheng_orient_attach();
    CHECK(sheng_orient_enabled() && gRegisteredPort == 0x4002u);
    CHECK(gPortReceive != NULL && gServiceHook != NULL);

    gServiceHook(gServiceContext, NULL, QSH_SNS_CLIENT_SVC_ID, 0u, 7u, 0x99u, 1);
    CHECK(gTxCount == 2u && gTxLen[0] > 12u && gTxLen[1] > 12u);
    CHECK(tx_contains_string(0, "device_orient"));
    CHECK(tx_contains_string(1, "accel"));
    CHECK(decode_tx_msgid(0) == QSH_MSGID_SUID_REQ && decode_tx_msgid(1) == QSH_MSGID_SUID_REQ);
    CHECK(native_orient_stats[2] == 7 && native_orient_stats[3] == 0x99 && native_orient_stats[1] == 3);

    size_t n = build_suid_event_pb(pb, sizeof(pb), "device_orient", dev.low, dev.high);
    feed_ind_pb(pb, n);
    CHECK(gTxCount == 3u && decode_tx_msgid(2) == QSH_MSGID_STD_ON_CHANGE_CFG);
    CHECK((native_orient_stats[11] & 0xFF) == 1);
    n = build_suid_event_pb(pb, sizeof(pb), "accel", acc.low, acc.high);
    feed_ind_pb(pb, n);
    CHECK(gTxCount == 4u && decode_tx_msgid(3) == QSH_MSGID_STD_SENSOR_CFG);
    CHECK(((native_orient_stats[11] >> 8) & 0xFF) == 1);
    CHECK((native_orient_stats[15] & 0xFu) == 0xFu);

    uint32_t accel0[3] = {0u, f32_bits(9.8f), 0u};
    n = build_sensor_event_pb(pb, sizeof(pb), acc, accel0, 3u, 1);
    gNowMs = 1000u;
    feed_ind_pb(pb, n);
    CHECK(gRegistryUpdates == 0u);
    gNowMs = 1400u;
    feed_ind_pb(pb, n);
    CHECK(gRegistryUpdates == 1u && gRegistryOrient == 0 && gRegistrySeq == 1u);
    int32_t pub = -9;
    uint32_t seq = 0;
    CHECK(sheng_orient_get(&pub, &seq) && pub == 0 && seq == 1u);
    CHECK(native_orient_stats[6] == 0 && native_orient_stats[7] == 2);

    uint32_t dev1[1] = {f32_bits(1.0f)};
    n = build_sensor_event_pb(pb, sizeof(pb), dev, dev1, 1u, 0);
    gNowMs = 2000u;
    feed_ind_pb(pb, n);
    CHECK(gRegistryUpdates == 2u && gRegistryOrient == 3 && gRegistrySeq == 2u);
    CHECK(native_orient_stats[6] == 1);

    uint32_t devFlat[1] = {f32_bits(4.0f)};
    n = build_sensor_event_pb(pb, sizeof(pb), dev, devFlat, 1u, 1);
    gNowMs = 2100u;
    feed_ind_pb(pb, n);
    CHECK(gRegistryUpdates == 2u && native_orient_stats[6] == 2);

    n = build_sensor_event_pb(pb, sizeof(pb), dev, dev1, 1u, 0);
    gNowMs = 2200u;
    feed_ind_pb(pb, n);
    CHECK(gRegistryUpdates == 2u && native_orient_stats[8] == 3 && native_orient_stats[9] == 2);
    CHECK(native_orient_stats[4] == 7 && native_orient_stats[5] == 0);
}

int main(void)
{
    test_core();
    test_parser();
    test_glue();
    printf("PASS orient_host (%u checks)\n", gChecks);
    return 0;
}
