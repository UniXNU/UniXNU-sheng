// SPDX-License-Identifier: BSD-2-Clause-Patent
// The audio service iOS's audio server plug-in opens (hal/ShengAudioPlugIn.c, interface in ShengAudioAbi.h). The service maps the
// control page and the two sample rings that AudioProbe.cpp owns and passes start and stop requests to its thread; the samples
// themselves never pass through here. AudioProbe.cpp registers this file's classes (static initializer taken out of __mod_init_func
// by the build) and starts the service once the speaker path is ready.
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include "ShengAudioAbi.h"
#include "ShengAudioClient.h"

extern "C" IOBufferMemoryDescriptor *sheng_audio_memory(uint32_t type);   // retained; null when absent
extern "C" int sheng_audio_request(uint32_t selector);                     // 0 accepted
// [0] service state (1 published; negative: the step that failed), [1] opens, [2] closes, [3] requests, [4] refused requests,
// [5] memory maps
extern "C" {volatile int32_t native_audio_service[8];}
extern "C" vm_offset_t phystokv(uint64_t pa);
extern "C" uint64_t pmap_find_pa(void *pmap, uint64_t va);
// [audio-clock]: the last host clock request: the step it stopped at (0 done, 1 address, 2 prepare, 3 read through the caller, 4 physical
// address, 5 value), the caller's address, the physical address, the value the caller reads (bits).
extern "C" {volatile uint64_t native_audio_clock[4];}

// CoreAudio takes the host clock to be 24 MHz (the timer of Apple's chips; AudioGetHostClockFrequency and the audio server's IO clock
// read one constant), so on this board's 19.2 MHz timer the audio server slept 512000 ticks (26.7 ms) for each 1024-frame cycle of
// 21.3 ms and fell behind until a time stamp pulled it forward (i546: 858 of 1474 cycles 25 to 40 ms apart, skew down to -13052 frames,
// stutter). The constant lives in the dyld shared cache, on a page with code, so the caller cannot write it; this sets the shared page
// itself, once for every process. Only a 24 MHz value inside the shared region is changed.
static IOReturn setHostClock(task_t task, uint64_t address) {
    constexpr uint64_t kApple = 0x4176e36000000000ULL;   // 24000000.0
    native_audio_clock[1] = address;
    native_audio_clock[2] = 0;
    native_audio_clock[3] = 0;
    native_audio_clock[0] = 1;
    if ((address & 7) || address < 0x180000000ULL || address >= 0x400000000ULL) return kIOReturnBadArgument;
    IOMemoryDescriptor *memory = IOMemoryDescriptor::withAddressRange(address, 8, kIODirectionOut, task);
    if (!memory) return kIOReturnNoMemory;
    native_audio_clock[0] = 2;
    IOReturn r = memory->prepare();
    if (r != kIOReturnSuccess) {memory->release(); return r;}
    // The physical address from the caller's own page table: the one IOKit gave (getPhysicalSegment) held 0 (i549, i551).
    uint64_t seen = 0;
    native_audio_clock[0] = 3;
    r = copyin(address, &seen, 8) ? kIOReturnNotReadable : kIOReturnNoResources;
    native_audio_clock[3] = seen;
    const uint64_t pa = r == kIOReturnNoResources ? pmap_find_pa(get_task_pmap(task), address) : 0;
    native_audio_clock[2] = pa;
    if (pa) {
        native_audio_clock[0] = 4;
        volatile uint64_t *value = reinterpret_cast<volatile uint64_t *>(phystokv(pa));
        mach_timebase_info_data_t tb;
        clock_timebase_info(&tb);
        // The timer frequency as a double, built from the integer (no floating point here).
        const uint64_t hz = 1000000000ULL * tb.denom / tb.numer;
        const unsigned top = 63 - (unsigned)__builtin_clzll(hz);
        const uint64_t bits = (uint64_t)(1023 + top) << 52 | ((hz << (52 - top)) & ((1ULL << 52) - 1));
        r = kIOReturnUnsupported;
        if (*value == seen && (seen == kApple || seen == bits)) {
            native_audio_clock[0] = 5;
            *value = bits;
            __asm__ volatile("dsb sy" ::: "memory");
            native_audio_clock[0] = 0;
            r = kIOReturnSuccess;
        }
    }
    memory->complete();
    memory->release();
    return r;
}

class ShengAudio : public IOService {
    OSDeclareDefaultStructors(ShengAudio)
    IOLock *requestLock = nullptr;
    ShengAudioUsers users = {};
public:
    void free() override {
        if (requestLock) IOLockFree(requestLock);
        IOService::free();
    }
    IOReturn request(ShengAudioClient &client, uint32_t selector) {
        IOLockLock(requestLock);
        const int result = sheng_audio_client_request(&users, &client, selector, sheng_audio_request);
        IOLockUnlock(requestLock);
        return result ? kIOReturnNotReady : kIOReturnSuccess;
    }
    void close(ShengAudioClient &client) {
        IOLockLock(requestLock);
        sheng_audio_client_close(&users, &client, sheng_audio_request);
        IOLockUnlock(requestLock);
    }
    bool startAudio() {
        requestLock = IOLockAlloc();
        if (!requestLock) return false;
        // iOS's audio server is sandboxed against unknown user clients; the kernel lets these processes open this service.
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        // macOS: the audio server runs drivers of /Library/Audio/Plug-Ins/HAL in its driver service helper
        // (com.apple.audio.Core-Audio-Driver-Service.helper, compared by its first 16 characters).
        setProperty("NativeSandboxGrantProcess", "coreaudiod,com.apple.audio.Core-Audio-Driver-Service.helper");
#else
        setProperty("NativeSandboxGrantProcess", "audiomxd,mediaserverd");
#endif
        setProperty("IOUserClientClass", "ShengAudioUserClient");
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(ShengAudio, IOService)

class ShengAudioUserClient : public IOUserClient {
    OSDeclareDefaultStructors(ShengAudioUserClient)
    task_t owner = nullptr;
    ShengAudio *audio = nullptr;
    ShengAudioClient client = {};
public:
    bool initWithTask(task_t task, void *security, UInt32 type, OSDictionary *properties) override {
        if (!IOUserClient::initWithTask(task, security, type, properties)) return false;
        owner = task;
        return true;
    }
    bool start(IOService *provider) override {
        audio = OSDynamicCast(ShengAudio, provider);
        if (!audio || !IOUserClient::start(provider)) {audio = nullptr; return false;}
        native_audio_service[1] = native_audio_service[1] + 1;
        return true;
    }
    IOReturn clientClose() override {
        // A diagnostic reader has no playback ownership. Release only this
        // connection's references; other active connections keep their stream.
        if (audio) audio->close(client);
        native_audio_service[2] = native_audio_service[2] + 1;
        terminate();
        return kIOReturnSuccess;
    }
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override {
        IOBufferMemoryDescriptor *m = sheng_audio_memory(type);
        if (!m) return kIOReturnBadArgument;
        *options = 0;
        *memory = m;   // the caller consumes the reference
        native_audio_service[5] = native_audio_service[5] + 1;
        return kIOReturnSuccess;
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch, OSObject *target,
                            void *reference) override {
        if (!args || !audio) return kIOReturnBadArgument;
        if (selector == ShengAudioSetHostClock && args->scalarInputCount == 1 && !args->structureInputSize)
            return setHostClock(owner, args->scalarInput[0]);
        if (selector > ShengAudioStopInput || args->scalarInputCount || args->structureInputSize) return kIOReturnBadArgument;
        native_audio_service[3] = native_audio_service[3] + 1;
        const IOReturn result = audio->request(client, selector);
        if (result != kIOReturnSuccess) native_audio_service[4] = native_audio_service[4] + 1;
        return result;
    }
};
OSDefineMetaClassAndStructors(ShengAudioUserClient, IOUserClient)

// Called by AudioProbe.cpp once the speaker path is ready and this file's classes are registered.
extern "C" void sheng_audio_service_start(void) {
    ShengAudio *audio = OSTypeAlloc(ShengAudio);
    if (!audio || !audio->init() || !audio->attach(IOService::getPlatform())) {
        if (audio) audio->release();
        native_audio_service[0] = -1;
        return;
    }
    if (!audio->start(IOService::getPlatform()) || !audio->startAudio()) {
        native_audio_service[0] = -2;
        audio->detach(IOService::getPlatform());
        audio->release();
        return;
    }
    native_audio_service[0] = 1;
    audio->release();   // the platform's attachment keeps it
}
