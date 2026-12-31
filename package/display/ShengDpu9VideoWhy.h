// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included once by the sheng legacy display, at file scope.
// Names the check that kept a video plane off the display. It never decides anything.
#pragma once
#include "NativeDpuBackend.h"

namespace sheng_video_why {
// Reasons follow the order of the driver's checks. Other means the second look found nothing wrong:
// an attribute changed in between, or this file no longer matches the driver.
enum Word : unsigned {
    Other, Planes, Memory, Transfer, Seed, Crop, Matrix, Layout, Reasons,
    SrcX=Reasons, SrcY, SrcW, SrcH, DstW, DstH, Format, LayoutBits, AttrHash, AcceptedAt,
    Trimmed, // accepted frames whose odd video crop was made even
    Words,
    None=Words
};
static_assert(Words==19, "sheng plane reason v1 size");

// Mirrors native_dpu::validateVideo. The host test compares both on random frames.
static inline unsigned shape(uint32_t format,const native_dpu::Geometry &g,
                             const native_dpu::VideoPlane (&plane)[2],uint64_t bytes,
                             unsigned matrix,uint32_t &bits) {
    if(!native_dpu::isVideoFormat(format))return Other;
    if(!bytes || bytes>(64ULL<<20))return Memory;
    if(!g.sw || !g.sh || ((g.sx|g.sy|g.sw|g.sh)&1U))return Crop;
    if(matrix!=601U && matrix!=709U && matrix!=2020U)return Matrix;
    const bool ten=format==native_dpu::kFmtP010Video || format==native_dpu::kFmtP010Full;
    uint64_t end=0;
    for(unsigned i=0;i<2U;++i) {
        const auto &p=plane[i];
        const uint64_t sample=(ten?2ULL:1ULL)<<i;
        const uint64_t w=(uint64_t(g.sx)+g.sw)>>i,h=(uint64_t(g.sy)+g.sh)>>i;
        uint32_t bad=0;
        if(p.element!=sample)bad|=1U;
        if(p.width<w)bad|=2U;
        if(p.height<h)bad|=4U;
        if(p.row&15ULL)bad|=8U;
        if(p.offset&63ULL)bad|=16U;
        if(p.row>65535ULL)bad|=32U;
        if(w*sample>p.row)bad|=64U;
        if(p.offset<end)bad|=128U;
        if(p.offset>=bytes || !p.size || p.size>bytes-p.offset || h*p.row>p.size)bad|=256U;
        if(bad) {
            bits=(i<<16)|bad;
            return Layout;
        }
        end=p.offset+p.size;
    }
    return None;
}

// Unknown attribute names are kept as a hash, enough to look one up in the system headers.
static inline uint32_t hash(const char *text) {
    uint32_t value=2166136261U;
    for(unsigned i=0;text && text[i] && i<64U;++i)value=(value^uint8_t(text[i]))*16777619U;
    return value;
}
} // namespace sheng_video_why

extern "C" { volatile uint32_t sheng_plane_why_v1[sheng_video_why::Words]; }
