// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included inside the sheng macOS build of NativeLegacyDisplay.

    OSDictionary *singleLayerLimit; // zero-allocated by IOKit, retained through fallback
    static bool canCompress(uint64_t caps) {
        return (caps & (native_dpu::kCapUbwcDirect|native_dpu::kCapUbwcCompanion)) &&
            &native_dpu_ubwc_ready && native_dpu_ubwc_ready();
    }
    static bool canRouteVideo(uint64_t caps) {
        return NATIVE_LEGACY_HAS_PLANAR_IOSURFACE && (caps & native_dpu::kCapYuvNv12P010) &&
               (caps & native_dpu::kCapVideoCpuStore) && nativeYuvPlaneBindingsPresent();
    }
    static bool useDedicatedCursor(unsigned layers,uint64_t caps) {
        return layers==4u && (caps & native_dpu::kCapDedicatedCursor);
    }
    static unsigned backendLayerCount(const NativeDpuBackendOps *ops) {
        if(!ops || !(ops->capabilities & native_dpu::kCapMultiLayer))return 1u;
        unsigned dpuLayers=0;
        const bool hasDpuLayersArg=PE_parse_boot_argn("dpu-layers",&dpuLayers,sizeof(dpuLayers));
        if(!hasDpuLayersArg)dpuLayers=nativeDpuBackendDefaultLayers(ops);
        if(dpuLayers>native_dpu::kMaxLayers)dpuLayers=native_dpu::kMaxLayers;
        if(nativeDpuBackendHasV2(ops) && ops->defaultMaxLayers && dpuLayers>ops->defaultMaxLayers)
            dpuLayers=ops->defaultMaxLayers;
        if(dpuLayers<1u)dpuLayers=1u;
        return dpuLayers;
    }
    void publishInitialLayerProperties() {
        unsigned mode=2;PE_parse_boot_argn("dpu-scanout",&mode,sizeof(mode));
        const auto *ops=__atomic_load_n(&gDpuBackendOps,__ATOMIC_ACQUIRE);
        const unsigned layers=backendLayerCount(ops);
        if(mode<2 || !&native_ufs_dpu_map || !&native_ufs_dpu_state ||
           !(native_ufs_dpu_state>>31) || !primary || layers<2u) {
            publishSingleLayerFallback();
            return;
        }
        const uint64_t caps=ops->capabilities;
        publishLayerCapabilities(layers,canCompress(caps),canRouteVideo(caps),useDedicatedCursor(layers,caps));
    }
    bool publishCursorPlane(bool dedicated) {
        if(!dedicated) {
            removeProperty("IOMFBSupportsGPLite");
            return setProperty("CursorPlane",1ULL,32);
        }
        return setProperty("IOMFBSupportsGPLite",kOSBooleanTrue) && setProperty("CursorPlane",3ULL,32);
    }
    void publishOneLayer() {
        // Reserve the immutable fallback before ever publishing multiple
        // layers. Downgrading then needs no new dictionary or OSNumber.
        auto *limit=oneLayerLimit();
        if(!limit || !setProperty("IOMFBNumLayers",limit)) {
            removeProperty("IOMFBNumLayers");
            if(limit && !setProperty("IOMFBNumLayers",limit))removeProperty("IOMFBNumLayers");
        }
        removeProperty("CursorPlane");
        removeProperty("IOMFBSupportsGPLite");
    }
    OSDictionary *oneLayerLimit() {
        auto *limit=__atomic_load_n(&singleLayerLimit,__ATOMIC_ACQUIRE);
        if(limit)return limit;
        OSDictionary *layers=OSDictionary::withCapacity(2);
        OSNumber *count=OSNumber::withNumber(1ULL,32);
        const bool ready=layers && count && layers->setObject("MaxNumLayers",count) &&
            layers->setObject("FullFrameRequired",count);
        OSSafeReleaseNULL(count);
        if(ready && __atomic_compare_exchange_n(&singleLayerLimit,&limit,layers,false,
                                               __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return layers;
        OSSafeReleaseNULL(layers);
        return limit;
    }
    // The compositor can query these on first open. Use the same format
    // limits there, at backend activation, and after a capability downgrade.
    void publishLayerFormats(bool compression,bool yuv) {
        constexpr uint64_t kMaxComp=64ULL<<20;
        if(compression) {
            setProperty("IOMFBMaxCompressedSizeInBytes",kMaxComp,64);
            setProperty("IOMFBCompressionSupport",1ULL,32);
            setProperty("IOMFBAsyncRGBCompressionSupport",0ULL,32);
        } else {
            removeProperty("IOMFBMaxCompressedSizeInBytes");
            removeProperty("IOMFBCompressionSupport");
            removeProperty("IOMFBAsyncRGBCompressionSupport");
        }
        if(auto *orig=OSDynamicCast(OSDictionary,getProperty("IOMFBMaxSrcPixels"))) {
            if(auto *copy=OSDictionary::withDictionary(orig)) {
                bool ready=true;
                if(compression) {
                    OSNumber *nBytes=OSNumber::withNumber(kMaxComp,64);
                    OSNumber *nComp=OSNumber::withNumber(1ULL,32);
                    OSNumber *nAsync=OSNumber::withNumber(0ULL,32);
                    ready=nBytes && nComp && nAsync &&
                        copy->setObject("IOMFBMaxCompressedSizeInBytes",nBytes) &&
                        copy->setObject("IOMFBCompressionSupport",nComp) &&
                        copy->setObject("IOMFBAsyncRGBCompressionSupport",nAsync);
                    OSSafeReleaseNULL(nBytes);OSSafeReleaseNULL(nComp);OSSafeReleaseNULL(nAsync);
                } else {
                    copy->removeObject("IOMFBMaxCompressedSizeInBytes");
                    copy->removeObject("IOMFBCompressionSupport");
                    copy->removeObject("IOMFBAsyncRGBCompressionSupport");
                }
                if(ready)setProperty("IOMFBMaxSrcPixels",copy);
                copy->release();
            }
        }
        if(auto *orig=OSDynamicCast(OSDictionary,getProperty("IOMFBScalingLimits"))) {
            if(auto *copy=OSDictionary::withDictionary(orig)) {
                if(yuv) {
                    OSNumber *ratio=OSNumber::withNumber(4ULL,32);
                    yuv=ratio && copy->setObject("YUVLayer_MinScaleFraction",ratio) &&
                        copy->setObject("YUVLayer_MaxScale",ratio);
                    OSSafeReleaseNULL(ratio);
                }
                if(!yuv) {
                    copy->removeObject("YUVLayer_MinScaleFraction");
                    copy->removeObject("YUVLayer_MaxScale");
                }
                if(!setProperty("IOMFBScalingLimits",copy))yuv=false;
                copy->release();
            } else yuv=false;
        } else yuv=false;
        if(yuv) {
            yuv=setProperty("IOMFBYUVPackedUnSupported",kOSBooleanTrue) &&
                setProperty("IOMFBYUV420UnSupported",kOSBooleanFalse) &&
                setProperty("IOMFBYUVSupportKey",kOSBooleanTrue);
        }
        if(!yuv) {
            removeProperty("IOMFBYUVSupportKey");
            removeProperty("IOMFBYUVPackedUnSupported");
            setProperty("IOMFBYUV420UnSupported",kOSBooleanTrue);
        }
    }
    void publishLayerCapabilities(unsigned layers,bool compression,bool yuv,bool dedicated) {
        OSDictionary *dict=OSDictionary::withCapacity(1);
        OSNumber *count=OSNumber::withNumber(uint64_t(layers),32);
        bool ready=oneLayerLimit() && dict && count && dict->setObject("MaxNumLayers",count) &&
            setProperty("IOMFBDisableFlip",kOSBooleanTrue);
        if(ready) {
            ready=publishCursorPlane(dedicated);
            if(ready)publishLayerFormats(compression,yuv);
        }
        const bool published=ready && setProperty("IOMFBNumLayers",dict);
        OSSafeReleaseNULL(count);OSSafeReleaseNULL(dict);
        if(!published)publishSingleLayerFallback();
    }
    void publishSingleLayerFallback() {
        publishOneLayer();
        removeProperty("IOMFBDisableFlip");
        publishLayerFormats(false,false);
    }
    void publishMultiLayerProperties() {
        if(!ml)return;
        if(ml->maxLayers==1u){publishSingleLayerFallback();return;}
        publishLayerCapabilities(ml->maxLayers,ml->ubwcEnabled,ml->yuvEnabled,ml->dedicatedCursor);
    }
