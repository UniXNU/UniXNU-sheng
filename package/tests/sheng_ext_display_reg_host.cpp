// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for deferred ShengExternalDisplay registration and /arm-io/dispext0 gIODTPlane publication.
// Verifies that Ref_FB (display-subsystem + ext-display-subsystem nodes in gIODTPlane) matches Act_FB
// (registered IOMobileFramebufferLegacy services) across unplugged boot, DP hotplug cycles, already-plugged
// boot (including concurrent hotplug worker delivery), failure rollback, and dp-always-reg=1 override.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

static int gChecks = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        std::exit(1); \
    } \
    ++gChecks; \
} while (0)

namespace mock_iokit {

using IOOptionBits = uint32_t;
using SInt32 = int32_t;

struct IORegistryPlane {};
static IORegistryPlane gDTPlaneObj;
static const IORegistryPlane *const gIODTPlane = &gDTPlaneObj;

struct IOLock {
    std::mutex mu;
};
static std::vector<IOLock *> gAllLocks;
static IOLock *IOLockAlloc() {
    auto *l = new IOLock;
    gAllLocks.push_back(l);
    return l;
}
static void IOLockLock(IOLock *l) { l->mu.lock(); }
static void IOLockUnlock(IOLock *l) { l->mu.unlock(); }

static std::mutex gBootArgMu;
static std::map<std::string, uint32_t> gBootArgs;
static bool PE_parse_boot_argn(const char *name, void *val, size_t size) {
    std::lock_guard<std::mutex> g(gBootArgMu);
    auto it = gBootArgs.find(name ? name : "");
    if (it == gBootArgs.end() || !val || !size) return false;
    std::memset(val, 0, size);
    std::memcpy(val, &it->second, std::min(size, sizeof(uint32_t)));
    return true;
}

static std::atomic<unsigned> gLiveObjects{0};

class OSObject {
    std::atomic<int> refs_{1};
public:
    virtual ~OSObject() { --gLiveObjects; }
    OSObject() { ++gLiveObjects; }
    void retain() { refs_.fetch_add(1, std::memory_order_relaxed); }
    virtual void free() { delete this; }
    void release() {
        if (refs_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            free();
        }
    }
};

#define OSSafeReleaseNULL(p) do { if ((p) != nullptr) { (p)->release(); (p) = nullptr; } } while (0)

class OSData : public OSObject {
public:
    std::vector<uint8_t> bytes;
    static OSData *withBytes(const void *data, size_t len) {
        auto *d = new OSData;
        const auto *p = static_cast<const uint8_t *>(data);
        d->bytes.assign(p, p + len);
        return d;
    }
};

static OSObject gTrueObj;
static OSObject *const kOSBooleanTrue = &gTrueObj;

static std::mutex gDtMu;
class IORegistryEntry;
static IORegistryEntry *gArmIoDtNode = nullptr;

class IORegistryEntry : public OSObject {
public:
    std::string serviceName;
    std::string dtName;
    std::map<std::string, std::vector<uint8_t>> dataProps;
    std::map<std::string, bool> boolProps;
    std::vector<IORegistryEntry *> dtChildren;
    unsigned dtAttachCalls = 0;
    unsigned dtDetachCalls = 0;

    void setName(const char *n, const IORegistryPlane *plane = nullptr) {
        std::lock_guard<std::mutex> g(gDtMu);
        if (plane == gIODTPlane) dtName = n ? n : "";
        else serviceName = n ? n : "";
    }

    bool setProperty(const char *k, OSObject *obj) {
        std::lock_guard<std::mutex> g(gDtMu);
        if (obj == kOSBooleanTrue) {
            boolProps[k] = true;
            return true;
        }
        auto *d = dynamic_cast<OSData *>(obj);
        if (!d) return false;
        dataProps[k] = d->bytes;
        return true;
    }

    bool attachToParent(IORegistryEntry *parent, const IORegistryPlane *plane) {
        if (!parent || plane != gIODTPlane) return false;
        std::lock_guard<std::mutex> g(gDtMu);
        if (std::find(parent->dtChildren.begin(), parent->dtChildren.end(), this) == parent->dtChildren.end()) {
            parent->dtChildren.push_back(this);
        }
        ++dtAttachCalls;
        return true;
    }

    void detachFromParent(IORegistryEntry *parent, const IORegistryPlane *plane) {
        if (!parent || plane != gIODTPlane) return;
        std::lock_guard<std::mutex> g(gDtMu);
        auto it = std::find(parent->dtChildren.begin(), parent->dtChildren.end(), this);
        if (it != parent->dtChildren.end()) {
            parent->dtChildren.erase(it);
        }
        ++dtDetachCalls;
    }

    static IORegistryEntry *fromPath(const char *path, const IORegistryPlane *plane) {
        std::lock_guard<std::mutex> g(gDtMu);
        if (plane == gIODTPlane && path && std::strcmp(path, "/arm-io") == 0 && gArmIoDtNode) {
            gArmIoDtNode->retain();
            return gArmIoDtNode;
        }
        return nullptr;
    }
};

// Count Ref_FB exactly as userland IOMobileFramebuffer enumerates /arm-io children in gIODTPlane
// with device_type == "display-subsystem" or "ext-display-subsystem".
static unsigned countRefFbLocked() {
    if (!gArmIoDtNode) return 0;
    unsigned count = 0;
    for (IORegistryEntry *child : gArmIoDtNode->dtChildren) {
        auto it = child->dataProps.find("device_type");
        if (it == child->dataProps.end()) continue;
        const char *s = reinterpret_cast<const char *>(it->second.data());
        if (std::strcmp(s, "display-subsystem") == 0 || std::strcmp(s, "ext-display-subsystem") == 0) {
            ++count;
        }
    }
    return count;
}

static unsigned countRefFb() {
    std::lock_guard<std::mutex> g(gDtMu);
    return countRefFbLocked();
}

static bool hasDispext0InDt() {
    std::lock_guard<std::mutex> g(gDtMu);
    if (!gArmIoDtNode) return false;
    for (IORegistryEntry *child : gArmIoDtNode->dtChildren) {
        if (child->dtName == "dispext0") return true;
    }
    return false;
}

static std::atomic<unsigned> gRegisteredFbServices{0};

class IOService : public IORegistryEntry {
public:
    bool attached = false;
    bool started = false;
    unsigned regCalls = 0;
    IOOptionBits lastRegOptions = 0;

    virtual bool init() { return true; }
    virtual IOService *probe(IOService *, SInt32 *) { return this; }
    virtual bool attach(IOService *) { attached = true; return true; }
    virtual void detach(IOService *) { attached = false; }
    virtual bool start(IOService *) { started = true; return true; }
    virtual void stop(IOService *) { started = false; }
    virtual void registerService(IOOptionBits options = 0) {
        // When an external display registers, dispext0 MUST already be published in gIODTPlane
        // so Act_FB never exceeds Ref_FB during concurrent userland matching.
        CHECK(hasDispext0InDt());
        ++regCalls;
        lastRegOptions = options;
        gRegisteredFbServices.fetch_add(1, std::memory_order_acq_rel);
    }

    static IOService *gResourceService;
    static IOService *getResourceService() { return gResourceService; }
};
IOService *IOService::gResourceService = nullptr;

static bool gFailSuperStart = false;
static bool gFailPageListAlloc = false;
static IOOptionBits gSuperRegOptions = 0x5au;
static std::atomic<bool> gDpReadyAtBoot{false};
static std::atomic<void *> gHotplugCbCtx{nullptr};

class IOMobileFramebufferLegacy : public IOService {
public:
    bool start(IOService *provider) override {
        if (gFailSuperStart) return false;
        if (!IOService::start(provider)) return false;
        // Mirrors Apple's IOMobileFramebufferLegacy::start(), which calls virtual registerService()
        // synchronously inside start().
        this->registerService(gSuperRegOptions);
        return true;
    }
    void stop(IOService *provider) override {
        IOService::stop(provider);
    }
};

// --- Exact production registration & gIODTPlane publication logic under test ---

class ShengExternalDisplay;
static ShengExternalDisplay *volatile gExtInstance = nullptr;
static IOService *activeExternalDisplay = nullptr;
static IOService *activeExternalNub = nullptr;
static bool activeExternalDtAttached = false;
static IOLock *activeExternalDtLock = nullptr;

bool sheng_ext_display_is_registered(void);
void sheng_ext_display_publish_dt(void);

class ShengExternalDisplay : public IOMobileFramebufferLegacy {
    bool connected = false;
    bool serviceRegistered_ = false;
    bool allowServiceRegister_ = false;
    IOOptionBits deferredRegOptions_ = 0;
    uint64_t *pageList = nullptr;

public:
    void clearActiveInstance() {
        ShengExternalDisplay *expected = this;
        (void)__atomic_compare_exchange_n(&gExtInstance, &expected, nullptr, false,
                                          __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
    }

    void free() override {
        clearActiveInstance();
        delete[] pageList;
        pageList = nullptr;
        IOMobileFramebufferLegacy::free();
    }

    bool isServiceRegistered() const {
        return __atomic_load_n(&serviceRegistered_, __ATOMIC_ACQUIRE);
    }

    void stop(IOService *provider) override {
        gHotplugCbCtx.store(nullptr, std::memory_order_release);
        clearActiveInstance();
        IOMobileFramebufferLegacy::stop(provider);
    }

    void ensureServiceRegistered(IOOptionBits options = 0) {
        if (__atomic_exchange_n(&serviceRegistered_, true, __ATOMIC_ACQ_REL)) return;
        sheng_ext_display_publish_dt();
        IOService::registerService(options);
    }

    void handleHotplugOnGate(bool plug) {
        if (plug) {
            if (connected) return;
            connected = true;
            allowServiceRegister_ = true;
            ensureServiceRegistered(deferredRegOptions_);
        } else {
            connected = false;
        }
    }

    bool start(IOService *provider) override {
        __atomic_store_n(&gExtInstance, this, __ATOMIC_RELEASE);
        uint32_t alwaysReg = 0;
        if (PE_parse_boot_argn("dp-always-reg", &alwaysReg, sizeof(alwaysReg)) && alwaysReg != 0) {
            allowServiceRegister_ = true;
        }
        if (!IOMobileFramebufferLegacy::start(provider)) {
            clearActiveInstance();
            return false;
        }
        pageList = gFailPageListAlloc ? nullptr : new uint64_t[16];
        if (!pageList) {
            IOMobileFramebufferLegacy::stop(provider);
            clearActiveInstance();
            return false;
        }
        gHotplugCbCtx.store(this, std::memory_order_release);
        if (gDpReadyAtBoot.load(std::memory_order_acquire)) {
            handleHotplugOnGate(true);
        }
        return true;
    }

    void registerService(IOOptionBits options = 0) override {
        if (!allowServiceRegister_) {
            deferredRegOptions_ = options;
            return;
        }
        ensureServiceRegistered(options);
    }
};

IOService *sheng_external_display_allocate(void) {
    ShengExternalDisplay *inst = new ShengExternalDisplay;
    __atomic_store_n(&gExtInstance, inst, __ATOMIC_RELEASE);
    return inst;
}

bool sheng_ext_display_is_registered(void) {
    ShengExternalDisplay *inst = __atomic_load_n(&gExtInstance, __ATOMIC_ACQUIRE);
    return inst && inst->isServiceRegistered();
}

void sheng_ext_display_publish_dt(void) {
    if (activeExternalDtLock) IOLockLock(activeExternalDtLock);
    if (!activeExternalDtAttached && activeExternalNub) {
        IORegistryEntry *dtParent = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
        if (dtParent) {
            activeExternalNub->setName("dispext0", gIODTPlane);
            activeExternalDtAttached = activeExternalNub->attachToParent(dtParent, gIODTPlane);
            OSSafeReleaseNULL(dtParent);
        }
    }
    if (activeExternalDtLock) IOLockUnlock(activeExternalDtLock);
}

int sheng_ext_display_attach(void) {
    if (activeExternalDisplay) return 0;
    if (!activeExternalDtLock) activeExternalDtLock = IOLockAlloc();
    IOService *parent = IOService::getResourceService();
    IORegistryEntry *dtParent = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
    if (!parent || !dtParent) { OSSafeReleaseNULL(dtParent); return -2; }
    IOService *extDisp = sheng_external_display_allocate();
    IOService *extNub = new IOService;
    int rc = -3;
    if (extDisp && extNub && extDisp->init() && extNub->init()) {
        extNub->setName("ShengExternalFramebuffer");
        const char extType[] = "ext-display-subsystem";
        OSData *extTypeData = OSData::withBytes(extType, sizeof(extType));
        if (extNub->attach(parent) && extNub->start(parent)) {
            bool extDt = false;
            if (extTypeData && extNub->setProperty("device_type", extTypeData)) {
                extNub->setProperty("external", kOSBooleanTrue);
                extNub->setName("dispext0", gIODTPlane);
                extDt = extNub->attachToParent(dtParent, gIODTPlane);
            }
            SInt32 extScore = 0;
            bool extAttached = false, extStarted = false;
            if (extDt && extDisp->probe(extNub, &extScore) == extDisp) {
                extAttached = extDisp->attach(extNub);
                if (extAttached) extStarted = extDisp->start(extNub);
            }
            if (extStarted) {
                if (activeExternalDtLock) IOLockLock(activeExternalDtLock);
                activeExternalDisplay = extDisp;
                activeExternalNub = extNub;
                activeExternalDtAttached = extDt;
                extDisp = nullptr;
                extNub = nullptr;
                if (activeExternalDtAttached && !sheng_ext_display_is_registered()) {
                    activeExternalNub->detachFromParent(dtParent, gIODTPlane);
                    activeExternalDtAttached = false;
                }
                if (activeExternalDtLock) IOLockUnlock(activeExternalDtLock);
                rc = 0;
            } else {
                if (extAttached) extDisp->detach(extNub);
                if (extDt) extNub->detachFromParent(dtParent, gIODTPlane);
                extNub->stop(parent);
                extNub->detach(parent);
                rc = extDt ? (extAttached ? -6 : -5) : -4;
            }
        }
        OSSafeReleaseNULL(extTypeData);
    }
    OSSafeReleaseNULL(extDisp);
    OSSafeReleaseNULL(extNub);
    OSSafeReleaseNULL(dtParent);
    return rc;
}

struct HarnessFixture {
    IOService *resources = nullptr;
    IORegistryEntry *armIo = nullptr;
    IOService *builtinNub = nullptr;

    HarnessFixture() {
        gBootArgs.clear();
        gFailSuperStart = false;
        gFailPageListAlloc = false;
        gSuperRegOptions = 0x5au;
        gDpReadyAtBoot.store(false, std::memory_order_release);
        gHotplugCbCtx.store(nullptr, std::memory_order_release);
        gRegisteredFbServices.store(1u, std::memory_order_release); // Built-in panel registered (Act_FB = 1)

        resources = new IOService;
        IOService::gResourceService = resources;
        armIo = new IORegistryEntry;
        gArmIoDtNode = armIo;

        builtinNub = new IOService;
        const char mainType[] = "display-subsystem";
        OSData *d = OSData::withBytes(mainType, sizeof(mainType));
        builtinNub->setProperty("device_type", d);
        d->release();
        builtinNub->setName("gop-display", gIODTPlane);
        builtinNub->attachToParent(armIo, gIODTPlane);
        CHECK(countRefFb() == 1u);
    }

    ~HarnessFixture() {
        if (activeExternalDisplay) {
            activeExternalDisplay->stop(activeExternalNub);
            activeExternalDisplay->detach(activeExternalNub);
            OSSafeReleaseNULL(activeExternalDisplay);
        }
        if (activeExternalNub) {
            if (activeExternalDtAttached) {
                activeExternalNub->detachFromParent(armIo, gIODTPlane);
                activeExternalDtAttached = false;
            }
            activeExternalNub->stop(resources);
            activeExternalNub->detach(resources);
            OSSafeReleaseNULL(activeExternalNub);
        }
        builtinNub->detachFromParent(armIo, gIODTPlane);
        OSSafeReleaseNULL(builtinNub);
        gArmIoDtNode = nullptr;
        OSSafeReleaseNULL(armIo);
        IOService::gResourceService = nullptr;
        OSSafeReleaseNULL(resources);
        __atomic_store_n(&gExtInstance, nullptr, __ATOMIC_RELEASE);
    }
};

static void testUnpluggedBootAndHotplugCycles() {
    HarnessFixture fx;

    // 1. Default unplugged boot (dp-always-reg=0): dispext0 detached after probe+start -> Ref_FB == Act_FB == 1.
    CHECK(sheng_ext_display_attach() == 0);
    CHECK(activeExternalDisplay != nullptr && activeExternalNub != nullptr);
    CHECK(!sheng_ext_display_is_registered());
    CHECK(!hasDispext0InDt());
    CHECK(countRefFb() == 1u && gRegisteredFbServices.load() == 1u);
    CHECK(activeExternalDisplay->regCalls == 0u);
    CHECK(activeExternalNub->dtAttachCalls == 1u && activeExternalNub->dtDetachCalls == 1u);

    // Calling sheng_ext_display_attach() again is a no-op.
    CHECK(sheng_ext_display_attach() == 0);
    CHECK(countRefFb() == 1u && gRegisteredFbServices.load() == 1u);

    // 2. First DP hotplug: publishes dispext0 before IOService::registerService(deferredOptions) -> Ref_FB == Act_FB == 2.
    auto *ext = static_cast<ShengExternalDisplay *>(activeExternalDisplay);
    ext->handleHotplugOnGate(true);
    CHECK(sheng_ext_display_is_registered());
    CHECK(hasDispext0InDt());
    CHECK(countRefFb() == 2u && gRegisteredFbServices.load() == 2u);
    CHECK(ext->regCalls == 1u && ext->lastRegOptions == 0x5au);
    CHECK(activeExternalNub->dtAttachCalls == 2u && activeExternalNub->dtDetachCalls == 1u);

    // 3. Repeated hotplug cycles and explicit publish_dt calls are idempotent.
    sheng_ext_display_publish_dt();
    ext->handleHotplugOnGate(false);
    ext->handleHotplugOnGate(true);
    ext->handleHotplugOnGate(false);
    ext->handleHotplugOnGate(true);
    CHECK(sheng_ext_display_is_registered());
    CHECK(hasDispext0InDt());
    CHECK(countRefFb() == 2u && gRegisteredFbServices.load() == 2u);
    CHECK(ext->regCalls == 1u);
    CHECK(activeExternalNub->dtAttachCalls == 2u && activeExternalNub->dtDetachCalls == 1u);
}

static void testDpAlwaysRegOverride() {
    HarnessFixture fx;
    gBootArgs["dp-always-reg"] = 1u;
    gSuperRegOptions = 0x33u;

    // Opt-in dp-always-reg=1 keeps legacy eager registration and dispext0 DT node even while unplugged.
    CHECK(sheng_ext_display_attach() == 0);
    CHECK(sheng_ext_display_is_registered());
    CHECK(hasDispext0InDt());
    CHECK(countRefFb() == 2u && gRegisteredFbServices.load() == 2u);
    CHECK(activeExternalDisplay->regCalls == 1u && activeExternalDisplay->lastRegOptions == 0x33u);
    CHECK(activeExternalNub->dtAttachCalls == 1u && activeExternalNub->dtDetachCalls == 0u);

    // Later hotplug does not double-register or double-attach dispext0.
    auto *ext = static_cast<ShengExternalDisplay *>(activeExternalDisplay);
    ext->handleHotplugOnGate(true);
    CHECK(countRefFb() == 2u && gRegisteredFbServices.load() == 2u);
    CHECK(ext->regCalls == 1u && activeExternalNub->dtAttachCalls == 1u);
}

static void testAlreadyPluggedBootAndConcurrentHotplug() {
    // 1. Synchronous DP-ready-at-boot inside start().
    {
        HarnessFixture fx;
        gDpReadyAtBoot.store(true, std::memory_order_release);
        CHECK(sheng_ext_display_attach() == 0);
        CHECK(sheng_ext_display_is_registered());
        CHECK(hasDispext0InDt());
        CHECK(countRefFb() == 2u && gRegisteredFbServices.load() == 2u);
        CHECK(activeExternalDisplay->regCalls == 1u);
        CHECK(activeExternalNub->dtAttachCalls == 1u && activeExternalNub->dtDetachCalls == 0u);
    }

    // 2. Concurrent worker-thread hotplug racing with post-start check in sheng_ext_display_attach().
    for (unsigned iter = 0; iter < 128u; ++iter) {
        HarnessFixture fx;
        std::atomic<bool> stopPoll{false};
        std::thread worker([&]() {
            while (!stopPoll.load(std::memory_order_acquire)) {
                auto *inst = static_cast<ShengExternalDisplay *>(gHotplugCbCtx.load(std::memory_order_acquire));
                if (inst) {
                    inst->handleHotplugOnGate(true);
                    return;
                }
            }
        });
        CHECK(sheng_ext_display_attach() == 0);
        stopPoll.store(true, std::memory_order_release);
        worker.join();
        // Whether worker fired before, during, or after attach's post-start check,
        // once handleHotplugOnGate(true) runs, Ref_FB and Act_FB must both equal 2.
        static_cast<ShengExternalDisplay *>(activeExternalDisplay)->handleHotplugOnGate(true);
        CHECK(sheng_ext_display_is_registered());
        CHECK(hasDispext0InDt());
        CHECK(countRefFb() == 2u && gRegisteredFbServices.load() == 2u);
        CHECK(activeExternalDisplay->regCalls == 1u);
    }
}

static void testStartFailuresRollbackCleanly() {
    {
        HarnessFixture fx;
        gFailSuperStart = true;
        CHECK(sheng_ext_display_attach() == -6);
        CHECK(activeExternalDisplay == nullptr && activeExternalNub == nullptr);
        CHECK(!sheng_ext_display_is_registered());
        CHECK(!hasDispext0InDt());
        CHECK(countRefFb() == 1u && gRegisteredFbServices.load() == 1u);
    }
    {
        HarnessFixture fx;
        gFailPageListAlloc = true;
        CHECK(sheng_ext_display_attach() == -6);
        CHECK(activeExternalDisplay == nullptr && activeExternalNub == nullptr);
        CHECK(!sheng_ext_display_is_registered());
        CHECK(!hasDispext0InDt());
        CHECK(countRefFb() == 1u && gRegisteredFbServices.load() == 1u);
    }
}

} // namespace mock_iokit

int main() {
    // kOSBooleanTrue is a static OSObject (+1 live object).
    const unsigned baseLive = mock_iokit::gLiveObjects.load();
    mock_iokit::testUnpluggedBootAndHotplugCycles();
    mock_iokit::testDpAlwaysRegOverride();
    mock_iokit::testAlreadyPluggedBootAndConcurrentHotplug();
    mock_iokit::testStartFailuresRollbackCleanly();
    CHECK(mock_iokit::gLiveObjects.load() == baseLive);
    for (mock_iokit::IOLock *l : mock_iokit::gAllLocks) delete l;
    mock_iokit::gAllLocks.clear();
    mock_iokit::activeExternalDtLock = nullptr;
    std::printf("PASS sheng_ext_display_reg_host (%d checks)\n", gChecks);
    return 0;
}
