// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan/UBSan tests for package/ShengFingerprint.h (stock DTBO FPC1020 constants, bring-up, rollback, IRQ debounce).
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../ShengFingerprint.h"

struct MockHw {
    uint32_t rail_on;
    uint32_t rail_mv;
    uint32_t rst_high;
    uint32_t irq_level;
    uint32_t total_delay_ms;
    int fail_rail;
    int fail_reset_high;
};

static int mock_rail(void *ctx, uint32_t mv, uint32_t enable) {
    struct MockHw *m = (struct MockHw *)ctx;
    if (enable && m->fail_rail) return -5;
    m->rail_on = enable ? 1u : 0u;
    m->rail_mv = enable ? mv : 0u;
    return 0;
}
static int mock_reset(void *ctx, uint32_t high) {
    struct MockHw *m = (struct MockHw *)ctx;
    if (high && m->fail_reset_high) return -6;
    m->rst_high = high ? 1u : 0u;
    return 0;
}
static int mock_irq(void *ctx, uint32_t *level) {
    struct MockHw *m = (struct MockHw *)ctx;
    *level = m->irq_level;
    return 0;
}
static void mock_delay(void *ctx, uint32_t ms) {
    ((struct MockHw *)ctx)->total_delay_ms += ms;
}

int main(void) {
    /* Verify exact stock OS3.0.306.0.WNXCNXM dtbo.img entry 47 constants */
    assert(strcmp(SHENG_FP_SUPPLY_NAME, "ldob9") == 0);
    assert(SHENG_FP_SUPPLY_MV == 3300u);
    assert(SHENG_FP_GPIO_IRQ == 40u);
    assert(SHENG_FP_GPIO_RESET == 41u);

    /* Case 1: Clean power-on & reset sequence */
    struct MockHw hw = {0};
    ShengFpState st = {0};
    ShengFpIo io = {&hw, mock_rail, mock_reset, mock_irq, mock_delay};
    ShengFpStep up[8];
    unsigned n = sheng_fp_power_on_program(up);
    assert(n == 8);
    assert(sheng_fp_run(&io, &st, up, n) == 0);
    assert(st.stage == ShengFpStageReady);
    assert(st.powered == 1 && hw.rail_on == 1 && hw.rail_mv == 3300u);
    assert(hw.rst_high == 1 && st.reset_count == 1);
    assert(hw.total_delay_ms == SHENG_FP_POWER_SETTLE_MS + SHENG_FP_RESET_LOW_MS + SHENG_FP_RESET_HIGH_MS);

    /* Case 2: IRQ rising edge detection + 20 ms debounce */
    assert(sheng_fp_observe_irq(&st, 0, 100) == 0);
    assert(sheng_fp_observe_irq(&st, 1, 120) == 1);
    assert(st.irq_edges == 1 && st.irq_level == 1);
    assert(sheng_fp_observe_irq(&st, 1, 125) == 0); /* still high */
    assert(sheng_fp_observe_irq(&st, 0, 130) == 0);
    assert(sheng_fp_observe_irq(&st, 1, 135) == 0); /* within 20 ms debounce window */
    assert(sheng_fp_observe_irq(&st, 0, 138) == 0);
    assert(sheng_fp_observe_irq(&st, 1, 140) == 1); /* >= 20 ms since 120 */
    assert(st.irq_edges == 2);

    /* Case 3: Status formatting */
    char text[160];
    int len = sheng_fp_format_status(&st, text, sizeof(text));
    assert(len > 0 && strstr(text, "sensor=fpc1020") != NULL && strstr(text, "ldob9(3300mV)") != NULL);

    /* Case 4: Clean power-off */
    ShengFpStep down[3];
    assert(sheng_fp_run(&io, &st, down, sheng_fp_power_off_program(down)) == 0);
    assert(st.stage == ShengFpStageOff && st.powered == 0 && hw.rail_on == 0 && hw.rst_high == 0);

    /* Case 5: Mid-sequence failure safely rolls back rail & reset */
    memset(&hw, 0, sizeof(hw));
    memset(&st, 0, sizeof(st));
    hw.fail_reset_high = 1;
    assert(sheng_fp_run(&io, &st, up, n) == -6);
    assert(st.stage < 0 && st.powered == 0 && hw.rail_on == 0 && hw.rst_high == 0);

    /* Case 6: fpcsheng QSEE outer request + inner common_get_version / sensor_init codec */
    uint8_t qreq[SHENG_FP_QSEE_REQ_BYTES];
    sheng_fp_pack_qsee_req(qreq, SHENG_FP_TA_COMMON_VER_SIZE, 0x123456789abcdef0ULL);
    assert(sheng_fp_get_le32(qreq + 0) == SHENG_FP_TA_COMMON_VER_SIZE);
    assert(sheng_fp_get_le32(qreq + 4) == 0x9abcdef0u);
    assert(sheng_fp_get_le32(qreq + 8) == 0x12345678u);

    uint8_t cmdbuf[SHENG_FP_QSEE_CMD_BUF_BYTES];
    assert(sheng_fp_pack_ta_common_ver(cmdbuf, sizeof(cmdbuf)) == SHENG_FP_TA_COMMON_VER_SIZE);
    assert(sheng_fp_get_le32(cmdbuf + 0x00) == SHENG_FP_TA_TARGET_COMMON);
    assert(sheng_fp_get_le32(cmdbuf + 0x04) == SHENG_FP_TA_COMMON_GET_VER);
    assert(sheng_fp_get_le32(cmdbuf + 0x1c) == SHENG_FP_TA_COMMON_VER_MAX);

    const char *fake_ver = "FPC_TA_N81A_1.2.3";
    sheng_fp_put_le32(cmdbuf + 0x1c, (uint32_t)(strlen(fake_ver) + 1));
    memcpy(cmdbuf + 0x20, fake_ver, strlen(fake_ver) + 1);
    char parsed[48];
    assert(sheng_fp_parse_ta_common_ver(cmdbuf, sizeof(cmdbuf), parsed, sizeof(parsed)) == strlen(fake_ver));
    assert(strcmp(parsed, fake_ver) == 0);

    assert(sheng_fp_pack_ta_sensor_init(cmdbuf, sizeof(cmdbuf)) == SHENG_FP_TA_SENSOR_MIN_SIZE);
    assert(sheng_fp_get_le32(cmdbuf + 0x00) == SHENG_FP_TA_TARGET_SENSOR);
    assert(sheng_fp_get_le32(cmdbuf + 0x04) == SHENG_FP_TA_SENSOR_INIT);

    memset(&st, 0, sizeof(st));
    st.stage = ShengFpStageReady;
    st.qsee_stage = ShengFpQseeSensorInit;
    st.qsee_ta_obj = 4;
    st.qsee_fw_bytes = 2232408;
    st.ta_ver_rc = 0;
    st.ta_sensor_rc = 0;
    memcpy(st.ta_ver, fake_ver, strlen(fake_ver) + 1);
    char full_text[256];
    assert(sheng_fp_format_status(&st, full_text, sizeof(full_text)) > 0);
    assert(strstr(full_text, "qsee=7") != NULL && strstr(full_text, "vrc=0x0 src=0x0 ver=FPC_TA_N81A_1.2.3") != NULL);

    /* Case 7: org.unixnu.fingerprint kern_ctl framing and binary status struct */
    ShengFpCtlStatus ctl_st;
    sheng_fp_fill_ctl_status(&st, SHENG_FP_CTL_MAX_CMD_BYTES, &ctl_st);
    assert(ctl_st.version == SHENG_FP_CTL_VERSION);
    assert(ctl_st.stage == ShengFpStageReady && ctl_st.qsee_stage == ShengFpQseeSensorInit);
    assert(ctl_st.cmd_buf_bytes == SHENG_FP_CTL_MAX_CMD_BYTES);
    assert(strcmp(ctl_st.ta_ver, fake_ver) == 0);

    uint8_t req_hdr[SHENG_FP_CTL_REQ_HDR_BYTES];
    uint32_t parsed_len = 0;
    sheng_fp_put_le32(req_hdr, SHENG_FP_TA_BIO_MIN_SIZE);
    assert(sheng_fp_ctl_parse_req(req_hdr, SHENG_FP_CTL_REQ_HDR_BYTES + SHENG_FP_TA_BIO_MIN_SIZE,
                                  SHENG_FP_CTL_MAX_CMD_BYTES, &parsed_len) == 0);
    assert(parsed_len == SHENG_FP_TA_BIO_MIN_SIZE);
    /* Reject truncated, oversized, or length-mismatched frames */
    assert(sheng_fp_ctl_parse_req(req_hdr, SHENG_FP_CTL_REQ_HDR_BYTES + SHENG_FP_TA_BIO_MIN_SIZE - 1,
                                  SHENG_FP_CTL_MAX_CMD_BYTES, &parsed_len) == -1);
    sheng_fp_put_le32(req_hdr, 2u);
    assert(sheng_fp_ctl_parse_req(req_hdr, SHENG_FP_CTL_REQ_HDR_BYTES + 2u,
                                  SHENG_FP_CTL_MAX_CMD_BYTES, &parsed_len) == -1);
    sheng_fp_put_le32(req_hdr, SHENG_FP_CTL_MAX_CMD_BYTES + 1u);
    assert(sheng_fp_ctl_parse_req(req_hdr, SHENG_FP_CTL_REQ_HDR_BYTES + SHENG_FP_CTL_MAX_CMD_BYTES + 1u,
                                  SHENG_FP_CTL_MAX_CMD_BYTES, &parsed_len) == -1);
    assert(SHENG_FP_CTL_LOAD_KM == 3 && SHENG_FP_CTL_SELECT_TA == 4);

    uint8_t rsp_hdr[SHENG_FP_CTL_RSP_HDR_BYTES];
    sheng_fp_ctl_pack_rsp_hdr(rsp_hdr, -7, 0x80u);
    int32_t parsed_status = 0;
    assert(sheng_fp_ctl_parse_rsp_hdr(rsp_hdr, SHENG_FP_CTL_RSP_HDR_BYTES + 0x80u,
                                      &parsed_status, &parsed_len) == 0);
    assert(parsed_status == -7 && parsed_len == 0x80u);
    assert(sheng_fp_ctl_parse_rsp_hdr(rsp_hdr, SHENG_FP_CTL_RSP_HDR_BYTES + 0x7fu,
                                      &parsed_status, &parsed_len) == -1);

    /* Case 8: Kernel BIO_INIT single-shot guard (prevents 8-instance TA pool exhaustion) */
    assert(sheng_fp_pack_ta_bio_init(cmdbuf, sizeof(cmdbuf)) == SHENG_FP_TA_BIO_MIN_SIZE);
    assert(sheng_fp_is_bio_init_cmd(cmdbuf, SHENG_FP_TA_BIO_MIN_SIZE) == 1);
    assert(sheng_fp_is_bio_init_cmd(cmdbuf, 4u) == 0);
    assert(sheng_fp_pack_ta_sensor_deep_sleep(cmdbuf, sizeof(cmdbuf)) == SHENG_FP_TA_SENSOR_MIN_SIZE);
    assert(sheng_fp_is_bio_init_cmd(cmdbuf, SHENG_FP_TA_SENSOR_MIN_SIZE) == 0);

    ShengFpState bio_ok = {0};
    bio_ok.qsee_stage = ShengFpQseeSensorInit;
    int32_t cached_rc = -99;
    assert(sheng_fp_bio_guard_begin(&bio_ok, &cached_rc) == 1);
    assert(bio_ok.bio_state == ShengFpBioPending);
    /* Interrupted / concurrent call fails closed while pending */
    assert(sheng_fp_bio_guard_begin(&bio_ok, &cached_rc) == -1 && cached_rc == -1);
    sheng_fp_bio_guard_finish(&bio_ok, 0, 0);
    assert(bio_ok.bio_state == ShengFpBioReady && bio_ok.ta_bio_rc == 0 && bio_ok.qsee_stage == ShengFpQseeBioReady);
    /* Subsequent calls succeed idempotently without re-invoking TA */
    cached_rc = -99;
    assert(sheng_fp_bio_guard_begin(&bio_ok, &cached_rc) == 0 && cached_rc == 0);

    ShengFpState bio_fail = {0};
    assert(sheng_fp_bio_guard_begin(&bio_fail, &cached_rc) == 1);
    sheng_fp_bio_guard_finish(&bio_fail, 0, -243285912);
    assert(bio_fail.bio_state == ShengFpBioFailed && bio_fail.ta_bio_rc == -243285912);
    assert(sheng_fp_bio_guard_begin(&bio_fail, &cached_rc) == -1 && cached_rc == -243285912);

    /* Case 9: Kernel KeyMint -> fpcsheng HMAC auth token key codec & bounds */
    uint8_t km_req[SHENG_FP_KM_AUTH_KEY_REQ_SIZE];
    assert(sheng_fp_pack_km_get_auth_key(km_req, sizeof(km_req)) == SHENG_FP_KM_AUTH_KEY_REQ_SIZE);
    assert(sheng_fp_get_le32(km_req + 0) == SHENG_FP_KM_CMD_GET_AUTH_KEY);
    assert(sheng_fp_get_le32(km_req + 4) == SHENG_FP_KM_AUTH_TYPE_FP);

    uint8_t km_rsp[64];
    memset(km_rsp, 0, sizeof(km_rsp));
    sheng_fp_put_le32(km_rsp + 0, 0u);
    sheng_fp_put_le32(km_rsp + 4, 16u);
    sheng_fp_put_le32(km_rsp + 8, 32u);
    for (uint32_t i = 0; i < 32u; ++i) km_rsp[16u + i] = (uint8_t)(0xa0u + i);
    uint32_t key_off = 0, key_len = 0;
    assert(sheng_fp_parse_km_auth_key(km_rsp, sizeof(km_rsp), &key_off, &key_len) == 0);
    assert(key_off == 16u && key_len == 32u);
    /* Reject non-zero status, zero length, oversized length, or out-of-bounds offset */
    sheng_fp_put_le32(km_rsp + 0, (uint32_t)-1);
    assert(sheng_fp_parse_km_auth_key(km_rsp, sizeof(km_rsp), &key_off, &key_len) == -1);
    sheng_fp_put_le32(km_rsp + 0, 0u);
    sheng_fp_put_le32(km_rsp + 8, 0u);
    assert(sheng_fp_parse_km_auth_key(km_rsp, sizeof(km_rsp), &key_off, &key_len) == -1);
    sheng_fp_put_le32(km_rsp + 8, SHENG_FP_TA_HW_AUTH_KEY_MAX_BYTES + 1u);
    assert(sheng_fp_parse_km_auth_key(km_rsp, 512u, &key_off, &key_len) == -1);
    sheng_fp_put_le32(km_rsp + 8, 32u);
    sheng_fp_put_le32(km_rsp + 4, 48u);
    assert(sheng_fp_parse_km_auth_key(km_rsp, sizeof(km_rsp), &key_off, &key_len) == -1);

    assert(sheng_fp_pack_ta_set_auth_key(cmdbuf, sizeof(cmdbuf), km_rsp + 16u, 32u) == SHENG_FP_TA_HW_AUTH_KEY_CMD_SIZE);
    assert(sheng_fp_get_le32(cmdbuf + 0x00) == SHENG_FP_TA_TARGET_HW_AUTH);
    assert(sheng_fp_get_le32(cmdbuf + 0x04) == SHENG_FP_TA_HW_AUTH_SET_KEY);
    assert(sheng_fp_get_le32(cmdbuf + 0x14) == 32u);
    assert(memcmp(cmdbuf + 0x18, km_rsp + 16u, 32u) == 0);
    assert(SHENG_FP_CTL_SYNC_AUTH_KEY == 5 && SHENG_FP_CTL_WAIT_IRQ == 6 && SHENG_FP_CTL_DEEP_SLEEP == 7);

    bio_ok.stage = ShengFpStageReady;
    bio_ok.auth_key_synced = 1u;
    assert(sheng_fp_format_status(&bio_ok, full_text, sizeof(full_text)) > 0);
    assert(strstr(full_text, "qsee=8") != NULL && strstr(full_text, "bio=2 brc=0x0 key=1") != NULL);

    {
        ShengFpState provider = {0};
        UnixnuFpInfo info;
        provider.qsee_stage = ShengFpQseeFwMissing;
        sheng_fp_fill_info(&provider, 0, &info);
        assert(info.version == 1 && info.size == 32 && sizeof(ShengFpCtlStatus) == 112);
        assert(info.state == UNIXNU_FP_STATE_FW_MISSING);
        assert(info.capabilities & UNIXNU_FP_CAP_MANAGED_INIT);
        assert(info.capabilities & UNIXNU_FP_CAP_EDIT_CATALOG);
        provider.qsee_stage = -5;
        sheng_fp_fill_info(&provider, 0, &info);
        assert(info.state == UNIXNU_FP_STATE_FW_REJECTED);
        provider.qsee_stage = -4;
        sheng_fp_fill_info(&provider, 0, &info);
        assert(info.state == UNIXNU_FP_STATE_DEVICE_ERROR);
        provider.qsee_stage = ShengFpQseeSensorInit;
        provider.key_error = 2;
        sheng_fp_bio_guard_finish(&provider, 0, -7);
        sheng_fp_fill_info(&provider, 1, &info);
        assert(info.init_state == UnixnuFpFailed && info.init_error == -7);
        assert(info.key_error == 2 && info.state == UNIXNU_FP_STATE_SLEEPING);
        provider.bio_state = ShengFpBioReady;
        provider.auth_key_synced = provider.powered = 1;
        provider.key_error = 0;
        sheng_fp_fill_info(&provider, 0, &info);
        assert(info.init_state == UnixnuFpReady && !info.init_error && !info.key_error);
        assert(info.state == (UNIXNU_FP_STATE_POWERED | UNIXNU_FP_STATE_KEY_READY));
    }
    {
        UnixnuFpRequest request = {UnixnuFpIdentify, 10000, 0, 0};
        assert(!unixnu_fp_valid_request(&request));
        request.blob_size = UNIXNU_FP_MAX_BLOB;
        assert(unixnu_fp_valid_request(&request));
        ++request.blob_size;
        assert(!unixnu_fp_valid_request(&request));
        request.blob_size = 8;
        request.operation = UnixnuFpDelete;
        assert(!unixnu_fp_valid_request(&request));
        request.fid = 7;
        assert(unixnu_fp_valid_request(&request));
        request.timeout_ms = 30001;
        assert(!unixnu_fp_valid_request(&request));
        assert(sizeof(UnixnuFpEvent) == 84 && sizeof(UnixnuFpChunk) == 4072);
    }
    printf("fingerprint host tests: FPC1020 stock parameters, power/reset sequence, rollback, IRQ debounce, fpcsheng QSEE codec, kernel BIO_INIT guard, KeyMint auth key sync, and kern_ctl framing verified\n");
    return 0;
}
