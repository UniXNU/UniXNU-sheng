// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of the panel's power across sleep (ShengPanelPower.h, ShengDscPps.h): the MSM DSI DMA packets, the DSC picture parameter
// set sheng's panel takes, its init sequence, and the order of the rails and the reset.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ShengPanelPower.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

// dsi_host.c dsi_cmd_dma_add: header {data0/len lo, data1/len hi, vc << 6 | dt, last | long}, payload, 0xff up to a multiple of 4.
static void long_packet_layout(void)
{
    uint8_t out[16];
    const uint8_t cmd[7] = {0x3b, 0x03, 0x8c, 0x1a, 0x04, 0x04, 0x00};
    CHECK(sheng_dsi_pack_packet(0, SHENG_MIPI_DSI_DCS_LONG_WRITE, cmd, 7, 1, out, sizeof out) == 12);
    const uint8_t want[12] = {7, 0, 0x39, 0xc0, 0x3b, 0x03, 0x8c, 0x1a, 0x04, 0x04, 0x00, 0xff};
    CHECK(memcmp(out, want, 12) == 0);
    const uint8_t two[2] = {0x53, 0x24};
    CHECK(sheng_dsi_pack_packet(0, SHENG_MIPI_DSI_DCS_SHORT_WRITE_PARAM, two, 2, 1, out, sizeof out) == 4);
    CHECK(out[0] == 0x53 && out[1] == 0x24 && out[2] == 0x15 && out[3] == 0x80);
    const uint8_t one[1] = {0x11};
    CHECK(sheng_dsi_pack_packet(0, SHENG_MIPI_DSI_DCS_SHORT_WRITE, one, 1, 1, out, sizeof out) == 4);
    CHECK(out[0] == 0x11 && out[1] == 0 && out[2] == 0x05 && out[3] == 0x80);
    CHECK(sheng_dsi_pack_packet(0, SHENG_MIPI_DSI_DCS_LONG_WRITE, cmd, 7, 1, out, 8) == 0);   // too small
    CHECK(sheng_dsi_pack_packet(0, SHENG_MIPI_DSI_DCS_SHORT_WRITE, one, 3, 1, out, 16) == 0);  // a short packet has 2 bytes at most
    uint8_t pps[128] = {0}, big[136];
    CHECK(sheng_dsi_pack_packet(0, SHENG_MIPI_DSI_PPS, pps, 128, 1, big, sizeof big) == 132);
    CHECK(big[0] == 128 && big[1] == 0 && big[2] == 0x0a && big[3] == 0xc0);
    CHECK(sheng_dsi_data_type(1) == SHENG_MIPI_DSI_DCS_SHORT_WRITE);
    CHECK(sheng_dsi_data_type(2) == SHENG_MIPI_DSI_DCS_SHORT_WRITE_PARAM);
    CHECK(sheng_dsi_data_type(3) == SHENG_MIPI_DSI_DCS_LONG_WRITE);
}

static unsigned be16(const uint8_t *p) {return (unsigned)p[0] << 8 | p[1];}

// DSC 1.1 pre-SCR, 8 bpc, 8 bpp, 762 x 16 slices, 3048 x 2032 picture:
// - with first_line_bpg_offset=13 (matching the bootloader's DPU 9.0 DSC encoder left live across standby) for sheng_nt36532e_pps
//   and the panel's page-0x10 DSC registers 0x91 (16 B) and 0x92 (2 B);
// - with first_line_bpg_offset=12 (Linux drm_dsc_helper.c default when 0) still matching drm_dsc_compute_rc_parameters.
static void pps_fields(void)
{
    uint8_t p[128];
    memset(p, 0xa5, sizeof p);
    CHECK(sheng_nt36532e_pps(p) == 0);
    CHECK(p[0] == 0x11 && p[1] == 0 && p[2] == 0);
    CHECK(p[3] == 0x89);                       // line_buf_depth 9, bpc 8
    CHECK(p[4] == 0x30 && p[5] == 0x80);       // convert_rgb, block_pred; bpp 128 (8.0)
    CHECK(be16(p + 6) == 2032 && be16(p + 8) == 3048);
    CHECK(be16(p + 10) == 16 && be16(p + 12) == 762 && be16(p + 14) == 762);
    CHECK(p[16] == 0x02 && p[17] == 0x00);     // initial_xmit_delay 512
    CHECK(be16(p + 18) == 669);                // initial_dec_delay (0x029d) with first_line_bpg_offset=13
    CHECK(p[20] == 0 && p[21] == 32);          // initial_scale_value
    CHECK(be16(p + 22) == 433);                // scale_increment_interval (0x01b1)
    CHECK(p[24] == 0 && p[25] == 10);          // scale_decrement_interval (0x000a)
    CHECK(p[26] == 0 && p[27] == 13);          // first_line_bpg_offset (DSIDSCProfileID=4)
    CHECK(be16(p + 28) == 1775 && be16(p + 30) == 1154);   // nfl_bpg_offset 0x06ef, slice_bpg_offset 0x0482
    CHECK(be16(p + 32) == 6144 && be16(p + 34) == 4336);   // initial_offset, final_offset 0x10f0
    CHECK(p[36] == 3 && p[37] == 12);
    CHECK(be16(p + 38) == 8192 && p[40] == 6 && p[41] == 11 && p[42] == 11 && p[43] == 0x33);
    const uint8_t thresh[14] = {14, 28, 42, 56, 70, 84, 98, 105, 112, 119, 121, 123, 125, 126};
    CHECK(memcmp(p + 44, thresh, 14) == 0);
    const unsigned ranges[15] = {0x0102, 0x0100, 0x0940, 0x09be, 0x19fc, 0x19fa, 0x19f8, 0x1a38, 0x1a78, 0x1ab6, 0x2af6, 0x2b34,
                                 0x2b74, 0x3b74, 0x6bf4};
    for (unsigned i = 0; i < 15; ++i) CHECK(be16(p + 58 + 2 * i) == ranges[i]);
    for (unsigned i = 88; i < 128; ++i) CHECK(p[i] == 0);

    // Novatek page-0x10 DSC registers 0x91 (16 payload bytes) and 0x92 (2 payload bytes), derived from the same RC model.
    uint8_t r91[17], r92[3];
    CHECK(sheng_nt36532e_dsc_regs(r91, r92) == 0);
    const uint8_t want91[17] = {0x91, 0x89, 0x28, 0x00, 0x10, 0xd2, 0x00, 0x02, 0x9d,
                                0x01, 0xb1, 0x00, 0x0a, 0x06, 0xef, 0x04, 0x82};
    const uint8_t want92[3] = {0x92, 0x10, 0xf0};
    CHECK(memcmp(r91, want91, sizeof want91) == 0);
    CHECK(memcmp(r92, want92, sizeof want92) == 0);

    // Default first_line_bpg_offset (0 -> 12) keeps exact drm_dsc_helper.c parity.
    const ShengDscInput in12 = {1, 1, 8, 1, 0, 8u << 4, 3048, 2032, 762, 16};
    CHECK(sheng_dsc_pps(&in12, p) == 0);
    CHECK(p[27] == 12 && be16(p + 18) == 637 && be16(p + 22) == 454 && be16(p + 28) == 1639 && be16(p + 30) == 1154);

    // Out-of-range first_line_bpg_offset (> 15 cannot fit the 4-bit field of reg 0x91 byte 5) is rejected.
    const ShengDscInput bad = {1, 1, 8, 1, 16, 8u << 4, 3048, 2032, 762, 16};
    CHECK(sheng_dsc_nt36532e_regs(&bad, r91, r92) == -22);
}

// panel-novatek-nt36532e.c sheng_tianma_init_sequence: 88 commands, the PPS, then 3 more (the 120/60 Hz frame rate controls); the
// sleep-out and display-on stay with ShengDisplayStandby.cpp's wake.
static void init_sequence_matches_linux(void)
{
    CHECK(SHENG_NT36532E_PRE_PPS == 88 && SHENG_NT36532E_POST_PPS == 3);
    const ShengPanelCmd *pre = sheng_nt36532e_pre_pps, *post = sheng_nt36532e_post_pps;
    CHECK(pre[0].len == 2 && pre[0].bytes[0] == 0xff && pre[0].bytes[1] == 0x26);
    CHECK(pre[10].len == 2 && pre[10].bytes[0] == 0xd1 && pre[10].bytes[1] == 0x28);   // page 0x27 reg 0xd1 matches boot panel
    CHECK(pre[87].len == 2 && pre[87].bytes[0] == 0x90 && pre[87].bytes[1] == 0x03);   // DSC on, then 0x91/0x92 and PPS
    unsigned found3b = 0;
    for (unsigned i = 0; i < SHENG_NT36532E_PRE_PPS; ++i) {
        // every entry carries a parameter: no bare DCS command (sleep in/out, display on/off) hides in the table; 0x11 and 0x29 with
        // a parameter are registers of the manufacturer page 0x23
        CHECK(pre[i].len >= 2 && pre[i].len <= 7);
        if (pre[i].len == 7) {   // the one long write: 0x3b's porches (page 0x23 also has a register 0x3b)
            ++found3b;
            const uint8_t want[7] = {0x3b, 0x03, 0x8c, 0x1a, 0x04, 0x04, 0x00};
            CHECK(pre[i].len == 7 && memcmp(pre[i].bytes, want, 7) == 0);
        }
    }
    CHECK(found3b == 1);
    CHECK(post[0].bytes[0] == 0x9d && post[0].bytes[1] == 0x01);
    CHECK(post[1].bytes[0] == 0xb2 && post[1].bytes[1] == 0x91);
    CHECK(post[2].bytes[0] == 0xb3 && post[2].bytes[1] == 0x40);
}

static int index_of(const ShengPanelStep *s, unsigned n, unsigned what, unsigned level)
{
    for (unsigned i = 0; i < n; ++i) if (s[i].what == what && s[i].level == level) return (int)i;
    return -1;
}

// nt36532e_prepare/unprepare and the fixed regulators (sm8550-xiaomi-sheng.dts: AVDD GPIO 30, AVEE GPIO 31, 233 us ramp; reset GPIO 133
// active low; nt36532e_reset: asserted 10 ms, released 3 ms, asserted 3 ms, released 15 ms).
static void panel_power_order(void)
{
    ShengPanelStep s[16];
    const unsigned on = sheng_panel_power_plan(1, s, 16);
    CHECK(on == 12);
    CHECK(s[0].what == ShengPanelAvdd && s[0].level == 1);
    CHECK(index_of(s, on, ShengPanelAvee, 1) > 0);
    const int firstReset = index_of(s, on, ShengPanelReset, 0);
    CHECK(firstReset > index_of(s, on, ShengPanelAvee, 1));
    const unsigned pulse[4][2] = {{0, 10000}, {1, 3000}, {0, 3000}, {1, 15000}};
    for (unsigned k = 0; k < 4; ++k) {
        const ShengPanelStep *r = &s[firstReset + 2 * (int)k];
        CHECK(r->what == ShengPanelReset && r->level == pulse[k][0]);
        CHECK(r[1].what == ShengPanelDelayUs && r[1].us == pulse[k][1]);
    }
    for (unsigned i = 0; i + 1 < on; ++i) if (s[i].what == ShengPanelAvdd || s[i].what == ShengPanelAvee) CHECK(s[i + 1].what == ShengPanelDelayUs && s[i + 1].us >= 233);
    const unsigned off = sheng_panel_power_plan(0, s, 16);
    CHECK(off == 5);
    CHECK(s[0].what == ShengPanelReset && s[0].level == 0);
    CHECK(index_of(s, off, ShengPanelAvee, 0) < index_of(s, off, ShengPanelAvdd, 0));
    CHECK(s[off - 1].what == ShengPanelAvdd && s[off - 1].level == 0);
    CHECK(sheng_panel_power_plan(1, s, 10) == 0);
    CHECK(SHENG_PANEL_AVDD_GPIO == 30u && SHENG_PANEL_AVEE_GPIO == 31u && SHENG_PANEL_RESET_GPIO == 133u);
}

static void control_values(void)
{
    CHECK(sheng_panel_bias_valid(0) && sheng_panel_bias_valid(1) && sheng_panel_bias_valid(2));
    CHECK(!sheng_panel_bias_valid(3) && !sheng_panel_bias_valid(-1));
    CHECK(!sheng_panel_bias_cut(0, 1));
    CHECK(sheng_panel_bias_cut(1, 1) && !sheng_panel_bias_cut(1, 0));
    CHECK(sheng_panel_bias_cut(2, 0) && sheng_panel_bias_cut(2, 1));
    // a pin the boot loader did not make a GPIO output is left alone
    CHECK(sheng_panel_pin_is_output(1u << 9));
    CHECK(!sheng_panel_pin_is_output(0x3cu));
    CHECK(!sheng_panel_pin_is_output((1u << 9) | (1u << 2)));   // function 1: not a GPIO
}

static void power_init_state_machine(void)
{
    int st = ShengPanelStateReady;
    CHECK(sheng_panel_state_rails_on(st) && !sheng_panel_state_needs_init(st));
    // Platform sleep cuts rails -> Off (rails off, needs init).
    st = sheng_panel_state_after_off(st);
    CHECK(st == ShengPanelStateOff && !sheng_panel_state_rails_on(st) && sheng_panel_state_needs_init(st));
    // Wake init failure -> Uninited (rails stay on, still needs init, never treated as Ready).
    st = sheng_panel_state_after_on(-17);
    CHECK(st == ShengPanelStateUninited && sheng_panel_state_rails_on(st) && sheng_panel_state_needs_init(st));
    // A subsequent sleep can still cut rails from Uninited.
    CHECK(sheng_panel_state_after_off(st) == ShengPanelStateOff);
    // Retry succeeds -> Ready (rails on, init complete).
    st = sheng_panel_state_after_on(0);
    CHECK(st == ShengPanelStateReady && sheng_panel_state_rails_on(st) && !sheng_panel_state_needs_init(st));
    // Abort return code must be disjoint from setup errors (-1..-3) and packet-index failures (-1..-94).
    CHECK(SHENG_PANEL_ERR_ABORTED < -((int)SHENG_NT36532E_PRE_PPS + 3 + (int)SHENG_NT36532E_POST_PPS));
}

int main(void)
{
    long_packet_layout();
    pps_fields();
    init_sequence_matches_linux();
    panel_power_order();
    control_values();
    power_init_state_machine();
    printf("panel power host: %u checks PASS\n", checks);
    return 0;
}
