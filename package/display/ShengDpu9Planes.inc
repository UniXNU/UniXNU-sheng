// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included inside the sheng macOS build of NativeLegacyDisplay.

    // Stack-local evidence for one validation, never retained by the queue.
    struct PlaneObservation {
        uint32_t updates=0,video=0,detail=0;
        bool trimmed=false;
        void record(bool accepted,unsigned reason,uint32_t active) const {
            auto inc=[](unsigned n){__atomic_fetch_add(&native_legacy_plane_stats[n],1u,__ATOMIC_RELAXED);};
            for(unsigned i=0;i<native_dpu::kMaxLayers;++i) {
                if(updates & (1u<<i))inc(i);
                if(video & (1u<<i))inc(4u+i);
            }
            if(video)inc(accepted?8u:9u);
            if(trimmed && accepted)__atomic_fetch_add(&sheng_plane_why_v1[sheng_video_why::Trimmed],1u,__ATOMIC_RELAXED);
            if(!accepted) {
                if(reason>=1u && reason<=4u)inc(9u+reason);
                if(detail>=14u && detail<=18u)inc(detail);
            } else {
                const unsigned count=static_cast<unsigned>(__builtin_popcount(active));
                if(count==3u || count==4u)inc(16u+count);
            }
        }
        // Runs only for a video plane that was already refused. Reads the same surface fields again,
        // in the same order, to name the check that failed. The row shows the crop the compositor asked for.
        static void explain(OSObject *surface,uint32_t format,const native_dpu::Geometry &g,const native_dpu::Geometry &asked) {
            namespace why=sheng_video_why;
            uint32_t bits=0,attribute=0;
            const unsigned reason=videoReason(surface,format,g,bits,attribute);
            const uint32_t last[]={asked.sx,asked.sy,asked.sw,asked.sh,asked.dw,asked.dh,format,bits,attribute,
                                   __atomic_load_n(&native_legacy_plane_stats[8],__ATOMIC_RELAXED)};
            static_assert(sizeof(last)==(why::Trimmed-why::Reasons)*sizeof(uint32_t),"one value per detail word");
            for(unsigned i=why::Reasons;i<why::Trimmed;++i)
                __atomic_store_n(&sheng_plane_why_v1[i],last[i-why::Reasons],__ATOMIC_RELAXED);
            __atomic_fetch_add(&sheng_plane_why_v1[reason<why::Reasons?reason:why::Other],1u,__ATOMIC_RELEASE);
        }
        static unsigned videoReason(OSObject *surface,uint32_t format,const native_dpu::Geometry &g,
                                    uint32_t &bits,uint32_t &attribute) {
            namespace why=sheng_video_why;
            if(!nativeYuvPlaneBindingsPresent() || !surface || native_legacy_surface_planes(surface)!=2u)return why::Planes;
            IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
            if(!memory || !memory->metaCast("IOMemoryDescriptor") || (memory->getFlags()&kIOMemoryRemote))return why::Memory;
            const uint64_t bytes=native_legacy_surface_allocation(surface);
            if(bytes>memory->getLength() || memory->getLength()>(64ull<<20))return why::Memory;
            native_dpu::VideoPlane plane[2]={};
            for(unsigned i=0;i<2u;++i)
                plane[i]={native_legacy_surface_plane_offset(surface,i),native_legacy_surface_plane_stride(surface,i),
                          native_legacy_surface_plane_width(surface,i),native_legacy_surface_plane_height(surface,i),
                          native_legacy_surface_plane_element(surface,i),native_legacy_surface_plane_size(surface,i)};
            // True when the attribute is absent or one of the names the driver knows.
            auto known=[&](const char *key,uint32_t &seed,const char *const *names,unsigned count) {
                OSObject *value=native_legacy_surface_copy_value(surface,key,&seed);
                if(!value)return true;
                auto *text=OSDynamicCast(OSString,value);
                bool match=false;
                for(unsigned i=0;text && i<count && !match;++i)match=text->isEqualTo(names[i]);
                if(!match)attribute=text?why::hash(text->getCStringNoCopy()):1u;
                value->release();
                return match;
            };
            static const char *const matrices[]={"ITU_R_601_4","ITU_R_709_2","ITU_R_2020"};
            static const char *const transfers[]={"ITU_R_709_2","sRGB","ITU_R_2020","SMPTE_240M_1995","Linear",
                                                  "SMPTE_ST_2084_PQ","ITU_R_2100_HLG"};
            uint32_t matrixSeed=0,transferSeed=0;
            const bool matrixKnown=known("YCbCrMatrix",matrixSeed,matrices,3);
            const uint32_t matrixAttribute=attribute;
            attribute=0;
            if(!known("TransferFunction",transferSeed,transfers,7))return why::Transfer;
            attribute=matrixAttribute;
            if(matrixSeed!=transferSeed)return why::Seed;
            return why::shape(format,g,plane,bytes,matrixKnown?709u:0u,bits);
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
