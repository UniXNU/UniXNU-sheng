// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by the sheng legacy display. The DPU fetches 4:2:0 video in whole 2x2 blocks.
#pragma once
#include "NativeDpuBackend.h"

namespace sheng_video_crop {
// Moves each odd source edge inward by one pixel and keeps the destination, so no pixel outside the
// requested crop is shown. Returns true if the crop changed. A crop that would become empty, or need
// more than the frontend's 4x enlargement, is left alone for the driver's own check to refuse.
static inline bool trim(native_dpu::Geometry &g) {
    if(!((g.sx|g.sy|g.sw|g.sh)&1U))return false;
    const uint64_t left=(uint64_t(g.sx)+1U)&~1ULL,right=(uint64_t(g.sx)+g.sw)&~1ULL;
    const uint64_t top=(uint64_t(g.sy)+1U)&~1ULL,bottom=(uint64_t(g.sy)+g.sh)&~1ULL;
    if(right<=left || bottom<=top || g.dw>(right-left)*4U || g.dh>(bottom-top)*4U)return false;
    g.sx=uint32_t(left);
    g.sy=uint32_t(top);
    g.sw=uint32_t(right-left);
    g.sh=uint32_t(bottom-top);
    return true;
}
} // namespace sheng_video_crop
