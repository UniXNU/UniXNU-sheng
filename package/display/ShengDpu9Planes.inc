// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included inside the sheng macOS build of NativeLegacyDisplay.

    // Stack-local evidence for one validation, never retained by the queue.
    struct PlaneObservation {
        uint32_t updates=0,video=0,detail=0;
        void record(bool accepted,unsigned reason,uint32_t active) const {
            auto inc=[](unsigned n){__atomic_fetch_add(&native_legacy_plane_stats[n],1u,__ATOMIC_RELAXED);};
            for(unsigned i=0;i<native_dpu::kMaxLayers;++i) {
                if(updates & (1u<<i))inc(i);
                if(video & (1u<<i))inc(4u+i);
            }
            if(video)inc(accepted?8u:9u);
            if(!accepted) {
                if(reason>=1u && reason<=4u)inc(9u+reason);
                if(detail>=14u && detail<=18u)inc(detail);
            } else {
                const unsigned count=static_cast<unsigned>(__builtin_popcount(active));
                if(count==3u || count==4u)inc(16u+count);
            }
        }
    };

    // No identifiers leave the driver. Count the actual inherited layout only
    // when both hardware and frontend have promoted this exact frame.
    void observeShengLatch() {
        uint32_t active=0,video=0;
        int first=-1;
        bool distinct=false;
        for(unsigned i=0;i<native_dpu::kMaxLayers;++i) {
            const auto &layer=ml->curLayerState[i];
            if(!layer.active)continue;
            active|=1u<<i;
            if(!layer.video.enabled())continue;
            video|=1u<<i;
            const int slot=ml->shownSlots[i];
            if(slot<0 || unsigned(slot)>=MultiLayerState::kMaxSlots)continue;
            const auto &v=ml->slots[slot];
            if(!v.surface || !v.memory || !v.physical)continue;
            if(first<0)first=slot;
            else {
                const auto &a=ml->slots[first];
                if(a.surface!=v.surface && a.memory!=v.memory && a.physical!=v.physical)distinct=true;
            }
        }
        auto *planes=native_legacy_plane_stats;
        if(video) {
            if(distinct)__atomic_fetch_add(&planes[21],1u,__ATOMIC_RELAXED);
            if(__builtin_popcount(active)==3)__atomic_fetch_add(&planes[22],1u,__ATOMIC_RELAXED);
            if(active==15u) {
                __atomic_fetch_add(&planes[23],1u,__ATOMIC_RELAXED);
                if(distinct)__atomic_fetch_add(&planes[24],1u,__ATOMIC_RELAXED);
            }
        }
        __atomic_store_n(&planes[25],ml->cursorIndex() | (active<<4) | (video<<8),__ATOMIC_RELAXED);
        const unsigned idx=ml->cursorIndex();
        const auto &c=ml->curLayerState[idx];
        const bool small=c.active && c.format==native_dpu::kFmtBgra8 && !c.video.enabled() &&
            !c.ubwc.active && !c.geom.scaled() && c.geom.sw<=256 && c.geom.sh<=256;
        // Require a full-panel RGB destination and two distinct video
        // backings in the same confirmed frame. Allow video below the UI.
        if(distinct && active==15u && idx==3u && __builtin_popcount(video)==2 &&
           (small || (c.active && c.format==0x26424741u && !c.video.enabled() &&
            !c.ubwc.active && !c.geom.scaled() && c.geom.sw<=256 && c.geom.sh<=256))) {
            const unsigned ui=static_cast<unsigned>(__builtin_ctz(7u & ~video));
            const auto &r=ml->curLayerState[ui].geom;
            uint32_t w=0,h=0;
            getDisplayDimensions(&w,&h);
            if(w && h && !r.dx && !r.dy && r.dw==w && r.dh==h)
                __atomic_fetch_add(&planes[26],1u,__ATOMIC_RELAXED);
        }
    }
