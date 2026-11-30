// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef SHENG_PEN_DOCK_POLICY_H
#define SHENG_PEN_DOCK_POLICY_H
#include <stdint.h>
enum { PenDockNoticeNone, PenDockNoticeAttached, PenDockNoticeRemoved };
typedef struct {
    uint64_t sampled_ms;
    uint32_t sequence;
    int valid,docked;
} PenDockInput;
typedef struct {
    uint64_t sampled_ms;
    uint32_t sequence;
    int known,docked,candidate;
    unsigned stable;
} PenDockPolicy;
// UI only. A missing BLE address or unknown battery never means removal.
// Initial state is silent. Two distinct fresh samples confirm an edge.
static inline int pen_dock_step(PenDockPolicy *p,PenDockInput in,uint64_t now) {
    if(!in.valid || in.sampled_ms>now || now-in.sampled_ms>5000) {p->stable=0;return PenDockNoticeNone;}
    if(p->known && (in.sequence==p->sequence || in.sampled_ms<p->sampled_ms))return PenDockNoticeNone;
    p->sequence=in.sequence;p->sampled_ms=in.sampled_ms;
    if(!p->known) {p->known=1;p->docked=in.docked;p->stable=0;return PenDockNoticeNone;}
    if(in.docked==p->docked) {p->stable=0;return PenDockNoticeNone;}
    if(!p->stable || p->candidate!=in.docked) {p->candidate=in.docked;p->stable=1;return PenDockNoticeNone;}
    p->docked=in.docked;p->stable=0;
    return in.docked?PenDockNoticeAttached:PenDockNoticeRemoved;
}
#endif
