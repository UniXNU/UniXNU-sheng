// SPDX-License-Identifier: BSD-2-Clause-Patent
// Front camera privacy green LED controller for the sheng board (PM8550 LPG channel 2 + TRILED green sink).
// Fail-closed over SPMI arbiter v7: verifies peripheral type/subtype and EE ownership read-only before any write.
// Driven by a single dedicated worker thread reacting to camera-active edges, kern.unixnu_led_mode, and sleep/wake.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <stdint.h>
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
#include <IOKit/pwr_mgt/RootDomain.h>
#endif
#include "ShengLed.h"
#include "ShengPowerPolicy.h"

extern "C" {
extern volatile uint32_t sheng_camera_active __attribute__((weak_import));
extern volatile uint32_t sheng_system_sleeping __attribute__((weak_import));
// [0] stage (1 probing, 2 ready, -1 map failed, -2 verify refused, -3 thread failed)
// [1] probe rc (0 ok, 1..10 refusal code from sheng_led_probe_ids)
// [2] LPG apid | type<<16 | subtype<<24
// [3] TRILED apid | type<<16 | subtype<<24
// [4] current state (0 off, 1 on)
// [5] apply count, [6] apply error count
// [7] last desired (mode<<8 | camera<<4 | sleep<<2 | wantOn)
volatile int32_t native_led_stats[8];
}

namespace {
struct Window {
    IOMemoryMap *map;
    volatile uint32_t *va;
};

bool mapWindow(Window &w, uint64_t base, uint64_t size)
{
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    w.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint32_t *>(w.map->getVirtualAddress()) : nullptr;
    return w.va != nullptr;
}

void releaseWindow(Window &w)
{
    if (w.map) w.map->release();
    w = {};
}

volatile uint32_t gStarted;
volatile uint32_t gReady;
volatile uint32_t gWakeSeq;
volatile uint32_t gDoneSeq;
volatile uint32_t gLocalSleeping;
int gWakeEvent;

uint32_t readCameraActive()
{
    return &sheng_camera_active ? __atomic_load_n(&sheng_camera_active, __ATOMIC_ACQUIRE) : 0u;
}

uint32_t readSleeping()
{
    const uint32_t local = __atomic_load_n(&gLocalSleeping, __ATOMIC_ACQUIRE);
    const uint32_t sys = &sheng_system_sleeping ? __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE) : 0u;
    return (local || sys) ? 1u : 0u;
}

void wakeWorker()
{
    __atomic_add_fetch(&gWakeSeq, 1u, __ATOMIC_ACQ_REL);
    thread_wakeup(&gWakeEvent);
}

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
IOReturn ledSleepWake(void *, void *, natural_t message, IOService *, void *, vm_size_t)
{
    switch (message) {
    case kIOMessageSystemWillSleep: {
        __atomic_store_n(&gLocalSleeping, 1u, __ATOMIC_RELEASE);
        if (__atomic_load_n(&gReady, __ATOMIC_ACQUIRE)) {
            const uint32_t target = __atomic_add_fetch(&gWakeSeq, 1u, __ATOMIC_ACQ_REL);
            thread_wakeup(&gWakeEvent);
            for (unsigned i = 0; i < 25; ++i) {
                if ((int32_t)(__atomic_load_n(&gDoneSeq, __ATOMIC_ACQUIRE) - target) >= 0) break;
                IOSleep(2);
            }
        }
        break;
    }
    case kIOMessageSystemWillNotSleep:
    case kIOMessageSystemHasPoweredOn:
        __atomic_store_n(&gLocalSleeping, 0u, __ATOMIC_RELEASE);
        if (__atomic_load_n(&gReady, __ATOMIC_ACQUIRE)) wakeWorker();
        break;
    default:
        break;
    }
    return kIOReturnSuccess;
}
#endif

void ledThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "sheng led");

    Window core = {}, cnfg = {}, obs = {}, chn = {};
    if (!mapWindow(core, SHENG_LED_SPMI_CORE, SHENG_LED_SPMI_CORE_BYTES) ||
        !mapWindow(cnfg, SHENG_LED_SPMI_CNFG, SHENG_LED_SPMI_CNFG_BYTES)) {
        releaseWindow(core);
        releaseWindow(cnfg);
        native_led_stats[0] = -1;
        IOLog("sheng led: spmi map failed\n");
        return;
    }

    br_arbiter arb = {core.va, cnfg.va, SHENG_LED_SPMI_EE};
    uint32_t ver = 0, apids = 0;
    int rc = sheng_led_check_arbiter(&arb, &ver, &apids);
    if (rc != SHENG_LED_OK) {
        releaseWindow(core);
        releaseWindow(cnfg);
        native_led_stats[1] = rc;
        native_led_stats[0] = -2;
        IOLog("sheng led: arbiter check refused rc=%d ver=0x%x apids=%u\n", rc, ver, apids);
        return;
    }

    const uint64_t obsBytes = ((uint64_t)BR_OBS_APID_STRIDE * apids + 0xfffu) & ~0xfffull;
    const uint64_t chnBytes = (uint64_t)BR_CHNL_APID_STRIDE * apids;
    if (!mapWindow(obs, SHENG_LED_SPMI_OBS, obsBytes) ||
        !mapWindow(chn, SHENG_LED_SPMI_CHN, chnBytes)) {
        releaseWindow(obs);
        releaseWindow(chn);
        releaseWindow(core);
        releaseWindow(cnfg);
        native_led_stats[0] = -1;
        IOLog("sheng led: spmi channel map failed\n");
        return;
    }

    sheng_led_hw hw = {};
    rc = sheng_led_probe_ids(obs.va, &arb, &hw);
    native_led_stats[1] = rc;
    native_led_stats[2] = (hw.lpg_apid >= 0 ? (hw.lpg_apid & 0xffff) : 0xffff) |
                          ((int32_t)hw.lpg_type << 16) | ((int32_t)hw.lpg_subtype << 24);
    native_led_stats[3] = (hw.triled_apid >= 0 ? (hw.triled_apid & 0xffff) : 0xffff) |
                          ((int32_t)hw.triled_type << 16) | ((int32_t)hw.triled_subtype << 24);
    if (rc != SHENG_LED_OK || !hw.verified) {
        releaseWindow(obs);
        releaseWindow(chn);
        releaseWindow(core);
        releaseWindow(cnfg);
        native_led_stats[0] = -2;
        IOLog("sheng led: refused writes rc=%d lpg=%d(0x%02x/0x%02x) triled=%d(0x%02x/0x%02x)\n",
              rc, hw.lpg_apid, hw.lpg_type, hw.lpg_subtype, hw.triled_apid, hw.triled_type, hw.triled_subtype);
        return;
    }

    bool currentOn = false;
    bool haveState = (sheng_led_read_green_enabled(obs.va, &arb, &hw, &currentOn) == 0);
    native_led_stats[4] = currentOn ? 1 : 0;
    __atomic_store_n(&gReady, 1u, __ATOMIC_RELEASE);
    native_led_stats[0] = 2;
    IOLog("sheng led: verified lpg apid=%d(0x%02x/0x%02x) triled apid=%d(0x%02x/0x%02x) on=%d\n",
          hw.lpg_apid, hw.lpg_type, hw.lpg_subtype, hw.triled_apid, hw.triled_type, hw.triled_subtype,
          currentOn ? 1 : 0);

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    IONotifier *sleepNotifier = nullptr;
    unsigned notifierTries = 0;
#endif

    uint32_t seenSeq = 0;
    for (;;) {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        if (!sleepNotifier && notifierTries < 240u) {
            if (IOService::getPMRootDomain()) {
                sleepNotifier = registerSleepWakeInterest(ledSleepWake, nullptr, nullptr);
            }
            ++notifierTries;
        }
#endif
        const uint32_t seq = __atomic_load_n(&gWakeSeq, __ATOMIC_ACQUIRE);
        const uint32_t mode = sheng_power_read_led_mode();
        const uint32_t camera = readCameraActive();
        const uint32_t sleeping = readSleeping();
        const bool wantOn = sheng_led_should_light(mode, camera, sleeping);
        native_led_stats[7] = (int32_t)(((mode & 0xfu) << 8) | ((camera ? 1u : 0u) << 4) |
                                        ((sleeping ? 1u : 0u) << 2) | (wantOn ? 1u : 0u));

        if (!haveState || wantOn != currentOn) {
            const uint32_t level = wantOn ? SHENG_LED_SOFT_BRIGHTNESS : 0u;
            const int arc = sheng_led_apply(obs.va, chn.va, &arb, &hw, level);
            if (arc == 0) {
                currentOn = wantOn;
                haveState = true;
                native_led_stats[4] = currentOn ? 1 : 0;
                native_led_stats[5] = native_led_stats[5] + 1;
            } else {
                native_led_stats[6] = native_led_stats[6] + 1;
                IOLog("sheng led: apply(%u) failed rc=%d\n", level, arc);
            }
        }
        seenSeq = seq;
        __atomic_store_n(&gDoneSeq, seenSeq, __ATOMIC_RELEASE);

        if (__atomic_load_n(&gWakeSeq, __ATOMIC_ACQUIRE) != seenSeq) continue;

        // Poll only while waiting for PMRootDomain sleep notifier; afterward sleep until explicitly woken.
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        const bool waitForever = sleepNotifier || notifierTries >= 240u;
#else
        const bool waitForever = true;
#endif
        if (waitForever) {
            assert_wait(&gWakeEvent, THREAD_UNINT);
        } else {
            uint64_t deadline = 0;
            clock_interval_to_deadline(250u, kMillisecondScale, &deadline);
            assert_wait_deadline(&gWakeEvent, THREAD_UNINT, deadline);
        }
        if (__atomic_load_n(&gWakeSeq, __ATOMIC_ACQUIRE) != seenSeq) {
            clear_wait(current_thread(), THREAD_AWAKENED);
        } else {
            thread_block(THREAD_CONTINUE_NULL);
        }
    }
}
}  // namespace

extern "C" void sheng_led_refresh(void)
{
    if (__atomic_load_n(&gReady, __ATOMIC_ACQUIRE)) wakeWorker();
}

extern "C" void sheng_led_probe(void)
{
    if (__atomic_exchange_n(&gStarted, 1u, __ATOMIC_ACQ_REL) != 0u) return;
    native_led_stats[0] = 1;
    thread_t thread = nullptr;
    if (kernel_thread_start(ledThread, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else {
        native_led_stats[0] = -3;
        IOLog("sheng led: thread start failed\n");
    }
}
