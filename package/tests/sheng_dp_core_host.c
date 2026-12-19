// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for ShengDpCore.h (C11 & C++17 ASan/UBSan).
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../ShengDpCore.h"

static int gChecks = 0;
#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        exit(1); \
    } \
    ++gChecks; \
} while (0)

static void finalize_edid_checksum(uint8_t blk[128])
{
    uint8_t sum = 0;
    for (unsigned i = 0; i < 127u; ++i) sum = (uint8_t)(sum + blk[i]);
    blk[127] = (uint8_t)(0u - sum);
}

static void encode_dtd(uint8_t d[18], uint32_t pclk_khz,
                       uint16_t hact, uint16_t hblk, uint16_t hfp, uint16_t hsw,
                       uint16_t vact, uint16_t vblk, uint16_t vfp, uint16_t vsw,
                       int hneg, int vneg, int interlaced)
{
    memset(d, 0, 18);
    const uint16_t p10 = (uint16_t)(pclk_khz / 10u);
    d[0] = (uint8_t)(p10 & 0xffu);
    d[1] = (uint8_t)(p10 >> 8);
    d[2] = (uint8_t)(hact & 0xffu);
    d[3] = (uint8_t)(hblk & 0xffu);
    d[4] = (uint8_t)(((hact >> 8) & 0x0fu) << 4 | ((hblk >> 8) & 0x0fu));
    d[5] = (uint8_t)(vact & 0xffu);
    d[6] = (uint8_t)(vblk & 0xffu);
    d[7] = (uint8_t)(((vact >> 8) & 0x0fu) << 4 | ((vblk >> 8) & 0x0fu));
    d[8] = (uint8_t)(hfp & 0xffu);
    d[9] = (uint8_t)(hsw & 0xffu);
    d[10] = (uint8_t)(((vfp & 0x0fu) << 4) | (vsw & 0x0fu));
    d[11] = (uint8_t)((((hfp >> 8) & 0x03u) << 6) | (((hsw >> 8) & 0x03u) << 4) |
                      (((vfp >> 4) & 0x03u) << 2) | ((vsw >> 4) & 0x03u));
    d[17] = (uint8_t)(0x18u | (hneg ? 0u : 0x02u) | (vneg ? 0u : 0x04u) | (interlaced ? 0x80u : 0u));
}

static void test_altmode_wire(void)
{
    uint8_t req[SHENG_DP_ALTMODE_REQ_BYTES];
    CHECK(sheng_dp_altmode_encode_pan_en(req) == 24u);
    CHECK(sheng_dp_le32(req + 0) == 32780u);
    CHECK(sheng_dp_le32(req + 4) == 1u);
    CHECK(sheng_dp_le32(req + 8) == 0x15u);
    CHECK(sheng_dp_le32(req + 12) == 0x10u);
    CHECK(sheng_dp_le32(req + 16) == 0u);
    CHECK(sheng_dp_le32(req + 20) == 0u);

    CHECK(sheng_dp_altmode_encode_pan_ack(req, 2u) == 24u);
    CHECK(sheng_dp_le32(req + 12) == 0x11u);
    CHECK(sheng_dp_le32(req + 16) == 2u);

    // Wrong owner ignored
    struct ShengDpAltmodeEvent ev;
    uint8_t bad[32];
    memset(bad, 0, sizeof(bad));
    sheng_dp_put32(bad, 32779u);
    CHECK(sheng_dp_altmode_decode(bad, sizeof(bad), &ev) == SHENG_DP_ALT_IGNORED);
    CHECK(sheng_dp_altmode_decode(bad, 8u, &ev) == SHENG_DP_ALT_IGNORED);

    // WRITE_REQ ack
    uint8_t ack[16];
    memset(ack, 0, sizeof(ack));
    sheng_dp_put32(ack + 0, 32780u);
    sheng_dp_put32(ack + 4, 1u);
    sheng_dp_put32(ack + 8, 0x15u);
    CHECK(sheng_dp_altmode_decode(ack, sizeof(ack), &ev) == SHENG_DP_ALT_ACK);

    // SM8550 32-byte USBC_NOTIFY_IND: 4-lane DP Pin C, CC2 reverse, HPD=1, IRQ=0
    uint8_t msg[32];
    memset(msg, 0, sizeof(msg));
    sheng_dp_put32(msg + 0, 32780u);
    sheng_dp_put32(msg + 4, 2u);
    sheng_dp_put32(msg + 8, ((uint32_t)0xff01u << 16) | 0x16u);
    msg[12] = 0u;  // port 0
    msg[13] = 1u;  // reverse (CC2)
    msg[14] = SHENG_DP_MUX_DP4LN;
    msg[16] = 0x12u; msg[17] = 0x34u;
    msg[18] = 0x01u; msg[19] = 0xffu;
    msg[20] = (uint8_t)(SHENG_DP_PIN_C | (1u << 6));
    CHECK(sheng_dp_altmode_decode(msg, sizeof(msg), &ev) == SHENG_DP_ALT_NOTIFY);
    CHECK(ev.svid == 0xff01u);
    CHECK(ev.vid == 0x3412u);
    CHECK(ev.port_idx == 0u);
    CHECK(ev.orientation == SHENG_DP_ORI_REVERSE);
    CHECK(ev.mux_ctrl == SHENG_DP_MUX_DP4LN);
    CHECK(ev.pin_assign == SHENG_DP_PIN_C);
    CHECK(ev.hpd_state == 1u);
    CHECK(ev.hpd_irq == 0u);
    int four_lane = -1, rev = -1;
    CHECK(sheng_dp_altmode_is_dp_active(&ev, &four_lane, &rev) == 1);
    CHECK(four_lane == 1 && rev == 1);

    // 2-lane DP + USB3 dock (Pin D), CC1 normal, HPD=1 + IRQ=1, svid only in body
    sheng_dp_put32(msg + 8, 0x16u);
    msg[13] = 0u;
    msg[14] = SHENG_DP_MUX_USB3_DP;
    msg[20] = (uint8_t)(SHENG_DP_PIN_D | (1u << 6) | (1u << 7));
    CHECK(sheng_dp_altmode_decode(msg, sizeof(msg), &ev) == SHENG_DP_ALT_NOTIFY);
    CHECK(ev.svid == 0xff01u);
    CHECK(ev.hpd_irq == 1u);
    CHECK(sheng_dp_altmode_is_dp_active(&ev, &four_lane, &rev) == 1);
    CHECK(four_lane == 0 && rev == 0);

    // Disconnect (SVID=DP, MUX=NO_CONN)
    msg[14] = SHENG_DP_MUX_NO_CONN;
    msg[20] = 0u;
    CHECK(sheng_dp_altmode_decode(msg, sizeof(msg), &ev) == SHENG_DP_ALT_NOTIFY);
    CHECK(sheng_dp_altmode_is_dp_active(&ev, &four_lane, &rev) == 0);

    // Truncated USBC_NOTIFY_IND rejected
    CHECK(sheng_dp_altmode_decode(msg, 20u, &ev) == SHENG_DP_ALT_IGNORED);

    // Legacy SC8180X notify fallback
    uint8_t leg[24];
    memset(leg, 0, sizeof(leg));
    sheng_dp_put32(leg + 0, 32780u);
    sheng_dp_put32(leg + 4, 2u);
    sheng_dp_put32(leg + 8, 0x13u);
    sheng_dp_put32(leg + 12, (0u) | (1u << 8) | (2u << 16) | ((uint32_t)SHENG_DP_PIN_E << 24) | (1u << 30));
    CHECK(sheng_dp_altmode_decode(leg, sizeof(leg), &ev) == SHENG_DP_ALT_NOTIFY);
    CHECK(ev.is_legacy == 1u && ev.svid == 0xff01u && ev.orientation == 1u && ev.hpd_state == 1u);
    CHECK(sheng_dp_altmode_is_dp_active(&ev, &four_lane, &rev) == 1 && four_lane == 1 && rev == 1);
}

static void test_mux_planners(void)
{
    struct ShengDpFsaPlan fsa;
    // Initial USB-only -> DP normal
    sheng_dp_plan_fsa4480(1, 0, 0x98u, &fsa);
    CHECK(fsa.need_pre_disable == 0u);
    CHECK(fsa.sel == 0x18u);
    CHECK(fsa.enable == 0xf8u);
    CHECK(fsa.need_post_delay == 1u);

    // DP normal -> DP reverse must pre-disable SBU first
    sheng_dp_plan_fsa4480(1, 1, 0xf8u, &fsa);
    CHECK(fsa.need_pre_disable == 1u);
    CHECK(fsa.pre_enable == 0x98u);
    CHECK(fsa.sel == 0x78u);
    CHECK(fsa.enable == 0xf8u);
    CHECK(fsa.need_post_delay == 1u);

    // DP -> USB-only disables SBU cleanly
    sheng_dp_plan_fsa4480(0, 0, 0xf8u, &fsa);
    CHECK(fsa.need_pre_disable == 1u);
    CHECK(fsa.pre_enable == 0x98u);
    CHECK(fsa.sel == 0x18u);
    CHECK(fsa.enable == 0x98u);
    CHECK(fsa.need_post_delay == 0u);

    // PS5169 all 4 modes x 2 orientations
    struct ShengDpRegWrite w[3];
    CHECK(sheng_dp_plan_ps5169(SHENG_PS5169_SAFE, 0, w) == 3u);
    CHECK(w[0].reg == 0x40u && w[0].val == 0x80u && w[1].val == 0x02u && w[2].val == 0x00u);
    CHECK(sheng_dp_plan_ps5169(SHENG_PS5169_USB, 0, w) == 1u && w[0].val == 0xc0u);
    CHECK(sheng_dp_plan_ps5169(SHENG_PS5169_USB, 1, w) == 1u && w[0].val == 0xd0u);
    CHECK(sheng_dp_plan_ps5169(SHENG_PS5169_DP4, 0, w) == 3u && w[0].val == 0xa0u && w[1].val == 0x00u && w[2].val == 0x04u);
    CHECK(sheng_dp_plan_ps5169(SHENG_PS5169_DP4, 1, w) == 3u && w[0].val == 0xb0u);
    CHECK(sheng_dp_plan_ps5169(SHENG_PS5169_USB_DP2, 0, w) == 3u && w[0].val == 0xe0u && w[2].val == 0x04u);
    CHECK(sheng_dp_plan_ps5169(SHENG_PS5169_USB_DP2, 1, w) == 3u && w[0].val == 0xf0u);
}

static void test_dpcd_and_edid(void)
{
    uint8_t dpcd[16];
    memset(dpcd, 0, sizeof(dpcd));
    dpcd[0] = 0x14u; // DP 1.4
    dpcd[1] = 0x1eu; // HBR3 8.1 Gbps
    dpcd[2] = 0xc4u; // enhanced + TPS3 + 4 lanes
    dpcd[3] = 0x81u; // TPS4 + downspread
    dpcd[5] = 0x01u; // DWN_STRM_PORT_PRESENT (branch/adapter)
    struct ShengDpDpcdCaps caps;
    CHECK(sheng_dp_dpcd_parse(dpcd, &caps) == 1);
    CHECK(caps.rev == 0x14u && caps.max_link_rate_khz == 810000u && caps.max_lanes == 4u);
    CHECK(caps.enhanced_frame == 1u && caps.tps3_supported == 1u && caps.tps4_supported == 1u && caps.downspread == 1u);
    CHECK(caps.downstream_present == 1u);

    // Unpowered / idle C-to-DP adapter sink readiness gate
    CHECK(sheng_dp_sink_ready_for_display(3u, 1u, 0u, 1u, 0u, 0u, 0) == 0); // dp=3, dpcd=1, edid=0 -> reject
    CHECK(sheng_dp_sink_ready_for_display(3u, 1u, 1u, 0u, 1u, 4u, 0) == 0); // branch with sink_count=0 -> reject
    CHECK(sheng_dp_sink_ready_for_display(3u, 1u, 0u, 1u, 1u, 4u, 0) == 1); // powered monitor with EDID -> accept
    CHECK(sheng_dp_sink_ready_for_display(3u, 1u, 1u, 1u, 1u, 4u, 0) == 1); // branch with sink_count=1 + EDID -> accept
    CHECK(sheng_dp_sink_ready_for_display(3u, 1u, 0u, 0u, 0u, 0u, 1) == 1); // explicit force_probe -> accept
    CHECK(sheng_dp_sink_ready_for_display(2u, 1u, 1u, 0u, 0u, 0u, 0) == 0); // dp=2 idle branch -> reject
    CHECK(sheng_dp_sink_ready_for_display(2u, 1u, 0u, 1u, 0u, 0u, 0) == 1); // dp=2 TPG with sink=1 -> accept
    CHECK(sheng_dp_sink_ready_for_display(3u, 0u, 0u, 1u, 1u, 4u, 1) == 0); // dpcd=0 always rejected

    // Invalid DPCD (0 lanes or 0 rate)
    dpcd[2] = 0x80u;
    CHECK(sheng_dp_dpcd_parse(dpcd, &caps) == 0);
    dpcd[2] = 0x82u; dpcd[1] = 0x00u;
    CHECK(sheng_dp_dpcd_parse(dpcd, &caps) == 0);

    // Build synthetic 256-byte EDID (Base + CEA-861 extension)
    uint8_t edid[256];
    memset(edid, 0, sizeof(edid));
    static const uint8_t kMagic[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
    memcpy(edid, kMagic, 8);
    // Mfg "DEL" -> D=4, E=5, L=12 => (4<<10)|(5<<5)|12 = 0x10ac
    edid[8] = 0x10u; edid[9] = 0xacu;
    edid[10] = 0x56u; edid[11] = 0x41u; // prod 0x4156
    edid[21] = 60u; edid[22] = 34u;     // 60 x 34 cm
    // DTD 0: 3840x2160@60 (533250 kHz, hb=160, hfp=48, hsw=32, vb=62, vfp=3, vsw=5)
    encode_dtd(edid + 54, 533250u, 3840, 160, 48, 32, 2160, 62, 3, 5, 0, 1, 0);
    // DTD 1: interlaced 1920x1080 (must be skipped)
    encode_dtd(edid + 72, 74250u, 1920, 280, 88, 44, 540, 22, 2, 5, 0, 0, 1);
    // Descriptor 2: Monitor name "DELL U2723QE\n"
    edid[90] = 0; edid[91] = 0; edid[92] = 0; edid[93] = 0xfcu; edid[94] = 0;
    memcpy(edid + 95, "DELL U2723QE\n", 13);
    edid[126] = 1u; // 1 extension block
    finalize_edid_checksum(edid);

    // CEA-861 block 1
    uint8_t *cea = edid + 128;
    cea[0] = 0x02u; cea[1] = 0x03u;
    cea[2] = 8u;    // DTD offset = 8 (4 bytes header + 4 bytes audio data block)
    cea[3] = 0x40u; // basic audio
    cea[4] = (1u << 5) | 3u; // Audio Data Block, len=3
    cea[5] = (1u << 3) | 7u; // LPCM, 8 channels
    cea[6] = 0x07u;          // 32/44.1/48 kHz
    cea[7] = 0x07u;
    // Extra DTD in CEA: 2560x1440@60 (241500 kHz, hb=160, vb=41)
    encode_dtd(cea + 8, 241500u, 2560, 160, 48, 32, 1440, 41, 3, 5, 0, 1, 0);
    // Extra duplicate 3840x2160@60 (must deduplicate and keep preferred=1)
    encode_dtd(cea + 26, 533250u, 3840, 160, 48, 32, 2160, 62, 3, 5, 0, 1, 0);
    finalize_edid_checksum(cea);

    struct ShengDpEdidInfo info;
    CHECK(sheng_dp_edid_parse(edid, sizeof(edid), &info) == 1);
    CHECK(info.valid == 1u);
    CHECK(strcmp(info.mfg, "DEL") == 0);
    CHECK(info.product_id == 0x4156u);
    CHECK(info.width_cm == 60u && info.height_cm == 34u);
    CHECK(strcmp(info.name, "DELL U2723QE") == 0);
    CHECK(info.audio_supported == 1u && info.audio_max_ch == 8u && info.audio_lpcm_48k == 1u);
    CHECK(info.mode_count == 2u);
    CHECK(info.modes[0].h_active == 3840u && info.modes[0].v_active == 2160u && info.modes[0].refresh_hz == 60u && info.modes[0].preferred == 1u);
    CHECK(info.modes[1].h_active == 2560u && info.modes[1].v_active == 1440u && info.modes[1].refresh_hz == 60u && info.modes[1].preferred == 0u);

    // Corrupt base checksum rejected
    edid[127] ^= 1u;
    CHECK(sheng_dp_edid_parse(edid, sizeof(edid), &info) == 0);
    CHECK(info.valid == 0u);
    edid[127] ^= 1u;

    // Valid base block with 0 DTDs falls back to 1080p60
    memset(edid + 54, 0, 72);
    edid[126] = 0u;
    finalize_edid_checksum(edid);
    CHECK(sheng_dp_edid_parse(edid, 128u, &info) == 1);
    CHECK(info.mode_count == 1u && info.modes[0].h_active == 1920u && info.modes[0].v_active == 1080u && info.modes[0].refresh_hz == 60u);

    // Formatter truncation safety
    struct ShengDpStatusSnapshot snap;
    memset(&snap, 0, sizeof(snap));
    snap.enabled = 1u; snap.dp_level = 2u; snap.stage = 6u; snap.alt_valid = 1u; snap.dp_active = 1u;
    snap.four_lane = 1u; snap.hpd_state = 1u; snap.svid = 0xff01u;
    snap.trained = 1u; snap.cr_ok = 1u; snap.eq_ok = 1u; snap.link_rate_khz = 540000u; snap.link_lanes = 4u;
    snap.lane_map = SHENG_DP_LANE_MAP_STRAIGHT; snap.tpg_enabled = 1u; snap.mainlink_ready = 1u;
    snap.edid = info;
    snap.edid_bytes = 128u;
    snap.dpu_active = 1u;
    snap.ext_underruns = 7u;
    char full[1024];
    const size_t n = sheng_dp_format_status(full, sizeof(full), &snap);
    CHECK(n > 0u && n < sizeof(full));
    CHECK(strstr(full, "mode[0] 1920x1080@60") != NULL);
    CHECK(strstr(full, "link trained=1") != NULL);
    CHECK(strstr(full, "ur=7") != NULL);
    char tiny[24];
    const size_t nt = sheng_dp_format_status(tiny, sizeof(tiny), &snap);
    CHECK(nt < sizeof(tiny) && tiny[sizeof(tiny) - 1] == '\0');
}

static void test_phase2_link_math_and_training(void)
{
    // Verify SM8550 QMP DP PHY v6/v4 offsets against mainline Linux headers
    CHECK(SHENG_QMP_DP_PHY_PD_CTL == 0x018u);
    CHECK(SHENG_QMP_DP_PHY_MODE == 0x01cu);
    CHECK(SHENG_QMP_DP_PHY_AUX_INT_MASK == 0x054u);
    CHECK(SHENG_QMP_DP_PHY_AUX_INT_CLR == 0x058u);
    CHECK(SHENG_QMP_DP_PHY_VCO_DIV == 0x070u);
    CHECK(SHENG_QMP_DP_PHY_AUX_INT_STAT == 0x0e0u);
    CHECK(SHENG_QMP_DP_PHY_STATUS == 0x0e4u);

    // Rational M/N approximation for DISPCC PIXEL0_RCG (widebus pclk/2 over 1350000 kHz VCO_DIV)
    uint32_t m = 0, n = 0;
    sheng_dp_rational_approx(74250u, 1350000u, 0xffffu, 0xffffu, &m, &n);
    CHECK(m == 11u && n == 200u); // exact 74250 / 1350000 = 11 / 200!
    sheng_dp_rational_approx(266625u, 1350000u, 0xffffu, 0xffffu, &m, &n);
    CHECK(n > 0u && m <= n);
    const uint64_t approx_khz = (1350000ULL * m) / n;
    CHECK(approx_khz >= 266620ULL && approx_khz <= 266630ULL);

    // Link rate chooser
    struct ShengDpTiming fhd = {148500u, 1920, 280, 88, 44, 1080, 45, 4, 5, 60, 0, 0, 1};
    struct ShengDpTiming qhd = {241500u, 2560, 160, 48, 32, 1440, 41, 3, 5, 60, 0, 1, 1};
    struct ShengDpTiming uhd = {533250u, 3840, 160, 48, 32, 2160, 62, 3, 5, 60, 0, 1, 1};
    CHECK(sheng_dp_choose_link_rate(&fhd, 4u, 810000u) == 162000u);
    CHECK(sheng_dp_choose_link_rate(&fhd, 2u, 810000u) == 270000u);
    CHECK(sheng_dp_choose_link_rate(&qhd, 4u, 810000u) == 270000u);
    CHECK(sheng_dp_choose_link_rate(&uhd, 4u, 810000u) == 540000u);
    CHECK(sheng_dp_choose_link_rate(&uhd, 2u, 810000u) == 810000u);

    // Best mode picker under 2-lane HBR2 budget (540000*2/3.15 = 342857 kHz -> picks QHD, skips 4K60)
    struct ShengDpEdidInfo ed;
    memset(&ed, 0, sizeof(ed));
    ed.valid = 1u;
    ed.mode_count = 3u;
    ed.modes[0] = uhd;
    ed.modes[1] = qhd; ed.modes[1].preferred = 0u;
    ed.modes[2] = fhd; ed.modes[2].preferred = 0u;
    struct ShengDpTiming picked;
    CHECK(sheng_dp_pick_best_mode(&ed, 2u, 540000u, &picked) == 1);
    CHECK(picked.h_active == 2560u && picked.v_active == 1440u);
    CHECK(sheng_dp_pick_best_mode(&ed, 4u, 540000u, &picked) == 1);
    CHECK(picked.h_active == 3840u && picked.v_active == 2160u);

    // Exact Linux mainline _dp_ctrl_calc_tu math across 1080p60, 1440p60/120/144, 4K60:
    // strictly enforces non-negative TU error (prevents DP TX FIFO overflow / vertical stripe).
    struct ShengDpTiming qhd60_sky = {241700u, 2560, 160, 48, 32, 1440, 41, 3, 5, 60, 0, 1, 1};
    struct ShengDpTiming qhd120    = {497750u, 2560, 160, 48, 32, 1440, 85, 3, 5, 120, 0, 1, 0};
    struct ShengDpTiming qhd144    = {590970u, 2560, 120, 40, 32, 1440, 91, 3, 5, 144, 0, 1, 0};
    struct TuCase { const struct ShengDpTiming *m; uint32_t rate; uint8_t lanes; uint32_t exp_tu; uint32_t exp_vb; uint32_t exp_ds; };
    const struct TuCase cases[] = {
        {&fhd,       162000u, 4u, 32u, 22u, 15u},
        {&fhd,       270000u, 2u, 40u, 33u, 15u},
        {&qhd60_sky, 540000u, 4u, 34u, 12u, 44u},
        {&qhd60_sky, 270000u, 4u, 34u, 23u, 21u},
        {&qhd120,    540000u, 4u, 37u, 26u, 25u},
        {&qhd144,    540000u, 4u, 32u, 27u, 15u},
        {&uhd,       540000u, 4u, 36u, 27u, 18u},
    };
    struct ShengDpTuParams tu;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        CHECK(sheng_dp_calc_tu(cases[i].m, cases[i].rate, cases[i].lanes, &tu) == 1);
        CHECK(tu.tu_size == cases[i].exp_tu);
        CHECK(tu.valid_upper == cases[i].exp_vb);
        CHECK(tu.delay_start == cases[i].exp_ds);
        CHECK(tu.nvid == 0x8000u);
        const uint64_t r_num = (uint64_t)cases[i].m->pixel_clock_khz * 3ULL;
        const uint64_t r_den = (uint64_t)cases[i].rate * cases[i].lanes;
        if (tu.valid_boundary2 & 1u) {
            const uint32_t vb_low = (tu.valid_boundary2 >> 1) & 0x7fu;
            const uint32_t u_cnt  = (tu.valid_boundary2 >> 16) & 0x0fu;
            const uint32_t l_cnt  = (tu.valid_boundary2 >> 20) & 0x0fu;
            CHECK(u_cnt >= 1u && l_cnt >= 1u);
            CHECK(vb_low + 1u == tu.valid_upper);
            const uint64_t avg_num = (uint64_t)tu.valid_upper * u_cnt + (uint64_t)vb_low * l_cnt;
            const uint64_t avg_den = (uint64_t)(u_cnt + l_cnt);
            CHECK(avg_num * r_den >= r_num * tu.tu_size * avg_den);
        } else {
            CHECK((uint64_t)tu.valid_upper * r_den >= r_num * tu.tu_size);
        }
    }
    CHECK(sheng_dp_calc_tu(&fhd, 270000u, 2u, &tu) == 1 && tu.mvid == 18022u);
    CHECK(sheng_dp_calc_tu(&uhd, 162000u, 2u, &tu) == 0);  // oversubscribed must fail

    // CR / EQ / swing-pre adjustment
    uint8_t st[6] = {0x11u, 0x11u, 0x00u, 0x00u, 0x21u, 0x39u};
    CHECK(sheng_dp_check_cr(st, 4u) == 1);
    CHECK(sheng_dp_check_eq(st, 4u) == 0);
    uint8_t v = 0, p = 0;
    // lane0 req=1(v=1,p=0), lane1 req=2(v=2,p=0), lane2 req=9(v=1,p=2), lane3 req=3(v=3,p=0) -> max_v=3, max_p=2 -> clamped v=3,p=0
    sheng_dp_adjust_levels(st, 4u, &v, &p);
    CHECK(v == 3u && p == 0u);
    // 2 lanes: lane0(v=1,p=0), lane1(v=2,p=0) -> v=2,p=0
    sheng_dp_adjust_levels(st, 2u, &v, &p);
    CHECK(v == 2u && p == 0u);
    st[0] = 0x77u; st[1] = 0x77u; st[2] = 0x01u;
    CHECK(sheng_dp_check_eq(st, 4u) == 1);
}

static void test_phase3_dpu_pipeline_plan(void)
{
    // Verify SM8550 DPU 9.0 catalog offsets (MDSS 0x0ae00000 + MDP 0x1000 + catalog)
    CHECK(SHENG_DPU_VIG0 == 0x05000u);
    CHECK(SHENG_DPU_CTL1 == 0x17000u);
    CHECK(SHENG_DPU_DMA4 == 0x2d000u);
    CHECK(SHENG_DPU_DMA5 == 0x2f000u);
    CHECK(SHENG_DPU_INTF0 == 0x35000u);
    CHECK(SHENG_DPU_LM4 == 0x49000u);
    CHECK(SHENG_DPU_LM5 == 0x4a000u);
    CHECK(SHENG_DPU_MERGE3D2 == 0x51000u);
    CHECK(SHENG_DPU_PP4 == 0x6e000u);
    CHECK(SHENG_DPU_PP5 == 0x6f000u);

    // CEA-861 1080p60 single-LM widebus with Linux DP bottom-right porch shift:
    // h_bp_raw=148, h_fp_raw=88 -> h_bp=(148+88)>>1=118, h_sw=22, h_act=960 -> h_tot=1100=0x44c, h_start=140=0x8c, h_end=1099=0x44b
    struct ShengDpTiming fhd = {148500u, 1920, 280, 88, 44, 1080, 45, 4, 5, 60, 0, 0, 1};
    struct ShengDpDpuPlan plan;
    CHECK(sheng_dp_dpu_plan_mode(&fhd, &plan) == 1);
    CHECK(plan.dual_lm == 0u && plan.slice_left == 1920u && plan.slice_right == 0u);
    CHECK(plan.h_total_wide == 1100u && plan.v_total == 1125u);
    CHECK(plan.hsync_ctl == 0x044c0016u);
    CHECK(plan.disp_hctl == 0x044b008cu);
    CHECK(plan.vsync_per_f0 == 1125u * 1100u);
    CHECK(plan.vsync_pw_f0 == 5u * 1100u);
    CHECK(plan.fetch_pipe_active == (1u << 4)); // DMA4 only, never touches DMA0..3 (bits 0..3)
    CHECK((plan.fetch_pipe_active & 0x0fu) == 0u);
    CHECK(plan.merge_3d_active == 0u);
    CHECK((plan.ctl_flush_start & SHENG_DPU_FLUSH_DMA4) != 0u);
    CHECK((plan.ctl_flush_start & SHENG_DPU_FLUSH_DMA5) == 0u);
    CHECK((plan.ctl_flush_flip & (SHENG_DPU_FLUSH_INTF | SHENG_DPU_FLUSH_PERIPH)) == 0u);

    // 2560x1440@60 (<= 300 MHz) stays single-LM; 2560x1440@120/144 (> 300 MHz) switches to dual-LM
    struct ShengDpTiming qhd = {241500u, 2560, 160, 48, 32, 1440, 41, 3, 5, 60, 0, 1, 1};
    CHECK(sheng_dp_dpu_plan_mode(&qhd, &plan) == 1);
    CHECK(plan.dual_lm == 0u && plan.slice_left == 2560u && plan.pol_ctl == 2u);
    struct ShengDpTiming qhd120 = {497750u, 2560, 160, 48, 32, 1440, 85, 3, 5, 120, 0, 1, 0};
    CHECK(sheng_dp_dpu_plan_mode(&qhd120, &plan) == 1);
    CHECK(plan.dual_lm == 1u && plan.slice_left == 1280u && plan.slice_right == 1280u && plan.merge_3d_active == (1u << 2));
    struct ShengDpTiming qhd144 = {590970u, 2560, 120, 40, 32, 1440, 91, 3, 5, 144, 0, 1, 0};
    CHECK(sheng_dp_dpu_plan_mode(&qhd144, &plan) == 1);
    CHECK(plan.dual_lm == 1u && plan.slice_left == 1280u && plan.slice_right == 1280u && plan.merge_3d_active == (1u << 2));

    // 3840x2160@60 switches to dual-LM (DMA4+DMA5, LM4+LM5, MERGE_3D_2)
    struct ShengDpTiming uhd = {533250u, 3840, 160, 48, 32, 2160, 62, 3, 5, 60, 0, 1, 1};
    CHECK(sheng_dp_dpu_plan_mode(&uhd, &plan) == 1);
    CHECK(plan.dual_lm == 1u && plan.slice_left == 1920u && plan.slice_right == 1920u);
    CHECK(plan.fetch_pipe_active == ((1u << 4) | (1u << 5)));
    CHECK((plan.fetch_pipe_active & 0x0fu) == 0u);
    CHECK(plan.merge_3d_active == (1u << 2));
    CHECK((plan.ctl_flush_start & SHENG_DPU_FLUSH_DMA5) != 0u);
    CHECK((plan.ctl_flush_start & SHENG_DPU_FLUSH_LM5) != 0u);
    CHECK((plan.ctl_flush_start & SHENG_DPU_FLUSH_MERGE3D) != 0u);
    CHECK((plan.ctl_flush_flip & SHENG_DPU_FLUSH_DMA5) != 0u);

    // Reject odd / zero / oversized modes
    struct ShengDpTiming bad = fhd;
    bad.h_active = 1921u;
    CHECK(sheng_dp_dpu_plan_mode(&bad, &plan) == 0);
    bad.h_active = 5120u;
    CHECK(sheng_dp_dpu_plan_mode(&bad, &plan) == 0);
}

int main(void)
{
    test_altmode_wire();
    test_mux_planners();
    test_dpcd_and_edid();
    test_phase2_link_math_and_training();
    test_phase3_dpu_pipeline_plan();
    printf("PASS sheng_dp_core_host (%d checks)\n", gChecks);
    return 0;
}
