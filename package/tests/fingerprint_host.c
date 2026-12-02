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

    printf("fingerprint host tests: FPC1020 stock parameters, power/reset sequence, rollback, IRQ debounce, fpcsheng QSEE codec, and kern_ctl framing verified\n");
    return 0;
}
