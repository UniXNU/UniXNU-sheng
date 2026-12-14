// SPDX-License-Identifier: MIT
// The VESA DSC picture parameter set (PPS) a panel takes after its reset, computed and packed as Linux's drm_dsc_helper.c does for the
// configurations msm's dsi_populate_dsc_params gives it: DSC 1.1 pre-SCR rate control, RGB input converted, no VBR, no 4:2:2.
// Only the 8 bpc / 8 bpp rate-control set is carried (sheng's NT36532E); other inputs return -22. Pure C, host-tested by
// tests/panel_power_host.c.
//
// Adapted from drivers/gpu/drm/display/drm_dsc_helper.c and include/drm/display/drm_dsc.h (ianchb/sm8550-mainline @ 42f3b40c):
// Copyright (C) 2018 Intel Corp.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files
// (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge,
// publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so,
// subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
// MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR
// ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH
// THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
#ifndef SHENG_DSC_PPS_H
#define SHENG_DSC_PPS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t version_major, version_minor, bits_per_component, block_pred_enable;
    uint8_t first_line_bpg_offset;   // 0 uses DSC 1.1 pre-SCR default (12); 13 matches DPU DSIDSCProfileID=4
    uint16_t bits_per_pixel;         // in 1/16 bit (8 bpp is 128)
    uint16_t pic_width, pic_height, slice_width, slice_height;
} ShengDscInput;

typedef struct {
    uint32_t bpc, bpp, rc_model_size, line_buf_depth;
    uint32_t initial_xmit_delay, first_line_bpg_offset, initial_offset;
    uint32_t initial_scale_value, chunk_size, scale_decrement_interval;
    uint32_t final_offset, nfl_bpg_offset, slice_bpg_offset;
    uint32_t scale_increment_interval, initial_dec_delay;
} ShengDscRc;

static inline uint32_t sheng_dsc_div_up(uint32_t a, uint32_t b) {return (a + b - 1) / b;}
static inline void sheng_dsc_be16(uint8_t *p, uint32_t v) {p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v;}

static inline int sheng_dsc_compute_rc(const ShengDscInput *in, ShengDscRc *rc)
{
    if (in->bits_per_component != 8 || in->bits_per_pixel != 8u << 4 || !in->slice_width || in->slice_height < 2) return -22;
    const uint32_t bpc = 8, bpp = in->bits_per_pixel, rc_model_size = 8192, mux_word_size = 48;
    const uint32_t initial_xmit_delay = 512, initial_offset = 6144;
    const uint32_t first_line_bpg_offset = in->first_line_bpg_offset ? in->first_line_bpg_offset : 12u;
    const uint32_t line_buf_depth = bpc + 1;
    uint32_t initial_scale_value = 8 * rc_model_size / (rc_model_size - initial_offset);   // drm_dsc_initial_scale_value
    // drm_dsc_compute_rc_parameters
    const uint32_t groups_per_line = sheng_dsc_div_up(in->slice_width, 3);
    const uint32_t chunk_size = sheng_dsc_div_up((uint32_t)in->slice_width * bpp, 8 * 16);
    uint32_t num_extra_mux_bits = 3 * (mux_word_size + (4 * bpc + 4) - 2);   // convert_rgb
    const uint32_t slice_bits = 8 * chunk_size * in->slice_height;
    while (num_extra_mux_bits > 0 && (slice_bits - num_extra_mux_bits) % mux_word_size) num_extra_mux_bits--;
    if (groups_per_line < initial_scale_value - 8) initial_scale_value = groups_per_line + 8;
    const uint32_t scale_decrement_interval = initial_scale_value > 8 ? groups_per_line / (initial_scale_value - 8) : 4095;
    const uint32_t final_offset = rc_model_size - (initial_xmit_delay * bpp + 8) / 16 + num_extra_mux_bits;
    if (final_offset >= rc_model_size) return -22;
    const uint32_t final_scale = (rc_model_size * 8) / (rc_model_size - final_offset);
    const uint32_t nfl_bpg_offset = sheng_dsc_div_up(first_line_bpg_offset << 11, in->slice_height - 1u);
    const uint32_t groups_total = groups_per_line * in->slice_height;
    const uint32_t slice_bpg_offset = sheng_dsc_div_up((rc_model_size - initial_offset + num_extra_mux_bits) << 11, groups_total);
    const uint32_t scale_increment_interval =
        final_scale > 9 ? (final_offset * (1u << 11)) / ((nfl_bpg_offset + slice_bpg_offset) * (final_scale - 9)) : 0;
    const uint32_t rbs_min = rc_model_size - initial_offset + sheng_dsc_div_up(initial_xmit_delay * bpp, 16) +
                             groups_per_line * first_line_bpg_offset;
    const uint32_t hrd_delay = sheng_dsc_div_up(rbs_min * 16, bpp);
    const uint32_t initial_dec_delay = hrd_delay - initial_xmit_delay;
    rc->bpc = bpc;
    rc->bpp = bpp;
    rc->rc_model_size = rc_model_size;
    rc->line_buf_depth = line_buf_depth;
    rc->initial_xmit_delay = initial_xmit_delay;
    rc->first_line_bpg_offset = first_line_bpg_offset;
    rc->initial_offset = initial_offset;
    rc->initial_scale_value = initial_scale_value;
    rc->chunk_size = chunk_size;
    rc->scale_decrement_interval = scale_decrement_interval;
    rc->final_offset = final_offset;
    rc->nfl_bpg_offset = nfl_bpg_offset;
    rc->slice_bpg_offset = slice_bpg_offset;
    rc->scale_increment_interval = scale_increment_interval;
    rc->initial_dec_delay = initial_dec_delay;
    return 0;
}

// Returns 0 with the 128 PPS bytes in out, or -22 (an input this table set does not carry, or a rate model that does not fit).
static inline int sheng_dsc_pps(const ShengDscInput *in, uint8_t out[128])
{
    // drm_dsc_helper.c rc_parameters_pre_scr, bpp 8 / bpc 8: {range_min_qp, range_max_qp, range_bpg_offset}
    static const int8_t ranges[15][3] = {{0, 4, 2}, {0, 4, 0}, {1, 5, 0}, {1, 6, -2}, {3, 7, -4}, {3, 7, -6}, {3, 7, -8}, {3, 8, -8},
                                         {3, 9, -8}, {3, 10, -10}, {5, 11, -10}, {5, 12, -12}, {5, 13, -12}, {7, 13, -12},
                                         {13, 15, -12}};
    // drm_dsc_rc_buf_thresh (DSC 1.11), stored >> 6
    static const uint16_t buf_thresh[14] = {896, 1792, 2688, 3584, 4480, 5376, 6272, 6720, 7168, 7616, 7744, 7872, 8000, 8064};
    const uint32_t flatness_min_qp = 3, flatness_max_qp = 12, rc_quant_incr_limit0 = 11, rc_quant_incr_limit1 = 11;
    ShengDscRc rc;
    if (sheng_dsc_compute_rc(in, &rc) != 0) return -22;
    // drm_dsc_pps_payload_pack
    for (unsigned i = 0; i < 128; ++i) out[i] = 0;
    out[0] = (uint8_t)(in->version_minor | in->version_major << 4);
    out[3] = (uint8_t)(rc.line_buf_depth | rc.bpc << 4);
    out[4] = (uint8_t)(((rc.bpp & 0x300u) >> 8) | 1u << 4 /* convert_rgb */ | (in->block_pred_enable ? 1u << 5 : 0u));
    out[5] = (uint8_t)rc.bpp;
    sheng_dsc_be16(out + 6, in->pic_height);
    sheng_dsc_be16(out + 8, in->pic_width);
    sheng_dsc_be16(out + 10, in->slice_height);
    sheng_dsc_be16(out + 12, in->slice_width);
    sheng_dsc_be16(out + 14, rc.chunk_size);
    out[16] = (uint8_t)((rc.initial_xmit_delay & 0x300u) >> 8);
    out[17] = (uint8_t)rc.initial_xmit_delay;
    sheng_dsc_be16(out + 18, rc.initial_dec_delay);
    out[21] = (uint8_t)rc.initial_scale_value;
    sheng_dsc_be16(out + 22, rc.scale_increment_interval);
    out[24] = (uint8_t)((rc.scale_decrement_interval & 0xf00u) >> 8);
    out[25] = (uint8_t)rc.scale_decrement_interval;
    out[27] = (uint8_t)rc.first_line_bpg_offset;
    sheng_dsc_be16(out + 28, rc.nfl_bpg_offset);
    sheng_dsc_be16(out + 30, rc.slice_bpg_offset);
    sheng_dsc_be16(out + 32, rc.initial_offset);
    sheng_dsc_be16(out + 34, rc.final_offset);
    out[36] = (uint8_t)flatness_min_qp;
    out[37] = (uint8_t)flatness_max_qp;
    sheng_dsc_be16(out + 38, rc.rc_model_size);
    out[40] = 6;                                // DSC_RC_EDGE_FACTOR_CONST
    out[41] = (uint8_t)rc_quant_incr_limit0;
    out[42] = (uint8_t)rc_quant_incr_limit1;
    out[43] = 3 | 3 << 4;                       // DSC_RC_TGT_OFFSET_LO_CONST | DSC_RC_TGT_OFFSET_HI_CONST << 4
    for (unsigned i = 0; i < 14; ++i) out[44 + i] = (uint8_t)(buf_thresh[i] >> 6);
    for (unsigned i = 0; i < 15; ++i) {
        const uint32_t word = (uint32_t)ranges[i][0] << 11 | (uint32_t)ranges[i][1] << 6 | ((uint32_t)(int32_t)ranges[i][2] & 0x3fu);
        sheng_dsc_be16(out + 58 + 2 * i, word);
    }
    return 0;
}

// Packs Novatek NT36532E page-0x10 DSC RC registers 0x91 (command + 16 payload bytes) and 0x92 (command + 2 payload bytes)
// directly from the computed DSC rate-control parameters. Returns 0 or -22.
static inline int sheng_dsc_nt36532e_regs(const ShengDscInput *in, uint8_t reg91[17], uint8_t reg92[3])
{
    ShengDscRc rc;
    if (sheng_dsc_compute_rc(in, &rc) != 0) return -22;
    if (rc.first_line_bpg_offset > 15u || rc.initial_xmit_delay > 0xfffu) return -22;
    reg91[0] = 0x91u;
    reg91[1] = (uint8_t)((rc.bpc << 4) | (rc.line_buf_depth & 0xfu));
    reg91[2] = (uint8_t)((in->block_pred_enable ? 0x20u : 0u) | ((rc.bpp >> 4) & 0xfu));
    sheng_dsc_be16(reg91 + 3, in->slice_height);
    reg91[5] = (uint8_t)((rc.first_line_bpg_offset << 4) | ((rc.initial_xmit_delay >> 8) & 0xfu));
    reg91[6] = (uint8_t)(rc.initial_xmit_delay & 0xffu);
    sheng_dsc_be16(reg91 + 7, rc.initial_dec_delay);
    sheng_dsc_be16(reg91 + 9, rc.scale_increment_interval);
    sheng_dsc_be16(reg91 + 11, rc.scale_decrement_interval);
    sheng_dsc_be16(reg91 + 13, rc.nfl_bpg_offset);
    sheng_dsc_be16(reg91 + 15, rc.slice_bpg_offset);
    reg92[0] = 0x92u;
    sheng_dsc_be16(reg92 + 1, rc.final_offset);
    return 0;
}

#ifdef __cplusplus
}
#endif
#endif
