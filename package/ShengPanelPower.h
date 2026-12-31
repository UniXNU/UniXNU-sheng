// SPDX-License-Identifier: BSD-2-Clause-Patent
// The NT36532E panel's power across sleep (HANDOFF TODO-3.3; kern.unixnu_panel_bias_sleep, default 1). Stages 1A-1D keep the panel's
// bias on through screen-off so that the TDDI's SRAM and the panel registers survive; with this control the bias goes off once the
// panel is in SLEEP_IN (1: only for platform sleep, 2: at every screen-off), and the wake brings the panel up from cold as Linux's
// nt36532e_prepare does: the rails, the reset pulses, the init sequence with the DSC picture parameter set, then ShengDisplayStandby's
// sleep-out and display-on; the touch side comes back through TouchProbe's TDDI firmware reload. User consent to cut the bias:
// 2026-12-13. Only ShengPanelPower.cpp touches the rails and the reset; Stages 1A-1D's files still never do.
// The rails are the fixed regulators sm8550-xiaomi-sheng.dts gives the panel (bl_vddpos_5p8 AVDD on TLMM GPIO 30, bl_vddneg_5p8 AVEE on
// GPIO 31, active high, 233 us ramp; they drive the KTZ8866s' bias enables), the reset is GPIO 133 (active low); VDDIO stays on.
// Sources (ianchb/sm8550-mainline @ 42f3b40c): panel-novatek-nt36532e.c (sheng_tianma_init_sequence, nt36532e_reset/prepare/unprepare,
// sheng_tianma_desc.dsc), dsi_host.c (dsi_cmd_dma_add, dsi_populate_dsc_params), include/video/mipi_display.h. Pure C, host-tested by
// tests/panel_power_host.c.
#ifndef SHENG_PANEL_POWER_H
#define SHENG_PANEL_POWER_H
#include <stddef.h>
#include <stdint.h>
#include "ShengDscPps.h"
#ifdef __cplusplus
extern "C" {
#endif

// ---- control ----
#define SHENG_PANEL_BIAS_OFF 0
#define SHENG_PANEL_BIAS_SLEEP 1      // only when the screen-off is a platform sleep
#define SHENG_PANEL_BIAS_SCREEN_OFF 2 // at every screen-off standby

static inline int sheng_panel_bias_valid(int value) {return value >= SHENG_PANEL_BIAS_OFF && value <= SHENG_PANEL_BIAS_SCREEN_OFF;}
static inline int sheng_panel_bias_cut(int control, int system_sleep)
{
    return control == SHENG_PANEL_BIAS_SCREEN_OFF || (control == SHENG_PANEL_BIAS_SLEEP && system_sleep);
}

// ---- power / init state separation ----
// Rails on (AVDD/AVEE high) and NT36532E init completion are tracked independently so a failed cold init sequence
// leaves the panel uninitialized (never mistaken for Ready) while still letting a subsequent sleep cut the rails.
enum ShengPanelPowerState {
    ShengPanelStateReady = 0,       // rails on and panel initialized (boot state or after full init sequence)
    ShengPanelStateOff = 1,         // reset asserted and AVDD/AVEE rails cut
    ShengPanelStateUninited = 2,    // rails on, but cold init sequence has not completed cleanly
};
static inline int sheng_panel_state_rails_on(int state) {return state != ShengPanelStateOff;}
static inline int sheng_panel_state_needs_init(int state) {return state != ShengPanelStateReady;}
static inline int sheng_panel_state_after_off(int state) {(void)state; return ShengPanelStateOff;}
static inline int sheng_panel_state_after_on(int init_rc) {return init_rc == 0 ? ShengPanelStateReady : ShengPanelStateUninited;}

// ---- pins ----
#define SHENG_PANEL_AVDD_GPIO 30u
#define SHENG_PANEL_AVEE_GPIO 31u
#define SHENG_PANEL_RESET_GPIO 133u
// TLMM config: function in bits 5:2 (0: GPIO), output enable bit 9; IO bit 1 drives the level. A pin the boot loader did not make a GPIO
// output is not this code's to drive.
static inline int sheng_panel_pin_is_output(uint32_t cfg) {return ((cfg >> 2) & 0xfu) == 0 && (cfg & (1u << 9));}

enum {ShengPanelAvdd = 1, ShengPanelAvee = 2, ShengPanelReset = 3, ShengPanelDelayUs = 4};
typedef struct {uint8_t what, level; uint32_t us;} ShengPanelStep;   // level: the pin's physical level

// The rails and the reset in order: on as nt36532e_prepare (regulators, then nt36532e_reset), off as nt36532e_unprepare (reset asserted,
// then the regulators, AVEE before AVDD). Returns the step count, 0 when capacity is short.
static inline unsigned sheng_panel_power_plan(int on, ShengPanelStep *s, unsigned capacity)
{
    static const ShengPanelStep up[12] = {
        {ShengPanelAvdd, 1, 0}, {ShengPanelDelayUs, 0, 1000}, {ShengPanelAvee, 1, 0}, {ShengPanelDelayUs, 0, 1000},
        {ShengPanelReset, 0, 0}, {ShengPanelDelayUs, 0, 10000}, {ShengPanelReset, 1, 0}, {ShengPanelDelayUs, 0, 3000},
        {ShengPanelReset, 0, 0}, {ShengPanelDelayUs, 0, 3000}, {ShengPanelReset, 1, 0}, {ShengPanelDelayUs, 0, 15000}};
    static const ShengPanelStep down[5] = {
        {ShengPanelReset, 0, 0}, {ShengPanelDelayUs, 0, 1000}, {ShengPanelAvee, 0, 0}, {ShengPanelDelayUs, 0, 1000},
        {ShengPanelAvdd, 0, 0}};
    const ShengPanelStep *src = on ? up : down;
    const unsigned n = on ? 12u : 5u;
    if (capacity < n) return 0;
    for (unsigned i = 0; i < n; ++i) s[i] = src[i];
    return n;
}

// ---- MIPI DSI packets in the MSM command DMA format ----
#ifndef SHENG_MIPI_DSI_DCS_SHORT_WRITE
#define SHENG_MIPI_DSI_DCS_SHORT_WRITE 0x05u
#endif
#ifndef SHENG_MIPI_DSI_DCS_SHORT_WRITE_PARAM
#define SHENG_MIPI_DSI_DCS_SHORT_WRITE_PARAM 0x15u
#endif
#define SHENG_MIPI_DSI_DCS_LONG_WRITE 0x39u
#define SHENG_MIPI_DSI_PPS 0x0au   // MIPI_DSI_PICTURE_PARAMETER_SET

// mipi_dsi_dcs_write_seq's packet type for a command of len bytes (the DCS code and its parameters).
static inline uint8_t sheng_dsi_data_type(unsigned len)
{
    return len == 1 ? SHENG_MIPI_DSI_DCS_SHORT_WRITE : len == 2 ? SHENG_MIPI_DSI_DCS_SHORT_WRITE_PARAM : SHENG_MIPI_DSI_DCS_LONG_WRITE;
}

// dsi_cmd_dma_add: a 4-byte header {short: data 0, data 1 | long: length low, high}, vc << 6 | type, bit 7 last, bit 6 long; a long
// packet's payload follows, padded with 0xff to a multiple of 4. Returns the bytes to send (the DMA length), 0 on bad arguments.
static inline size_t sheng_dsi_pack_packet(uint8_t vc, uint8_t dt, const uint8_t *payload, uint16_t len, int last, uint8_t *out,
                                           size_t capacity)
{
    const int is_long = dt == SHENG_MIPI_DSI_DCS_LONG_WRITE || dt == SHENG_MIPI_DSI_PPS;
    if (!is_long && len > 2) return 0;
    const size_t bytes = is_long ? ((size_t)4 + len + 3) & ~(size_t)3 : 4;
    if (capacity < bytes) return 0;
    out[0] = is_long ? (uint8_t)len : (len > 0 ? payload[0] : 0);
    out[1] = is_long ? (uint8_t)(len >> 8) : (len > 1 ? payload[1] : 0);
    out[2] = (uint8_t)((vc & 3u) << 6 | (dt & 0x3fu));
    out[3] = (uint8_t)((last ? 0x80u : 0) | (is_long ? 0x40u : 0));
    if (is_long) {
        for (size_t i = 0; i < len; ++i) out[4 + i] = payload[i];
        for (size_t i = 4 + (size_t)len; i < bytes; ++i) out[i] = 0xff;
    }
    return bytes;
}

// ---- sheng's NT36532E (TIANMA-sheng) ----
typedef struct {uint8_t len; uint8_t bytes[7];} ShengPanelCmd;
#define SHENG_NT36532E_PRE_PPS 88u
#define SHENG_NT36532E_POST_PPS 3u
#ifdef __APPLE__
#define SHENG_PP_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_PP_RO_CONST
#endif
// sheng_tianma_init_sequence up to the PPS (the last one turns the panel's DSC on).
static const ShengPanelCmd sheng_nt36532e_pre_pps[SHENG_NT36532E_PRE_PPS] SHENG_PP_RO_CONST = {
    {2, {0xff, 0x26}}, {2, {0xfb, 0x01}}, {3, {0xcd, 0x3a, 0x46}}, {3, {0xce, 0x39, 0x46}}, {2, {0xff, 0x25}}, {2, {0xfb, 0x01}},
    {2, {0x05, 0x00}}, {2, {0xff, 0x27}}, {2, {0xfb, 0x01}}, {2, {0xd0, 0x31}}, {2, {0xd1, 0x28}}, {2, {0xd2, 0x38}},
    {2, {0xde, 0x43}}, {2, {0xdf, 0x02}}, {2, {0x13, 0x00}}, {2, {0x14, 0x11}}, {2, {0xff, 0x23}}, {2, {0xfb, 0x01}},
    {2, {0x00, 0x80}}, {2, {0x01, 0x84}}, {2, {0x05, 0xf6}}, {2, {0x06, 0x02}}, {2, {0x11, 0x03}}, {2, {0x12, 0xc7}},
    {2, {0x15, 0xae}}, {2, {0x16, 0x16}}, {2, {0x29, 0x0a}}, {2, {0x30, 0xff}}, {2, {0x31, 0xfe}}, {2, {0x32, 0xfd}},
    {2, {0x33, 0xfb}}, {2, {0x34, 0xf8}}, {2, {0x35, 0xf5}}, {2, {0x36, 0xf3}}, {2, {0x37, 0xf2}}, {2, {0x38, 0xf2}},
    {2, {0x39, 0xf2}}, {2, {0x3a, 0xef}}, {2, {0x3b, 0xec}}, {2, {0x3d, 0xe9}}, {2, {0x3f, 0xe5}}, {2, {0x40, 0xe5}},
    {2, {0x41, 0xe5}}, {2, {0x2a, 0x13}}, {2, {0x45, 0xff}}, {2, {0x46, 0xf4}}, {2, {0x47, 0xe7}}, {2, {0x48, 0xda}},
    {2, {0x49, 0xcd}}, {2, {0x4a, 0xc0}}, {2, {0x4b, 0xb3}}, {2, {0x4c, 0xb1}}, {2, {0x4d, 0xb1}}, {2, {0x4e, 0xb1}},
    {2, {0x4f, 0x95}}, {2, {0x50, 0x79}}, {2, {0x51, 0x5c}}, {2, {0x52, 0x58}}, {2, {0x53, 0x58}}, {2, {0x54, 0x58}},
    {2, {0x2b, 0x0e}}, {2, {0x58, 0xff}}, {2, {0x59, 0xfb}}, {2, {0x5a, 0xf7}}, {2, {0x5b, 0xf3}}, {2, {0x5c, 0xef}},
    {2, {0x5d, 0xe3}}, {2, {0x5e, 0xd8}}, {2, {0x5f, 0xd6}}, {2, {0x60, 0xd6}}, {2, {0x61, 0xd6}}, {2, {0x62, 0xc8}},
    {2, {0x63, 0xb7}}, {2, {0x64, 0xaa}}, {2, {0x65, 0xa8}}, {2, {0x66, 0xa8}}, {2, {0x67, 0xa8}}, {2, {0xff, 0xf0}},
    {2, {0xfb, 0x01}}, {2, {0xfa, 0x05}}, {2, {0x76, 0x16}}, {2, {0xff, 0x10}}, {2, {0xfb, 0x01}}, {2, {0x35, 0x00}},
    {7, {0x3b, 0x03, 0x8c, 0x1a, 0x04, 0x04, 0x00}}, {3, {0x51, 0x0f, 0xff}}, {2, {0x53, 0x24}}, {2, {0x90, 0x03}}};
// after the PPS: 0x9d, then the frame rate controls for the 120/60 Hz modes (the AVR mode switches between them).
static const ShengPanelCmd sheng_nt36532e_post_pps[SHENG_NT36532E_POST_PPS] = {
    {2, {0x9d, 0x01}}, {2, {0xb2, 0x91}}, {2, {0xb3, 0x40}}};

// sheng_tianma_desc.dsc with the whole picture (dsi_timing_setup: pic_width is the mode's hdisplay, both links together)
// and first_line_bpg_offset=13 to match the bootloader's DPU 9.0 DSC encoder (DSIDSCProfileID=4) kept powered across standby.
static inline ShengDscInput sheng_nt36532e_dsc_input(void)
{
    const ShengDscInput in = {1, 1, 8, 1, 13, 8u << 4, 3048, 2032, 762, 16};
    return in;
}

static inline int sheng_nt36532e_pps(uint8_t out[128])
{
    const ShengDscInput in = sheng_nt36532e_dsc_input();
    return sheng_dsc_pps(&in, out);
}

static inline int sheng_nt36532e_dsc_regs(uint8_t reg91[17], uint8_t reg92[3])
{
    const ShengDscInput in = sheng_nt36532e_dsc_input();
    return sheng_dsc_nt36532e_regs(&in, reg91, reg92);
}

// Abortable variants for ShengDisplayStandby cancellation boundaries (return SHENG_PANEL_ERR_ABORTED,
// disjoint from negative packet-index failures -1..-94 and setup errors -1..-3, when aborted() triggers).
#define SHENG_PANEL_ERR_ABORTED (-1000)
int sheng_panel_power_off_abortable(int (*aborted)(void *ctx), void *ctx);
int sheng_panel_power_on_abortable(int (*send)(void *ctx, const uint8_t *packet, uint32_t bytes),
                                   int (*aborted)(void *ctx), void *ctx);

#ifdef __cplusplus
}
#endif
#endif
