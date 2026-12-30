// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included inside the sheng macOS build of NativeLegacyDisplay.

    static constexpr uint64_t kVideoStoreBudgetNs=50000000ull;
    static bool videoStoreExpired(uint64_t start) {
        uint64_t ns=0;
        absolutetime_to_nanoseconds(mach_absolute_time()-start,&ns);
        return ns>=kVideoStoreBudgetNs;
    }
    static bool videoExtentValid(const DirectSlot &s,const native_dpu::LayerDesc &layer) {
        if(!s.memory || !s.surface || !s.pages || s.pages>native_dpu::kMaxSlotPages ||
           s.compMemory || s.ubwc.active || layer.ubwc.active || !layer.active ||
           !native_dpu::isVideoFormat(layer.format))return false;
        const auto &g=layer.geom;
        const auto &v=layer.video;
        const bool ten=layer.format==native_dpu::kFmtP010Video || layer.format==native_dpu::kFmtP010Full;
        const uint64_t w=uint64_t(g.sx)+g.sw,h=uint64_t(g.sy)+g.sh;
        const uint64_t row=w*(ten?2u:1u);
        const uint64_t bytes=s.memory->getLength();
        const uint64_t alloc=native_legacy_surface_allocation(s.surface);
        return v.enabled() && v.tenBit==ten && g.sw && g.sh && w<=16384 && h<=16384 &&
            !((g.sx|g.sy|g.sw|g.sh)&1u) && !((v.yBase|v.uvBase)&63u) &&
            !((v.yPitch|v.uvPitch)&15u) && v.yPitch<=65535 && v.uvPitch<=65535 &&
            v.yPitch==layer.stride && v.yPitch>=row && v.uvPitch>=row &&
            v.yBase+h*v.yPitch<=v.uvBase && v.uvBase+(h/2)*v.uvPitch<=v.bytes &&
            v.bytes<=alloc && alloc<=bytes && bytes<=uint64_t(s.pages)*4096u;
    }
    // The display reads the linear planes after producer fences. A reused
    // slot is a translation cache, not evidence that the pixels are clean.
    // Use the descriptor's existing wire. A small physical span per call
    // keeps XNU on its range path and respects per-page cache attributes.
    static bool storeVideoRows(IOMemoryDescriptor *mem,uint64_t first,uint64_t end,uint64_t since) {
        if(!mem || first>=end || end>mem->getLength() || (mem->getFlags()&kIOMemoryRemote))return false;
        unsigned chunk=0;
        while(first<end) {
            if((chunk++&63u)==0 && videoStoreExpired(since))return false;
            const uint64_t left=4096u-(first&4095u);
            const uint64_t n=end-first<left ? end-first : left;
            if(mem->performOperation(kIOMemoryIncoherentIOStore,first,n)!=kIOReturnSuccess)return false;
            first+=n;
        }
        return true;
    }
    __attribute__((noinline)) static bool storeVideoPlanes(const DirectSlot &slot,const native_dpu::LayerDesc &layer,
                                                            uint64_t since) {
        const auto &v=layer.video;
        const auto &g=layer.geom;
        if(!videoExtentValid(slot,layer))return false;
        const uint64_t first=g.sy,last=first+g.sh;
        const uint64_t yBegin=v.yBase+first*v.yPitch,yEnd=v.yBase+last*v.yPitch;
        const uint64_t uvBegin=v.uvBase+(first/2)*v.uvPitch,uvEnd=v.uvBase+(last/2)*v.uvPitch;
        if(yEnd>v.uvBase || uvEnd>v.bytes || v.bytes>(64ull<<20))return false;
        const auto start=mach_absolute_time();
        if(!storeVideoRows(slot.memory,yBegin,yEnd,since) || !storeVideoRows(slot.memory,uvBegin,uvEnd,since))return false;
#if defined(__aarch64__)
        __asm__ volatile("dsb sy" ::: "memory");
#endif
        uint64_t ns=0;
        absolutetime_to_nanoseconds(mach_absolute_time()-start,&ns);
        const uint64_t us=ns/1000;
        auto *stats=native_legacy_video_store;
        __atomic_fetch_add(&stats[v.tenBit?1:0],1ull,__ATOMIC_RELAXED);
        __atomic_fetch_add(&stats[4],(yEnd-yBegin)+(uvEnd-uvBegin),__ATOMIC_RELAXED);
        __atomic_fetch_add(&stats[5],us,__ATOMIC_RELAXED);
        uint64_t peak=__atomic_load_n(&stats[6],__ATOMIC_RELAXED);
        while(peak<us && !__atomic_compare_exchange_n(&stats[6],&peak,us,true,__ATOMIC_RELAXED,__ATOMIC_RELAXED)) {}
        return true;
    }
    // Confirm the descriptor still names the mapping fenced by gpuWroteLayers.
    bool videoMappingsCurrent(const int *slots,const native_dpu::LayerDesc *layers,uint32_t count) const {
        for(unsigned l=0;l<count;++l) {
            if(!layers[l].active || !layers[l].video.enabled())continue;
            const int s=slots?slots[l]:-1;
            if(!ml || s<0 || unsigned(s)>=MultiLayerState::kMaxSlots ||
               !(ml->slotMask & (1u<<unsigned(s))) || !(ml->reservedSlotMask & (1u<<unsigned(s))))return false;
            const auto &v=ml->slots[s];
            const auto &key=layers[l].surface;
            if(!key.mappingSerial || ml->mappingSerial[s]!=key.mappingSerial || !key.first ||
               key.first!=v.physical || key.middle!=v.midPhysical || key.last!=v.lastPhysical ||
               key.anchorPa!=v.anchorPhysical || key.pages!=v.pages || key.iova!=v.iova ||
               v.iova!=layers[l].iova || !v.surface || native_legacy_surface_descriptor(v.surface)!=v.memory ||
               !videoExtentValid(v,layers[l]))return false;
        }
        return true;
    }
    bool prepareVideo(const NativeDpuBackendOps *ops,const native_dpu::LayerDesc *layers,uint32_t count,
                      const int *slots,const ValidatedPlan *plan) {
        const uint64_t start=mach_absolute_time();
        auto current=[&] {
            return ops==__atomic_load_n(&gDpuBackendOps,__ATOMIC_ACQUIRE) && backendActive &&
                displayHardwareReady() && videoMappingsCurrent(slots,layers,count);
        };
        if(!current()) {
            __atomic_fetch_add(&native_legacy_video_store[7],1ull,__ATOMIC_RELAXED);
            return false;
        }
        for(unsigned l=0;l<count;++l) {
            if(!layers[l].active || !layers[l].video.enabled())continue;
            const int s=slots[l];
            if(plan && !plan->layers[l].updated && !ml->needsWakeFrame && ml->shownSlots[l]==s &&
               ml->curLayerState[l].active && ml->curLayerState[l].video.enabled()) {
                __atomic_fetch_add(&native_legacy_video_store[2],1ull,__ATOMIC_RELAXED);
                continue;
            }
            if(!storeVideoPlanes(ml->slots[s],layers[l],start)) {
                __atomic_fetch_add(&native_legacy_video_store[3],1ull,__ATOMIC_RELAXED);
                return false;
            }
        }
        if(!current() || videoStoreExpired(start)) {
            __atomic_fetch_add(&native_legacy_video_store[7],1ull,__ATOMIC_RELAXED);
            return false;
        }
        return true;
    }
