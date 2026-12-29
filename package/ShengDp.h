// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi Pad 6S Pro (sheng / SM8550) USB-C DisplayPort Alt-Mode driver interface.
// Phase 1: AUX/DPCD/EDID; Phase 2: QMP DP PLL, Link Training & TPG;
// Phase 3: DPU 9.0 CTL_1/INTF_0 second scanout & ShengExternalDisplay hooks.
#ifndef SHENG_DP_H
#define SHENG_DP_H

#include <stddef.h>
#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

#include "ShengDpCore.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*ShengDpHotplugCb)(bool connected, void *ctx);
typedef void (*ShengDpHotplugRefCb)(void *ctx);

void sheng_dp_probe(void);
uint32_t sheng_dp_altmode_start(uint8_t *out);
uint32_t sheng_dp_altmode_receive(const uint8_t *data, uint32_t length, uint8_t *out);
bool sheng_dp_altmode_is_acked(void);
void sheng_dp_altmode_note_sent(uint32_t retries);
void sheng_dp_altmode_reset_link(void);
size_t sheng_dp_format_report(char *out, size_t capacity);
int sheng_dp_control(int set, int value);

// Phase 2/3 query & control hooks for ShengExternalDisplay:
bool sheng_dp_is_ready(void);
unsigned sheng_dp_get_edid(uint8_t *out, unsigned max_bytes);
unsigned sheng_dp_get_modes(struct ShengDpTiming *out, unsigned max_modes);
bool sheng_dp_get_active_mode(struct ShengDpTiming *out);
// The mode this same display showed before its link was lost, on a cable that stayed attached.
bool sheng_dp_get_resume_mode(struct ShengDpTiming *out);
bool sheng_dp_set_mode(const struct ShengDpTiming *mode, bool enable_tpg);
void sheng_dp_get_identity(char mfg_out[4], uint16_t *prod_out, uint8_t *w_cm_out,
                           uint8_t *h_cm_out, char name_out[16]);
bool sheng_dp_hotplug_owner(void *ctx);
uint64_t sheng_dp_hotplug_token(void *ctx, bool connected);
bool sheng_dp_hotplug_current(void *ctx, bool connected, uint64_t token);
void sheng_dp_set_hotplug_cb(ShengDpHotplugCb cb, void *ctx);
void sheng_dp_set_hotplug_cb_ex(ShengDpHotplugCb cb, void *ctx,
                               ShengDpHotplugRefCb retain_cb,
                               ShengDpHotplugRefCb release_cb);
void sheng_dp_clear_hotplug_cb(void *ctx);
uint32_t sheng_dp_max_pclk_khz(void);

// Phase 3 DPU 9.0 INTF_0 second scanout pipeline hooks (CTL_1 + DMA4/5 + LM4/5 + PP4/5 + MERGE_3D_2 + INTF_0):
bool sheng_dp_dpu_start(const struct ShengDpTiming *mode, uint32_t iova, uint32_t stride, bool solid_black);
bool sheng_dp_dpu_flip(uint32_t iova, uint32_t stride, uint32_t width, uint32_t height, bool solid_black);
bool sheng_dp_dpu_flip_ubwc(uint32_t iova, uint32_t stride, uint32_t width, uint32_t height,
                            bool solid_black, const struct ShengDpUbwc *ubwc);
bool sheng_dp_scaler_available(void);
bool sheng_dp_dpu_scale(uint32_t iova, uint32_t stride, uint32_t bytes,
                       uint32_t sw, uint32_t sh, const struct ShengDpUbwc *ubwc);
bool sheng_dp_dpu_stop(void);
uint32_t sheng_dp_dpu_frame_count(void);
bool sheng_dp_dpu_flush_pending(void);
bool sheng_dp_dpu_is_active(void);
bool sheng_dp_is_active(void);
bool sheng_dp_set_sink_power(bool on);
void sheng_dp_sleep_quiesce(void);
void sheng_dp_sleep_wake(void);

#ifdef __cplusplus
}
#endif

#endif // SHENG_DP_H
