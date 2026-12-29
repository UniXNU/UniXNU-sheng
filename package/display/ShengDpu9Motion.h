// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "NativeDpuBackend.h"

// The compositor may place the RGB desktop in slot 1 and a video in
// slot 2, leaving slot 0 unused. Accept translations only. The backend
// revalidates the backing and allocates a fresh plan before reusing state.
static inline uint32_t shengVideoMotionMask(const native_dpu::FetchLayout &now,
                                          const native_dpu::FetchLayout &previous) {
    const bool underlay = !now.active[0] && now.active[2] && now.video[2].enabled() &&
                          (!now.active[1] || !now.video[1].enabled());
    if (!underlay) return 0;
    if (now.active[3]) {
        const auto &g = now.geom[3];
        if (now.video[3].enabled() || now.ubwc[3].active || g.scaled() || g.sx || g.sy ||
            !g.dw || !g.dh || g.dw > 256u || g.dh > 256u ||
            (now.format[3] != native_dpu::kFmtBgra8 && now.format[3] != 0x26424741u)) return 0;
    }
    auto pinned = now;
    uint32_t mask = 0;
    for (unsigned i = 0; i < native_dpu::kMaxLayers; ++i) {
        if (!now.active[i] || (i != 3u && !now.video[i].enabled())) continue;
        auto &g = pinned.geom[i];
        if (g.dx == previous.geom[i].dx && g.dy == previous.geom[i].dy) continue;
        mask |= 1u << i;
        g.dx = previous.geom[i].dx;
        g.dy = previous.geom[i].dy;
    }
    return mask && pinned.matches(previous) ? mask : 0u;
}
