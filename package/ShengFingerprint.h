/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Xiaomi Pad 6S Pro (sheng, SM8550) side-mounted FPC1020 fingerprint sensor board facts and pure state machine.
 *
 * Hardware parameters extracted from stock firmware OS3.0.306.0.WNXCNXM dtbo.img entry 47
 * (/fragment@28/__overlay__/fingerprint_fpc and /fragment@32):
 *   - Sensor: compatible = "fpc,fpc1020" ("xiaomi-fingerprint")
 *   - Supply: fp_vdd_vreg-supply = <&L9B> ("ldob9" in RPMh cmd-db), 3300000 uV (0x325aa0)
 *   - Reset GPIO: TLMM GPIO 41 (0x29), active low pulse >= 3 ms then release high >= 3 ms
 *   - IRQ GPIO:   TLMM GPIO 40 (0x28), input, rising-edge / active-high sensor interrupt
 *
 * Scope boundary: on SM8550, SPI image transfer and template matching execute inside QSEE TrustZone (fpctzapp),
 * and macOS native Touch ID (AppleMesa/BiometricKit) requires Apple SEP. This module owns the REE-side
 * power rail, reset timing, IRQ observation, protocol helpers and status reporting. Host-tested by fingerprint_host.c. */
#ifndef SHENG_FINGERPRINT_H
#define SHENG_FINGERPRINT_H
#include <stddef.h>
#include <stdint.h>
#include "FingerprintABI.h"
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif
#include <string.h>

#define SHENG_FP_SUPPLY_NAME    "ldob9"
#define SHENG_FP_SUPPLY_MV      3300u   /* dtbo.img entry 47 /fragment@32: 0x325aa0 uV */
#define SHENG_FP_SUPPLY_MODE    7u      /* RPMh LDO HPM */
#define SHENG_FP_GPIO_IRQ       40u     /* dtbo.img entry 47: fpc,gpio_irq = <&tlmm 0x28 0> */
#define SHENG_FP_GPIO_RESET     41u     /* dtbo.img entry 47: fpc,gpio_rst = <&tlmm 0x29 0> */
#define SHENG_FP_POWER_SETTLE_MS 3u
#define SHENG_FP_RESET_LOW_MS    3u
#define SHENG_FP_RESET_HIGH_MS   3u
#define SHENG_FP_IRQ_DEBOUNCE_MS 20u

enum {
    ShengFpStageOff = 0,
    ShengFpStageRailReady = 1,
    ShengFpStagePinsReady = 2,
    ShengFpStageResetDone = 3,
    ShengFpStageReady = 4,
};

enum {
    ShengFpQseeIdle = 0,
    ShengFpQseeShmReady = 1,
    ShengFpQseeClientEnv = 2,
    ShengFpQseeLoaderReady = 3,
    ShengFpQseeFwMissing = 4,
    ShengFpQseeTaLoaded = 5,
    ShengFpQseeCmdReady = 6,
    ShengFpQseeSensorInit = 7,
    ShengFpQseeBioReady = 8,
};

enum {
    ShengFpBioIdle = UnixnuFpIdle,
    ShengFpBioPending = UnixnuFpInitializing,
    ShengFpBioReady = UnixnuFpReady,
    ShengFpBioFailed = UnixnuFpFailed,
};

/* fpcsheng.mbn QSEE command router protocol (verified from stock fpcsheng.mbn PT_LOAD#1 disassembly):
 *   Outer send_req (12 bytes): uint32_t size (<= 0x100000) + uint64_t shm_paddr
 *   Outer send_rsp (4 bytes):  int32_t  ta_status (0 == OK)
 *   Inner SHM payload:         uint32_t target_id (+0x00), uint32_t cmd_id (+0x04), module-specific fields. */
#define SHENG_FP_QSEE_REQ_BYTES     12u
#define SHENG_FP_QSEE_RSP_BYTES     4u
#define SHENG_FP_QSEE_CMD_BUF_BYTES 4096u
typedef UnixnuFpStatusV1 ShengFpCtlStatus;
#define SHENG_FP_CTL_NAME UNIXNU_FP_CONTROL
#define SHENG_FP_CTL_GET_STATUS UNIXNU_FP_GET_STATUS_V1
#define SHENG_FP_CTL_VERSION        1u
#define SHENG_FP_CTL_RESET          2
#define SHENG_FP_CTL_LOAD_KM        3
#define SHENG_FP_CTL_SELECT_TA      4
#define SHENG_FP_CTL_SYNC_AUTH_KEY  5
#define SHENG_FP_CTL_WAIT_IRQ       6
#define SHENG_FP_CTL_DEEP_SLEEP     7
#define SHENG_FP_WAIT_IRQ_MAX_MS    30000u
#define SHENG_FP_TA_SEL_FPC         0u
#define SHENG_FP_TA_SEL_KM          1u
#define SHENG_FP_CTL_MIN_CMD_BYTES  4u
#define SHENG_FP_CTL_MAX_CMD_BYTES  (256u * 1024u)
#define SHENG_FP_KM_MAX_CMD_BYTES   (64u * 1024u)
#define SHENG_FP_CTL_REQ_HDR_BYTES  4u
#define SHENG_FP_CTL_RSP_HDR_BYTES  8u

#define SHENG_FP_TA_TARGET_HW_AUTH  3u /* 0x03: fpc_ta_hw_auth_module */
#define SHENG_FP_TA_TARGET_DB       4u
#define SHENG_FP_TA_TARGET_TEST     5u
#define SHENG_FP_TA_TARGET_SENSOR   10u /* 0x0a: fpc_ta_sensor_module */
#define SHENG_FP_TA_TARGET_BIO      11u /* 0x0b: fpc_ta_bio_module */
#define SHENG_FP_TA_TARGET_COMMON   12u /* 0x0c: fpc_ta_common_module */

#define SHENG_FP_TA_HW_AUTH_GET_CHAL      2u
#define SHENG_FP_TA_HW_AUTH_SET_HAT       3u
#define SHENG_FP_TA_HW_AUTH_SET_KEY       5u
#define SHENG_FP_TA_HW_AUTH_KEY_CMD_SIZE  0x140u
#define SHENG_FP_TA_HW_AUTH_KEY_MAX_BYTES 224u

#define SHENG_FP_KM_CMD_GET_AUTH_KEY      0x00000205u
#define SHENG_FP_KM_AUTH_TYPE_FP          2u
#define SHENG_FP_KM_AUTH_KEY_REQ_SIZE     16u

#define SHENG_FP_TA_COMMON_PING     0u
#define SHENG_FP_TA_COMMON_GET_VER  1u
#define SHENG_FP_TA_COMMON_VER_SIZE 0x420u
#define SHENG_FP_TA_COMMON_VER_MAX  0x400u

#define SHENG_FP_TA_SENSOR_INIT             0u
#define SHENG_FP_TA_SENSOR_CHECK_LOST       1u
#define SHENG_FP_TA_SENSOR_LOST_WAKEUP      2u
#define SHENG_FP_TA_SENSOR_WAKEUP_SETUP     3u
#define SHENG_FP_TA_SENSOR_CAPTURE_IMAGE    4u
#define SHENG_FP_TA_SENSOR_DEEP_SLEEP       5u
#define SHENG_FP_TA_SENSOR_GET_OTP_INFO     6u
#define SHENG_FP_TA_SENSOR_QUALIFY_INT      11u
#define SHENG_FP_TA_SENSOR_MIN_SIZE         0x80u

#define SHENG_FP_TA_BIO_INIT                0u
#define SHENG_FP_TA_BIO_BEGIN_ENROLL        1u
#define SHENG_FP_TA_BIO_ENROLL              2u
#define SHENG_FP_TA_BIO_END_ENROLL          3u
#define SHENG_FP_TA_BIO_IDENTIFY            4u
#define SHENG_FP_TA_BIO_IDENTIFY_UPDATE     5u
#define SHENG_FP_TA_BIO_DB_RECREATE         7u
#define SHENG_FP_TA_BIO_DELETE_FP           9u
#define SHENG_FP_TA_BIO_STORE_INDICES       10u
#define SHENG_FP_TA_BIO_GET_DB_ID           11u
#define SHENG_FP_TA_BIO_GET_ALL_TEMPLATES   20u
#define SHENG_FP_TA_BIO_BEGIN_IDENTIFY      21u
#define SHENG_FP_TA_BIO_MIN_SIZE            0x80u

#define SHENG_FP_TA_DB_GET_WRAPPED_SIZE     6u
#define SHENG_FP_TA_DB_MIN_SIZE             0x80u

enum {
    ShengFpOpRailOn = 1,
    ShengFpOpRailOff = 2,
    ShengFpOpResetLow = 3,
    ShengFpOpResetHigh = 4,
    ShengFpOpDelayMs = 5,
    ShengFpOpReadIrq = 6,
};

typedef struct {
    uint8_t op;
    uint32_t arg;
} ShengFpStep;

typedef struct {
    int32_t stage;
    uint32_t powered;
    uint32_t reset_count;
    uint32_t irq_level;
    uint32_t irq_edges;
    uint32_t last_error;
    uint64_t last_irq_ms;
    int32_t qsee_stage;
    int32_t qsee_err;
    uint32_t qsee_res;
    uint32_t qsee_ta_obj;
    uint32_t qsee_fw_bytes;
    int32_t ta_ver_rc;
    int32_t ta_sensor_rc;
    uint32_t bio_state;
    int32_t ta_bio_rc;
    uint32_t auth_key_synced;
    int32_t key_error;
    char ta_ver[48];
} ShengFpState;


typedef struct {
    void *ctx;
    int (*rail_set)(void *ctx, uint32_t mv, uint32_t enable);
    int (*reset_set)(void *ctx, uint32_t high);
    int (*irq_read)(void *ctx, uint32_t *level);
    void (*delay_ms)(void *ctx, uint32_t ms);
} ShengFpIo;

static inline void sheng_fp_put_le32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xffu);
    dst[1] = (uint8_t)((v >> 8) & 0xffu);
    dst[2] = (uint8_t)((v >> 16) & 0xffu);
    dst[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline uint32_t sheng_fp_get_le32(const uint8_t *src)
{
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

static inline void sheng_fp_pack_qsee_req(uint8_t out[SHENG_FP_QSEE_REQ_BYTES], uint32_t size, uint64_t shm_paddr)
{
    sheng_fp_put_le32(out + 0, size);
    sheng_fp_put_le32(out + 4, (uint32_t)(shm_paddr & 0xffffffffULL));
    sheng_fp_put_le32(out + 8, (uint32_t)(shm_paddr >> 32));
}

static inline uint32_t sheng_fp_pack_ta_cmd(uint8_t *buf, uint32_t cap, uint32_t target, uint32_t cmd, uint32_t size)
{
    if (!buf || size < 8u || size > cap) return 0;
    memset(buf, 0, size);
    sheng_fp_put_le32(buf + 0x00, target);
    sheng_fp_put_le32(buf + 0x04, cmd);
    return size;
}

static inline uint32_t sheng_fp_pack_ta_common_ver(uint8_t *buf, uint32_t cap)
{
    if (!sheng_fp_pack_ta_cmd(buf, cap, SHENG_FP_TA_TARGET_COMMON, SHENG_FP_TA_COMMON_GET_VER,
                              SHENG_FP_TA_COMMON_VER_SIZE))
        return 0;
    sheng_fp_put_le32(buf + 0x1c, SHENG_FP_TA_COMMON_VER_MAX);
    return SHENG_FP_TA_COMMON_VER_SIZE;
}

static inline uint32_t sheng_fp_pack_ta_sensor_init(uint8_t *buf, uint32_t cap)
{
    return sheng_fp_pack_ta_cmd(buf, cap, SHENG_FP_TA_TARGET_SENSOR, SHENG_FP_TA_SENSOR_INIT,
                                SHENG_FP_TA_SENSOR_MIN_SIZE);
}

static inline uint32_t sheng_fp_pack_ta_sensor_deep_sleep(uint8_t *buf, uint32_t cap)
{
    return sheng_fp_pack_ta_cmd(buf, cap, SHENG_FP_TA_TARGET_SENSOR, SHENG_FP_TA_SENSOR_DEEP_SLEEP,
                                SHENG_FP_TA_SENSOR_MIN_SIZE);
}

static inline uint32_t sheng_fp_pack_ta_bio_init(uint8_t *buf, uint32_t cap)
{
    return sheng_fp_pack_ta_cmd(buf, cap, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_INIT,
                                SHENG_FP_TA_BIO_MIN_SIZE);
}

static inline int sheng_fp_is_bio_init_cmd(const uint8_t *payload, uint32_t len)
{
    return payload != NULL && len >= 8u &&
           sheng_fp_get_le32(payload + 0x00) == SHENG_FP_TA_TARGET_BIO &&
           sheng_fp_get_le32(payload + 0x04) == SHENG_FP_TA_BIO_INIT;
}

/* Kernel-side single-shot BIO_INIT guard: the stock TA leaks algorithm instances on
 * repeated BIO_INIT (pool limit 8). Returns 1 when caller must invoke TA BIO_INIT,
 * 0 when already initialized (idempotent success), or -1 when failed/interrupted. */
static inline int sheng_fp_bio_guard_begin(ShengFpState *st, int32_t *cached_rc_out)
{
    if (!st) return -1;
    if (st->bio_state == ShengFpBioReady) {
        if (cached_rc_out) *cached_rc_out = 0;
        return 0;
    }
    if (st->bio_state == ShengFpBioPending || st->bio_state == ShengFpBioFailed) {
        if (cached_rc_out) *cached_rc_out = st->ta_bio_rc ? st->ta_bio_rc : -1;
        return -1;
    }
    st->bio_state = ShengFpBioPending;
    st->ta_bio_rc = -1;
    return 1;
}

static inline void sheng_fp_bio_guard_finish(ShengFpState *st, int transport_rc, int32_t ta_rc)
{
    if (!st) return;
    if (transport_rc == 0 && ta_rc == 0) {
        st->bio_state = ShengFpBioReady;
        st->ta_bio_rc = 0;
        if (st->qsee_stage < ShengFpQseeBioReady) st->qsee_stage = ShengFpQseeBioReady;
    } else {
        st->bio_state = ShengFpBioFailed;
        st->ta_bio_rc = (transport_rc == 0 && ta_rc != 0) ? ta_rc : -1;
    }
}

static inline uint32_t sheng_fp_pack_km_get_auth_key(uint8_t *buf, uint32_t cap)
{
    if (!buf || cap < SHENG_FP_KM_AUTH_KEY_REQ_SIZE) return 0;
    memset(buf, 0, SHENG_FP_KM_AUTH_KEY_REQ_SIZE);
    sheng_fp_put_le32(buf + 0, SHENG_FP_KM_CMD_GET_AUTH_KEY);
    sheng_fp_put_le32(buf + 4, SHENG_FP_KM_AUTH_TYPE_FP);
    return SHENG_FP_KM_AUTH_KEY_REQ_SIZE;
}

static inline int sheng_fp_parse_km_auth_key(const uint8_t *rsp, uint32_t rsp_len,
                                             uint32_t *key_off_out, uint32_t *key_len_out)
{
    if (!rsp || !key_off_out || !key_len_out || rsp_len < 12u) return -1;
    const int32_t st = (int32_t)sheng_fp_get_le32(rsp + 0);
    const uint32_t off = sheng_fp_get_le32(rsp + 4);
    const uint32_t len = sheng_fp_get_le32(rsp + 8);
    if (st != 0 || len == 0 || len > SHENG_FP_TA_HW_AUTH_KEY_MAX_BYTES) return -1;
    if (off < 12u || off > rsp_len || len > rsp_len - off) return -1;
    *key_off_out = off;
    *key_len_out = len;
    return 0;
}

static inline uint32_t sheng_fp_pack_ta_set_auth_key(uint8_t *buf, uint32_t cap,
                                                     const uint8_t *key, uint32_t key_len)
{
    if (!key || key_len == 0 || key_len > SHENG_FP_TA_HW_AUTH_KEY_MAX_BYTES) return 0;
    if (!sheng_fp_pack_ta_cmd(buf, cap, SHENG_FP_TA_TARGET_HW_AUTH, SHENG_FP_TA_HW_AUTH_SET_KEY,
                              SHENG_FP_TA_HW_AUTH_KEY_CMD_SIZE))
        return 0;
    sheng_fp_put_le32(buf + 0x14, key_len);
    memcpy(buf + 0x18, key, key_len);
    return SHENG_FP_TA_HW_AUTH_KEY_CMD_SIZE;
}

static inline int sheng_fp_ctl_parse_req(const uint8_t *hdr, size_t frame_len, uint32_t max_cmd_bytes,
                                         uint32_t *payload_len_out)
{
    if (!hdr || !payload_len_out || frame_len < SHENG_FP_CTL_REQ_HDR_BYTES) return -1;
    const uint32_t payload_len = sheng_fp_get_le32(hdr);
    if (payload_len < SHENG_FP_CTL_MIN_CMD_BYTES || payload_len > max_cmd_bytes) return -1;
    if (frame_len != (size_t)SHENG_FP_CTL_REQ_HDR_BYTES + (size_t)payload_len) return -1;
    *payload_len_out = payload_len;
    return 0;
}

static inline void sheng_fp_ctl_pack_rsp_hdr(uint8_t out[SHENG_FP_CTL_RSP_HDR_BYTES], int32_t ta_status,
                                             uint32_t payload_len)
{
    sheng_fp_put_le32(out + 0, (uint32_t)ta_status);
    sheng_fp_put_le32(out + 4, payload_len);
}

static inline int sheng_fp_ctl_parse_rsp_hdr(const uint8_t *hdr, size_t frame_len, int32_t *ta_status_out,
                                             uint32_t *payload_len_out)
{
    if (!hdr || !ta_status_out || !payload_len_out || frame_len < SHENG_FP_CTL_RSP_HDR_BYTES) return -1;
    const int32_t status = (int32_t)sheng_fp_get_le32(hdr + 0);
    const uint32_t payload_len = sheng_fp_get_le32(hdr + 4);
    if (frame_len != (size_t)SHENG_FP_CTL_RSP_HDR_BYTES + (size_t)payload_len) return -1;
    *ta_status_out = status;
    *payload_len_out = payload_len;
    return 0;
}

static inline void sheng_fp_fill_info(const ShengFpState *st, uint32_t sleeping, UnixnuFpInfo *out)
{
    memset(out, 0, sizeof(*out));
    out->version = UNIXNU_FP_INFO_VERSION;
    out->size = sizeof(*out);
    out->capabilities = UNIXNU_FP_CAP_MANAGED_INIT | UNIXNU_FP_CAP_KEY_SYNC |
                        UNIXNU_FP_CAP_WAIT_TOUCH | UNIXNU_FP_CAP_SLEEP |
                        UNIXNU_FP_CAP_IDENTIFY | UNIXNU_FP_CAP_ENROLL | UNIXNU_FP_CAP_MANAGE |
                        UNIXNU_FP_CAP_OWNER_AUTH | UNIXNU_FP_CAP_RENEW | UNIXNU_FP_CAP_EDIT_CATALOG |
                        UNIXNU_FP_CAP_TAKE_MATCH;
    if (st->powered) out->state |= UNIXNU_FP_STATE_POWERED;
    if (st->auth_key_synced) out->state |= UNIXNU_FP_STATE_KEY_READY;
    if (sleeping) out->state |= UNIXNU_FP_STATE_SLEEPING;
    if (st->qsee_stage == ShengFpQseeFwMissing) out->state |= UNIXNU_FP_STATE_FW_MISSING;
    if (st->qsee_stage == -5) out->state |= UNIXNU_FP_STATE_FW_REJECTED;
    else if (st->qsee_stage < 0 || (st->qsee_stage == ShengFpQseeCmdReady && st->ta_sensor_rc))
        out->state |= UNIXNU_FP_STATE_DEVICE_ERROR;
    out->init_state = st->bio_state;
    if (st->bio_state == ShengFpBioFailed) out->init_error = st->ta_bio_rc;
    out->key_error = st->key_error;
    out->max_wait_ms = SHENG_FP_WAIT_IRQ_MAX_MS;
}

static inline void sheng_fp_fill_ctl_status(const ShengFpState *st, uint32_t cmd_buf_bytes, ShengFpCtlStatus *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->version = SHENG_FP_CTL_VERSION;
    if (!st) return;
    out->stage = st->stage;
    out->qsee_stage = st->qsee_stage;
    out->powered = st->powered;
    out->reset_count = st->reset_count;
    out->irq_level = st->irq_level;
    out->irq_edges = st->irq_edges;
    out->last_error = st->last_error;
    out->qsee_err = st->qsee_err;
    out->qsee_res = st->qsee_res;
    out->qsee_ta_obj = st->qsee_ta_obj;
    out->qsee_fw_bytes = st->qsee_fw_bytes;
    out->ta_ver_rc = st->ta_ver_rc;
    out->ta_sensor_rc = st->ta_sensor_rc;
    out->cmd_buf_bytes = cmd_buf_bytes;
    memcpy(out->ta_ver, st->ta_ver, sizeof(out->ta_ver));
    out->ta_ver[sizeof(out->ta_ver) - 1] = '\0';
}

static inline size_t sheng_fp_parse_ta_common_ver(const uint8_t *buf, uint32_t cap, char *out, size_t out_cap)
{
    if (!out || out_cap == 0) return 0;
    out[0] = '\0';
    if (!buf || cap < SHENG_FP_TA_COMMON_VER_SIZE) return 0;
    uint32_t raw_len = sheng_fp_get_le32(buf + 0x1c);
    if (raw_len > SHENG_FP_TA_COMMON_VER_MAX) raw_len = SHENG_FP_TA_COMMON_VER_MAX;
    size_t w = 0;
    for (uint32_t i = 0; i < raw_len && w + 1 < out_cap; ++i) {
        const uint8_t c = buf[0x20 + i];
        if (c == 0) break;
        if (c >= 0x20 && c < 0x7f) out[w++] = (char)c;
    }
    out[w] = '\0';
    return w;
}

static inline unsigned sheng_fp_power_on_program(ShengFpStep out[8])
{
    unsigned n = 0;
    out[n++] = (ShengFpStep){ShengFpOpResetLow, 0};
    out[n++] = (ShengFpStep){ShengFpOpRailOn, SHENG_FP_SUPPLY_MV};
    out[n++] = (ShengFpStep){ShengFpOpDelayMs, SHENG_FP_POWER_SETTLE_MS};
    out[n++] = (ShengFpStep){ShengFpOpResetLow, 0};
    out[n++] = (ShengFpStep){ShengFpOpDelayMs, SHENG_FP_RESET_LOW_MS};
    out[n++] = (ShengFpStep){ShengFpOpResetHigh, 0};
    out[n++] = (ShengFpStep){ShengFpOpDelayMs, SHENG_FP_RESET_HIGH_MS};
    out[n++] = (ShengFpStep){ShengFpOpReadIrq, 0};
    return n;
}

static inline unsigned sheng_fp_power_off_program(ShengFpStep out[3])
{
    unsigned n = 0;
    out[n++] = (ShengFpStep){ShengFpOpResetLow, 0};
    out[n++] = (ShengFpStep){ShengFpOpDelayMs, 1};
    out[n++] = (ShengFpStep){ShengFpOpRailOff, 0};
    return n;
}

static inline int sheng_fp_run(const ShengFpIo *io, ShengFpState *st, const ShengFpStep *steps, unsigned count)
{
    if (!io || !st || !steps || !io->rail_set || !io->reset_set || !io->irq_read || !io->delay_ms) return -1;
    for (unsigned i = 0; i < count; ++i) {
        int rc = 0;
        switch (steps[i].op) {
        case ShengFpOpRailOn:
            rc = io->rail_set(io->ctx, steps[i].arg, 1);
            if (!rc) { st->powered = 1; st->stage = ShengFpStageRailReady; }
            break;
        case ShengFpOpRailOff:
            rc = io->rail_set(io->ctx, 0, 0);
            if (!rc) { st->powered = 0; st->stage = ShengFpStageOff; }
            break;
        case ShengFpOpResetLow:
            rc = io->reset_set(io->ctx, 0);
            break;
        case ShengFpOpResetHigh:
            rc = io->reset_set(io->ctx, 1);
            if (!rc) { st->reset_count++; st->stage = ShengFpStageResetDone; }
            break;
        case ShengFpOpDelayMs:
            io->delay_ms(io->ctx, steps[i].arg);
            break;
        case ShengFpOpReadIrq: {
            uint32_t lvl = 0;
            rc = io->irq_read(io->ctx, &lvl);
            if (!rc) { st->irq_level = lvl ? 1u : 0u; st->stage = ShengFpStageReady; }
            break;
        }
        default:
            return -1;
        }
        if (rc) {
            st->last_error = (uint32_t)(i + 1u);
            if (st->powered) {
                (void)io->reset_set(io->ctx, 0);
                (void)io->rail_set(io->ctx, 0, 0);
                st->powered = 0;
            }
            st->stage = -(int32_t)(i + 1u);
            return rc;
        }
    }
    return 0;
}

/* Observe polled or interrupt-driven IRQ pin transitions with bounded debounce. Returns 1 on a new rising edge. */
static inline int sheng_fp_observe_irq(ShengFpState *st, uint32_t raw_level, uint64_t now_ms)
{
    if (!st || st->stage != ShengFpStageReady) return 0;
    const uint32_t level = raw_level ? 1u : 0u;
    const uint32_t prev = st->irq_level;
    st->irq_level = level;
    if (!prev && level) {
        if (!st->last_irq_ms || now_ms >= st->last_irq_ms + SHENG_FP_IRQ_DEBOUNCE_MS) {
            st->irq_edges++;
            st->last_irq_ms = now_ms;
            return 1;
        }
    }
    return 0;
}

static inline int sheng_fp_format_status(const ShengFpState *st, char *buf, size_t cap)
{
    if (!st || !buf || cap == 0) return -1;
    if (st->qsee_stage >= ShengFpQseeTaLoaded) {
        return snprintf(buf, cap,
                        "sensor=fpc1020 rail=%s(%umV) rst=%u irq=%u stage=%d powered=%u resets=%u irq_lvl=%u edges=%u err=%u qsee=%d ta=0x%x fw=%u qerr=%d qres=0x%x vrc=0x%x src=0x%x ver=%s bio=%u brc=0x%x key=%u",
                        SHENG_FP_SUPPLY_NAME, SHENG_FP_SUPPLY_MV, SHENG_FP_GPIO_RESET, SHENG_FP_GPIO_IRQ,
                        st->stage, st->powered, st->reset_count, st->irq_level, st->irq_edges, st->last_error,
                        st->qsee_stage, st->qsee_ta_obj, st->qsee_fw_bytes, st->qsee_err, st->qsee_res,
                        (uint32_t)st->ta_ver_rc, (uint32_t)st->ta_sensor_rc,
                        st->ta_ver[0] ? st->ta_ver : "-",
                        st->bio_state, (uint32_t)st->ta_bio_rc, st->auth_key_synced);
    }
    return snprintf(buf, cap,
                    "sensor=fpc1020 rail=%s(%umV) rst=%u irq=%u stage=%d powered=%u resets=%u irq_lvl=%u edges=%u err=%u qsee=%d ta=0x%x fw=%u qerr=%d qres=0x%x",
                    SHENG_FP_SUPPLY_NAME, SHENG_FP_SUPPLY_MV, SHENG_FP_GPIO_RESET, SHENG_FP_GPIO_IRQ,
                    st->stage, st->powered, st->reset_count, st->irq_level, st->irq_edges, st->last_error,
                    st->qsee_stage, st->qsee_ta_obj, st->qsee_fw_bytes, st->qsee_err, st->qsee_res);
}


static inline int unixnu_fp_valid_request(const UnixnuFpRequest *r)
{
    return r && r->operation >= UnixnuFpIdentify && r->operation <= UnixnuFpDelete &&
           r->timeout_ms && r->timeout_ms <= SHENG_FP_WAIT_IRQ_MAX_MS &&
           (r->operation == UnixnuFpDelete ? r->fid != 0 : r->fid == 0) &&
           r->blob_size <= UNIXNU_FP_MAX_BLOB &&
           (r->blob_size || r->operation == UnixnuFpEnroll || r->operation == UnixnuFpList);
}
#endif
