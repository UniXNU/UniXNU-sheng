// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Lenovo Legion Tab Y700 Gen 5 (TB323FU / baldur, SM8850P / Kaanapali)
 * sheng adaptation (SM8550, Hexagon v73)
 * Virtual Apple Neural Engine IOKit device ("AppleVirtIONeuralEngineDevice")
 * bridging stock macOS 27.3 AppleNeuralEngine.framework (_ANEVirtualClient)
 * to native-aned (legacy baldur-aned) for userspace dispatch.
 *
 * Opt in with native-ane=1 or hw.native_ane_enable=1. The legacy boot
 * argument baldur-ane is used only when native-ane is absent.
 * Deferred MetaClass constructor (__GLOBAL__sub_I_BaldurVirtAne.cpp); zero
 * allocations or threads when disabled; rejects WindowServer synchronous calls.
 */
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>

#include <libkern/OSKextLib.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSString.h>

#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <mach/kmod.h>
#include <mach/mach_time.h>

#include <pexpert/pexpert.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include "BaldurVirtAne.h"

extern "C" {
extern IOReturn (*baldur_ane_scratch_call)(IOUserClient *, IOExternalMethodArguments *);
extern void (*baldur_ane_scratch_drop)(IOUserClient *, uint32_t);
IOReturn baldur_ane_prepare_surface(IOUserClient *, IOExternalMethodArguments *);
void          proc_selfname(char *, int);
int           proc_selfpid(void);
ipc_space_t   get_task_ipcspace(task_t task);
kern_return_t mach_port_deallocate(ipc_space_t space, mach_port_name_t name);
}
extern kmod_info_t g_kernel_kmod_info;

extern "C" void baldur_ane_meta_init(void)
    __asm__("__GLOBAL__sub_I_BaldurVirtAne.cpp");

class AppleVirtIONeuralEngineDevice;
class AppleVirtIONeuralEngineDeviceUserClient;

using AneDevice = AppleVirtIONeuralEngineDevice;
using AneUC     = AppleVirtIONeuralEngineDeviceUserClient;

enum BanState : uint32_t {
    BAN_FREE = 0U,
    BAN_FILLING,
    BAN_PENDING,
    BAN_RUNNING,
    BAN_DONE,
    BAN_ABANDONED
};

struct BanRequest {
    uint64_t id;
    uint64_t clientID;
    uint32_t selector;
    uint32_t state;
    uint32_t inputSize;
    uint32_t outputSize;
    IOReturn status;
    AneUC   *owner;

    bool     surfPending;
    uint32_t surfOp;
    uint32_t surfId;
    uint32_t surfLen;
    uint64_t surfOff;
    uint8_t *surfBuf;
    uint64_t surfTotalSize;
    IOReturn surfStatus;
};

static IOLock    *gLock;
static AneDevice *gDevice;
static AneUC     *gDaemon;

static uint64_t gNextID;
static uint64_t gGeneration;

static uint32_t gEnabled;
static uint32_t gPublishing;
static uint32_t gMetaState;
static uint32_t gBootstrapReady;
static uint32_t gTimeoutMs = BAN_REQUEST_MS;

static uint32_t gCalls00;
static uint32_t gCalls0f;
static uint32_t gCalls12;
static uint32_t gCallsRelay;
static uint32_t gOkRelay;
static uint32_t gErrRelay;
static uint32_t gTimeoutRelay;
static uint32_t gWsReject;
static uint32_t gSurfIoOk;
static uint32_t gSurfIoErr;
static uint64_t gShortCalls, gShortTime, gShortRelay, gFastReplies, gLateReplies;
static unsigned gScratchDepth=4;
static unsigned gPoolEnabled=1;
static uint32_t gPinned, gUnmapped, gRemapped;
static uint32_t gPrepSeen, gPrepHit, gPrepNew, gPrepFail, gPrepArmed, gPrepNamed;

static inline BanMailbox *mailbox(BanSharedSlot *q)
{
    return reinterpret_cast<BanMailbox *>(
        reinterpret_cast<BanPayload *>(q+BAN_SLOT_COUNT)+BAN_SLOT_COUNT);
}

/* ---- macOS 27.3 IOSurfaceRootUserClient helpers (mirrors VtHost.cpp) ---- */

namespace {
constexpr uint32_t kSurfLockResultBytes = 0xc68U;
enum : uint32_t {
    kSurfSelRelease        = 1U,
    kSurfSelLookup         = 4U,
    kSurfSelLookupFromPort = 0x22U,
    kSurfSelCreatePort     = 0x23U,
    kSurfTrapRelease       = 4U,
    kSurfTrapDestroyMap    = 5U,
};

IOService *aneSurfaceRoot()
{
    static IOService *root = nullptr;
    if (!root) {
        OSDictionary *matching = IOService::serviceMatching("IOSurfaceRoot");
        IOService *found = matching ? IOService::waitForMatchingService(matching, 1000000000ULL) : nullptr;
        OSSafeReleaseNULL(matching);
        if (found && !OSCompareAndSwapPtr(nullptr, found, &root)) {
            found->release();
        }
    }
    return root;
}

IOUserClient *aneOpenSurfaceClient(task_t task)
{
    IOService *root = aneSurfaceRoot();
    if (!root) return nullptr;
    IOUserClient *client = nullptr;
    const IOReturn r = root->newUserClient(task, task, 0, nullptr, &client);
    if (r != kIOReturnSuccess) {
        OSSafeReleaseNULL(client);
        return nullptr;
    }
    return client;
}

IOUserClient *aneProcessSurfaceClient(int pid)
{
    IOService *root = aneSurfaceRoot();
    OSIterator *clients = root ? root->getClientIterator() : nullptr;
    if (!clients) return nullptr;
    char prefix[24];
    snprintf(prefix, sizeof(prefix), "pid %d,", pid);
    const size_t plen = strlen(prefix);
    IOUserClient *found = nullptr;
    while (OSObject *obj = clients->getNextObject()) {
        IOUserClient *client = OSDynamicCast(IOUserClient, obj);
        OSString *creator = client ? OSDynamicCast(OSString, client->getProperty(kIOUserClientCreatorKey)) : nullptr;
        if (creator && strncmp(creator->getCStringNoCopy(), prefix, plen) == 0) {
            found = client;
            found->retain();
            break;
        }
    }
    clients->release();
    return found;
}

IOReturn aneSurfaceMethod(IOUserClient *client, uint32_t selector,
                          const uint64_t *input, uint32_t inputCount,
                          uint64_t *output, uint32_t outputCount,
                          void *structure, uint32_t structureSize)
{
    IOExternalMethodArguments args = {};
    args.version = kIOExternalMethodArgumentsCurrentVersion;
    args.selector = selector;
    args.scalarInput = input;
    args.scalarInputCount = inputCount;
    args.scalarOutput = output;
    args.scalarOutputCount = outputCount;
    args.structureOutput = structure;
    args.structureOutputSize = structureSize;
    IOUserClient2022 *c2022 = OSDynamicCast(IOUserClient2022, client);
    return c2022
        ? c2022->externalMethod(selector, reinterpret_cast<IOExternalMethodArgumentsOpaque *>(&args))
        : client->callExternalMethod(selector, &args);
}

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
IOReturn aneSurfaceTrap(IOUserClient *client, uint32_t index, uint32_t id)
{
    IOService *target = nullptr;
    IOExternalTrap *trap = client ? client->getTargetAndTrapForIndex(&target, index) : nullptr;
    if (!trap || !target || !trap->func) return kIOReturnUnsupported;
    IOTrap func = trap->func;
    return (target->*func)(reinterpret_cast<void *>(static_cast<uintptr_t>(id)),
                           nullptr, nullptr, nullptr, nullptr, nullptr);
}
#endif

void aneReleaseSurface(IOUserClient *client, uint32_t id)
{
    if (!client || !id) return;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    IOReturn r = aneSurfaceTrap(client, kSurfTrapRelease, id);
    if (r == kIOReturnSuccess) {
        (void)aneSurfaceTrap(client, kSurfTrapDestroyMap, id);
    }
#else
    const uint64_t input = id;
    (void)aneSurfaceMethod(client, kSurfSelRelease, &input, 1U, nullptr, 0U, nullptr, 0U);
#endif
}

bool aneLookupSurface(IOUserClient *client, uint32_t id,
                      uint64_t &baseOut, uint64_t &sizeOut,
                      IOUserClient *holder, IOReturn *errOut)
{
    baseOut = 0ULL;
    sizeOut = 0ULL;
    auto *result = static_cast<uint8_t *>(IOMallocData(kSurfLockResultBytes));
    if (!result) {
        if (errOut) *errOut = kIOReturnNoMemory;
        return false;
    }
    bzero(result, kSurfLockResultBytes);

    IOReturn status = kIOReturnError;
    if (holder) {
        const uint64_t create[2] = { id, 0ULL };
        uint64_t port = 0ULL;
        status = aneSurfaceMethod(holder, kSurfSelCreatePort, create, 2U, &port, 1U, nullptr, 0U);
        if (status == kIOReturnSuccess) {
            status = aneSurfaceMethod(client, kSurfSelLookupFromPort, &port, 1U,
                                      nullptr, 0U, result, kSurfLockResultBytes);
            (void)mach_port_deallocate(get_task_ipcspace(current_task()),
                                       static_cast<mach_port_name_t>(port));
        }
    } else {
        const uint64_t input = id;
        status = aneSurfaceMethod(client, kSurfSelLookup, &input, 1U,
                                  nullptr, 0U, result, kSurfLockResultBytes);
    }
    if (errOut) *errOut = status;

    bool ok = (status == kIOReturnSuccess);
    if (ok) {
        uint64_t base = 0ULL, allocSize = 0ULL, viewOffset = 0ULL;
        uint64_t rows = 0ULL, rowBytes = 0ULL;
        uint32_t outId = 0U;
        memcpy(&base, result + 0x00U, sizeof(base));
        memcpy(&outId, result + 0x18U, sizeof(outId));
        memcpy(&allocSize, result + 0x20U, sizeof(allocSize));
        /* 26C5035r IOSurfaceRoot lookup returns the allocation mapping.
         * E5RT can pack many distinct IOSurface IDs in the same allocation.
         * Match IOSurfaceGetBaseAddress before applying the per-call offset.
         * The physical row width bounds a byte view, not a tensor stride. */
        memcpy(&rows, result + 0x30U, sizeof(rows));
        memcpy(&rowBytes, result + 0x38U, sizeof(rowBytes));
        memcpy(&viewOffset, result + 0x40U, sizeof(viewOffset));
        ok = (outId == id && base != 0ULL && viewOffset < allocSize &&
              base <= UINT64_MAX - allocSize);
        if (ok) {
            baseOut = base + viewOffset;
            sizeOut = allocSize - viewOffset;
            if (rowBytes && rows && rows <= sizeOut / rowBytes)
                sizeOut = rows * rowBytes;
        } else {
            aneReleaseSurface(client, id);
        }
    }
    IOFreeData(result, kSurfLockResultBytes);
    return ok;
}
} /* namespace */

class AppleVirtIONeuralEngineDevice : public IOService {
    OSDeclareDefaultStructors(AppleVirtIONeuralEngineDevice)

public:
    IOReturn newUserClient(
        task_t task,
        void *security,
        UInt32 type,
        OSDictionary *properties,
        IOUserClient **handler) override;
};

/* A spare is a fresh or newly mapped, cleared scratch allocation. Its
 * caller, connection and serialized name/size dictionary must match.
 * Issued IDs go through the normal release and map destruction traps. */
struct AneScratch {
    struct Key {
        uint32_t words[22];
    };
    struct Spare {
        Key key;
        uint32_t id;
        alignas(8) uint8_t result[kSurfLockResultBytes];
    } slots[4];
    struct Seen {
        Key key;
        uint32_t id;
        bool prepared;
    } last[4];
    unsigned cursor;
    uint64_t tid, until;
    IOUserClient *client;

    static bool plain(const Key &k)
    {
        const uint32_t *w=k.words;
        // IOSurfaceCreate adds the caller's image name. Both key orders
        // occur with CFDictionary. Each record is word aligned.
        if (w[0]!=0xd3 || w[1]!=0x81000002) return false;
        bool sizeFirst=w[2]==0x08000013;
        const uint32_t *sz=w+(sizeFirst ? 2 : 13);
        const uint32_t *nm=w+(sizeFirst ? 11 : 2);
        uint32_t num=sz[6]^(sizeFirst ? 0U : 0x80000000U);
        return sz[0]==0x08000013 && !memcmp(sz+1,"IOSurfaceAllocSize",19) &&
            (num==0x04000040 || num==0x04000020) && sz[7] && sz[7]<=4096 && !sz[8] &&
            nm[0]==0x0800000e && !memcmp(nm+1,"IOSurfaceName",14) &&
            nm[5]==(sizeFirst ? 0x89000011U : 0x09000011U) &&
            !memcmp(nm+6,"AppleNeuralEngine",17);
    }

    // Two banks allow the next four mappings to be prepared while the
    // current evaluation still owns its own four scratch surfaces.
    enum : uint32_t { MAPPED=1, AVAILABLE=2, PREPARED=3 };
    struct Backing {
        Key key;
        uint32_t id, state;
    } held[8];
    IOUserClient *pool;

    void track(const Seen &use, unsigned which)
    {
        Backing *vacant=nullptr;
        for (auto &b : held) {
            if (b.id==use.id) {
                b.state=MAPPED;
                return;
            }
            if (!b.id && (&b-held)/2==which) vacant=&b;
        }
        if (!vacant || !pool) return;
        uint64_t pair[2]={use.id,0}, port=0;
        IOExternalMethodArguments a={};
        a.version=kIOExternalMethodArgumentsCurrentVersion;
        a.selector=kSurfSelCreatePort;
        a.scalarInput=pair;
        a.scalarInputCount=2;
        a.scalarOutput=&port;
        a.scalarOutputCount=1;
        if (baldur_ane_prepare_surface(client,&a)!=kIOReturnSuccess || !port) return;
        auto *buf=static_cast<uint8_t *>(IOMallocZeroData(kSurfLockResultBytes));
        if (buf) {
            IOReturn kr=aneSurfaceMethod(pool,kSurfSelLookupFromPort,&port,1,
                                         nullptr,0,buf,kSurfLockResultBytes);
            if (kr==kIOReturnSuccess) {
                uint32_t id=0;
                memcpy(&id,buf+0x18,4);
                if (id==use.id) {
                    *vacant={use.key,id,MAPPED};
                    __atomic_fetch_add(&gPinned,1U,__ATOMIC_RELAXED);
                } else if (id) aneReleaseSurface(pool,id);
            }
            IOFreeData(buf,kSurfLockResultBytes);
        }
        (void)mach_port_deallocate(get_task_ipcspace(current_task()),(mach_port_name_t)port);
    }

    bool remap(Spare &s)
    {
        static const uint8_t zeros[4096]={};
        for (auto &b : held) {
            if (b.state!=AVAILABLE || memcmp(&s.key,&b.key,sizeof(s.key))) continue;
            uint64_t pair[2]={b.id,0}, port=0;
            IOReturn kr=aneSurfaceMethod(pool,kSurfSelCreatePort,pair,2,&port,1,nullptr,0);
            if (kr!=kIOReturnSuccess || !port) return false;
            IOExternalMethodArguments a={};
            a.version=kIOExternalMethodArgumentsCurrentVersion;
            a.selector=kSurfSelLookupFromPort;
            a.scalarInput=&port;
            a.scalarInputCount=1;
            a.structureOutput=s.result;
            a.structureOutputSize=sizeof(s.result);
            bzero(s.result,sizeof(s.result));
            kr=baldur_ane_prepare_surface(client,&a);
            (void)mach_port_deallocate(get_task_ipcspace(current_task()),(mach_port_name_t)port);
            if (kr!=kIOReturnSuccess) return false;
            uint64_t va=0,len=0,offset=0;
            uint32_t id=0;
            memcpy(&va,s.result,8);
            memcpy(&id,s.result+0x18,4);
            memcpy(&len,s.result+0x20,8);
            memcpy(&offset,s.result+0x40,8);
            const uint32_t size=s.key.words[s.key.words[2]==0x08000013 ? 9 : 20];
            if (id!=b.id || !va || len!=size || !len || len>sizeof(zeros) || offset ||
                a.structureOutputSize!=sizeof(s.result) ||
                copyout(zeros,static_cast<user_addr_t>(va),len)!=0) {
                if (id) aneReleaseSurface(client,id);
                return false;
            }
            b.state=PREPARED;
            s.id=id;
            return true;
        }
        return false;
    }

    void discard()
    {
        if (!client) return;
        if (!client->isInactive()) {
            for (auto &s : slots) {
                if (s.id) aneReleaseSurface(client,s.id);
                s.id=0;
            }
        }
        OSSafeReleaseNULL(client);
        if (pool) {
            for (auto &b : held) if (b.id) aneReleaseSurface(pool,b.id);
            pool->clientClose();
            OSSafeReleaseNULL(pool);
        }
    }

    void prepare(const uint32_t *ids, const BanMailbox::Reply &reply, uint64_t end)
    {
        if (thread_tid(current_thread())!=tid || !client || client->isInactive() ||
            mach_absolute_time()>until) return;
        unsigned budget=__atomic_load_n(&gScratchDepth,__ATOMIC_RELAXED);
        const bool recycle=__atomic_load_n(&gPoolEnabled,__ATOMIC_RELAXED)!=0;
        if (recycle) {
            if (!pool) pool=aneOpenSurfaceClient(current_task());
            for (unsigned j=0; j<4; j++) {
                for (const auto &entry : last)
                    if (entry.prepared && entry.id==ids[j]) track(entry,j);
            }
        }
        for (unsigned i=0; i<4 && i<budget; ++i) {
            if (__atomic_load_n(&reply.state,__ATOMIC_ACQUIRE)!=BAN_REPLY_WAIT ||
                mach_absolute_time()>=end) break;
            Spare &s=slots[i];
            if (!ids[i] || s.id) continue;
            const Seen *prior=nullptr;
            for (const auto &entry : last)
                if (entry.id==ids[i]) prior=&entry;
            if (!prior) continue;
            s.key=prior->key;
            if (recycle && pool && remap(s)) {
                __atomic_fetch_add(&gRemapped,1U,__ATOMIC_RELAXED);
                continue;
            }
            IOExternalMethodArguments a={};
            uint64_t parent=0;
            a.version=kIOExternalMethodArgumentsCurrentVersion;
            a.scalarInput=&parent;
            a.scalarInputCount=1;
            a.structureInput=&s.key;
            a.structureInputSize=sizeof(s.key);
            bzero(s.result,sizeof(s.result));
            a.structureOutput=s.result;
            a.structureOutputSize=sizeof(s.result);
            IOReturn rc=baldur_ane_prepare_surface(client,&a);
            if (rc!=kIOReturnSuccess) {
                __atomic_fetch_add(&gPrepFail,1U,__ATOMIC_RELAXED);
                break;
            }
            uint32_t id=0;
            memcpy(&id,s.result+0x18,sizeof(id));
            if (!id || a.structureOutputSize!=sizeof(s.result)) {
                if (id) aneReleaseSurface(client,id);
                __atomic_fetch_add(&gPrepFail,1U,__ATOMIC_RELAXED);
                break;
            }
            s.id=id;
            __atomic_fetch_add(&gPrepNew,1U,__ATOMIC_RELAXED);
        }
    }
};

class AppleVirtIONeuralEngineDeviceUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleVirtIONeuralEngineDeviceUserClient)

public:
    UInt32   role = 0U;
    task_t   ownerTask = nullptr;
    uint64_t generation = 0ULL;
    bool     closed = false;
    bool     ready = false;

    IOBufferMemoryDescriptor *memory = nullptr;
    BanSharedSlot            *shared = nullptr;

    IOLock        *surfLock = nullptr;
    IOUserClient  *surfClient = nullptr;
    IOUserClient  *surfHolder = nullptr;
    struct View {
        uint64_t base, bytes;
        uint32_t id;
    } views[16] = {};
    uint32_t nextView = 0;
    uint8_t *columnBuf = nullptr;
    AneScratch *scratch = nullptr;

    BanRequest      requests[BAN_SLOT_COUNT] = {};
    BanDaemonConfig config = {};

    IOReturn clientClose() override;
    void     free() override;

    IOReturn clientMemoryForType(
        UInt32 type,
        IOOptionBits *options,
        IOMemoryDescriptor **desc) override;

    IOReturn externalMethod(
        uint32_t selector,
        IOExternalMethodArguments *args,
        IOExternalMethodDispatch *,
        OSObject *,
        void *) override;

    IOReturn performSurfaceIo(
        uint32_t op,
        uint32_t iosid,
        uint64_t offset,
        uint32_t length,
        uint8_t *bounce,
        uint64_t *totalSizeOut);

    IOReturn submit(uint32_t selector, IOExternalMethodArguments *a);
    IOReturn waitRequest(IOExternalMethodArguments *a);
    IOReturn completeRequest(IOExternalMethodArguments *a);
    IOReturn daemonSurfaceIo(IOExternalMethodArguments *a);
};

OSDefineMetaClassAndStructors(AppleVirtIONeuralEngineDevice, IOService)
OSDefineMetaClassAndStructors(AppleVirtIONeuralEngineDeviceUserClient, IOUserClient)

static bool
aneEnabled()
{
    return __atomic_load_n(&gEnabled, __ATOMIC_ACQUIRE) != 0U;
}

/* gLock protects registration and teardown. The owning thread alone
 * fills the four slots, during its own admitted ANE request. No other
 * process or thread may take an allocation. Never nest IOKit in gLock. */
static AneUC *gScratchOwner;
static void aneScratchDrop(IOUserClient *client, uint32_t id)
{
    if (!id || !__atomic_load_n(&gPoolEnabled,__ATOMIC_RELAXED) || !IOLockTryLock(gLock))
        return;
    AneUC *owner=gScratchOwner;
    if (owner && owner->ownerTask==current_task() && !owner->closed) {
        AneScratch *p=owner->scratch;
        if (p && p->tid==thread_tid(current_thread()) && p->client==client) {
            for (auto &b : p->held) {
                if (b.id==id && b.state==AneScratch::MAPPED) {
                    b.state=AneScratch::AVAILABLE;
                    ++gUnmapped;
                    break;
                }
            }
        }
    }
    IOLockUnlock(gLock);
}
static IOReturn aneScratchCall(IOUserClient *client, IOExternalMethodArguments *a)
{
    AneScratch::Key key;
    memcpy(&key,a->structureInput,sizeof(key));
    if (!__atomic_load_n(&gScratchDepth,__ATOMIC_RELAXED) ||
        strcmp(client->getMetaClass()->getClassName(),"IOSurfaceRootUserClient")!=0 ||
        client->isInactive() || !IOLockTryLock(gLock))
        return client->callExternalMethod(0,a);
    AneUC *owner=gScratchOwner;
    AneScratch *p=owner ? owner->scratch : nullptr;
    if (!p || owner->ownerTask!=current_task() || p->tid!=thread_tid(current_thread()) ||
        mach_absolute_time()>p->until || (p->client && p->client!=client) ||
        owner->closed || !aneEnabled()) {
        IOLockUnlock(gLock);
        return client->callExternalMethod(0,a);
    }
    ++gPrepNamed;
    if (!AneScratch::plain(key)) {
        IOLockUnlock(gLock);
        return client->callExternalMethod(0,a);
    }
    if (!p->client) {
        client->retain();
        p->client=client;
    }
    ++gPrepSeen;
    for (auto &s : p->slots) {
        if (!s.id || memcmp(&s.key,&key,sizeof(key))) continue;
        memcpy(a->structureOutput,s.result,sizeof(s.result));
        p->last[p->cursor++ & 3U]={key,s.id,true};
        s.id=0;
        ++gPrepHit;
        IOLockUnlock(gLock);
        return kIOReturnSuccess;
    }
    IOLockUnlock(gLock);
    IOReturn rc=client->callExternalMethod(0,a);
    if (rc==kIOReturnSuccess && a->structureOutputSize==kSurfLockResultBytes) {
        uint32_t id=0;
        memcpy(&id,static_cast<uint8_t *>(a->structureOutput)+0x18,sizeof(id));
        IOLockLock(gLock);
        if (id && owner==gScratchOwner && owner->scratch==p && p->client==client)
            p->last[p->cursor++ & 3U]={key,id,false};
        IOLockUnlock(gLock);
    }
    return rc;
}

static bool
aneLive(AneUC *uc)
{
    return aneEnabled() && !uc->closed && uc->generation == gGeneration;
}

static AneUC *
disconnectDaemonLocked()
{
    AneUC *d = gDaemon;
    if (!d) return nullptr;

    gDaemon = nullptr;
    d->ready = false;

    IOLockWakeup(gLock, d, false);
    for (unsigned i = 0U; i < BAN_SLOT_COUNT; ++i) {
        IOLockWakeup(gLock, &d->requests[i], false);
    }
    return d;
}

IOReturn
AneUC::clientClose()
{
    AneUC *drop = nullptr;

    IOLockLock(gLock);
    if (!closed) {
        closed = true;
        if (this==gScratchOwner) gScratchOwner=nullptr;
        if (this == gDaemon) {
            drop = disconnectDaemonLocked();
        } else if (gDaemon) {
            for (unsigned i = 0U; i < BAN_SLOT_COUNT; ++i) {
                BanRequest &r = gDaemon->requests[i];
                if (r.owner == this) {
                    IOLockWakeup(gLock, &r, false);
                }
            }
        }
    }
    IOLockUnlock(gLock);

    if (drop) drop->release();
    terminate();
    return kIOReturnSuccess;
}

void
AneUC::free()
{
    if (scratch) {
        IOLockLock(gLock);
        if (this==gScratchOwner) gScratchOwner=nullptr;
        IOLockUnlock(gLock);
        scratch->discard();
        IOFree(scratch,sizeof(AneScratch));
        scratch=nullptr;
    }
    if (surfClient) {
        for (auto &v : views) {
            if (v.id) aneReleaseSurface(surfClient, v.id);
        }
        surfClient->clientClose();
        surfClient->release();
        surfClient = nullptr;
    }
    if (surfHolder) {
        surfHolder->release();
        surfHolder = nullptr;
    }
    if (columnBuf) IOFreeData(columnBuf, BAN_PAYLOAD_CAP);
    if (surfLock) {
        IOLockFree(surfLock);
        surfLock = nullptr;
    }
    if (memory) {
        memory->release();
        memory = nullptr;
    }
    shared = nullptr;
    IOUserClient::free();
}

IOReturn
AneDevice::newUserClient(
    task_t task,
    void *security,
    UInt32 type,
    OSDictionary *,
    IOUserClient **handler)
{
    if (!handler) return kIOReturnBadArgument;
    *handler = nullptr;

    if (!aneEnabled()) return kIOReturnNotReady;
    if (type != BAN_CLIENT_APP && type != BAN_CLIENT_DAEMON) return kIOReturnUnsupported;

    if (type == BAN_CLIENT_DAEMON &&
        IOUserClient::clientHasPrivilege(security, kIOClientPrivilegeAdministrator) != kIOReturnSuccess) {
        return kIOReturnNotPrivileged;
    }

    auto *uc = OSTypeAlloc(AppleVirtIONeuralEngineDeviceUserClient);
    if (!uc) return kIOReturnNoMemory;

    if (!uc->initWithTask(task, security, type)) {
        uc->release();
        return kIOReturnNoMemory;
    }

    uc->role = type;
    uc->ownerTask = task;
    if (type == BAN_CLIENT_APP) {
        uc->surfLock = IOLockAlloc();
        if (!uc->surfLock) {
            uc->release();
            return kIOReturnNoMemory;
        }
    }

    if (!uc->setProperty(kIOUserClientDefaultLockingKey, kOSBooleanFalse) ||
        !uc->setProperty(kIOUserClientDefaultLockingSingleThreadExternalMethodKey, kOSBooleanFalse)) {
        uc->release();
        return kIOReturnNoMemory;
    }

    if (type == BAN_CLIENT_DAEMON) {
        const IOOptionBits opts =
            static_cast<IOOptionBits>(kIODirectionInOut) |
            static_cast<IOOptionBits>(kIOMemoryKernelUserShared);
        uc->memory = IOBufferMemoryDescriptor::inTaskWithOptions(
            kernel_task, opts, BAN_MAPPING_BYTES, 0x4000U);
        if (!uc->memory ||
            !(uc->shared = static_cast<BanSharedSlot *>(uc->memory->getBytesNoCopy()))) {
            uc->release();
            return kIOReturnNoMemory;
        }
        bzero(uc->shared, BAN_MAPPING_BYTES);
    }

    if (!uc->attach(this)) {
        uc->release();
        return kIOReturnError;
    }
    if (!uc->start(this)) {
        uc->detach(this);
        uc->release();
        return kIOReturnError;
    }

    IOReturn result = kIOReturnSuccess;
    IOLockLock(gLock);
    if (!aneEnabled() || gDevice != this) {
        result = kIOReturnNotReady;
    } else if (type == BAN_CLIENT_DAEMON && gDaemon) {
        result = kIOReturnExclusiveAccess;
    } else {
        uc->generation = gGeneration;
        if (type == BAN_CLIENT_DAEMON) {
            uc->retain();
            gDaemon = uc;
        }
    }
    IOLockUnlock(gLock);

    if (result != kIOReturnSuccess) {
        uc->terminate();
        uc->release();
        return result;
    }

    *handler = uc;
    return kIOReturnSuccess;
}

IOReturn
AneUC::clientMemoryForType(
    UInt32 type,
    IOOptionBits *options,
    IOMemoryDescriptor **desc)
{
    if (!desc || !options) return kIOReturnBadArgument;
    *desc = nullptr;

    if (role != BAN_CLIENT_DAEMON ||
        type != BAN_MEMORY_QUEUE ||
        current_task() != ownerTask ||
        !memory) {
        return kIOReturnNotPrivileged;
    }

    IOLockLock(gLock);
    if (!aneLive(this) || gDaemon != this) {
        IOLockUnlock(gLock);
        return kIOReturnNotReady;
    }
    memory->retain();
    *desc = memory;
    *options = kIOMapDefaultCache;
    IOLockUnlock(gLock);
    return kIOReturnSuccess;
}

static IOReturn
readStructInput(IOExternalMethodArguments *a, uint8_t *dst, uint32_t size)
{
    if (size == 0U) return kIOReturnSuccess;
    if (a->structureInputDescriptor) {
        auto *md = a->structureInputDescriptor;
        IOReturn rc = md->prepare(kIODirectionOut);
        if (rc != kIOReturnSuccess) return rc;
        const IOByteCount copied = md->readBytes(0, dst, size);
        md->complete(kIODirectionOut);
        return copied == size ? kIOReturnSuccess : kIOReturnIOError;
    }
    if (!a->structureInput) return kIOReturnBadArgument;
    memcpy(dst, a->structureInput, size);
    return kIOReturnSuccess;
}

static IOReturn
writeStructOutput(IOExternalMethodArguments *a, const uint8_t *src, uint32_t size, uint32_t capacity)
{
    if (a->structureOutputDescriptor) {
        a->structureOutputSize = 0U;
        if (size == 0U) {
            a->structureOutputDescriptorSize = 0U;
            return kIOReturnSuccess;
        }
        auto *md = a->structureOutputDescriptor;
        if (size > md->getLength()) return kIOReturnNoSpace;
        IOReturn rc = md->prepare(kIODirectionIn);
        if (rc != kIOReturnSuccess) return rc;
        const IOByteCount written = md->writeBytes(0, src, size);
        md->complete(kIODirectionIn);
        if (written != size) return kIOReturnIOError;
        a->structureOutputDescriptorSize = size;
        return kIOReturnSuccess;
    }
    if (size == 0U) {
        a->structureOutputSize = 0U;
        return kIOReturnSuccess;
    }
    if (!a->structureOutput || size > capacity) return kIOReturnNoSpace;
    memcpy(a->structureOutput, src, size);
    a->structureOutputSize = size;
    return kIOReturnSuccess;
}

/* Internal operations, executed only on the calling application's thread. */
enum { kPrefetch = 3U, kColumn = 4U };
IOReturn
AneUC::performSurfaceIo(uint32_t op, uint32_t iosid, uint64_t offset,
                        uint32_t length, uint8_t *bounce, uint64_t *totalSizeOut)
{
    if (totalSizeOut) *totalSizeOut = 0ULL;
    if (!iosid || !surfLock) return kIOReturnBadArgument;
    if ((op == BAN_SURF_READ || op == BAN_SURF_WRITE) && length > 0U && !bounce) {
        return kIOReturnBadArgument;
    }

    IOLockLock(surfLock);
    if (!surfClient) {
        surfClient = aneOpenSurfaceClient(ownerTask);
    }
    if (!surfClient) {
        IOLockUnlock(surfLock);
        return kIOReturnNotReady;
    }

    uint64_t base = 0ULL, allocSize = 0ULL;
    IOReturn lookupErr = kIOReturnSuccess;
    const bool local = current_task() == ownerTask;
    bool cached = false;
    if (local) for (const auto &v : views) {
        if (v.id != iosid) continue;
        base = v.base;
        allocSize = v.bytes;
        cached = true;
        break;
    }
    bool ok = cached || aneLookupSurface(surfClient, iosid, base, allocSize, nullptr, &lookupErr);
    if (!ok && lookupErr == kIOReturnNotPermitted) {
        if (!surfHolder) {
            surfHolder = aneProcessSurfaceClient(proc_selfpid());
        }
        if (surfHolder) {
            ok = aneLookupSurface(surfClient, iosid, base, allocSize, surfHolder, &lookupErr);
        }
    }
    if (!ok) {
        IOLockUnlock(surfLock);
        return lookupErr != kIOReturnSuccess ? lookupErr : kIOReturnNotFound;
    }

    if (totalSizeOut) *totalSizeOut = allocSize;
    IOReturn rc = kIOReturnSuccess;
    if (op == kPrefetch) {
        if (allocSize <= length) {
            length = static_cast<uint32_t>(allocSize);
            op = BAN_SURF_READ;
        } else {
            op = BAN_SURF_QUERY;
        }
    }
    if (op == kColumn && allocSize != 32ULL * length) op = BAN_SURF_WRITE;
    if (op == BAN_SURF_READ || op == BAN_SURF_WRITE) {
        if (offset > allocSize || length > allocSize - offset) {
            rc = kIOReturnOverrun;
        } else if (length && local) {
            const user_addr_t ptr = static_cast<user_addr_t>(base + offset);
            const int err = op == BAN_SURF_READ ? copyin(ptr, bounce, length)
                                                : copyout(bounce, ptr, length);
            if (err) rc = kIOReturnVMError;
        } else if (length > 0U) {
            IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange(
                static_cast<mach_vm_address_t>(base + offset),
                static_cast<mach_vm_size_t>(length),
                kIODirectionInOut,
                ownerTask);
            if (!md) {
                rc = kIOReturnNoMemory;
            } else {
                rc = md->prepare(kIODirectionInOut);
                if (rc == kIOReturnSuccess) {
                    const IOByteCount n = (op == BAN_SURF_READ)
                        ? md->readBytes(0, bounce, length)
                        : md->writeBytes(0, bounce, length);
                    md->complete(kIODirectionInOut);
                    if (n != length) rc = kIOReturnIOError;
                }
                md->release();
            }
        }
    } else if (op == kColumn && local && length && !(length & 1U)) {
        /* A width-one FP16 view has one element in each 64-byte row.
         * Expand in small blocks instead of sending the padding via MIG. */
        if (!columnBuf) {
            columnBuf = static_cast<uint8_t *>(IOMallocData(BAN_PAYLOAD_CAP));
            if (columnBuf) bzero(columnBuf, BAN_PAYLOAD_CAP);
        }
        if (!columnBuf) rc = kIOReturnNoMemory;
        for (uint32_t pos = 0; rc == kIOReturnSuccess && pos < length;) {
            uint32_t n = length - pos;
            if (n > BAN_PAYLOAD_CAP / 32U) n = BAN_PAYLOAD_CAP / 32U;
            for (uint32_t i = 0; i < n; i += 2U)
                memcpy(columnBuf + i * 32U, bounce + pos + i, 2U);
            if (copyout(columnBuf, static_cast<user_addr_t>(base + pos * 32U), n * 32U))
                rc = kIOReturnVMError;
            pos += n;
        }
    } else if (op != BAN_SURF_QUERY) {
        rc = kIOReturnBadArgument;
    }

    /* Keep the lookup reference, not a borrowed VA. Releasing the
     * reference and destroying its map must happen together. */
    if (!cached) {
        if (local && rc == kIOReturnSuccess && allocSize <= 2U * 1024U * 1024U) {
            View &v = views[nextView++ % 16U];
            if (v.id) aneReleaseSurface(surfClient, v.id);
            v = {base, allocSize, iosid};
        } else {
            aneReleaseSurface(surfClient, iosid);
        }
    }
    IOLockUnlock(surfLock);
    return rc;
}

IOReturn
AneUC::submit(uint32_t selector, IOExternalMethodArguments *a)
{
    const uint64_t entered=mach_absolute_time();
    const uint32_t outStructCap = a->structureOutputDescriptor
        ? static_cast<uint32_t>(a->structureOutputDescriptor->getLength() > BAN_OUTPUT_MAX
                                    ? BAN_OUTPUT_MAX
                                    : a->structureOutputDescriptor->getLength())
        : (a->structureOutput ? a->structureOutputSize : 0U);
    const uint32_t outScalarCap = a->scalarOutput ? a->scalarOutputCount : 0U;
    a->structureOutputSize = 0U;
    if (a->structureOutputDescriptor) a->structureOutputDescriptorSize = 0U;
    a->scalarOutputCount = 0U;

    if (current_task() == kernel_task) return kIOReturnNotReady;

    char name[32] = {};
    proc_selfname(name, sizeof(name));
    if (strcmp(name, "WindowServer") == 0) {
        __atomic_fetch_add(&gWsReject, 1U, __ATOMIC_RELAXED);
        return kIOReturnNotReady;
    }

    const uint64_t length = a->structureInputDescriptor
        ? static_cast<uint64_t>(a->structureInputDescriptor->getLength())
        : static_cast<uint64_t>(a->structureInputSize);
    if (length > BAN_INPUT_MAX ||
        a->scalarInputCount > BAN_MAX_SCALARS ||
        outScalarCap > BAN_MAX_SCALARS) {
        return kIOReturnBadArgument;
    }

    __atomic_fetch_add(&gCallsRelay, 1U, __ATOMIC_RELAXED);

    uint32_t timeoutMs = __atomic_load_n(&gTimeoutMs, __ATOMIC_ACQUIRE);
    if (timeoutMs < 50U) timeoutMs = 50U;
    if (timeoutMs > 60000U) timeoutMs = 60000U;

    uint64_t deadline = 0ULL;
    clock_interval_to_deadline(timeoutMs, NSEC_PER_MSEC, &deadline);

    /* A simultaneous daemon wait is not a full queue. The WindowServer
     * exclusion above still runs before taking any relay lock. */
    IOLockLock(gLock);

    AneUC *d = gDaemon;
    if (!aneLive(this) || !d || !d->ready || d->ownerTask == current_task()) {
        IOLockUnlock(gLock);
        __atomic_fetch_add(&gErrRelay, 1U, __ATOMIC_RELAXED);
        return kIOReturnNotReady;
    }

    unsigned index = 0U;
    for (; index < BAN_SLOT_COUNT; ++index) {
        if (d->requests[index].state == BAN_FREE) break;
    }
    if (index == BAN_SLOT_COUNT) {
        IOLockUnlock(gLock);
        __atomic_fetch_add(&gErrRelay, 1U, __ATOMIC_RELAXED);
        return kIOReturnBusy;
    }

    d->retain();

    BanRequest &r = d->requests[index];
    BanSharedSlot &slot = d->shared[index];

    r.id = ++gNextID;
    r.clientID = getRegistryEntryID();
    r.selector = selector;
    r.owner = this;
    r.inputSize = static_cast<uint32_t>(length);
    r.outputSize = 0U;
    r.status = kIOReturnNotReady;
    r.surfPending = false;
    r.surfBuf = nullptr;
    r.surfStatus = kIOReturnNotReady;
    r.surfTotalSize = 0ULL;
    r.state = BAN_FILLING;

    IOLockUnlock(gLock);

    bzero(&slot.meta, sizeof(slot.meta));
    slot.meta.selector      = selector;
    slot.meta.inScalarCount = a->scalarInputCount;
    slot.meta.outScalarCap  = outScalarCap;
    slot.meta.inStructSize  = static_cast<uint32_t>(length);
    slot.meta.outStructCap  = outStructCap;
    if (a->scalarInput && a->scalarInputCount > 0U) {
        memcpy(slot.meta.inScalars, a->scalarInput, a->scalarInputCount * sizeof(uint64_t));
    }

    IOReturn rc = readStructInput(a, slot.input, static_cast<uint32_t>(length));
    /* Selector 0x13 (doEvaluateWithModel:) passes a 16B { userPtr, userLen } descriptor
     * pointing at the 0x1ac0-byte evaluation struct in the caller's address space.
     * Pull the full struct inline into slot.input while on the caller's thread! */
    if (rc == kIOReturnSuccess && selector == 0x13U && length == 16U) {
        uint64_t uptr = 0ULL, ulen = 0ULL;
        memcpy(&uptr, slot.input + 0U, sizeof(uptr));
        memcpy(&ulen, slot.input + 8U, sizeof(ulen));
        if (uptr != 0ULL && ulen >= 64ULL && ulen <= BAN_INPUT_MAX) {
            if (copyin(static_cast<user_addr_t>(uptr), slot.input, static_cast<size_t>(ulen)) == 0) {
                slot.meta.inStructSize = static_cast<uint32_t>(ulen);
                r.inputSize = static_cast<uint32_t>(ulen);
            } else {
                rc = kIOReturnVMError;
            }
        }
    }
    BanPayload *packet = nullptr;
    uint32_t aux[4]={};
    uint32_t expected[BAN_PAYLOAD_OUTPUTS] = {}, outputs = 0;
    if (rc == kIOReturnSuccess && selector == 0x13U && current_task() == ownerTask &&
        r.inputSize >= 0x360U && d->config.reserved == BAN_PAYLOAD_FLAG) {
        uint32_t inputs = 0, first = 0;
        memcpy(&inputs, slot.input + 0x3c, 4U);
        memcpy(&outputs, slot.input + 0x44, 4U);
        memcpy(&first, slot.input + 0x60, 4U);
        if (inputs == 1U && first && outputs && outputs <= BAN_PAYLOAD_OUTPUTS) {
            memcpy(expected, slot.input + 0x260, outputs * 4U);
            if (outputs==1 && length==16 && r.inputSize==0x1ac0) {
                memcpy(aux,slot.input+8,4);
                memcpy(aux+1,slot.input+16,12);
            }
            packet = reinterpret_cast<BanPayload *>(d->shared + BAN_SLOT_COUNT) + index;
            bzero(packet, offsetof(BanPayload, input));
            uint64_t bytes = 0;
            if (performSurfaceIo(kPrefetch, first, 0, BAN_PAYLOAD_CAP, packet->input, &bytes)
                    == kIOReturnSuccess && bytes && bytes <= BAN_PAYLOAD_CAP) {
                packet->inputSid = first;
                packet->inputSize = static_cast<uint32_t>(bytes);
            }
            slot.meta.reserved = BAN_PAYLOAD_FLAG;
        }
    }
    bzero(slot.output, BAN_OUTPUT_MAX);

    IOLockLock(gLock);
    if (!aneLive(this) || gDaemon != d || !d->ready) {
        rc = kIOReturnNotReady;
    } else if (rc == kIOReturnSuccess && mach_absolute_time() >= deadline) {
        rc = kIOReturnTimeout;
    }

    const uint64_t queued=mach_absolute_time();
    const bool scratchCall=aux[1] && aux[2] && aux[3] && packet && packet->inputSize &&
        __atomic_load_n(&gScratchDepth,__ATOMIC_RELAXED);
    AneScratch *prep=scratchCall ? scratch : nullptr;
    if (rc == kIOReturnSuccess) {
        bool posted=false;
        BanMailbox *box=mailbox(d->shared);
        BanMailbox::Reply &ack=box->replies[index];
        if (packet && packet->inputSize && outputs==1 && d->config.reserved2==BAN_POLL_ABI &&
            __atomic_load_n(&box->port,__ATOMIC_ACQUIRE)==BAN_PORT_LISTEN) {
            bool first=true;
            for (const auto &p : d->requests) if (p.state==BAN_PENDING) first=false;
            if (first) {
                box->args[0]=r.id;
                box->args[1]=index;
                box->args[2]=r.inputSize;
                box->args[3]=r.clientID;
                __atomic_store_n(&ack.state,BAN_REPLY_WAIT,__ATOMIC_RELAXED);
                uint32_t expectedPort=BAN_PORT_LISTEN;
                posted=__atomic_compare_exchange_n(&box->port,&expectedPort,BAN_PORT_POSTED,
                    false,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
            }
        }
        if (posted) {
            r.state=BAN_RUNNING;
            IOLockUnlock(gLock);
            uint64_t end;
            clock_interval_to_deadline(70,NSEC_PER_USEC,&end);
            if (prep) prep->prepare(aux,ack,end);
            while (__atomic_load_n(&ack.state,__ATOMIC_ACQUIRE)==BAN_REPLY_WAIT &&
                   mach_absolute_time()<end) { }
            uint32_t state=BAN_REPLY_WAIT;
            bool late=__atomic_compare_exchange_n(&ack.state,&state,BAN_REPLY_SLEEP,
                false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
            IOLockLock(gLock);
            if (late) {
                /* Completion will use the usual IOKit wakeup or has
                 * already finished while this thread took gLock. */
                ++gLateReplies;
            } else if (state==BAN_REPLY_READY) {
                uint32_t size=ack.size;
                r.outputSize=size<=BAN_OUTPUT_MAX ? size : 0U;
                r.status=size<=BAN_OUTPUT_MAX ? static_cast<IOReturn>(ack.status) : kIOReturnBadArgument;
                r.state=BAN_DONE;
                ++gFastReplies;
            } else {
                rc=kIOReturnBadArgument;
            }
        } else {
            __atomic_thread_fence(__ATOMIC_RELEASE);
            r.state = BAN_PENDING;
            IOLockWakeup(gLock, d, true);
        }

        while (r.state != BAN_DONE && rc==kIOReturnSuccess) {
            if (r.surfPending) {
                const uint32_t sop  = r.surfOp;
                const uint32_t sid  = r.surfId;
                const uint64_t soff = r.surfOff;
                const uint32_t slen = r.surfLen;
                uint8_t *sbuf       = r.surfBuf;
                IOLockUnlock(gLock);

                uint64_t totalSz = 0ULL;
                const IOReturn sstatus = performSurfaceIo(sop, sid, soff, slen, sbuf, &totalSz);

                IOLockLock(gLock);
                r.surfTotalSize = totalSz;
                r.surfStatus    = sstatus;
                r.surfPending   = false;
                IOLockWakeup(gLock, &r.surfPending, false);
                continue;
            }
            if (!aneLive(this) || gDaemon != d || !d->ready) {
                rc = kIOReturnNotReady;
                break;
            }
            const int wr = IOLockSleepDeadline(gLock, &r, deadline, THREAD_INTERRUPTIBLE);
            if (r.surfPending) continue;
            if (r.state == BAN_DONE) break;
            if (wr == THREAD_TIMED_OUT) {
                rc = kIOReturnTimeout;
                break;
            }
            if (wr != THREAD_AWAKENED) {
                rc = kIOReturnAborted;
                break;
            }
        }
    }

    if (r.surfPending) {
        r.surfStatus = kIOReturnAborted;
        r.surfPending = false;
        IOLockWakeup(gLock, &r.surfPending, false);
    }

    const uint64_t returned=mach_absolute_time();
    uint32_t outSize = 0U;
    bool copyOutDesc = false;
    uint8_t localOut[BAN_OUTPUT_MAX];
    if (r.state == BAN_DONE && aneLive(this) && gDaemon == d) {
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        rc = r.status;
        if (rc == kIOReturnSuccess) {
            outSize = r.outputSize;
            const uint32_t scCnt = slot.meta.outScalarCount;
            if (a->scalarOutput && scCnt <= outScalarCap) {
                if (scCnt > 0U) {
                    memcpy(a->scalarOutput, slot.meta.outScalars, scCnt * sizeof(uint64_t));
                }
                a->scalarOutputCount = scCnt;
            }
            if (outSize > 0U) {
                if (a->structureOutputDescriptor != nullptr) {
                    if (outSize <= BAN_OUTPUT_MAX) {
                        memcpy(localOut, slot.output, outSize);
                        copyOutDesc = true;
                    } else {
                        rc = kIOReturnNoSpace;
                    }
                } else {
                    rc = writeStructOutput(a, slot.output, outSize, outStructCap);
                }
            }
        }
    } else if (rc == kIOReturnSuccess) {
        rc = kIOReturnNotReady;
    }

    if (packet && packet->outputCount && r.state == BAN_DONE && rc == kIOReturnSuccess) {
        /* BAN_DONE retains the slot while we drop gLock for copyout. */
        IOLockUnlock(gLock);
        const uint32_t count = packet->outputCount;
        if (count != outputs) rc = kIOReturnBadArgument;
        for (uint32_t j = 0; rc == kIOReturnSuccess && j < outputs; ++j) {
            const uint32_t bytes = packet->outputSize[j], sid = packet->outputSid[j];
            unsigned t = 0;
            while (t < outputs && expected[t] != sid) ++t;
            if (!sid || !bytes || bytes > BAN_PAYLOAD_CAP || t == outputs) {
                rc = kIOReturnBadArgument;
                break;
            }
            expected[t] = 0;
            const uint32_t op = (packet->columns & (1U << j))
                ? static_cast<uint32_t>(kColumn)
                : static_cast<uint32_t>(BAN_SURF_WRITE);
            rc = performSurfaceIo(op, sid, 0, bytes, packet->output[j], nullptr);
        }
        IOLockLock(gLock);
    }
    if (packet && outputs==1 && rc==kIOReturnSuccess && packet->outputCount==1) {
        uint64_t ns=0, relay=0;
        absolutetime_to_nanoseconds(mach_absolute_time()-entered,&ns);
        absolutetime_to_nanoseconds(returned-queued,&relay);
        if (ns<1000000ULL) {
            ++gShortCalls;
            if (scratchCall && !closed) {
                if (!scratch) {
                    scratch=static_cast<AneScratch *>(IOMallocZero(sizeof(AneScratch)));
                    if (scratch) scratch->tid=thread_tid(current_thread());
                }
                if (scratch && scratch->tid==thread_tid(current_thread())) {
                    clock_interval_to_deadline(1500,NSEC_PER_USEC,&scratch->until);
                    gScratchOwner=this;
                    ++gPrepArmed;
                }
            }
            gShortTime+=ns;
            gShortRelay+=relay;
        }
    }
    r.owner = nullptr;
    r.state = (r.state == BAN_RUNNING) ? BAN_ABANDONED : BAN_FREE;

    IOLockUnlock(gLock);

    if (copyOutDesc) {
        rc = writeStructOutput(a, localOut, outSize, outStructCap);
    }

    d->release();

    if (rc == kIOReturnSuccess) {
        __atomic_fetch_add(&gOkRelay, 1U, __ATOMIC_RELAXED);
    } else if (rc == kIOReturnTimeout) {
        __atomic_fetch_add(&gTimeoutRelay, 1U, __ATOMIC_RELAXED);
    } else {
        __atomic_fetch_add(&gErrRelay, 1U, __ATOMIC_RELAXED);
    }
    return rc;
}

IOReturn
AneUC::waitRequest(IOExternalMethodArguments *a)
{
    if (!a->scalarOutput || a->scalarOutputCount < 4U) return kIOReturnBadArgument;
    a->scalarOutputCount = 0U;

    uint64_t deadline = 0ULL;
    clock_interval_to_deadline(BAN_WAIT_MS, NSEC_PER_MSEC, &deadline);

    IOLockLock(gLock);
    for (;;) {
        if (!aneLive(this) || gDaemon != this || !ready) {
            IOLockUnlock(gLock);
            return kIOReturnNotReady;
        }

        unsigned best = BAN_SLOT_COUNT;
        for (unsigned i = 0U; i < BAN_SLOT_COUNT; ++i) {
            if (requests[i].state != BAN_PENDING) continue;
            if (best == BAN_SLOT_COUNT || requests[i].id < requests[best].id) {
                best = i;
            }
        }

        if (best != BAN_SLOT_COUNT) {
            BanRequest &r = requests[best];
            r.state = BAN_RUNNING;
            __atomic_thread_fence(__ATOMIC_ACQUIRE);

            a->scalarOutput[0] = r.id;
            a->scalarOutput[1] = best;
            a->scalarOutput[2] = r.inputSize;
            a->scalarOutput[3] = r.clientID;
            a->scalarOutputCount = 4U;

            IOLockUnlock(gLock);
            return kIOReturnSuccess;
        }

        const int wr = IOLockSleepDeadline(gLock, this, deadline, THREAD_INTERRUPTIBLE);
        if (wr != THREAD_AWAKENED) {
            IOLockUnlock(gLock);
            return (wr == THREAD_TIMED_OUT) ? kIOReturnTimeout : kIOReturnAborted;
        }
    }
}

IOReturn
AneUC::completeRequest(IOExternalMethodArguments *a)
{
    if (!a->scalarInput || a->scalarInputCount != 4U) return kIOReturnBadArgument;

    const uint64_t id     = a->scalarInput[0];
    const uint64_t index  = a->scalarInput[1];
    const uint64_t length = a->scalarInput[2];
    const uint64_t status = a->scalarInput[3];

    if (index >= BAN_SLOT_COUNT || length > BAN_OUTPUT_MAX || status > UINT32_MAX) {
        return kIOReturnBadArgument;
    }

    IOLockLock(gLock);
    if (!aneLive(this) || gDaemon != this || !ready) {
        IOLockUnlock(gLock);
        return kIOReturnNotReady;
    }

    BanRequest &r = requests[index];
    if (r.id != id) {
        IOLockUnlock(gLock);
        return kIOReturnNotFound;
    }
    if (r.state == BAN_ABANDONED) {
        r.state = BAN_FREE;
        IOLockUnlock(gLock);
        return kIOReturnAborted;
    }
    if (r.state != BAN_RUNNING) {
        IOLockUnlock(gLock);
        return kIOReturnBadArgument;
    }

    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    r.outputSize = static_cast<uint32_t>(length);
    r.status = static_cast<IOReturn>(static_cast<uint32_t>(status));
    r.state = BAN_DONE;
    IOLockWakeup(gLock, &r, true);

    IOLockUnlock(gLock);
    return kIOReturnSuccess;
}

IOReturn
AneUC::daemonSurfaceIo(IOExternalMethodArguments *a)
{
    if (!a->scalarInput || a->scalarInputCount != 6U) return kIOReturnBadArgument;

    const uint64_t reqId   = a->scalarInput[0];
    const uint64_t index   = a->scalarInput[1];
    const uint64_t iosid64 = a->scalarInput[2];
    const uint64_t op64    = a->scalarInput[3];
    const uint64_t offset  = a->scalarInput[4];
    const uint64_t len64   = a->scalarInput[5];

    if (index >= BAN_SLOT_COUNT || iosid64 == 0ULL || iosid64 > UINT32_MAX ||
        op64 > BAN_SURF_WRITE || len64 > BAN_SURF_CHUNK_MAX) {
        return kIOReturnBadArgument;
    }

    const uint32_t op  = static_cast<uint32_t>(op64);
    const uint32_t len = static_cast<uint32_t>(len64);

    const uint32_t outCap = a->structureOutputDescriptor
        ? static_cast<uint32_t>(a->structureOutputDescriptor->getLength() > BAN_SURF_CHUNK_MAX
                                    ? BAN_SURF_CHUNK_MAX
                                    : a->structureOutputDescriptor->getLength())
        : (a->structureOutput ? a->structureOutputSize : 0U);
    a->structureOutputSize = 0U;
    if (a->structureOutputDescriptor) a->structureOutputDescriptorSize = 0U;

    if (op == BAN_SURF_READ && len > outCap) return kIOReturnNoSpace;
    if (op == BAN_SURF_WRITE) {
        const uint64_t inCap = a->structureInputDescriptor
            ? static_cast<uint64_t>(a->structureInputDescriptor->getLength())
            : static_cast<uint64_t>(a->structureInputSize);
        if (len > inCap) return kIOReturnBadArgument;
    }

    uint8_t *bounce = nullptr;
    if ((op == BAN_SURF_READ || op == BAN_SURF_WRITE) && len > 0U) {
        bounce = static_cast<uint8_t *>(IOMallocData(len));
        if (!bounce) return kIOReturnNoMemory;
        if (op == BAN_SURF_WRITE) {
            IOReturn irc = readStructInput(a, bounce, len);
            if (irc != kIOReturnSuccess) {
                IOFreeData(bounce, len);
                return irc;
            }
        }
    }

    IOLockLock(gLock);
    if (!aneLive(this) || gDaemon != this || !ready) {
        IOLockUnlock(gLock);
        if (bounce) IOFreeData(bounce, len);
        return kIOReturnNotReady;
    }

    BanRequest &r = requests[index];
    if (r.id != reqId || r.state != BAN_RUNNING || !r.owner || r.surfPending) {
        IOLockUnlock(gLock);
        if (bounce) IOFreeData(bounce, len);
        return kIOReturnNotFound;
    }

    r.surfOp        = op;
    r.surfId        = static_cast<uint32_t>(iosid64);
    r.surfOff       = offset;
    r.surfLen       = len;
    r.surfBuf       = bounce;
    r.surfTotalSize = 0ULL;
    r.surfStatus    = kIOReturnNotReady;
    r.surfPending   = true;
    IOLockWakeup(gLock, &r, true);

    /* Wait uninterruptibly until app thread completes performSurfaceIo or aborts,
     * guaranteeing bounce is never freed while in use by the app thread. */
    while (r.surfPending) {
        (void)IOLockSleep(gLock, &r.surfPending, THREAD_UNINT);
    }

    const IOReturn rc = r.surfStatus;
    const uint64_t totalSz = r.surfTotalSize;
    r.surfBuf = nullptr;
    IOLockUnlock(gLock);

    IOReturn outRc = rc;
    if (outRc == kIOReturnSuccess) {
        if (a->scalarOutput && a->scalarOutputCount >= 1U) {
            a->scalarOutput[0] = totalSz;
            a->scalarOutputCount = 1U;
        }
        if (op == BAN_SURF_READ && len > 0U) {
            outRc = writeStructOutput(a, bounce, len, outCap);
        }
    } else if (a->scalarOutput) {
        a->scalarOutputCount = 0U;
    }

    if (bounce) IOFreeData(bounce, len);
    if (outRc == kIOReturnSuccess) {
        __atomic_fetch_add(&gSurfIoOk, 1U, __ATOMIC_RELAXED);
    } else {
        __atomic_fetch_add(&gSurfIoErr, 1U, __ATOMIC_RELAXED);
    }
    return outRc;
}

IOReturn
AneUC::externalMethod(
    uint32_t selector,
    IOExternalMethodArguments *a,
    IOExternalMethodDispatch *,
    OSObject *,
    void *)
{
    if (!a) return kIOReturnBadArgument;
    if (!aneEnabled()) return kIOReturnNotReady;
    if (current_task() != ownerTask) return kIOReturnNotPrivileged;

    if (role == BAN_CLIENT_DAEMON) {
        switch (selector) {
        case BAN_WAIT_REQ:
            return waitRequest(a);

        case BAN_COMPLETE_REQ:
            return completeRequest(a);

        case BAN_DAEMON_SURFACE_IO:
            return daemonSurfaceIo(a);

        case BAN_DAEMON_READY: {
            if (!a->structureInput || a->structureInputDescriptor ||
                a->structureInputSize != sizeof(BanDaemonConfig)) {
                return kIOReturnBadArgument;
            }
            BanDaemonConfig cfg = {};
            memcpy(&cfg, a->structureInput, sizeof(cfg));
            if (!cfg.interfaceVersion || !cfg.architecture[0] || !cfg.outputSurfaceSize) {
                return kIOReturnBadArgument;
            }
            cfg.architecture[31] = '\0';
            cfg.variant[11] = '\0';

            IOLockLock(gLock);
            if (!aneLive(this) || gDaemon != this || ready) {
                IOLockUnlock(gLock);
                return kIOReturnNotReady;
            }
            config = cfg;
            if (cfg.reserved2==BAN_POLL_ABI)
                __atomic_store_n(&mailbox(shared)->abi,BAN_POLL_ABI,__ATOMIC_RELEASE);
            ready = true;
            IOLockUnlock(gLock);

            printf("BALDUR ANE: daemon ready ver=%u cap=0x%llx board=0x%llx arch=%s var=%s outSurf=0x%llx\n",
                   cfg.interfaceVersion,
                   static_cast<unsigned long long>(cfg.capabilityMask ? cfg.capabilityMask : 0x4ULL),
                   static_cast<unsigned long long>(cfg.boardType),
                   cfg.architecture, cfg.variant,
                   static_cast<unsigned long long>(cfg.outputSurfaceSize));
            return kIOReturnSuccess;
        }

        default:
            return kIOReturnUnsupported;
        }
    }

    /* Fast path: check daemon readiness & snapshot config for handshake selectors */
    if (selector == BAN_OPEN) {
        IOLockLock(gLock);
        const bool ok = aneLive(this) && gDaemon && gDaemon->ready;
        IOLockUnlock(gLock);
        if (!ok) return kIOReturnNotReady;
        __atomic_fetch_add(&gCalls00, 1U, __ATOMIC_RELAXED);
        if (a->scalarOutput && a->scalarOutputCount >= 1U) {
            a->scalarOutput[0] = 1ULL;
            a->scalarOutputCount = 1U;
        }
        return kIOReturnSuccess;
    }

    if (selector == BAN_SEND_BUILD_VER) {
        IOLockLock(gLock);
        const bool ok = aneLive(this) && gDaemon && gDaemon->ready;
        IOLockUnlock(gLock);
        return ok ? kIOReturnSuccess : kIOReturnNotReady;
    }

    if (selector == BAN_EXCHANGE_VERSION || selector == BAN_DEVICE_INFO) {
        const uint32_t capacity = a->structureOutputSize;
        a->structureOutputSize = 0U;
        if (!a->structureOutput || a->structureOutputDescriptor) {
            return kIOReturnBadArgument;
        }

        BanDaemonConfig cfg = {};
        IOLockLock(gLock);
        if (!aneLive(this) || !gDaemon || !gDaemon->ready) {
            IOLockUnlock(gLock);
            return kIOReturnNotReady;
        }
        cfg = gDaemon->config;
        IOLockUnlock(gLock);

        if (selector == BAN_EXCHANGE_VERSION) {
            const uint32_t n = __atomic_fetch_add(&gCalls0f, 1U, __ATOMIC_RELAXED);
            if (n < 4U) {
                char pname[32] = {};
                proc_selfname(pname, sizeof(pname));
                printf("BALDUR ANE: sel=0x0f proc=%s inSz=%u outCap=%u\n",
                       pname, a->structureInputSize, capacity);
            }
            if (capacity < sizeof(BanVersionInfo)) return kIOReturnNoSpace;
            if (a->structureInputDescriptor || a->structureInputSize > 0x1000U) {
                return kIOReturnBadArgument;
            }

            BanVersionInfo v = {};
            v.negotiatedDataInterfaceVersion = cfg.interfaceVersion;
            v.negotiatedCapabilityMask = cfg.capabilityMask ? cfg.capabilityMask : 0x4ULL;
            strlcpy(v.hostBuildVersionStr, "26C5035r", sizeof(v.hostBuildVersionStr));
            v.outputDictIOSurfaceSize = cfg.outputSurfaceSize;

            memcpy(a->structureOutput, &v, sizeof(v));
            a->structureOutputSize = sizeof(v);
            return kIOReturnSuccess;
        }

        const uint32_t n12 = __atomic_fetch_add(&gCalls12, 1U, __ATOMIC_RELAXED);
        if (n12 < 4U) {
            char pname[32] = {};
            proc_selfname(pname, sizeof(pname));
            printf("BALDUR ANE: sel=0x12 proc=%s outCap=%u\n", pname, capacity);
        }
        if (capacity < sizeof(BanDeviceInfo)) return kIOReturnNoSpace;

        BanDeviceInfo info = {};
        info.aneBoardtype    = cfg.boardType;
        info.hasANE          = 1U;
        info.isInternalBuild = 0U;
        info.numANEs         = 1U;
        info.numANECores     = 16U;
        strlcpy(info.aneArchitectureTypeStr, cfg.architecture, sizeof(info.aneArchitectureTypeStr));
        strlcpy(info.aneSubTypeAndVariant, cfg.variant, sizeof(info.aneSubTypeAndVariant));

        memcpy(a->structureOutput, &info, sizeof(info));
        a->structureOutputSize = sizeof(info);
        return kIOReturnSuccess;
    }

    /* Relay ALL operational virtual ANE selectors (0x10..0x1e) cleanly to baldur-aned */
    if (selector >= BAN_DICTIONARY && selector <= BAN_RELAY_MAX) {
        return submit(selector, a);
    }

    return kIOReturnUnsupported;
}

static int
publishAne()
{
    if (!gLock) {
        gLock = IOLockAlloc();
        if (!gLock) return ENOMEM;
    }
    if (gMetaState == 2U) return EIO;

    if (gMetaState == 0U) {
        void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
        if (!handle) return EIO;
        baldur_ane_meta_init();
        const OSReturn rc = OSMetaClass::postModLoad(handle);
        if (rc != kOSReturnSuccess) {
            gMetaState = 2U;
            return EIO;
        }
        gMetaState = 1U;
        __atomic_store_n(&baldur_ane_scratch_call,&aneScratchCall,__ATOMIC_RELEASE);
        __atomic_store_n(&baldur_ane_scratch_drop,&aneScratchDrop,__ATOMIC_RELEASE);
    }

    IOService *resources = IOService::getResourceService();
    if (!resources) return ENXIO;

    auto *device = OSTypeAlloc(AppleVirtIONeuralEngineDevice);
    if (!device) return ENOMEM;
    if (!device->init()) {
        device->release();
        return ENOMEM;
    }

    device->setName(BALDUR_ANE_SERVICE);
    device->setProperty("IOClass", BALDUR_ANE_SERVICE);
    device->setProperty("IOProviderClass", "IOResources");
    device->setProperty("IOMatchCategory", BALDUR_ANE_SERVICE);
    device->setProperty("IOUserClientClass", "AppleVirtIONeuralEngineDeviceUserClient");
    device->setProperty("NativeANEABI", 3ULL, 32U);
    device->setProperty("BaldurANEABI", 3ULL, 32U);

    if (!device->attach(resources)) {
        device->release();
        return ENXIO;
    }
    if (!device->start(resources)) {
        device->detach(resources);
        device->release();
        return ENXIO;
    }

    IOLockLock(gLock);
    ++gGeneration;
    gDevice = device;
    __atomic_store_n(&gEnabled, 1U, __ATOMIC_RELEASE);
    IOLockUnlock(gLock);

    device->registerService();
    printf("BALDUR ANE: virtual service %s published (ABI v2)\n", BALDUR_ANE_SERVICE);
    return 0;
}

static int
unpublishAne()
{
    IOLockLock(gLock);
    __atomic_store_n(&gEnabled, 0U, __ATOMIC_RELEASE);
    ++gGeneration;
    AneUC *daemon = disconnectDaemonLocked();
    AneDevice *device = gDevice;
    gDevice = nullptr;
    IOLockUnlock(gLock);

    if (daemon) daemon->release();
    if (device) {
        const bool ok = device->terminate();
        device->release();
        if (!ok) return EBUSY;
    }
    return 0;
}

static int
setAneEnabled(int value)
{
    if (value != 0 && value != 1) return EINVAL;
    if (!__atomic_load_n(&gBootstrapReady, __ATOMIC_ACQUIRE)) return ENXIO;
    if (__atomic_exchange_n(&gPublishing, 1U, __ATOMIC_ACQ_REL)) return EBUSY;

    int rc = 0;
    if (static_cast<bool>(value) != aneEnabled()) {
        rc = value ? publishAne() : unpublishAne();
    }
    __atomic_store_n(&gPublishing, 0U, __ATOMIC_RELEASE);
    return rc;
}

static int
aneEnableCtl SYSCTL_HANDLER_ARGS
{
    (void)arg1;
    (void)arg2;
    int value = aneEnabled() ? 1 : 0;
    int err = sysctl_handle_int(oidp, &value, 0, req);
    if (err || !req->newptr) return err;
    return setAneEnabled(value);
}

static int
aneTimeoutCtl SYSCTL_HANDLER_ARGS
{
    (void)arg1;
    (void)arg2;
    int value = static_cast<int>(__atomic_load_n(&gTimeoutMs, __ATOMIC_ACQUIRE));
    int err = sysctl_handle_int(oidp, &value, 0, req);
    if (err || !req->newptr) return err;
    if (value < 50 || value > 60000) return EINVAL;
    __atomic_store_n(&gTimeoutMs, static_cast<uint32_t>(value), __ATOMIC_RELEASE);
    return 0;
}

static int
aneStatusRead SYSCTL_HANDLER_ARGS
{
    (void)oidp;
    (void)arg1;
    (void)arg2;

    uint32_t daemonConn = 0U, daemonReady = 0U;
    uint64_t gen = 0ULL;
    char arch[32] = "none";

    if (gLock) {
        IOLockLock(gLock);
        gen = gGeneration;
        if (gDaemon) {
            daemonConn = 1U;
            daemonReady = gDaemon->ready ? 1U : 0U;
            if (gDaemon->ready && gDaemon->config.architecture[0]) {
                strlcpy(arch, gDaemon->config.architecture, sizeof(arch));
            }
        }
        IOLockUnlock(gLock);
    }

    uint64_t calls = 0ULL, ns = 0ULL, relay = 0ULL, fast = 0ULL, late = 0ULL;
    uint32_t seen = 0U, hit = 0U, armed = 0U, named = 0U, drops = 0U;
    if (gLock) {
        IOLockLock(gLock);
        calls=gShortCalls;
        ns=gShortTime;
        relay=gShortRelay;
        fast=gFastReplies;
        late=gLateReplies;
        seen=gPrepSeen; hit=gPrepHit; armed=gPrepArmed; named=gPrepNamed;
        drops=gUnmapped;
        IOLockUnlock(gLock);
    }
    char buf[512];
    const int n = snprintf(buf, sizeof(buf),
        "enabled=%u daemon=%u ready=%u gen=%llu to_ms=%u calls00=%u calls0f=%u calls12=%u "
        "relay=%u ok=%u err=%u to=%u ws_rej=%u sio=%u/%u arch=%s "
        "short=%llu total_ns=%llu relay_ns=%llu poll=%llu/%llu scratch=%u/%u/%u/%u arms=%u/%u "
        "pool=%u/%u/%u",
        aneEnabled() ? 1U : 0U, daemonConn, daemonReady,
        static_cast<unsigned long long>(gen),
        __atomic_load_n(&gTimeoutMs, __ATOMIC_ACQUIRE),
        __atomic_load_n(&gCalls00, __ATOMIC_RELAXED),
        __atomic_load_n(&gCalls0f, __ATOMIC_RELAXED),
        __atomic_load_n(&gCalls12, __ATOMIC_RELAXED),
        __atomic_load_n(&gCallsRelay, __ATOMIC_RELAXED),
        __atomic_load_n(&gOkRelay, __ATOMIC_RELAXED),
        __atomic_load_n(&gErrRelay, __ATOMIC_RELAXED),
        __atomic_load_n(&gTimeoutRelay, __ATOMIC_RELAXED),
        __atomic_load_n(&gWsReject, __ATOMIC_RELAXED),
        __atomic_load_n(&gSurfIoOk, __ATOMIC_RELAXED),
        __atomic_load_n(&gSurfIoErr, __ATOMIC_RELAXED),
        arch, (unsigned long long)calls, (unsigned long long)ns,
        (unsigned long long)relay, (unsigned long long)fast, (unsigned long long)late,
        seen,__atomic_load_n(&gPrepNew,__ATOMIC_RELAXED),hit,
        __atomic_load_n(&gPrepFail,__ATOMIC_RELAXED),armed,named,
        __atomic_load_n(&gPinned,__ATOMIC_RELAXED),drops,
        __atomic_load_n(&gRemapped,__ATOMIC_RELAXED));
    if (n < 0 || static_cast<size_t>(n) >= sizeof(buf)) return EOVERFLOW;
    return SYSCTL_OUT(req, buf, static_cast<size_t>(n) + 1U);
}

SYSCTL_PROC(_hw, OID_AUTO, native_ane_enable,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, aneEnableCtl, "I",
    "Enable Native virtual Apple Neural Engine (AppleVirtIONeuralEngineDevice)");

SYSCTL_PROC(_hw, OID_AUTO, native_ane_timeout_ms,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, aneTimeoutCtl, "I",
    "Native virtual ANE request timeout in milliseconds (50..60000)");

SYSCTL_UINT(_hw, OID_AUTO, native_ane_scratch_pool, CTLFLAG_RW | CTLFLAG_LOCKED,
    &gPoolEnabled, 0, "Remap cleared private ANE scratch after native release");
SYSCTL_UINT(_hw, OID_AUTO, native_ane_scratch_depth, CTLFLAG_RW | CTLFLAG_LOCKED,
    &gScratchDepth, 0, "Maximum ANE scratch allocations while waiting (0..4)");

SYSCTL_PROC(_hw, OID_AUTO, native_ane_status,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, aneStatusRead, "A",
    "Native virtual Apple Neural Engine status and counters");

SYSCTL_PROC(_hw, OID_AUTO, baldur_ane_enable,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, aneEnableCtl, "I",
    "Enable Baldur virtual Apple Neural Engine (AppleVirtIONeuralEngineDevice)");

SYSCTL_PROC(_hw, OID_AUTO, baldur_ane_timeout_ms,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, aneTimeoutCtl, "I",
    "Baldur virtual ANE request timeout in milliseconds (50..60000)");

SYSCTL_UINT(_hw, OID_AUTO, baldur_ane_scratch_pool, CTLFLAG_RW | CTLFLAG_LOCKED,
    &gPoolEnabled, 0, "Remap cleared private ANE scratch after native release");
SYSCTL_UINT(_hw, OID_AUTO, baldur_ane_scratch_depth, CTLFLAG_RW | CTLFLAG_LOCKED,
    &gScratchDepth, 0, "Maximum ANE scratch allocations while waiting (0..4)");

SYSCTL_PROC(_hw, OID_AUTO, baldur_ane_status,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, aneStatusRead, "A",
    "Baldur virtual Apple Neural Engine status and counters");

extern "C" void
baldur_ane_start(void)
{
    unsigned enabled = 0U;
    if (!PE_parse_boot_argn("native-ane", &enabled, sizeof(enabled))) {
        (void)PE_parse_boot_argn("baldur-ane", &enabled, sizeof(enabled));
    }
    __atomic_store_n(&gBootstrapReady, 1U, __ATOMIC_RELEASE);
    if (enabled == 1U) {
        const int rc = setAneEnabled(1);
        if (rc != 0) {
            printf("BALDUR ANE: publish failed %d\n", rc);
        }
    }
}
