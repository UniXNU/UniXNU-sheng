// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the real early and activated display publishers with a small IORegistry mock.
#include "NativeDpuBackend.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

using Values = std::map<std::string,uint64_t>;
struct OSNumber {
    uint64_t value;
    static OSNumber *withNumber(uint64_t value, unsigned) { return new OSNumber{value}; }
    void release() { delete this; }
};
struct OSDictionary {
    Values values;
    static OSDictionary *withCapacity(unsigned) { return new OSDictionary; }
    static OSDictionary *withDictionary(const OSDictionary *d) { return new OSDictionary(*d); }
    bool setObject(const char *name, OSNumber *value) { values[name]=value->value; return true; }
    void removeObject(const char *name) { values.erase(name); }
    void release() { delete this; }
};
#define OSDynamicCast(type, obj) static_cast<type *>(obj)
#define OSSafeReleaseNULL(obj) do { if (obj) (obj)->release(); (obj)=nullptr; } while (0)
#define NATIVE_LEGACY_HAS_PLANAR_IOSURFACE 1
constexpr bool kOSBooleanTrue=true, kOSBooleanFalse=false;
static const NativeDpuBackendOps *gDpuBackendOps;
static bool planar=true;
static bool nativeYuvPlaneBindingsPresent() { return planar; }
static bool native_dpu_ubwc_ready() { return true; }
static uint32_t native_ufs_dpu_state=1u<<31;
static void native_ufs_dpu_map() {}
static unsigned requested=0;
static bool PE_parse_boot_argn(const char *arg, unsigned *value, size_t) {
    if (!requested || strcmp(arg,"dpu-layers")) return false;
    *value=requested;
    return true;
}
struct Registry {
    bool primary=true;
    struct State {unsigned maxLayers;bool ubwcEnabled,yuvEnabled,dedicatedCursor;} *ml=nullptr;
    Values flags;
    std::map<std::string,OSDictionary> dictionaries;
    std::string fail;
    std::string last;
    OSDictionary *getProperty(const char *key) {
        return dictionaries.count(key)?&dictionaries.at(key):nullptr;
    }
    void removeProperty(const char *key) { flags.erase(key); dictionaries.erase(key); }
    bool setProperty(const char *key, OSDictionary *value) {
        if (fail==key) { fail.clear();return false; }
        dictionaries[key]=*value;
        last=key;
        return true;
    }
    bool setProperty(const char *key, uint64_t value, unsigned=0) {
        if (fail==key) { fail.clear();return false; }
        flags[key]=value;
        last=key;
        return true;
    }
#include "ShengDpu9Layers.inc"
    ~Registry() { OSSafeReleaseNULL(singleLayerLimit); }
    uint64_t count() const { return dictionaries.at("IOMFBNumLayers").values.at("MaxNumLayers"); }
    void checkFallback() const {
        assert(count()==1 && dictionaries.at("IOMFBNumLayers").values.at("FullFrameRequired")==1);
        for (const auto key : {"CursorPlane","IOMFBSupportsGPLite","IOMFBDisableFlip",
                               "IOMFBYUVSupportKey","IOMFBCompressionSupport"})
            assert(!flags.count(key));
        assert(!dictionaries.at("IOMFBScalingLimits").values.count("YUVLayer_MaxScale"));
        assert(!dictionaries.at("IOMFBMaxSrcPixels").values.count("IOMFBCompressionSupport"));
    }
};
int main() {
    using namespace native_dpu;
    NativeDpuBackendOps ops{};
    ops.abiVersion=kBackendAbiVersionV2;
    ops.structSize=sizeof(ops);
    ops.capabilities=kCapDefaultMultiLayer|kCapMultiLayer|kCapDedicatedCursor|
        kCapYuvNv12P010|kCapVideoCpuStore|kCapUbwcDirect;
    ops.defaultMaxLayers=4;
    Registry d{};
    d.dictionaries["IOMFBScalingLimits"].values["RGBLayer_MaxScale"]=1;
    d.dictionaries["IOMFBMaxSrcPixels"].values["pixels"]=1024;
    d.publishInitialLayerProperties();
    d.checkFallback();
    gDpuBackendOps=&ops;
    d.publishInitialLayerProperties();
    assert(d.count()==4 && d.flags.at("CursorPlane")==3 && d.flags.at("IOMFBSupportsGPLite"));
    assert(d.flags.at("IOMFBYUVSupportKey") && !d.flags.at("IOMFBYUV420UnSupported"));
    assert(d.dictionaries.at("IOMFBScalingLimits").values.at("YUVLayer_MaxScale")==4);
    assert(d.last=="IOMFBNumLayers");
    planar=false;
    d.publishInitialLayerProperties();
    assert(!d.flags.count("IOMFBYUVSupportKey"));
    planar=true;
    ops.capabilities &= ~kCapVideoCpuStore;
    d.publishInitialLayerProperties();
    assert(!d.flags.count("IOMFBYUVSupportKey"));
    ops.capabilities |= kCapVideoCpuStore;
    ops.defaultMaxLayers=3;
    requested=4;
    d.publishInitialLayerProperties();
    assert(d.count()==3 && d.flags.at("CursorPlane")==1 && !d.flags.count("IOMFBSupportsGPLite"));
    requested=2;
    d.publishInitialLayerProperties();
    assert(d.count()==2 && d.flags.at("CursorPlane")==1);
    requested=1;
    d.publishInitialLayerProperties();
    d.checkFallback();
    Registry::State state{4,true,true,true};
    d.ml=&state;
    d.publishMultiLayerProperties();
    assert(d.count()==4 && d.flags.at("CursorPlane")==3 && d.flags.at("IOMFBYUVSupportKey"));
    for (auto key : {"IOMFBSupportsGPLite","CursorPlane","IOMFBNumLayers"}) {
        d.fail=key;
        d.publishMultiLayerProperties();
        d.checkFallback();
    }
    assert(d.dictionaries.at("IOMFBScalingLimits").values.at("RGBLayer_MaxScale")==1);
    // Verify FetchLayout::cursorMovedFrom supports underlay 3-layer (slot 0 inactive) on slot 3,
    // while keeping slot 0 required for legacy 2-layer cursor on slot 1.
    {
        FetchLayout a{}, b{};
        a.active[1] = a.active[2] = a.active[3] = true;
        a.format[1] = a.format[3] = kFmtBgra8;
        a.format[2] = kFmtNv12Video;
        a.stride[1] = 3048u * 4u; a.stride[2] = 1920u; a.stride[3] = 64u * 4u;
        a.geom[1] = {0, 0, 3048, 2032, 0, 0, 3048, 2032};
        a.geom[2] = {0, 0, 1920, 1080, 100, 100, 1280, 720};
        a.geom[3] = {0, 0, 64, 64, 200, 200, 64, 64};
        a.video[2] = {0, 1920u * 1080u, 1920, 1920, 1920u * 1080u * 3u / 2u, 709, false, false, 0};
        b = a;
        b.geom[3].dx = 216;
        assert(b.cursorMovedFrom(a, 3u));
        assert(!b.cursorMovedFrom(a, 1u));
        FetchLayout l1{}, l2{};
        l1.active[1] = true; l1.format[1] = kFmtBgra8; l1.stride[1] = 256;
        l1.geom[1] = {0, 0, 64, 64, 10, 10, 64, 64};
        l2 = l1; l2.geom[1].dx = 20;
        assert(!l2.cursorMovedFrom(l1, 1u));
    }
    std::puts("PASS sheng early and live properties, layer caps, explicit opt-out, underlay cursorMovedFrom and failed publication");
}
