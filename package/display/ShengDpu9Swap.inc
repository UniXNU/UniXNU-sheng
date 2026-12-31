// SPDX-License-Identifier: BSD-2-Clause-Patent
// Work-loop observations only. Never acquire a family request or call a
// surface/provider method under planLock. An adopted plan has no validation.
    ValidatedPlan *shengPlanLocked(const OriginalLegacySwapRequest *request) const {
        for(auto &p:ml->plans)if(p.valid && p.request==request && p.tracked && p.seq)return &p;
        return nullptr;
    }
    sheng_swap::Kind shengKind(const ValidatedPlan &p) const {
        using namespace sheng_swap;
        if(p.bgUpdated)return Other;
        unsigned mask=0;
        for(unsigned l=0;l<native_dpu::kMaxLayers;++l)if(p.layers[l].updated)mask|=1u<<l;
        const auto &base=p.layers[0];
        if(mask==1u && base.active && !base.video.enabled())return Desktop;
        const unsigned idx=ml->cursorIndex();
        const auto &c=p.layers[idx];
        const auto &prev=ml->curLayerState[idx];
        const int slot=ml->shownSlots[idx];
        if(mask!=(1u<<idx) || !c.active || !prev.active || slot<0 || c.video.enabled() ||
           c.ubwc.active || c.geom.scaled() || prev.video.enabled() || prev.ubwc.active ||
           c.format!=prev.format || c.transfer!=prev.transfer || c.stride!=prev.stride)return Other;
        const auto &ds=ml->slots[slot];
        if(c.surface!=ds.surface || p.cursorMemory!=ds.memory || ds.ubwc.active)return Other;
        auto g=c.geom;
        if(g.dx==prev.geom.dx && g.dy==prev.geom.dy)return Other;
        g.dx=prev.geom.dx;g.dy=prev.geom.dy;
        return g==prev.geom?Cursor:Other;
    }
    // A surface can switch descriptor or compression after validation. Compare
    // the submitted mapping with the serial captured by the last real latch.
    bool shengCursorMapping(const ValidatedPlan &p,int slot,const native_dpu::LayerDesc &actual) const {
        const unsigned idx=ml->cursorIndex();
        const auto &c=p.layers[idx];
        return slot==ml->shownSlots[idx] && actual.active && ml->shownCursorSerial &&
               actual.surface.mappingSerial==ml->shownCursorSerial && !actual.ubwc.active &&
               !actual.video.enabled() && actual.format==c.format && actual.transfer==c.transfer &&
               actual.stride==c.stride && actual.geom==c.geom;
    }
    // Count each priority arrival once, even when the cursor itself waits.
    void shengBeforeWait(const ValidatedPlan &plan) {
        if(!plan.tracked || !plan.seq || plan.checkedHead)return;
        const auto *next=queuedAfter(plan.request);
        if(!next)return;
        const IOInterruptState st=mlLock();
        auto *cursor=shengPlanLocked(plan.request);
        if(cursor && cursor->seq==plan.seq) {
            cursor->checkedHead=true;
            for(unsigned i=0;next && i<64;++i,next=queuedAfter(next)) {
                auto *p=shengPlanLocked(next);
                if(p && p->seq<plan.seq && shengKind(*p)==sheng_swap::Desktop && !isConfirmedDeferred(next)) {
                    if(!p->waited)sheng_swap::add(sheng_swap::BeforeWait);
                    break;
                }
            }
        }
        mlUnlock(st);
    }
    void shengWait(const ValidatedPlan &plan) {
        if(!plan.tracked || !plan.seq || ml->waitSeq==plan.seq)return;
        const IOInterruptState st=mlLock();
        auto *p=shengPlanLocked(plan.request);
        if(p && p->seq==plan.seq) {
            ml->waitSeq=p->seq;
            sheng_swap::add(sheng_swap::Waits);
            if(p->abandoned)sheng_swap::add(sheng_swap::Rewait);
            p->waited=true;
            p->abandoned=false;
        }
        mlUnlock(st);
    }
    void shengAbandon(bool canceled) {
        using namespace sheng_swap;
        if(!ml->waitSeq)return;
        const auto *head=canceled?nullptr:pendingSwapRequest();
        const bool queued=head && mlIsQueuedSwap(fenceFor);
        const IOInterruptState st=mlLock();
        auto *old=queued?shengPlanLocked(fenceFor):nullptr;
        add(HeadChange);
        if(old && old->seq==ml->waitSeq) {
            old->abandoned=true;
            const auto *p=shengPlanLocked(head);
            const bool cursor=p && shengKind(*p)==Cursor;
            add(cursor?CursorPreempt:OtherPreempt);
            if(cursor && queuedAfter(head)==fenceFor && shengKind(*old)==Desktop)add(Adjacent);
        } else add(Disappeared);
        mlUnlock(st);
        shengEndAbandonedWait();
    }
    void shengEndAbandonedWait() {
        using namespace sheng_swap;
        uint64_t ns=0;
        absolutetime_to_nanoseconds(mach_absolute_time()-fenceSince,&ns);
        add(Abandoned);
        add(AbandonedUs,ns/1000);
        ml->waitSeq=0;
    }
    void shengClearTiming() {
        ml->pendingCursorSerial=0;
        obsValidatedUs=pendingFlipSubmitUs=pendingFenceWaitUs=0;
        pendingE1={};
    }
    void shengSubmit(const ValidatedPlan &plan,sheng_swap::Kind kind,uint64_t serial) {
        pendingFlipSubmitUs=nowUs();
        obsValidatedUs=plan.tracked && plan.seq?plan.validatedAtUs:0;
        pendingFenceWaitUs=pendingE1.fenceWaitUs;
        ml->pendingCursorSerial=serial;
        ml->pendingKind=kind;
    }
    void shengFailed(sheng_swap::Kind kind,const ValidatedPlan &plan) {
        // Rebuilding the same head can fail before gpuWroteLayers settles its
        // wait. Charge the abandoned interval without recording a preemption.
        if(ml->waitSeq && ml->waitSeq==plan.seq)shengEndAbandonedWait();
        if(plan.tracked && plan.seq)sheng_swap::add(sheng_swap::DesktopFail+kind);
        shengClearTiming();
    }
