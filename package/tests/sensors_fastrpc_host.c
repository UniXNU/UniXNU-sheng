/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan test for QcomQrtr data_hook/1200B packets, QcomTftpQrtr.h,
 * QcomFastrpcProto.h, QcomFastrpcListener.h, and ShengSensorsVfs.h. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "QcomQrtr.h"
#include "QcomTftpQrtr.h"
#include "QcomFastrpcProto.h"
#include "QcomFastrpcListener.h"
#include "ShengSensorsVfs.h"
#include "ShengSensorsRegistryData.h"
#include "SmmuBypass.h"

static unsigned gChecks;
#define CHECK(v) do { \
    ++gChecks; \
    if (!(v)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #v); exit(1); } \
} while (0)

static uint8_t gLastTx[1200];
static uint32_t gLastTxLen;
static uint32_t gTxCount;
static uint32_t gLastFromPort;

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int mock_qrtr_send(void *ctx, const uint8_t *pkt, uint32_t len)
{
    (void)ctx;
    CHECK(len <= sizeof(gLastTx));
    memcpy(gLastTx, pkt, len);
    gLastTxLen = len;
    gLastFromPort = rd32(pkt + 12);
    gTxCount++;
    return 0;
}

static void feed_qrtr_data(QcomQrtr *q, uint32_t src_node, uint32_t src_port, uint32_t dst_port,
                           const uint8_t *payload, uint32_t len)
{
    uint32_t padded = (len + 3u) & ~3u;
    uint8_t pkt[1200];
    CHECK(32u + padded <= sizeof(pkt));
    memset(pkt, 0, 32u + padded);
    wr32(pkt + 0, 1u);
    wr32(pkt + 4, QCOM_QRTR_DATA);
    wr32(pkt + 8, src_node);
    wr32(pkt + 12, src_port);
    wr32(pkt + 20, len);
    wr32(pkt + 24, 1u);
    wr32(pkt + 28, dst_port);
    memcpy(pkt + 32, payload, len);
    CHECK(qcom_qrtr_receive(q, pkt, 32u + padded) == 0);
}

static void *vfs_alloc(void *ctx, size_t n) { (void)ctx; return malloc(n ? n : 1u); }
static void vfs_free(void *ctx, void *p) { (void)ctx; free(p); }

static ShengSensorsVfs gVfs;
static QcomTftpServer gTftp;

static int vfs_read_cb(void *ctx, const char *p, uint8_t **b, uint32_t *l) { (void)ctx; return sheng_sns_vfs_read(&gVfs, p, b, l); }
static int vfs_write_at_cb(void *ctx, const char *p, uint32_t off, const uint8_t *b, uint32_t l) { (void)ctx; return sheng_sns_vfs_write_at(&gVfs, p, off, b, l); }
static int vfs_write_cb(void *ctx, const char *p, const uint8_t *b, uint32_t l) { (void)ctx; return sheng_sns_vfs_write(&gVfs, p, b, l); }
static void vfs_free_cb(void *ctx, uint8_t *b) { (void)ctx; free(b); }
static int vfs_stat_cb(void *ctx, const char *p, int *d, uint64_t *s) { (void)ctx; return sheng_sns_vfs_stat(&gVfs, p, d, s); }
static int vfs_dir_cb(void *ctx, const char *p, uint8_t **n, uint32_t *l) { (void)ctx; return sheng_sns_vfs_list_dir(&gVfs, p, n, l); }

static void tftp_rx_cb(void *ctx, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from,
                       const uint8_t *data, uint32_t len)
{
    (void)ctx; (void)q;
    qcom_tftp_on_packet(&gTftp, port, node, from, data, len);
}

static uint32_t pack_req(uint8_t *in_base, int n_in, const void *const *in_p, const uint32_t *in_l,
                         int n_out, const uint32_t *out_l)
{
    uint32_t c = 0;
    for (int i = 0; i < n_in; ++i) {
        qcom_flis_w32(in_base + c, in_l[i]); c += 4u;
        if (in_l[i]) {
            c = (c + 7u) & ~7u;
            memcpy(in_base + c, in_p[i], in_l[i]);
            c += in_l[i];
        }
    }
    for (int j = 0; j < n_out; ++j) {
        qcom_flis_w32(in_base + c, out_l[j]); c += 4u;
    }
    return c;
}

static void unpack_rsp(const uint8_t *out_base, int n_out, const uint8_t **out_p, uint32_t *out_l)
{
    uint32_t c = 0;
    for (int j = 0; j < n_out; ++j) {
        uint32_t len = qcom_flis_r32(out_base + c); c += 4u;
        out_l[j] = len;
        if (len) {
            c = (c + 7u) & ~7u;
            out_p[j] = out_base + c;
            c += len;
        } else {
            out_p[j] = NULL;
        }
    }
}

static void test_vfs_and_tftp(void)
{
    static uint8_t kBigCfg[700];
    for (size_t i = 0; i < sizeof(kBigCfg); ++i) kBigCfg[i] = (uint8_t)('A' + (i % 26u));
    static const uint8_t kAlsJson[] = "{\"stk3bcx_0\":{\"slave_config\":71}}";
    static const ShengSensorRegFile kFiles[] = {
        { "config/sm8550_stk3bcx_0.json", kAlsJson, (uint32_t)(sizeof(kAlsJson) - 1u) },
        { "registry/stk3bcx_0.als", kBigCfg, (uint32_t)sizeof(kBigCfg) },
    };
    sheng_sns_vfs_init(&gVfs, kFiles, 2u, vfs_alloc, vfs_free, NULL);

    /* Virtual files + path traversal normalization */
    uint8_t *buf = NULL; uint32_t len = 0;
    CHECK(sheng_sns_vfs_read(&gVfs, "/vendor/etc/sensors/sns_reg_config", &buf, &len) == 0 && len > 64u);
    CHECK(memcmp(buf, "version=14\n", 11) == 0);
    free(buf);
    CHECK(sheng_sns_vfs_read(&gVfs, "/sys/devices/soc0/soc_id", &buf, &len) == 0 && len == 4u && memcmp(buf, "519\n", 4) == 0);
    free(buf);
    CHECK(sheng_sns_vfs_read(&gVfs, "readonly/vendor/firmware/../../etc/sensors/config/sm8550_stk3bcx_0.json", &buf, &len) == 0);
    CHECK(len == sizeof(kAlsJson) - 1u && memcmp(buf, kAlsJson, len) == 0);
    free(buf);

    /* RW overlay roundtrip */
    const uint8_t rw[] = "calib=123\n";
    CHECK(sheng_sns_vfs_write(&gVfs, "/mnt/vendor/persist/sensors/registry/registry/als_cal", rw, sizeof(rw) - 1u) == 0);
    int is_dir = 0; uint64_t fsz = 0;
    CHECK(sheng_sns_vfs_stat(&gVfs, "/mnt/vendor/persist/sensors/registry/registry/als_cal", &is_dir, &fsz) == 0);
    CHECK(is_dir == 0 && fsz == sizeof(rw) - 1u);
    CHECK(sheng_sns_vfs_read(&gVfs, "als_cal", &buf, &len) == 0 && len == sizeof(rw) - 1u && memcmp(buf, rw, len) == 0);
    free(buf);

    /* QRTR 12 local ports + 548B TFTP DATA packet + data_hook session routing */
    QcomQrtr q;
    qcom_qrtr_init(&q, 1u, mock_qrtr_send, NULL);
    qcom_tftp_init(&gTftp, &q, vfs_read_cb, vfs_free_cb, NULL, NULL);
    qcom_tftp_set_write_cb(&gTftp, vfs_write_cb);
    CHECK(qcom_qrtr_add_service(&q, 0x40u, 0x101u, 1u, tftp_rx_cb, NULL) == 0);
    CHECK(qcom_qrtr_add_service(&q, 0u, 0u, 0x4001u, tftp_rx_cb, NULL) == 0);
    CHECK(qcom_qrtr_add_service(&q, QCOM_TFTP_SVC_ID, 0x0001u, QCOM_TFTP_LISTEN_PORT0, tftp_rx_cb, NULL) == 0);
    CHECK(qcom_qrtr_add_service(&q, QCOM_TFTP_SVC_ID, 0x0101u, QCOM_TFTP_LISTEN_PORT1, tftp_rx_cb, NULL) == 0);
    CHECK(qcom_qrtr_add_service(&q, QCOM_TFTP_SVC_ID, 0x0201u, QCOM_TFTP_LISTEN_PORT2, tftp_rx_cb, NULL) == 0);
    CHECK(qcom_qrtr_add_service(&q, QCOM_TFTP_SVC_ID, 0x0301u, QCOM_TFTP_LISTEN_PORT3, tftp_rx_cb, NULL) == 0);
    CHECK(qcom_qrtr_add_service(&q, QCOM_TFTP_SVC_ID, 0x0000u, QCOM_TFTP_LISTEN_PORT0 + 1u, tftp_rx_cb, NULL) == 0);
    CHECK(qcom_qrtr_add_service(&q, QCOM_TFTP_SVC_ID, 0x0002u, QCOM_TFTP_LISTEN_PORT2 + 1u, tftp_rx_cb, NULL) == 0);
    qcom_qrtr_set_data_hook(&q, tftp_rx_cb, NULL);

    /* RRQ for 700-byte file without options -> immediate 512B DATA block 1 (548B QRTR frame!) */
    uint8_t rrq[64];
    rrq[0] = 0; rrq[1] = 1;
    uint32_t rpos = 2u;
    const char *fn = "stk3bcx_0.als";
    const char *md = "octet";
    memcpy(rrq + rpos, fn, strlen(fn) + 1u); rpos += (uint32_t)strlen(fn) + 1u;
    memcpy(rrq + rpos, md, strlen(md) + 1u); rpos += (uint32_t)strlen(md) + 1u;
    gTxCount = 0;
    feed_qrtr_data(&q, 5u, 0x3333u, QCOM_TFTP_LISTEN_PORT2, rrq, rpos);
    CHECK(gTxCount == 1u && gLastTxLen == 32u + 4u + 512u && gLastFromPort == QCOM_TFTP_PORT_MIN);
    CHECK(gLastTx[32] == 0 && gLastTx[33] == 3 && gLastTx[34] == 0 && gLastTx[35] == 1);
    CHECK(memcmp(gLastTx + 36, kBigCfg, 512u) == 0);

    /* ACK block 1 routed via data_hook -> sends remaining 188B block 2 */
    const uint8_t ack1[4] = { 0, 4, 0, 1 };
    feed_qrtr_data(&q, 5u, 0x3333u, QCOM_TFTP_PORT_MIN, ack1, sizeof(ack1));
    CHECK(gTxCount == 2u && gLastTxLen == 32u + 4u + 188u);
    CHECK(gLastTx[32] == 0 && gLastTx[33] == 3 && gLastTx[34] == 0 && gLastTx[35] == 2);
    CHECK(memcmp(gLastTx + 36, kBigCfg + 512u, 188u) == 0);
    const uint8_t ack2[4] = { 0, 4, 0, 2 };
    feed_qrtr_data(&q, 5u, 0x3333u, QCOM_TFTP_PORT_MIN, ack2, sizeof(ack2));
    CHECK(!gTftp.sess[0].active);

    /* Unterminated RRQ must be ignored safely */
    const uint8_t bad_rrq[6] = { 0, 1, 'a', 'b', 'c', 'd' };
    feed_qrtr_data(&q, 5u, 0x3333u, QCOM_TFTP_LISTEN_PORT2, bad_rrq, sizeof(bad_rrq));
    CHECK(gTxCount == 2u);

    /* Missing file -> ERROR(1) */
    uint8_t miss_rrq[32];
    miss_rrq[0] = 0; miss_rrq[1] = 1;
    memcpy(miss_rrq + 2, "nope\0octet\0", 11);
    feed_qrtr_data(&q, 5u, 0x3333u, QCOM_TFTP_LISTEN_PORT2, miss_rrq, 13u);
    CHECK(gTxCount == 3u && gLastTx[32] == 0 && gLastTx[33] == 5 && gLastTx[35] == 1);

    qcom_tftp_shutdown(&gTftp);
    sheng_sns_vfs_shutdown(&gVfs);
}

static void test_fastrpc_and_listener(void)
{
    uint8_t page[QCOM_FASTRPC_PAGE_SIZE];
    QcomFastrpcMsg msg;
    CHECK(qcom_fastrpc_build_attach_pd(page, 0x80001001ull, 1u, 100, QCOM_FASTRPC_PD_ROOT, &msg) == -1);
    CHECK(qcom_fastrpc_build_attach_sns(page, 0x80002000ull, 4u, 103, &msg) == 0);
    CHECK(msg.addr == ((3ull << 32) | 0x80002000ull));
    CHECK((msg.ctx & 0x3u) == QCOM_FASTRPC_PD_SENSORS && msg.handle == QCOM_FASTRPC_INIT_HANDLE);
    uint32_t o0 = 0;
    CHECK(qcom_fastrpc_build_remotectl_open(page, 0x80002000ull, 7u, 103, QCOM_FASTRPC_PD_SENSORS,
                                            "adsp_default_listener", &o0, &msg) == 0 && o0 > 0);
    uint64_t rctx = 0; int32_t rv = -1;
    const uint8_t rsp[12] = { 2, 0, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    CHECK(qcom_fastrpc_parse_rsp(rsp, sizeof(rsp), &rctx, &rv) == 0 && rctx == 0x40002ull && rv == 0);

    static const uint8_t kCfg[] = "{\"stk3bcx\":1}\n";
    static const ShengSensorRegFile kFiles[] = {
        { "config/sm8550_stk3bcx_0.json", kCfg, (uint32_t)(sizeof(kCfg) - 1u) },
    };
    sheng_sns_vfs_init(&gVfs, kFiles, 1u, vfs_alloc, vfs_free, NULL);
    uint8_t *heap = (uint8_t *)calloc(1, FLIS_HEAP_MIN_BYTES);
    CHECK(heap != NULL);
    QcomFastrpcListener flis;
    qcom_flis_init(&flis, vfs_read_cb, vfs_free_cb, vfs_stat_cb, vfs_dir_cb, NULL, NULL);
    qcom_flis_set_write_cb(&flis, vfs_write_at_cb);
    CHECK(qcom_flis_build_next2(&flis, heap, 0x80100000ull, 103, QCOM_FASTRPC_PD_SENSORS, 0u, 0, 0u, &msg) == 0);
    CHECK(msg.addr == ((3ull << 32) | 0x80100000ull) && msg.handle == 3u);

    /* remotectl_open("apps_std") -> handle 0x10 */
    uint32_t in_lens[2] = { 8u, 9u };
    uint32_t in0[2] = { 9u, 64u };
    const void *in_p[2] = { in0, "apps_std" };
    uint32_t out_lens[2] = { 8u, 64u };
    uint32_t req_len = pack_req(heap + FLIS_IN_OFF, 2, in_p, in_lens, 2, out_lens);
    uint32_t prev_len = 0;
    CHECK(qcom_flis_dispatch(&flis, heap, FLIS_H_REMOTECTL, QCOM_FASTRPC_SCALARS(0u, 2u, 2u), req_len, &prev_len) == 0);
    const uint8_t *op[2]; uint32_t ol[2];
    unpack_rsp(heap + FLIS_PREV_OFF, 2, op, ol);
    CHECK(qcom_flis_r32(op[0]) == FLIS_H_APPS_STD && qcom_flis_r32(op[0] + 4) == 0u);

    /* Reject non-NUL-terminated module name cleanly */
    const uint8_t bad_mod[4] = { 'a', 'b', 'c', 'd' };
    in_lens[1] = 4u; in_p[1] = bad_mod;
    req_len = pack_req(heap + FLIS_IN_OFF, 2, in_p, in_lens, 2, out_lens);
    CHECK(qcom_flis_dispatch(&flis, heap, FLIS_H_REMOTECTL, QCOM_FASTRPC_SCALARS(0u, 2u, 2u), req_len, &prev_len) == FLIS_AEE_EUNSUP);

    /* apps_std_opendir + readdir + closedir */
    const char *dpath = "/vendor/etc/sensors/config";
    uint32_t dlen = (uint32_t)strlen(dpath) + 1u;
    const void *din_p[2] = { &dlen, dpath };
    uint32_t din_l[2] = { 4u, dlen };
    uint32_t dout_l[1] = { 8u };
    req_len = pack_req(heap + FLIS_IN_OFF, 2, din_p, din_l, 1, dout_l);
    CHECK(qcom_flis_dispatch(&flis, heap, FLIS_H_APPS_STD, QCOM_FASTRPC_SCALARS(26u, 2u, 1u), req_len, &prev_len) == 0);
    unpack_rsp(heap + FLIS_PREV_OFF, 1, op, ol);
    uint64_t dh = qcom_flis_r64(op[0]);
    CHECK(dh == 1ull);

    const void *rin_p[1] = { &dh }; uint32_t rin_l[1] = { 8u }; uint32_t rout_l[1] = { 264u };
    req_len = pack_req(heap + FLIS_IN_OFF, 1, rin_p, rin_l, 1, rout_l);
    CHECK(qcom_flis_dispatch(&flis, heap, FLIS_H_APPS_STD, QCOM_FASTRPC_SCALARS(28u, 1u, 1u), req_len, &prev_len) == 0);
    unpack_rsp(heap + FLIS_PREV_OFF, 1, op, ol);
    CHECK(strcmp((const char *)(op[0] + 4), "sm8550_stk3bcx_0.json") == 0 && qcom_flis_r32(op[0] + 260) == 0u);
    CHECK(qcom_flis_dispatch(&flis, heap, FLIS_H_APPS_STD, QCOM_FASTRPC_SCALARS(27u, 1u, 0u),
                             pack_req(heap + FLIS_IN_OFF, 1, rin_p, rin_l, 0, NULL), &prev_len) == 0);

    qcom_flis_shutdown(&flis);
    free(heap);
    sheng_sns_vfs_shutdown(&gVfs);
}

static void test_stock_registry_data(void)
{
    CHECK(kShengSensorRegFileCount == 50u);
    sheng_sns_vfs_init(&gVfs, kShengSensorRegFiles, kShengSensorRegFileCount, vfs_alloc, vfs_free, NULL);
    uint8_t *buf = NULL; uint32_t len = 0;
    CHECK(sheng_sns_vfs_read(&gVfs, "/odm/etc/sensors/config/sm8550_stk3bcx_0.json", &buf, &len) == 0 && len == 8343u);
    free(buf);
    CHECK(sheng_sns_vfs_read(&gVfs, "/odm/etc/sensors/config/stk3bcx_0.json", &buf, &len) == 0 && len == 1450u);
    free(buf);
    CHECK(sheng_sns_vfs_read(&gVfs, "/odm/etc/sensors/config/sm8550_icm4x6xx_0.json", &buf, &len) == 0 && len == 9201u);
    free(buf);
    CHECK(sheng_sns_vfs_read(&gVfs, "/mnt/vendor/persist/sensors/registry/sns_reg_version", &buf, &len) == 0 && len == 11u);
    CHECK(memcmp(buf, "version=0\n", 10) == 0);
    free(buf);
    CHECK(sheng_sns_vfs_read(&gVfs, "/vendor/etc/sensors/config/chre_dynamic_sensors.json", &buf, &len) == 0 && len == 573u);
    free(buf);
    CHECK(sheng_sns_vfs_list_dir(&gVfs, "/odm/etc/sensors/config", &buf, &len) == 0 && len > 800u);
    free(buf);
    /* Multi-chunk write_at roundtrip */
    CHECK(sheng_sns_vfs_write_at(&gVfs, "/mnt/vendor/persist/sensors/registry/registry/multi", 0u, (const uint8_t *)"0123456789", 10u) == 0);
    CHECK(sheng_sns_vfs_write_at(&gVfs, "/mnt/vendor/persist/sensors/registry/registry/multi", 10u, (const uint8_t *)"ABCDEF", 6u) == 0);
    CHECK(sheng_sns_vfs_read(&gVfs, "multi", &buf, &len) == 0 && len == 16u && memcmp(buf, "0123456789ABCDEF", 16) == 0);
    free(buf);
    /* Multi-block TFTP transfer of real sm8550_stk3bcx_0.json (8343 B -> 17 blocks) */
    QcomQrtr q;
    qcom_qrtr_init(&q, 1u, mock_qrtr_send, NULL);
    qcom_tftp_init(&gTftp, &q, vfs_read_cb, vfs_free_cb, NULL, NULL);
    qcom_qrtr_set_data_hook(&q, tftp_rx_cb, NULL);
    uint8_t rrq[64]; rrq[0] = 0; rrq[1] = 1;
    const char *fn = "sm8550_stk3bcx_0.json";
    const char *md = "octet";
    uint32_t rp = 2u;
    memcpy(rrq + rp, fn, strlen(fn) + 1u); rp += (uint32_t)strlen(fn) + 1u;
    memcpy(rrq + rp, md, strlen(md) + 1u); rp += (uint32_t)strlen(md) + 1u;
    gTxCount = 0;
    tftp_rx_cb(NULL, &q, QCOM_TFTP_LISTEN_PORT2, 5u, 0x4444u, rrq, rp);
    uint32_t total = 0;
    for (uint16_t blk = 1u; blk <= 17u; ++blk) {
        CHECK(gLastTx[32] == 0 && gLastTx[33] == 3);
        CHECK((((uint16_t)gLastTx[34] << 8) | gLastTx[35]) == blk);
        total += rd32(gLastTx + 20) - 4u;
        uint8_t ack[4] = { 0, 4, (uint8_t)(blk >> 8), (uint8_t)(blk & 0xffu) };
        feed_qrtr_data(&q, 5u, 0x4444u, QCOM_TFTP_PORT_MIN, ack, sizeof(ack));
    }
    CHECK(total == 8343u && !gTftp.sess[0].active);
    qcom_tftp_shutdown(&gTftp);
    sheng_sns_vfs_shutdown(&gVfs);
}

typedef struct {
    uint32_t reg[0xd0000 / 4];
} MockSmmu;

static uint32_t mock_smmu_rd(void *ctx, unsigned off)
{
    MockSmmu *m = (MockSmmu *)ctx;
    return (off < sizeof(m->reg)) ? m->reg[off / 4] : 0u;
}

static void mock_smmu_wr(void *ctx, unsigned off, uint32_t val)
{
    MockSmmu *m = (MockSmmu *)ctx;
    if (off < sizeof(m->reg)) m->reg[off / 4] = val;
}

static void test_fastrpc_smmu_bypass_sharing(void)
{
    MockSmmu *smmu = (MockSmmu *)calloc(1, sizeof(*smmu));
    CHECK(smmu != NULL);
    /* SM8550 Apps SMMU geometry: 128 SMRs, S1TS=1, 64 context banks, 32-page GR0+GR1, 40-bit IAS/OAS/UBS, AArch64 S1. */
    smmu->reg[0x20 / 4] = (1u << 30) | 128u;
    smmu->reg[0x24 / 4] = (4u << 28) | 64u;
    smmu->reg[0x28 / 4] = (1u << 12) | (2u << 8) | (2u << 4) | 2u;
    struct smmu_io io = { smmu, mock_smmu_rd, mock_smmu_wr };

    /* AudioProbe streams map first onto shared bypass bank 63 at 0xd0000000..0xd0010000. */
    const uint16_t audio_sids[3] = { 0x1001u, 0x1081u, 0x1061u };
    for (unsigned i = 0; i < 3u; ++i) {
        struct smmu_plan p = smmu_plan_bypass(&io, audio_sids[i], 0xd0000000ull, 0x10000ull);
        CHECK(!p.error && p.bank == 63u);
        CHECK(!smmu_configure_bypass(&io, &p, audio_sids[i]));
    }
    /* ShengFastRpc streams {0x1003, 0x1083, 0x1063} share the same bypass bank over 0xd0020000..0xd0070000. */
    const uint16_t frpc_sids[3] = { 0x1003u, 0x1083u, 0x1063u };
    for (unsigned i = 0; i < 3u; ++i) {
        struct smmu_plan p = smmu_plan_bypass(&io, frpc_sids[i], 0xd0020000ull, 0x50000ull);
        CHECK(!p.error && p.bank == 63u && p.bank_ready == 1 && p.reuse == 0);
        CHECK(!smmu_configure_bypass(&io, &p, frpc_sids[i]));
    }
    /* Re-planning an already-mapped FastRPC stream reuses its SMR slot cleanly. */
    struct smmu_plan again = smmu_plan_bypass(&io, 0x1003u, 0xd0020000ull, 0x50000ull);
    CHECK(!again.error && again.bank == 63u && again.reuse == 1);
    free(smmu);
}

int main(void)
{
    test_vfs_and_tftp();
    test_fastrpc_and_listener();
    test_stock_registry_data();
    test_fastrpc_smmu_bypass_sharing();
    printf("PASS sensors_fastrpc: %u checks\n", gChecks);
    return 0;
}
