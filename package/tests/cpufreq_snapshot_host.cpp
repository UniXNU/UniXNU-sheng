// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host exercise of the production CpuFreqProbe.cpp and the extracted C sysctl handler.
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <sys/mman.h>
#include <unistd.h>

static constexpr uint64_t kBases[4] = {0x17d91000, 0x17d92000, 0x17d93000, 0x17d90000};
static uint32_t *gWindows[4];
static bool gCanMap[4] = {true, true, true, true};
static std::vector<class IOMemoryMap *> gMaps;
static unsigned gMapAttempts, gMapSuccesses, gLockAllocations, gThreadStarts, gThreadDeallocations;
static bool gFailLockAllocation, gFailThreadStart;
static std::atomic<uint64_t> gAbsTime{1000000};
static constexpr uint64_t kTimebaseNumer = 3, kTimebaseDenom = 2;
static uint64_t rawForNs(uint64_t ns) { return ns * kTimebaseDenom / kTimebaseNumer; }
static uint64_t nsForRaw(uint64_t raw) { return raw * kTimebaseNumer / kTimebaseDenom; }
static std::array<std::atomic<uint64_t>, 8> gIdle{};
static std::array<uint32_t, 11> gBootArgs{};
static std::mutex gSleepMutex;
static std::condition_variable gSleepCv;
static std::vector<std::array<uint32_t, 8>> gBusySchedule;
static std::function<void(size_t)> gOnSleepStep;
static size_t gSleepCalls, gSleepPermits;
static bool gSleepGated, gSleepWaiting;

struct IOLock { std::mutex mutex; };
class IOMemoryMap {
public:
    explicit IOMemoryMap(uintptr_t address) : address(address) {}
    uintptr_t getVirtualAddress() const { return address; }
    void release() {}
    uintptr_t address;
};
class IODeviceMemory {
public:
    explicit IODeviceMemory(unsigned index) : index(index) {}
    static IODeviceMemory *withRange(uint64_t base, uint64_t size);
    IOMemoryMap *map(unsigned options);
    void release() { delete this; }
    unsigned index;
};
using wait_result_t = int;
using thread_t = void *;
static constexpr int KERN_SUCCESS = 0, KERN_FAILURE = 1;
static constexpr unsigned kIOMapAnywhere = 1, kIOMapInhibitCache = 2;

extern "C" int PE_parse_boot_argn(const char *, void *, int);
extern "C" void absolutetime_to_nanoseconds(uint64_t, uint64_t *);
extern "C" void nanoseconds_to_absolutetime(uint64_t, uint64_t *);
extern "C" uint64_t mach_absolute_time(void);
extern "C" int kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *);
extern "C" void thread_deallocate(thread_t);
extern "C" void IOSleep(unsigned);
extern "C" void IODelay(unsigned);
extern "C" IOLock *IOLockAlloc(void);
extern "C" void IOLockLock(IOLock *);
extern "C" void IOLockUnlock(IOLock *);
extern "C" uint64_t sheng_cpu_idle_mach(int);
extern "C" int host_sysctl_test(void);
extern "C" int host_sysctl_lut_test(void);

#include "../CpuFreqProbe.cpp"

extern "C" {
volatile uint32_t native_adreno_method_stats[22][4];
static uint32_t gAdrenoSubmitExtra = 0;
static bool gIncrementSubmitOnSleep = false;
uint32_t native_adreno_submit_count(void) {
    return native_adreno_method_stats[5][0] + native_adreno_method_stats[19][0] + native_adreno_method_stats[21][0] + gAdrenoSubmitExtra;
}
volatile uint32_t native_hid_input_events[8];
volatile int32_t native_keyboard_hid_stats[6];
volatile uint32_t native_thermal_info[9];
volatile uint32_t native_thermal_over[3];
volatile int32_t native_thermal_now[8];
volatile uint32_t native_thermal_lmh[3][8];
volatile uint32_t sheng_system_sleeping;
volatile uint32_t native_legacy_panel_off;
volatile uint32_t native_external_display_active;
volatile uint32_t sheng_thermal_pressure_level;
volatile uint32_t sheng_power_mode;
volatile uint32_t sheng_sched_low_power;
volatile uint32_t sheng_gpu_busy_pm = 450u;
int sheng_edge_prime_cpu = 7;
static std::atomic<bool> gHostGpuRenderActive{true};
static std::atomic<uint32_t> gHostPrimeRole{3u};
bool sheng_sched_has_active_gpu_render(void) { return gHostGpuRenderActive.load(std::memory_order_relaxed); }
uint32_t sheng_sched_cpu_running_role(int cpuid) {
    return (cpuid == sheng_edge_prime_cpu) ? gHostPrimeRole.load(std::memory_order_relaxed) : 0u;
}
static bool hostSharedHeld;
bool sm8550_apps_smmu_lock(void) { if (hostSharedHeld) return false; hostSharedHeld = true; return true; }
void sm8550_apps_smmu_unlock(void) { hostSharedHeld = false; }
volatile uint32_t armcpu_cpu_init_completed = 1;
static std::atomic<uint32_t> gRecCoreCalls{0};
static std::atomic<uint32_t> gLastRecCoreMask{SHENG_CPU_MASK_ALL};
static std::atomic<bool> gRecCoreSawLockHeld{false};
static std::atomic<uint32_t> gAwdlPanelCalls{0};
static std::atomic<int> gLastAwdlPanelOn{-1};
static std::atomic<bool> gAwdlPanelSawLockHeld{false};
void sheng_wifi_awdl_panel_power(int on) {
    if (gLock) {
        if (!gLock->mutex.try_lock()) {
            gAwdlPanelSawLockHeld.store(true, std::memory_order_relaxed);
        } else {
            gLock->mutex.unlock();
        }
    }
    gLastAwdlPanelOn.store(on, std::memory_order_relaxed);
    gAwdlPanelCalls.fetch_add(1u, std::memory_order_relaxed);
}
static std::atomic<uint32_t> gPsciParkedCalls{0};
static std::atomic<uint32_t> gLastPsciParkedMask{0};
static std::atomic<bool> gPsciParkedSawLockHeld{false};
static std::atomic<uint32_t> gSpiParkCalls{0};
static std::atomic<int> gLastSpiParkState{0};
static std::atomic<bool> gSpiParkSawLockHeld{false};
static std::vector<std::string> gParkEvents;
static void recordParkEvent(const char *tag, uint32_t val, bool hex) {
    char buf[32];
    std::snprintf(buf, sizeof buf, hex ? "%s:0x%x" : "%s:%u", tag, val);
    gParkEvents.emplace_back(buf);
}
void sched_perfcontrol_update_recommended_cores(uint32_t recommended_cores) {
    if (gLock) {
        if (!gLock->mutex.try_lock()) {
            gRecCoreSawLockHeld.store(true, std::memory_order_relaxed);
        } else {
            gLock->mutex.unlock();
        }
    }
    gLastRecCoreMask.store(recommended_cores, std::memory_order_relaxed);
    gRecCoreCalls.fetch_add(1u, std::memory_order_relaxed);
    recordParkEvent("rec", recommended_cores, true);
}
void armcpu_psci_set_parked_mask(uint32_t mask) {
    if (gLock) {
        if (!gLock->mutex.try_lock()) {
            gPsciParkedSawLockHeld.store(true, std::memory_order_relaxed);
        } else {
            gLock->mutex.unlock();
        }
    }
    gLastPsciParkedMask.store(mask, std::memory_order_relaxed);
    gPsciParkedCalls.fetch_add(1u, std::memory_order_relaxed);
    recordParkEvent("psci", mask, true);
}
int armcpu_spi_park_to_boot(int park) {
    if (gLock) {
        if (!gLock->mutex.try_lock()) {
            gSpiParkSawLockHeld.store(true, std::memory_order_relaxed);
        } else {
            gLock->mutex.unlock();
        }
    }
    gLastSpiParkState.store(park ? 1 : 0, std::memory_order_relaxed);
    gSpiParkCalls.fetch_add(1u, std::memory_order_relaxed);
    recordParkEvent("spi", park ? 1u : 0u, false);
    return 0;
}
}
static int gGoldShedBootArg = -1;
static int gD2ShedTurboBootArg = -1;
static int gD0HidBoostBootArg = -1;
static int gGameKneeBootArg = -1;
static int gAntiLmhBootArg = -1;
static int gIdleL3SaveBootArg = -1;
static int gPanelOffParkBootArg = -1;
static int gBrightSaveBootArg = -1;

static uint64_t gThermalSampleNsOverride = 0;
static uint32_t gThermalPeriodMs = 100;
static bool gThermalFreezeSampleNs = false;
static int32_t gThermalGpuMc = kThermalNone;
static int32_t gThermalMemMc = kThermalNone;
static uint32_t gThermalPressureLevel = 0;
static size_t gStaleJumpAtStep = ~size_t(0);
static uint64_t gStaleJumpNs = 0;

extern "C" bool sheng_thermal_boost_snapshot(ShengThermalBoostSnapshot *out) {
    if (!out || native_thermal_info[0] != 2) return false;
    uint64_t nowNs = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &nowNs);
    out->sample_ns = gThermalFreezeSampleNs ? gThermalSampleNsOverride : nowNs;
    out->period_ms = gThermalPeriodMs;
    out->sample_count = native_thermal_info[1] ? native_thermal_info[1] : 1u;
    out->over_any = (native_thermal_over[0] | native_thermal_over[1] | native_thermal_over[2]) != 0 ? 1u : 0u;
    for (unsigned d = 0; d < 3; ++d) {
        out->cpu_mc[d] = native_thermal_now[d];
        out->lmh_pending[d] = native_thermal_lmh[d][7];
    }
    out->gpu_mc = gThermalGpuMc;
    out->mem_mc = gThermalMemMc;
    out->pressure_level = gThermalPressureLevel ? gThermalPressureLevel : sheng_thermal_pressure_level;
    return true;
}

static std::atomic<unsigned> checks;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } ++checks; } while (0)

struct StopSampler {};

static int windowIndex(uint64_t base) {
    for (unsigned i = 0; i < 4; ++i) if (base == kBases[i]) return static_cast<int>(i);
    return -1;
}

IODeviceMemory *IODeviceMemory::withRange(uint64_t base, uint64_t size) {
    ++gMapAttempts;
    const int index = windowIndex(base);
    if (index < 0 || size != 0x1000 || !gWindows[index]) return nullptr;
    return new IODeviceMemory(static_cast<unsigned>(index));
}
IOMemoryMap *IODeviceMemory::map(unsigned options) {
    (void)options;
    if (!gCanMap[index]) return nullptr;
    auto *mapping = new IOMemoryMap(reinterpret_cast<uintptr_t>(gWindows[index]));
    gMaps.push_back(mapping);
    ++gMapSuccesses;
    return mapping;
}

extern "C" int PE_parse_boot_argn(const char *name, void *out, int size) {
    if (std::strcmp(name, "edge-gold-lmh-shed") == 0 && size >= static_cast<int>(sizeof(uint32_t))) {
        if (gGoldShedBootArg < 0) return 0;
        const uint32_t v = static_cast<uint32_t>(gGoldShedBootArg);
        std::memcpy(out, &v, sizeof v);
        return 1;
    }
    if (std::strcmp(name, "cpufreq-d2-shed-turbo") == 0 && size >= static_cast<int>(sizeof(uint32_t))) {
        if (gD2ShedTurboBootArg < 0) return 0;
        const uint32_t v = static_cast<uint32_t>(gD2ShedTurboBootArg);
        std::memcpy(out, &v, sizeof v);
        return 1;
    }
    if (std::strcmp(name, "cpufreq-d0-hid-boost") == 0 && size >= static_cast<int>(sizeof(uint32_t))) {
        if (gD0HidBoostBootArg < 0) return 0;
        const uint32_t v = static_cast<uint32_t>(gD0HidBoostBootArg);
        std::memcpy(out, &v, sizeof v);
        return 1;
    }
    if (std::strcmp(name, "cpufreq-game-knee") == 0 && size >= static_cast<int>(sizeof(uint32_t))) {
        if (gGameKneeBootArg < 0) return 0;
        const uint32_t v = static_cast<uint32_t>(gGameKneeBootArg);
        std::memcpy(out, &v, sizeof v);
        return 1;
    }
    if (std::strcmp(name, "cpufreq-anti-lmh") == 0 && size >= static_cast<int>(sizeof(uint32_t))) {
        if (gAntiLmhBootArg < 0) return 0;
        const uint32_t v = static_cast<uint32_t>(gAntiLmhBootArg);
        std::memcpy(out, &v, sizeof v);
        return 1;
    }
    if (std::strcmp(name, "cpufreq-idle-l3-save") == 0 && size >= static_cast<int>(sizeof(uint32_t))) {
        if (gIdleL3SaveBootArg < 0) return 0;
        const uint32_t v = static_cast<uint32_t>(gIdleL3SaveBootArg);
        std::memcpy(out, &v, sizeof v);
        return 1;
    }
    if (std::strcmp(name, "cpufreq-bright-save") == 0 && size >= static_cast<int>(sizeof(uint32_t))) {
        if (gBrightSaveBootArg < 0) return 0;
        const uint32_t v = static_cast<uint32_t>(gBrightSaveBootArg);
        std::memcpy(out, &v, sizeof v);
        return 1;
    }
    if (std::strcmp(name, "cpufreq-panel-off-park") == 0 && size >= static_cast<int>(sizeof(uint32_t))) {
        if (gPanelOffParkBootArg < 0) return 0;
        const uint32_t v = static_cast<uint32_t>(gPanelOffParkBootArg);
        std::memcpy(out, &v, sizeof v);
        return 1;
    }
    static const char *const names[] = {
        "cpufreq", "cpufreq-cap", "cpufreq-min", "cpufreq-boost-ms", "cpufreq-frame-ms", "cpufreq-frame-pct",
        "cpufreq-boost", "cpufreq-boost-max-c", "cpufreq-boost-resume-c", "cpufreq-thermal-legacy", "cpufreq-e-shed"
    };
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; ++i) {
        if (std::strcmp(name, names[i]) == 0 && size >= static_cast<int>(sizeof(uint32_t))) {
            const auto it = gBootArgs[i];
            if (!it) return 0;
            std::memcpy(out, &it, sizeof it);
            return 1;
        }
    }
    return 0;
}
extern "C" uint64_t mach_absolute_time(void) { return gAbsTime.load(std::memory_order_relaxed); }
extern "C" void absolutetime_to_nanoseconds(uint64_t t, uint64_t *out) { *out = nsForRaw(t); }
extern "C" void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *out) { *out = rawForNs(ns); }
extern "C" int kernel_thread_start(void (*entry)(void *, wait_result_t), void *arg, thread_t *thread) {
    ++gThreadStarts;
    *thread = reinterpret_cast<thread_t>(entry);
    (void)arg;
    return gFailThreadStart ? KERN_FAILURE : KERN_SUCCESS;
}
extern "C" void thread_deallocate(thread_t) { ++gThreadDeallocations; }
extern "C" IOLock *IOLockAlloc(void) {
    ++gLockAllocations;
    return gFailLockAllocation ? nullptr : new IOLock;
}
extern "C" void IOLockLock(IOLock *lock) { lock->mutex.lock(); }
extern "C" void IOLockUnlock(IOLock *lock) { lock->mutex.unlock(); }
extern "C" uint64_t sheng_cpu_idle_mach(int cpu) { return gIdle[static_cast<unsigned>(cpu)].load(std::memory_order_relaxed); }
static size_t gDelayCalls;
extern "C" void IODelay(unsigned us) { (void)us; ++gDelayCalls; }
extern "C" void IOSleep(unsigned ms) {
    std::array<uint32_t, 8> busy{};
    size_t step;
    if (gSleepGated) {
        std::unique_lock<std::mutex> guard(gSleepMutex);
        step = gSleepCalls++;
        if (step >= gBusySchedule.size()) throw StopSampler{};
        gSleepWaiting = true;
        gSleepCv.notify_all();
        gSleepCv.wait(guard, [] { return gSleepPermits != 0; });
        --gSleepPermits;
        gSleepWaiting = false;
        busy = gBusySchedule[step];
    } else {
        step = gSleepCalls++;
        if (step >= gBusySchedule.size()) throw StopSampler{};
        busy = gBusySchedule[step];
    }
    uint64_t dtNs = static_cast<uint64_t>(ms) * 1000000;
    if (step == gStaleJumpAtStep) {
        uint64_t beforeNs = 0;
        absolutetime_to_nanoseconds(mach_absolute_time(), &beforeNs);
        gThermalSampleNsOverride = beforeNs;
        gThermalFreezeSampleNs = true;
        dtNs += gStaleJumpNs;
    }
    gAbsTime.fetch_add(rawForNs(dtNs), std::memory_order_relaxed);
    if (gIncrementSubmitOnSleep) ++gAdrenoSubmitExtra;
    for (unsigned c = 0; c < 8; ++c)
        gIdle[c].fetch_add(rawForNs(dtNs) * (1000 - busy[c]) / 1000, std::memory_order_relaxed);
    if (gOnSleepStep) gOnSleepStep(step);
}

static uint32_t lutRow(unsigned l, unsigned cores = 2, unsigned source = 1) {
    return (source << 30) | (cores << 16) | l;
}
static void initWindows() {
    for (unsigned i = 0; i < 4; ++i) {
        void *memory = nullptr;
        CHECK(posix_memalign(&memory, 4096, 4096) == 0);
        gWindows[i] = static_cast<uint32_t *>(memory);
        std::memset(gWindows[i], 0, 4096);
        gWindows[i][0] = 1;
        gWindows[i][0x20 / 4] = 20; // hardware state is 384 MHz and does not follow the fake vote
        gWindows[i][0xb0 / 4] = 1;
        gWindows[i][0x100 / 4 + 0] = lutRow(0, 2, 0);      // GPLL0/2 = 300 MHz
        gWindows[i][0x100 / 4 + 1] = lutRow(20);           // 384 MHz
        gWindows[i][0x100 / 4 + 2] = lutRow(30);           // 576 MHz
        gWindows[i][0x100 / 4 + 3] = lutRow(40);           // 768 MHz
        gWindows[i][0x100 / 4 + 4] = lutRow(50, 1);        // 960 MHz turbo: excluded for CPU domains
        gWindows[i][0x100 / 4 + 5] = lutRow(50);           // duplicate-frequency terminator
        gWindows[i][0x100 / 4 + 6] = lutRow(60);           // unreachable 1152 MHz row after terminator
    }
}
static void configure(unsigned mode, unsigned cap = 0, unsigned floor = 0,
                      unsigned boost = 0, unsigned boostMaxC = 0, unsigned boostResumeC = 0,
                      unsigned thermalLegacy = 0, unsigned eShed = 0) {
    gBootArgs = {mode, cap, floor, 1000, 300, 60, boost, boostMaxC, boostResumeC, thermalLegacy, eShed};
    gThermalGpuMc = kThermalNone;
    gThermalMemMc = kThermalNone;
    gThermalPressureLevel = 0;
    gAdrenoSubmitExtra = 0;
}
static std::string snapshot() {
    char text[SHENG_CPUFREQ_SNAPSHOT_TEXT];
    const size_t size = sheng_cpufreq_snapshot_text(text, sizeof text);
    CHECK(size > 0 && size <= sizeof text && text[size - 1] == '\0');
    return std::string(text, size - 1);
}
static sheng_cpufreq_lut_snapshot lutSnapshot() {
    sheng_cpufreq_lut_snapshot result{};
    CHECK(sheng_cpufreq_lut_snapshot_copy(&result, sizeof result) == sizeof result);
    return result;
}
static std::string lineFor(const std::string &text, const std::string &prefix) {
    const size_t start = text.find(prefix);
    CHECK(start != std::string::npos);
    const size_t end = text.find('\n', start);
    CHECK(end != std::string::npos);
    return text.substr(start, end - start);
}
static uint32_t field(const std::string &line, const char *name) {
    const std::string key = std::string(" ") + name + "=";
    const size_t at = line.find(key);
    CHECK(at != std::string::npos);
    char *end = nullptr;
    const unsigned long value = std::strtoul(line.c_str() + at + key.size(), &end, 10);
    CHECK(end != line.c_str() + at + key.size());
    return static_cast<uint32_t>(value);
}
static uint64_t wideField(const std::string &line, const char *name) {
    const std::string key = std::string(" ") + name + "=";
    const size_t at = line.find(key);
    CHECK(at != std::string::npos);
    char *end = nullptr;
    const unsigned long long value = std::strtoull(line.c_str() + at + key.size(), &end, 10);
    CHECK(end != line.c_str() + at + key.size());
    return static_cast<uint64_t>(value);
}
static std::array<uint32_t, 8> cpuFields(const std::string &text) {
    const std::string line = lineFor(text, "cpu_busy_pm=");
    std::array<uint32_t, 8> values{};
    const int count = std::sscanf(line.c_str(), "cpu_busy_pm=%u,%u,%u,%u,%u,%u,%u,%u",
        &values[0], &values[1], &values[2], &values[3], &values[4], &values[5], &values[6], &values[7]);
    CHECK(count == 8);
    return values;
}
static bool coherentSnapshot(const std::string &text) {
    if (text.find("available=1") == std::string::npos || text.find("mode=4 busy_valid=1") == std::string::npos) return false;
    const std::array<uint32_t, 8> cpu = cpuFields(text);
    const unsigned max0 = std::max(cpu[0], std::max(cpu[1], cpu[2]));
    const unsigned max1 = std::max(std::max(cpu[3], cpu[4]), std::max(cpu[5], cpu[6]));
    return field(lineFor(text, "d0 "), "busy_pm") == max0 &&
           field(lineFor(text, "d1 "), "busy_pm") == max1 &&
           field(lineFor(text, "d2 "), "busy_pm") == cpu[7];
}
static void checkBounds() {
    char untouched[12];
    std::memset(untouched, 0x5a, sizeof untouched);
    CHECK(sheng_cpufreq_snapshot_text(nullptr, 8) == 0);
    CHECK(sheng_cpufreq_snapshot_text(untouched + 2, 0) == 0);
    CHECK(untouched[0] == 0x5a && untouched[1] == 0x5a && untouched[2] == 0x5a);
    CHECK(sheng_cpufreq_snapshot_text(untouched + 2, 1) == 1);
    CHECK(untouched[2] == '\0' && untouched[1] == 0x5a && untouched[3] == 0x5a);
    CHECK(sheng_cpufreq_snapshot_text(untouched + 2, 7) == 7);
    CHECK(untouched[8] == '\0' && untouched[1] == 0x5a && untouched[9] == 0x5a);
    char full[SHENG_CPUFREQ_SNAPSHOT_TEXT];
    const size_t length = sheng_cpufreq_snapshot_text(full, sizeof full);
    CHECK(length > 1 && full[length - 1] == '\0' && std::strlen(full) + 1 == length);
}
static void checkLutCopyBounds() {
    sheng_cpufreq_lut_snapshot lut{};
    CHECK(sheng_cpufreq_lut_snapshot_copy(nullptr, sizeof lut) == 0);
    CHECK(sheng_cpufreq_lut_snapshot_copy(&lut, sizeof lut - 1) == 0);
    CHECK(sheng_cpufreq_lut_snapshot_copy(&lut, sizeof lut) == sizeof lut);
    CHECK(lut.version == SHENG_CPUFREQ_LUT_VERSION && lut.byte_size == sizeof lut);
}
static void cleanup() {
    for (IOMemoryMap *map : gMaps) delete map;
    gMaps.clear();
    if (gLock) { delete gLock; gLock = nullptr; }
    if (gMemBcmLock) { delete gMemBcmLock; gMemBcmLock = nullptr; }
    for (unsigned i = 0; i < 4; ++i) { std::free(gWindows[i]); gWindows[i] = nullptr; }
    gGoldShedBootArg = -1;
    gD2ShedTurboBootArg = -1;
    gD0HidBoostBootArg = -1;
    gGameKneeBootArg = -1;
    gAntiLmhBootArg = -1;
    gIdleL3SaveBootArg = -1;
    gPanelOffParkBootArg = -1;
    armcpu_cpu_init_completed = 1;
    gRecCoreCalls.store(0u, std::memory_order_relaxed);
    gLastRecCoreMask.store(SHENG_CPU_MASK_ALL, std::memory_order_relaxed);
    gRecCoreSawLockHeld.store(false, std::memory_order_relaxed);
    gAwdlPanelCalls.store(0u, std::memory_order_relaxed);
    gLastAwdlPanelOn.store(-1, std::memory_order_relaxed);
    gAwdlPanelSawLockHeld.store(false, std::memory_order_relaxed);
    gPsciParkedCalls.store(0u, std::memory_order_relaxed);
    gLastPsciParkedMask.store(0u, std::memory_order_relaxed);
    gPsciParkedSawLockHeld.store(false, std::memory_order_relaxed);
    gSpiParkCalls.store(0u, std::memory_order_relaxed);
    gLastSpiParkState.store(0, std::memory_order_relaxed);
    gSpiParkSawLockHeld.store(false, std::memory_order_relaxed);
    gParkEvents.clear();
    sheng_thermal_pressure_level = 0;
    sheng_power_mode = 0;
    native_legacy_panel_off = 0;
    sheng_system_sleeping = 0;
}
static void checkNoMmioRead() {
    // Poison the live register virtual addresses; any attempted rd32/wr32 in either cached read path faults.
    uintptr_t saved[3];
    for (unsigned d = 0; d < 3; ++d) { saved[d] = gDomain[d].va; gDomain[d].va = 1; }
    const uintptr_t savedL3 = gL3.va;
    gL3.va = 1;
    const unsigned mappings = gMapAttempts;
    CHECK(coherentSnapshot(snapshot()));
    CHECK(host_sysctl_test() == 0);
    CHECK(host_sysctl_lut_test() == 0);
    checkLutCopyBounds();
    CHECK(gMapAttempts == mappings && native_cpufreq_count == 0 && native_cpufreq_ring == nullptr);
    for (unsigned d = 0; d < 3; ++d) gDomain[d].va = saved[d];
    gL3.va = savedL3;
}

static int disabledTest() {
    initWindows();
    configure(0);
    sheng_cpufreq_probe();
    sheng_cpufreq_poll();
    CHECK(gMapAttempts == 0 && gLockAllocations == 0 && !gSnapshotLock);
    const std::string text = snapshot();
    CHECK(text.find("available=0 sequence=0") != std::string::npos);
    CHECK(text.find("mode=0 busy_valid=0") != std::string::npos);
    const auto lut = lutSnapshot();
    CHECK(lut.domain_count == 3 && lut.entries_per_domain == SHENG_CPUFREQ_LUT_ENTRIES);
    for (const auto &domain : lut.domain) {
        CHECK(domain.flags == 0 && domain.row_count == 0);
        CHECK(domain.duplicate_frequency_index == SHENG_CPUFREQ_LUT_NO_DUPLICATE_INDEX);
    }
    checkBounds();
    cleanup();
    return 0;
}
static int lockFailureTest() {
    initWindows();
    configure(4);
    gFailLockAllocation = true;
    sheng_cpufreq_probe();
    sheng_cpufreq_poll();
    CHECK(gLockAllocations == 1 && gMapAttempts == 0 && !gSnapshotLock);
    CHECK(snapshot().find("available=0 sequence=0") != std::string::npos);
    cleanup();
    return 0;
}
static int mode1Test() {
    initWindows();
    configure(1);
    gWindows[1][0] = 0;
    gCanMap[2] = false;
    sheng_cpufreq_probe();
    std::string text = snapshot();
    CHECK(text.find("available=1 sequence=1") != std::string::npos);
    CHECK(text.find("mode=1 busy_valid=0") != std::string::npos);
    const std::string d0 = lineFor(text, "d0 "), d1 = lineFor(text, "d1 "), d2 = lineFor(text, "d2 ");
    CHECK(field(d0, "mapped") == 1 && field(d0, "enabled") == 1 && field(d0, "ready") == 0);
    CHECK(field(d1, "mapped") == 1 && field(d1, "enabled") == 0 && field(d1, "ready") == 0);
    CHECK(field(d2, "mapped") == 0 && field(d2, "enabled") == 0 && field(d2, "ready") == 0);
    CHECK(field(d0, "lut_min_khz") == 300000 && field(d0, "lut_max_khz") == 768000);
    CHECK(field(d1, "lut_min_khz") == 0 && field(d2, "lut_max_khz") == 0);
    const auto lut = lutSnapshot();
    CHECK(lut.domain[0].flags == (SHENG_CPUFREQ_LUT_FLAG_CAPTURED | SHENG_CPUFREQ_LUT_FLAG_ENABLED | SHENG_CPUFREQ_LUT_FLAG_DUPLICATE_FREQUENCY));
    CHECK(lut.domain[0].first_cpu == 0 && lut.domain[0].cpu_count == 3 && lut.domain[0].register_base == kBases[0]);
    CHECK(lut.domain[0].row_count == SHENG_CPUFREQ_LUT_ENTRIES && lut.domain[0].duplicate_frequency_index == 5);
    CHECK(lut.domain[0].row[4] == gWindows[0][0x100 / 4 + 4]);
    CHECK(lut.domain[0].row[5] == gWindows[0][0x100 / 4 + 5]);
    CHECK(lut.domain[0].row[39] == gWindows[0][0x100 / 4 + 39]);
    CHECK(lut.domain[1].flags == 0 && lut.domain[2].flags == 0);
    CHECK(lut.domain[1].duplicate_frequency_index == SHENG_CPUFREQ_LUT_NO_DUPLICATE_INDEX);
    CHECK(lut.domain[2].duplicate_frequency_index == SHENG_CPUFREQ_LUT_NO_DUPLICATE_INDEX);
    const std::string l3 = lineFor(text, "l3 ");
    CHECK(field(l3, "mapped") == 1 && field(l3, "enabled") == 1 && field(l3, "vote_valid") == 0);
    CHECK(field(l3, "lut_min_khz") == 300000 && field(l3, "lut_max_khz") == 960000);
    CHECK(gWindows[0][0x320 / 4] == 0 && gWindows[1][0x320 / 4] == 0 && gWindows[3][0x90 / 4] == 0);
    CHECK(gMapAttempts == 4 && gMapSuccesses == 3);
    const uint64_t first = wideField(lineFor(text, "version="), "sequence");
    gAbsTime.fetch_add(rawForNs(777), std::memory_order_relaxed);
    sheng_cpufreq_poll();
    text = snapshot();
    CHECK(wideField(lineFor(text, "version="), "sequence") == first + 1);
    CHECK(field(lineFor(text, "d0 "), "ready") == 0);
    checkBounds();
    cleanup();
    return 0;
}
static int mode2Test() {
    initWindows();
    configure(2, 600);
    sheng_cpufreq_probe();
    const std::string text = snapshot();
    CHECK(text.find("mode=2 busy_valid=0") != std::string::npos);
    CHECK(field(lineFor(text, "d0 "), "vote_valid") == 1 && field(lineFor(text, "d0 "), "vote_khz") == 576000);
    CHECK(field(lineFor(text, "d1 "), "vote_valid") == 0 && field(lineFor(text, "d2 "), "vote_valid") == 0);
    CHECK(gWindows[0][0x320 / 4] == 2 && gWindows[0][0x324 / 4] == 2 && gWindows[0][0x328 / 4] == 2);
    CHECK(gWindows[1][0x320 / 4] == 0 && gWindows[2][0x320 / 4] == 0);
    CHECK(gWindows[3][0x90 / 4] == 0 && gMapAttempts == 4);
    CHECK(field(lineFor(text, "d0 "), "lut_min_khz") == 300000 && field(lineFor(text, "d0 "), "lut_max_khz") == 768000);
    CHECK(field(lineFor(text, "d0 "), "min_khz") == 0 && field(lineFor(text, "d0 "), "max_khz") == 0);
    sheng_cpufreq_poll();
    CHECK(gWindows[0][0x320 / 4] == 2);
    checkBounds();
    cleanup();
    return 0;
}
static int mode3Test() {
    initWindows();
    configure(3);
    sheng_cpufreq_probe();
    const std::string text = snapshot();
    CHECK(text.find("mode=3 busy_valid=0") != std::string::npos);
    for (unsigned d = 0; d < 3; ++d) {
        const std::string line = lineFor(text, "d" + std::to_string(d) + " ");
        CHECK(field(line, "mapped") == 1 && field(line, "enabled") == 1 && field(line, "ready") == 0);
        CHECK(field(line, "vote_valid") == 1 && field(line, "vote_khz") == 768000);
        CHECK(field(line, "lut_min_khz") == 300000 && field(line, "lut_max_khz") == 768000);
        CHECK(gWindows[d][0x320 / 4] == 3);
    }
    CHECK(gWindows[0][0x324 / 4] == 3 && gWindows[0][0x328 / 4] == 3);
    CHECK(gWindows[1][0x324 / 4] == 3 && gWindows[1][0x32c / 4] == 3);
    CHECK(gWindows[3][0x90 / 4] == 4); // L3 includes the turbo row; CPU domains do not.
    const std::string l3 = lineFor(text, "l3 ");
    CHECK(field(l3, "mapped") == 1 && field(l3, "enabled") == 1 && field(l3, "vote_valid") == 1 && field(l3, "vote_khz") == 960000);
    const auto lut = lutSnapshot();
    for (unsigned d = 0; d < 3; ++d) {
        CHECK(lut.domain[d].flags == (SHENG_CPUFREQ_LUT_FLAG_CAPTURED | SHENG_CPUFREQ_LUT_FLAG_ENABLED | SHENG_CPUFREQ_LUT_FLAG_DUPLICATE_FREQUENCY));
        CHECK(lut.domain[d].row_count == SHENG_CPUFREQ_LUT_ENTRIES && lut.domain[d].duplicate_frequency_index == 5);
        CHECK(lut.domain[d].row[4] == gWindows[d][0x100 / 4 + 4]);
        CHECK(lut.domain[d].row[5] == gWindows[d][0x100 / 4 + 5]);
        CHECK(lut.domain[d].row[39] == gWindows[d][0x100 / 4 + 39]);
    }
    CHECK(gMapAttempts == 4 && gMapSuccesses == 4);
    checkBounds();
    cleanup();
    return 0;
}
static int noThreadTest() {
    initWindows();
    configure(4, 600, 500);
    gFailThreadStart = true;
    sheng_cpufreq_probe();
    CHECK(gThreadStarts == 1 && gThreadDeallocations == 0 && gSnapshotLock == gLock);
    const std::string first = snapshot();
    CHECK(first.find("mode=4 busy_valid=0") != std::string::npos);
    const uint64_t sequence = wideField(lineFor(first, "version="), "sequence");
    const uint64_t sample = wideField(lineFor(first, "version="), "sample_ns");
    gAbsTime.store(rawForNs(sample + 9000000), std::memory_order_relaxed);
    sheng_cpufreq_poll();
    const std::string stale = snapshot();
    CHECK(wideField(lineFor(stale, "version="), "sequence") == sequence);
    CHECK(wideField(lineFor(stale, "version="), "age_ns") == 9000000);
    CHECK(field(lineFor(stale, "d0 "), "ready") == 0);
    gAbsTime.store(rawForNs(sample - 3), std::memory_order_relaxed);
    CHECK(wideField(lineFor(snapshot(), "version="), "age_ns") == 0);
    checkBounds();
    cleanup();
    return 0;
}
static int mode4Test() {
    initWindows();
    configure(4, 600, 500);
    sheng_cpufreq_probe();
    CHECK(gThreadStarts == 1 && gThreadDeallocations == 1 && gSnapshotLock == gLock);
    CHECK(gMapAttempts == 5 && gMapSuccesses == 4);
    std::string text = snapshot();
    CHECK(text.find("mode=4 busy_valid=0") != std::string::npos);
    CHECK(field(lineFor(text, "d0 "), "vote_valid") == 0 && field(lineFor(text, "d0 "), "vote_khz") == 0);
    CHECK(field(lineFor(text, "d0 "), "lut_min_khz") == 300000 && field(lineFor(text, "d0 "), "lut_max_khz") == 768000);
    const auto initialLut = lutSnapshot();
    for (unsigned d = 0; d < SHENG_CPUFREQ_LUT_DOMAINS; ++d) {
        const auto &domain = initialLut.domain[d];
        CHECK(domain.flags == (SHENG_CPUFREQ_LUT_FLAG_CAPTURED | SHENG_CPUFREQ_LUT_FLAG_ENABLED | SHENG_CPUFREQ_LUT_FLAG_DUPLICATE_FREQUENCY));
        CHECK(domain.row_count == SHENG_CPUFREQ_LUT_ENTRIES && domain.duplicate_frequency_index == 5);
        CHECK(domain.row[39] == gWindows[d][0x100 / 4 + 39]);
    }

    const std::array<uint32_t, 8> wantedBusy = {100, 300, 200, 400, 600, 800, 0, 500};
    gBusySchedule = {wantedBusy};
    gSleepCalls = 0;
    try { governorThread(nullptr, 0); CHECK(false); }
    catch (const StopSampler &) {}
    text = snapshot();
    CHECK(text.find("mode=4 busy_valid=1") != std::string::npos);
    CHECK(wideField(lineFor(text, "version="), "sequence") == 2);
    CHECK(wideField(lineFor(text, "version="), "interval_ns") == nsForRaw(rawForNs(16000000)));
    CHECK(wideField(lineFor(text, "version="), "sample_ns") == nsForRaw(gAbsTime.load()));
    CHECK(cpuFields(text) == wantedBusy);
    CHECK(coherentSnapshot(text));
    for (unsigned d = 0; d < 3; ++d) {
        const std::string line = lineFor(text, "d" + std::to_string(d) + " ");
        CHECK(field(line, "ready") == 1 && field(line, "vote_valid") == 1);
        CHECK(field(line, "lut_min_khz") == 300000 && field(line, "lut_max_khz") == 768000);
        CHECK(field(line, "min_khz") == 576000 && field(line, "max_khz") == 576000);
        CHECK(field(line, "state_khz") == 384000 && field(line, "vote_khz") == 576000);
        CHECK(gWindows[d][0x320 / 4] == 2);
    }
    CHECK(field(lineFor(text, "d0 "), "busy_pm") == 300);
    CHECK(field(lineFor(text, "d1 "), "busy_pm") == 800);
    CHECK(field(lineFor(text, "d2 "), "busy_pm") == 500);
    CHECK(native_cpufreq_ring == nullptr && native_cpufreq_count == 0);

    const uint64_t sample = wideField(lineFor(text, "version="), "sample_ns");
    gAbsTime.store(rawForNs(sample + 1234566), std::memory_order_relaxed);
    CHECK(wideField(lineFor(snapshot(), "version="), "age_ns") == 1234566);
    gWindows[1][0x20 / 4] = 1; // hardware changes after sampling; mode-4 poll must not replace the cached sample.
    gAbsTime.store(rawForNs(sample + 7654320), std::memory_order_relaxed);
    sheng_cpufreq_poll();
    const std::string afterPoll = snapshot();
    CHECK(wideField(lineFor(afterPoll, "version="), "sequence") == 2);
    CHECK(wideField(lineFor(afterPoll, "version="), "sample_ns") == sample);
    CHECK(wideField(lineFor(afterPoll, "version="), "age_ns") == 7654320);
    CHECK(field(lineFor(afterPoll, "d1 "), "state_khz") == 384000);
    CHECK(cpuFields(afterPoll) == wantedBusy && coherentSnapshot(afterPoll));

    checkBounds();
    checkNoMmioRead();

    // Exercise the real governor loop with concurrent cached readers. Every returned record must be one coherent sample.
    gSleepGated = true;
    gSleepWaiting = false;
    gSleepPermits = 0;
    gSleepCalls = 0;
    gBusySchedule.clear();
    for (unsigned step = 0; step < 32; ++step) {
        std::array<uint32_t, 8> pattern{};
        for (unsigned c = 0; c < 8; ++c) pattern[c] = ((step * 137 + c * 211) % 10) * 100;
        gBusySchedule.push_back(pattern);
    }
    std::atomic<bool> keepReading{true};
    std::atomic<unsigned> reads{0}, failures{0};
    std::vector<std::thread> readers;
    std::thread writer([] { try { governorThread(nullptr, 0); } catch (const StopSampler &) {} });
    {
        std::unique_lock<std::mutex> guard(gSleepMutex);
        gSleepCv.wait(guard, [] { return gSleepWaiting; });
    }
    for (unsigned i = 0; i < 3; ++i) readers.emplace_back([&] {
        while (keepReading.load(std::memory_order_relaxed)) {
            char buffer[SHENG_CPUFREQ_SNAPSHOT_TEXT];
            const size_t length = sheng_cpufreq_snapshot_text(buffer, sizeof buffer);
            if (!length || length > sizeof buffer || buffer[length - 1] != '\0' ||
                (std::string(buffer).find("busy_valid=1") != std::string::npos && !coherentSnapshot(buffer)))
                failures.fetch_add(1, std::memory_order_relaxed);
            reads.fetch_add(1, std::memory_order_relaxed);
        }
    });
    for (unsigned step = 0; step < 32; ++step) {
        {
            std::lock_guard<std::mutex> guard(gSleepMutex);
            CHECK(gSleepWaiting);
            ++gSleepPermits;
            gSleepCv.notify_all();
        }
        if (step + 1 < 32) {
            std::unique_lock<std::mutex> guard(gSleepMutex);
            gSleepCv.wait(guard, [&] { return gSleepCalls >= step + 2 && gSleepWaiting; });
        }
    }
    writer.join();
    keepReading.store(false, std::memory_order_relaxed);
    for (auto &reader : readers) reader.join();
    gSleepGated = false;
    CHECK(reads.load() > 0 && failures.load() == 0);
    CHECK(wideField(lineFor(snapshot(), "version="), "sequence") == 34);
    CHECK(native_cpufreq_count == 0 && native_cpufreq_ring == nullptr);
    cleanup();
    return 0;
}

static int fullLutPreservedTest() {
    initWindows();
    for (unsigned d = 0; d < 3; ++d) {
        gWindows[d][0x100 / 4 + 0] = lutRow(0, 2, 0);
        gWindows[d][0x100 / 4 + 1] = lutRow(0, 2, 0);
        for (unsigned i = 2; i < SHENG_CPUFREQ_LUT_ENTRIES; ++i)
            gWindows[d][0x100 / 4 + i] = lutRow(i + 1, 2, 1);
    }
    configure(3);
    sheng_cpufreq_probe();
    const auto lut = lutSnapshot();
    for (const auto &domain : lut.domain) {
        CHECK(domain.flags == (SHENG_CPUFREQ_LUT_FLAG_CAPTURED | SHENG_CPUFREQ_LUT_FLAG_ENABLED | SHENG_CPUFREQ_LUT_FLAG_DUPLICATE_FREQUENCY));
        CHECK(domain.row_count == SHENG_CPUFREQ_LUT_ENTRIES);
        CHECK(domain.duplicate_frequency_index == 1);
        CHECK(domain.row[0] == lutRow(0, 2, 0) && domain.row[1] == lutRow(0, 2, 0));
        CHECK(domain.row[2] == lutRow(3, 2, 1) && domain.row[39] == lutRow(40, 2, 1));
    }
    cleanup();
    return 0;
}

static int boostDefaultOffTest() {
    initWindows();
    configure(4);
    std::memset((void *)native_thermal_over, 0, sizeof native_thermal_over);
    std::memset((void *)native_thermal_lmh, 0, sizeof native_thermal_lmh);
    native_thermal_info[0] = 2;
    for (unsigned g = 0; g < 8; ++g) native_thermal_now[g] = 40000;
    sheng_cpufreq_probe();
    native_hid_input_events[6] = 1;
    gBusySchedule = {{1000, 1000, 1000, 1000, 1000, 1000, 1000, 1000}};
    gSleepCalls = 0;
    try { governorThread(nullptr, 0); CHECK(false); }
    catch (const StopSampler &) {}
    const std::string text = snapshot();
    CHECK(field(lineFor(text, "version="), "boost_enabled") == 0);
    for (unsigned d = 0; d < 3; ++d) {
        const std::string line = lineFor(text, "d" + std::to_string(d) + " ");
        CHECK(field(line, "boost_khz") == 960000);
        CHECK(field(line, "boost_active") == 0);
        CHECK(field(line, "vote_khz") == 768000);
    }
    cleanup();
    return 0;
}

static int boostThermalGateTest() {
    initWindows();
    gWindows[2][0x20 / 4] = 40; // 768 MHz running state (unthrottled)
    configure(4, 0, 0, 1, 85, 78, 1);
    std::memset((void *)native_thermal_info, 0, sizeof native_thermal_info);
    std::memset((void *)native_thermal_over, 0, sizeof native_thermal_over);
    std::memset((void *)native_thermal_lmh, 0, sizeof native_thermal_lmh);
    for (unsigned g = 0; g < 8; ++g) native_thermal_now[g] = kThermalNone;
    sheng_cpufreq_probe();

    auto runOne = [&](std::array<uint32_t, 8> busy) {
        gBusySchedule = {busy};
        gSleepCalls = 0;
        try { governorThread(nullptr, 0); CHECK(false); }
        catch (const StopSampler &) {}
        return snapshot();
    };

    // 1. Unknown thermal state -> refuse boost even at 100% busy.
    std::string text = runOne({100, 100, 100, 100, 100, 100, 100, 1000});
    CHECK(field(lineFor(text, "version="), "boost_enabled") == 1);
    CHECK(field(lineFor(text, "d2 "), "boost_khz") == 960000);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 768000);

    // 2. Valid thermal (60C), but touch boost at 50% busy -> non-turbo max only.
    native_thermal_info[0] = 2;
    for (unsigned g = 0; g < 8; ++g) native_thermal_now[g] = 60000;
    native_hid_input_events[6] = 2;
    text = runOne({100, 100, 100, 100, 100, 100, 100, 500});
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 768000);

    // 3. >= 90% busy at 60C -> enters 960 MHz turbo boost.
    text = runOne({100, 100, 100, 100, 100, 100, 100, 950});
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 1);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 960000);
    CHECK(gWindows[2][0x320 / 4] == 4);
    gWindows[2][0x20 / 4] = 50; // 960 MHz running state

    // 4. Hits 85C -> immediate drop to 768 MHz (no 4-window delay).
    native_thermal_now[2] = 85000;
    text = runOne({100, 100, 100, 100, 100, 100, 100, 950});
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 768000);
    gWindows[2][0x20 / 4] = 40; // 768 MHz running state

    // 5. Cools to 80C (> 78C resume) -> stays latched out.
    native_thermal_now[2] = 80000;
    text = runOne({100, 100, 100, 100, 100, 100, 100, 950});
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 768000);

    // 6. Cools to 78C -> hysteresis clears, re-enters boost.
    native_thermal_now[2] = 78000;
    text = runOne({100, 100, 100, 100, 100, 100, 100, 950});
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 1);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 960000);
    gWindows[2][0x20 / 4] = 50;

    // 7. LMh interrupt pending -> immediate drop even at 70C and clear EPSS REG_INTR_CLR (0x308).
    native_thermal_now[2] = 70000;
    native_thermal_lmh[2][7] = 1;
    gWindows[2][0x308 / 4] = 0;
    text = runOne({100, 100, 100, 100, 100, 100, 100, 950});
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 768000);
    CHECK(gWindows[2][0x308 / 4] == 4);
    gWindows[2][0x20 / 4] = 40;

    // 8. LMh clears at 70C -> re-enters boost.
    native_thermal_lmh[2][7] = 0;
    text = runOne({100, 100, 100, 100, 100, 100, 100, 950});
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 1);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 960000);
    gWindows[2][0x20 / 4] = 50;

    // 9. Over-temp status bit -> immediate drop.
    native_thermal_over[0] = 1;
    text = runOne({100, 100, 100, 100, 100, 100, 100, 950});
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 768000);

    // 10. Over-temp clears -> re-enters boost, then hardware state throttles (<80% of vote) -> immediate drop.
    native_thermal_over[0] = 0;
    gWindows[2][0x20 / 4] = 40;
    text = runOne({100, 100, 100, 100, 100, 100, 100, 950});
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 1);
    gWindows[2][0x20 / 4] = 20; // 384 MHz < 80% of 960 MHz
    text = runOne({100, 100, 100, 100, 100, 100, 100, 950});
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 768000);

    // 11. P2 regression: LMh status unknown (2 = GIC distributor unmapped) -> refuse boost without clearing 0x308.
    gWindows[2][0x20 / 4] = 40;
    gWindows[2][0x308 / 4] = 0;
    native_thermal_now[2] = 70000;
    native_thermal_lmh[2][7] = 2;
    text = runOne({100, 100, 100, 100, 100, 100, 100, 950});
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 768000);
    CHECK(gWindows[2][0x308 / 4] == 0);

    // Recover when LMh status becomes explicitly clear (0).
    native_thermal_lmh[2][7] = 0;
    text = runOne({100, 100, 100, 100, 100, 100, 100, 950});
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 1);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 960000);

    // 12. P2 regression: Stale thermal snapshot (> 1000 ms old when sampler stops) -> refuse boost.
    gWindows[2][0x20 / 4] = 50;
    uint64_t frozenNs = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &frozenNs);
    gThermalSampleNsOverride = frozenNs;
    gThermalFreezeSampleNs = true;
    gAbsTime.fetch_add(rawForNs(1100000000ull), std::memory_order_relaxed);
    text = runOne({100, 100, 100, 100, 100, 100, 100, 950});
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 768000);

    // Fresh thermal sample resumes -> re-enters boost.
    gThermalFreezeSampleNs = false;
    gWindows[2][0x20 / 4] = 40;
    text = runOne({100, 100, 100, 100, 100, 100, 100, 950});
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 1);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 960000);

    cleanup();
    return 0;
}

static int memBcmCompletionTest() {
    initWindows();
    // Allocate a fake RSC v3 register window (0x10000 bytes).
    std::vector<uint32_t> rsc(kRscSize / 4, 0);
    rsc[0] = 3u << 16; // RSC major version 3
    gMemBcm = {};
    gMemBcm.rscVa = reinterpret_cast<uintptr_t>(rsc.data());
    gMemBcm.layout = qcom_rsc_layout(rsc[0]);
    gMemBcm.sh0 = {0x10000u, 4200000u, 8, 0, true};
    gMemBcm.mc0 = {0x20000u, 4200000u, 8, 1, true};
    gMemBcm.ready = true;

    const uint32_t tcsBase = kRscTcsOffset + gMemBcm.layout.tcs_stride * kRscSharedTcs;
    const uint32_t statusIdx = (tcsBase + gMemBcm.layout.status) / 4;
    const uint32_t cmdEnableIdx = (tcsBase + gMemBcm.layout.cmd_enable) / 4;
    const uint32_t ctrlIdx = (tcsBase + gMemBcm.layout.control) / 4;
    const uint32_t cmd0StatusIdx = (tcsBase + gMemBcm.layout.cmd_data + 4u) / 4;
    const uint32_t cmd1StatusIdx = (tcsBase + gMemBcm.layout.cmd_stride + gMemBcm.layout.cmd_data + 4u) / 4;
    const uint32_t irqStatusIdx = (kRscTcsOffset + gMemBcm.layout.irq_status) / 4;

    // 1. Hardware busy (irq_status=0, status=0): must time out after 10 sleeps, leave inFlight=true and TCS untouched.
    gBusySchedule.assign(20, {0, 0, 0, 0, 0, 0, 0, 0});
    gSleepCalls = 0;
    CHECK(!applyMemBcmTier(2));
    CHECK(gSleepCalls == 10);
    CHECK(gMemBcm.inFlight && gMemBcm.inFlightCmds == 2);
    CHECK(hostSharedHeld && !sm8550_apps_smmu_lock());
    CHECK(gMemBcm.tier == 0 && gMemBcm.sends == 0);
    CHECK(gMemBcm.fails == 1);
    CHECK(rsc[cmdEnableIdx] == 3u);

    // 2. Controller idle bit set, but only 1 of 2 commands has CMD_STATUS_COMPL -> still incomplete.
    rsc[statusIdx] = 1u;
    rsc[cmd0StatusIdx] = 1u << 16;
    rsc[cmd1StatusIdx] = 0u;
    reclaimMemBcmInFlight();
    CHECK(gMemBcm.inFlight && rsc[cmdEnableIdx] == 3u);
    CHECK(!applyMemBcmTier(2));
    CHECK(gMemBcm.inFlight && gMemBcm.sends == 0 && gMemBcm.fails == 2);

    // 3. Both commands report CMD_STATUS_COMPL with irq_status still 0 (IRQ_ENABLE bit 2 off on SM8550) -> reclaim succeeds.
    rsc[cmd1StatusIdx] = 1u << 16;
    reclaimMemBcmInFlight();
    CHECK(!gMemBcm.inFlight && gMemBcm.inFlightCmds == 0);
    CHECK(!hostSharedHeld && gMemBcm.tier == 2 && gMemBcm.sends == 1 && gMemBcm.fails == 2);
    CHECK(rsc[cmdEnableIdx] == 0u && rsc[ctrlIdx] == 0u);

    // 4. Subsequent tier 2 vote completes via status + CMD_STATUS_COMPL (irq_status=0) with 0 sleeps.
    gSleepCalls = 0;
    CHECK(applyMemBcmTier(2));
    CHECK(gSleepCalls == 0);
    CHECK(!gMemBcm.inFlight && gMemBcm.tier == 2 && gMemBcm.sends == 2);
    CHECK(gMemBcm.mc0Vote == 16381u && gMemBcm.sh0Vote == 16381u);
    CHECK(rsc[cmdEnableIdx] == 0u && rsc[ctrlIdx] == 0u);

    // 5. Completion via irq_status bit 2 still succeeds even when status/cmd_status are 0.
    rsc[statusIdx] = 0u;
    rsc[cmd0StatusIdx] = 0u;
    rsc[cmd1StatusIdx] = 0u;
    rsc[irqStatusIdx] = 1u << kRscSharedTcs;
    CHECK(applyMemBcmTier(1));
    CHECK(!gMemBcm.inFlight && gMemBcm.tier == 1 && gMemBcm.sends == 3);
    CHECK(gMemBcm.mc0Vote == 8191u && gMemBcm.sh0Vote == 8191u);

    CHECK(applyMemBcmTier(0));
    CHECK(gMemBcm.tier == 0 && gMemBcm.mc0Vote == 0 && gMemBcm.sh0Vote == 0 && gMemBcm.acvVote == 0);
    CHECK(!hostSharedHeld);

    // 6. Three-command SH0 + MC0 + ACV perfmode (BIT(3) = 8 on SM8550), per-VCD commit grouping, and snapshot export.
    gMemBcm.acv = {0x30000u, 0u, 0, 2, true};
    const uint32_t cmd0DataIdx = (tcsBase + gMemBcm.layout.cmd_data) / 4;
    const uint32_t cmd1DataIdx = (tcsBase + gMemBcm.layout.cmd_stride + gMemBcm.layout.cmd_data) / 4;
    const uint32_t cmd2DataIdx = (tcsBase + 2u * gMemBcm.layout.cmd_stride + gMemBcm.layout.cmd_data) / 4;
    const uint32_t cmd2StatusIdx = (tcsBase + 2u * gMemBcm.layout.cmd_stride + gMemBcm.layout.cmd_data + 4u) / 4;
    rsc[irqStatusIdx] = 0u;
    rsc[statusIdx] = 1u;
    rsc[cmd0StatusIdx] = 1u << 16;
    rsc[cmd1StatusIdx] = 1u << 16;
    rsc[cmd2StatusIdx] = 1u << 16;
    gSleepCalls = 0;
    gDelayCalls = 0;
    CHECK(applyMemBcmTier(2));
    CHECK(gSleepCalls == 0 && gDelayCalls == 0);
    CHECK(gMemBcm.tier == 2 && gMemBcm.acvVote == 8u);
    CHECK((rsc[cmd0DataIdx] & (1u << 30)) != 0u);
    CHECK((rsc[cmd1DataIdx] & (1u << 30)) != 0u);
    CHECK(rsc[cmd2DataIdx] == ((1u << 30) | (1u << 29) | 8u));
    CHECK(applyMemBcmTier(1));
    CHECK(gMemBcm.tier == 1 && gMemBcm.acvVote == 0u);
    CHECK(rsc[cmd2DataIdx] == (1u << 30));
    CHECK(applyMemBcmTier(0));
    CHECK(gMemBcm.tier == 0 && gMemBcm.acvVote == 0u);
    CHECK(rsc[cmd2DataIdx] == (1u << 30));
    // 6b. Per-VCD commit grouping: when SH0 and MC0 share one VCD, only MC0 sets commit bit 30.
    gMemBcm.sh0.vcd = 1;
    gMemBcm.mc0.vcd = 1;
    gMemBcm.acv.vcd = 2;
    CHECK(applyMemBcmTier(2));
    CHECK((rsc[cmd0DataIdx] & (1u << 30)) == 0u);
    CHECK((rsc[cmd1DataIdx] & (1u << 30)) != 0u);
    CHECK((rsc[cmd2DataIdx] & (1u << 30)) != 0u);
    CHECK(applyMemBcmTier(0));
    // 6c. Monotonic thermalCapPercent boundary checks (89999/90000/90001/92500/95000).
    CHECK(thermalCapPercent(kThermalNone, true) == 100u);
    CHECK(thermalCapPercent(89999, false) == 100u);
    CHECK(thermalCapPercent(89999, true) == 75u);
    CHECK(thermalCapPercent(90000, false) == 75u);
    CHECK(thermalCapPercent(90001, false) == 75u);
    CHECK(thermalCapPercent(92500, false) == 63u);
    CHECK(thermalCapPercent(95000, false) == 50u);
    CHECK(thermalCapPercent(99000, false) == 50u);
    CHECK(thermalCapPercent(90000, false) >= thermalCapPercent(90001, false));
    CHECK(thermalCapPercent(90001, false) >= thermalCapPercent(92500, false));
    CHECK(thermalCapPercent(92500, false) >= thermalCapPercent(95000, false));
    snapshotMemBcm();
    CHECK(field(lineFor(snapshot(), "mem_bcm "), "acv_vote") == 0u);
    CHECK(!hostSharedHeld);
    gMemBcm = {};
    cleanup();
    return 0;
}

static void initSm8550Windows() {
    initWindows();
    // Domain 0 (A510/E): 300, 768, 1209.6, 1612.8, 2016 MHz (nonTurboMax >= 1500 MHz -> gEFloorKHz=768 MHz applies).
    const unsigned d0L[] = {0, 40, 63, 84, 105};
    for (unsigned i = 0; i < 5; ++i) gWindows[0][0x100 / 4 + i] = lutRow(d0L[i], 2, i ? 1 : 0);
    gWindows[0][0x100 / 4 + 5] = lutRow(105, 2, 1);
    gWindows[0][0x20 / 4] = 105;

    // Domain 1 (Gold): 300, 768, 1209.6, 1574.4, 1804.8, 2400, 2803.2 MHz + turbo 3014.4 MHz.
    const unsigned d1L[] = {0, 40, 63, 82, 94, 125, 146};
    for (unsigned i = 0; i < 7; ++i) gWindows[1][0x100 / 4 + i] = lutRow(d1L[i], 2, i ? 1 : 0);
    gWindows[1][0x100 / 4 + 7] = lutRow(157, 1, 1);
    gWindows[1][0x100 / 4 + 8] = lutRow(157, 2, 1);
    gWindows[1][0x20 / 4] = 146;

    // Domain 2 (X3 Prime): 300, 768, 1209.6, 1574.4, 1785.6, 2400, 2995.2 MHz + turbo 3187.2 MHz.
    const unsigned d2L[] = {0, 40, 63, 82, 93, 125, 156};
    for (unsigned i = 0; i < 7; ++i) gWindows[2][0x100 / 4 + i] = lutRow(d2L[i], 2, i ? 1 : 0);
    gWindows[2][0x100 / 4 + 7] = lutRow(166, 1, 1);
    gWindows[2][0x100 / 4 + 8] = lutRow(166, 2, 1);
    gWindows[2][0x20 / 4] = 156;

    // L3: 300, 691.2, 1075.2, 1459.2, 1708.8 MHz.
    const unsigned l3L[] = {0, 36, 56, 76, 89};
    for (unsigned i = 0; i < 5; ++i) gWindows[3][0x100 / 4 + i] = lutRow(l3L[i], 2, i ? 1 : 0);
    gWindows[3][0x100 / 4 + 5] = lutRow(89, 2, 1);
}

static void setupFakeMemBcm(std::vector<uint32_t> &rsc) {
    rsc.assign(kRscSize / 4, 0);
    rsc[0] = 3u << 16;
    gMemBcm = {};
    gMemBcm.rscVa = reinterpret_cast<uintptr_t>(rsc.data());
    gMemBcm.layout = qcom_rsc_layout(rsc[0]);
    gMemBcm.sh0 = {0x10000u, 4200000u, 8, 0, true};
    gMemBcm.mc0 = {0x20000u, 4200000u, 8, 1, true};
    gMemBcm.acv = {0x30000u, 0u, 0, 2, true};
    gMemBcm.ready = true;
    const uint32_t tcsBase = kRscTcsOffset + gMemBcm.layout.tcs_stride * kRscSharedTcs;
    rsc[(tcsBase + gMemBcm.layout.status) / 4] = 1u;
    for (unsigned c = 0; c < 3; ++c)
        rsc[(tcsBase + c * gMemBcm.layout.cmd_stride + gMemBcm.layout.cmd_data + 4u) / 4] = 1u << 16;
}

static int powerPolicyLpmTest() {
    initSm8550Windows();
    // Pure policy helper checks across all combinations.
    const auto pAuto = sheng_cpufreq_compute_policy(SHENG_PM_AUTO, 0, 0, 70, 80, 85);
    CHECK(pAuto.allow_turbo == 1 && pAuto.hid_boost_mode == SHENG_CPUFREQ_HID_FULL && pAuto.allow_framing == 1);
    CHECK(pAuto.frame_pct[0] == 70 && pAuto.frame_pct[1] == 80 && pAuto.frame_pct[2] == 85);
    CHECK(pAuto.l3_mode == SHENG_CPUFREQ_L3_MAX && pAuto.mem_bcm_max_tier == 2 && pAuto.sched_low_power == 0);
    CHECK(pAuto.poll_active_ms == 8 && pAuto.poll_idle_ms == 16);

    const auto pLpm = sheng_cpufreq_compute_policy(SHENG_PM_LOW_POWER, 0, 0, 70, 80, 85);
    CHECK(pLpm.allow_turbo == 0 && pLpm.hid_boost_mode == SHENG_CPUFREQ_HID_GENTLE && pLpm.allow_framing == 1);
    CHECK(pLpm.max_khz[0] == 0 && pLpm.max_khz[1] == 1600000 && pLpm.max_khz[2] == 1800000);
    CHECK(pLpm.frame_pct[0] == 50 && pLpm.frame_pct[1] == 55 && pLpm.frame_pct[2] == 60);
    CHECK(pLpm.l3_mode == SHENG_CPUFREQ_L3_ADAPTIVE && pLpm.mem_bcm_max_tier == 1 && pLpm.sched_low_power == 1);

    const auto pHigh = sheng_cpufreq_compute_policy(SHENG_PM_HIGH_POWER, 0, 0, 70, 80, 85);
    CHECK(pHigh.allow_turbo == 1 && pHigh.mem_bcm_max_tier == 2 && pHigh.l3_mode == SHENG_CPUFREQ_L3_MAX && pHigh.sched_low_power == 0);

    // Runtime governor test with Auto -> LowPower -> HighPower transitions.
    configure(4, 0, 0, 1, 85, 78);
    std::memset((void *)native_thermal_over, 0, sizeof native_thermal_over);
    std::memset((void *)native_thermal_lmh, 0, sizeof native_thermal_lmh);
    native_thermal_info[0] = 2;
    native_thermal_info[1] = 1;
    for (unsigned g = 0; g < 8; ++g) native_thermal_now[g] = 55000;
    sheng_power_mode = SHENG_PM_AUTO;
    native_legacy_panel_off = 0;
    sheng_thermal_pressure_level = 0;
    sheng_sched_low_power = 0;
    sheng_cpufreq_probe();
    std::vector<uint32_t> rsc;
    setupFakeMemBcm(rsc);

    auto runSteps = [&](std::vector<std::array<uint32_t, 8>> sched) {
        gBusySchedule = std::move(sched);
        gSleepCalls = 0;
        try { governorThread(nullptr, 0); CHECK(false); }
        catch (const StopSampler &) {}
        return snapshot();
    };

    // 1. Auto mode at 95% busy: turbo enabled on X3 (3187.2 MHz), d1 at 2803.2 MHz, L3 max (1708.8 MHz), MemBCM Tier 2 + ACV=8.
    std::string text = runSteps({{950, 950, 950, 950, 950, 950, 950, 950}});
    CHECK(sheng_sched_low_power == 0);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 3014400);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 3187200 && field(lineFor(text, "d2 "), "boost_active") == 1);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 1708800);
    CHECK(gMemBcm.tier == 2 && gMemBcm.acvVote == 8);

    // 2. Switch to Balanced Low Power (mode=1) under 95% load:
    //    Turbo off, d1 <= 1600 MHz (1574.4 MHz), d2 <= 1800 MHz (1785.6 MHz), L3 < max, MemBCM <= Tier 1 (ACV=0), sched_low_power=1.
    sheng_power_mode = SHENG_PM_LOW_POWER;
    text = runSteps({{950, 950, 950, 950, 950, 950, 950, 950}});
    CHECK(sheng_sched_low_power == 1);
    CHECK(field(lineFor(text, "version="), "power_mode") == 1);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 1574400 && field(lineFor(text, "d1 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 1785600 && field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") < 1708800);
    CHECK(gMemBcm.tier == 1 && gMemBcm.acvVote == 0);

    // 3. Idle in Low Power -> touch HID event mid-flight: gentle boost lifts P domains from 300 MHz to ~60% of effMax (<= 1209.6 MHz),
    //    NOT full effMax (1574.4/1785.6 MHz) or nonTurboMax (2803.2/2995.2 MHz), while d0 strictly respects gEFloorKHz (768 MHz)
    //    and L3 drops all the way down to min (300 MHz).
    uint32_t idleD0 = 0, idleD1 = 0, idleD2 = 0, idleL3 = 0;
    uint32_t touchD1 = 0, touchD2 = 0, touchBoostFlag = 0;
    gBusySchedule.assign(26, {0, 0, 0, 0, 0, 0, 0, 0});
    gSleepCalls = 0;
    gOnSleepStep = [&](size_t step) {
        if (step == 20) {
            idleD0 = gDomain[0].votedKHz;
            idleD1 = gDomain[1].votedKHz;
            idleD2 = gDomain[2].votedKHz;
            idleL3 = gL3.votedKHz;
            native_hid_input_events[6] = native_hid_input_events[6] + 1;
        } else if (step == 22) {
            touchD1 = gDomain[1].votedKHz;
            touchD2 = gDomain[2].votedKHz;
            touchBoostFlag = gSnapshot.flags & 1u;
        }
    };
    try { governorThread(nullptr, 0); CHECK(false); }
    catch (const StopSampler &) {}
    gOnSleepStep = nullptr;
    CHECK(idleD0 == 768000 && idleD1 == 300000 && idleD2 == 300000 && idleL3 == 300000);
    CHECK(touchBoostFlag == 1u);
    CHECK(touchD1 == 1209600 && touchD1 < 1574400);
    CHECK(touchD2 == 1209600 && touchD2 < 1785600);

    // 4. Switch to High Power (mode=2): restores full turbo, L3 max, MemBCM Tier 2 + ACV=8, sched_low_power=0.
    sheng_power_mode = SHENG_PM_HIGH_POWER;
    text = runSteps({{950, 950, 950, 950, 950, 950, 950, 950}});
    CHECK(sheng_sched_low_power == 0);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 3187200 && field(lineFor(text, "d2 "), "boost_active") == 1);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 1708800);
    CHECK(gMemBcm.tier == 2 && gMemBcm.acvVote == 8);

    gMemBcm = {};
    cleanup();
    return 0;
}

static int panelOffPolicyTest() {
    initSm8550Windows();
    configure(4, 0, 0, 1, 85, 78);
    native_thermal_info[0] = 2;
    native_thermal_info[1] = 1;
    for (unsigned g = 0; g < 8; ++g) native_thermal_now[g] = 50000;
    sheng_power_mode = SHENG_PM_AUTO;
    native_legacy_panel_off = 1;
    sheng_thermal_pressure_level = 0;
    sheng_cpufreq_probe();
    std::vector<uint32_t> rsc;
    setupFakeMemBcm(rsc);

    // Touch events and GPU submits injected mid-flight while panel is off must NOT trigger HID boost, framing, or Tier 2 MemBCM.
    gBusySchedule.assign(8, {0, 0, 0, 0, 0, 0, 0, 0});
    gSleepCalls = 0;
    gOnSleepStep = [&](size_t step) {
        if (step == 1 || step == 2) {
            native_hid_input_events[6] = native_hid_input_events[6] + 1;
            native_adreno_method_stats[5][0] = native_adreno_method_stats[5][0] + 1;
        }
    };
    try { governorThread(nullptr, 0); CHECK(false); }
    catch (const StopSampler &) {}
    gOnSleepStep = nullptr;
    std::string text = snapshot();
    CHECK(field(lineFor(text, "version="), "panel_off") == 1);
    CHECK(gAwdlPanelCalls.load() == 1u && gLastAwdlPanelOn.load() == 0 && !gAwdlPanelSawLockHeld.load());
    CHECK(field(lineFor(text, "version="), "touch_boost") == 0);
    CHECK(field(lineFor(text, "version="), "frame_floor") == 0);
    // Wave E0-2: Governor poll relaxes to 200 ms idle while panel is off.
    CHECK(wideField(lineFor(text, "version="), "interval_ns") == nsForRaw(rawForNs(200000000ull)));
    // All domains including d0 drop to 300 MHz (no 768 MHz E-floor while panel is off), L3 drops to MIN (300 MHz).
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 300000);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 300000);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 300000);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 300000);

    // High load with panel off: turbo off, d1 capped <= 1.4 GHz, d2 capped <= 1.5 GHz, L3 stays MIN (300 MHz), MemBCM Tier 0.
    gBusySchedule = {{950, 950, 950, 950, 950, 950, 950, 950}};
    gSleepCalls = 0;
    try { governorThread(nullptr, 0); CHECK(false); }
    catch (const StopSampler &) {}
    text = snapshot();
    CHECK(field(lineFor(text, "d1 "), "vote_khz") <= SHENG_CPUFREQ_PANEL_OFF_D1_MAX_KHZ);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") <= SHENG_CPUFREQ_PANEL_OFF_D2_MAX_KHZ);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 300000);
    CHECK(gMemBcm.tier == 0 && gMemBcm.acvVote == 0);

    // Verify kill-switch (cpufreq-panel-off-save=0) restores legacy panel_off policy (50 ms, d0 768 MHz, Tier <= 1).
    const auto pLegacyOff = sheng_cpufreq_compute_policy_ex(SHENG_PM_AUTO, 1, 0, 70, 80, 85, 0);
    CHECK(pLegacyOff.max_khz[1] == 0 && pLegacyOff.max_khz[2] == 0);
    CHECK(pLegacyOff.l3_mode == SHENG_CPUFREQ_L3_ADAPTIVE && pLegacyOff.mem_bcm_max_tier == 1);
    CHECK(pLegacyOff.poll_active_ms == 32 && pLegacyOff.poll_idle_ms == 50);
    CHECK(sheng_cpufreq_effective_e_floor_khz(768000, 1, 0) == 768000);
    CHECK(sheng_cpufreq_effective_e_floor_khz(768000, 1, 1) == 0);

    // Panel turns back on -> normal 16 ms idle poll and d0 768 MHz floor resume after downHoldNs (64 ms).
    native_legacy_panel_off = 0;
    gBusySchedule.assign(6, {0, 0, 0, 0, 0, 0, 0, 0});
    gSleepCalls = 0;
    try { governorThread(nullptr, 0); CHECK(false); }
    catch (const StopSampler &) {}
    text = snapshot();
    CHECK(field(lineFor(text, "version="), "panel_off") == 0);
    CHECK(gAwdlPanelCalls.load() == 2u && gLastAwdlPanelOn.load() == 1 && !gAwdlPanelSawLockHeld.load());
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 768000);
    CHECK(wideField(lineFor(text, "version="), "interval_ns") == nsForRaw(rawForNs(16000000ull)));

    gMemBcm = {};
    cleanup();
    return 0;
}

static int thermalDeratingTest() {
    initSm8550Windows();
    configure(4, 0, 0, 1, 85, 78, 1);
    native_thermal_info[0] = 2;
    native_thermal_info[1] = 1;
    for (unsigned g = 0; g < 8; ++g) native_thermal_now[g] = 55000;
    sheng_power_mode = SHENG_PM_AUTO;
    native_legacy_panel_off = 0;
    sheng_thermal_pressure_level = 0;
    sheng_cpufreq_probe();
    std::vector<uint32_t> rsc;
    setupFakeMemBcm(rsc);

    auto runFull = [&]() {
        gBusySchedule = {{950, 950, 950, 950, 950, 950, 950, 950}};
        gSleepCalls = 0;
        try { governorThread(nullptr, 0); CHECK(false); }
        catch (const StopSampler &) {}
        return snapshot();
    };

    // Nominal (0): full turbo & Tier 2.
    std::string text = runFull();
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 3187200 && gMemBcm.tier == 2);
    snapshotMemBcm(); // the governor publishes a window's votes with the next window
    std::string mem = lineFor(snapshot(), "mem_bcm ");
    CHECK(field(mem, "tier") == 2 && field(mem, "want") == 2 && field(mem, "cap") == 2);
    CHECK(field(mem, "clamps") == 0 && field(mem, "fails") == 0);

    // Moderate (1): 85% of nonTurboMax (d2 <= 2545.9 -> 2400 MHz), turbo off, MemBCM <= Tier 1.
    sheng_thermal_pressure_level = 1;
    text = runFull();
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 2400000 && field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") <= 2400000 && gMemBcm.tier == 1 && gMemBcm.acvVote == 0);
    // The load still asks for tier 2: the line tells the request from the cap and from the tier in force.
    snapshotMemBcm();
    mem = lineFor(snapshot(), "mem_bcm ");
    CHECK(field(mem, "tier") == 1 && field(mem, "want") == 2 && field(mem, "cap") == 1);
    CHECK(field(mem, "clamps") > 0 && field(mem, "fails") == 0);

    // Heavy (2): 70% of nonTurboMax (d2 <= 2096.6 -> 1785.6 MHz, d1 <= 1962.2 -> 1804.8 MHz), MemBCM <= Tier 1.
    sheng_thermal_pressure_level = 2;
    text = runFull();
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 1785600);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 1804800);
    CHECK(gMemBcm.tier == 1 && gMemBcm.acvVote == 0);

    // Trapping (3): 55% of nonTurboMax (d2 <= 1647.3 -> 1574.4 MHz), L3 min (300 MHz), MemBCM Tier 0, d0 >= 768 MHz.
    sheng_thermal_pressure_level = 3;
    text = runFull();
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 1574400);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") >= 768000);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 300000);
    CHECK(gMemBcm.tier == 0 && gMemBcm.acvVote == 0);

    // Sleeping (4): 40% of nonTurboMax (d2 <= 1198 -> 768 MHz), d0 still respects 768 MHz floor!
    sheng_thermal_pressure_level = 4;
    text = runFull();
    CHECK(field(lineFor(text, "d2 "), "vote_khz") <= 1209600);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 768000);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 300000);
    CHECK(gMemBcm.tier == 0);

    // Direct 95 C active thermal ceiling (thermalCapPercent == 50%) with pressure level 0:
    // caps d2 <= 50% of 2995.2 MHz (1209.6 MHz) after 64 ms downNs while keeping d0 at 768 MHz floor.
    sheng_thermal_pressure_level = 0;
    native_thermal_now[0] = 95000;
    native_thermal_now[2] = 95000;
    gBusySchedule.assign(8, {950, 950, 950, 950, 950, 950, 950, 950});
    gSleepCalls = 0;
    try { governorThread(nullptr, 0); CHECK(false); }
    catch (const StopSampler &) {}
    text = snapshot();
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 1209600);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 768000);

    gMemBcm = {};
    cleanup();
    return 0;
}

static int sleepQuiesceTest() {
    initSm8550Windows();
    configure(4, 0, 0, 1, 85, 78);
    native_thermal_info[0] = 2;
    native_thermal_info[1] = 1;
    for (unsigned g = 0; g < 8; ++g) native_thermal_now[g] = 50000;
    sheng_power_mode = SHENG_PM_AUTO;
    native_legacy_panel_off = 0;
    sheng_thermal_pressure_level = 0;
    sheng_system_sleeping = 0;
    sheng_cpufreq_probe();
    std::vector<uint32_t> rsc;
    setupFakeMemBcm(rsc);

    // Ramp everything to peak first.
    gBusySchedule = {{950, 950, 950, 950, 950, 950, 950, 950}};
    gSleepCalls = 0;
    try { governorThread(nullptr, 0); CHECK(false); }
    catch (const StopSampler &) {}
    CHECK(gDomain[2].votedKHz == 3187200 && gL3.votedKHz == 1708800 && gMemBcm.tier == 2 && gMemBcm.acvVote == 8);

    // 1. Direct synchronous call from ShengSleep on WillSleep: drops d0 to E-floor (768 MHz), d1/d2 to 300 MHz, L3 to 300 MHz, MemBCM Tier 0.
    sheng_cpufreq_sleep_quiesce();
    CHECK(gDomain[0].votedKHz == 768000);
    CHECK(gDomain[1].votedKHz == 300000);
    CHECK(gDomain[2].votedKHz == 300000);
    CHECK(gL3.votedKHz == 300000);
    CHECK(gMemBcm.tier == 0 && gMemBcm.mc0Vote == 0 && gMemBcm.sh0Vote == 0 && gMemBcm.acvVote == 0);
    CHECK(!gMemBcm.inFlight && !hostSharedHeld);

    // 2. Delayed in-flight MemBCM reclaim during sheng_cpufreq_sleep_quiesce():
    //    leave a Tier-2 request in-flight, complete hardware on sleep retry, verify AppsSmmuLock released and Tier drops to 0.
    const uint32_t tcsBase = kRscTcsOffset + gMemBcm.layout.tcs_stride * kRscSharedTcs;
    const uint32_t statusIdx = (tcsBase + gMemBcm.layout.status) / 4;
    rsc[statusIdx] = 0u;
    gBusySchedule.assign(20, {0, 0, 0, 0, 0, 0, 0, 0});
    gSleepCalls = 0;
    CHECK(!applyMemBcmTier(2));
    CHECK(gMemBcm.inFlight && hostSharedHeld);
    gBusySchedule.assign(20, {0, 0, 0, 0, 0, 0, 0, 0});
    gSleepCalls = 0;
    gOnSleepStep = [&](size_t step) {
        if (step == 1) rsc[statusIdx] = 1u; // hardware finishes while quiesce polls
    };
    sheng_cpufreq_sleep_quiesce();
    gOnSleepStep = nullptr;
    CHECK(!gMemBcm.inFlight && !hostSharedHeld && gMemBcm.tier == 0 && gMemBcm.acvVote == 0);

    // 3. Wake back up and ramp again, then test automatic quiesce on sheng_system_sleeping 0->1 edge inside governorThread.
    gBusySchedule = {{950, 950, 950, 950, 950, 950, 950, 950}};
    gSleepCalls = 0;
    try { governorThread(nullptr, 0); CHECK(false); }
    catch (const StopSampler &) {}
    CHECK(gDomain[2].votedKHz == 3187200 && gMemBcm.tier == 2);

    sheng_system_sleeping = 1;
    gBusySchedule = {{0, 0, 0, 0, 0, 0, 0, 0}};
    gSleepCalls = 0;
    try { governorThread(nullptr, 0); CHECK(false); }
    catch (const StopSampler &) {}
    CHECK(gDomain[0].votedKHz == 768000 && gDomain[1].votedKHz == 300000 && gDomain[2].votedKHz == 300000);
    CHECK(gL3.votedKHz == 300000 && gMemBcm.tier == 0 && !hostSharedHeld);

    sheng_system_sleeping = 0;
    gMemBcm = {};
    cleanup();
    return 0;
}

static int ackThermalPolicyTest() {
    initWindows();
    // Build realistic SM8550-like LUTs: d0 up to 2016 MHz, d1 up to 2803.2 MHz, d2 up to 2956.8 MHz + 3187.2 MHz turbo.
    const unsigned d0L[] = {16, 40, 57, 69, 86, 105};       // 307.2, 768, 1094.4, 1324.8, 1651.2, 2016.0 MHz
    const unsigned d1L[] = {26, 73, 94, 107, 124, 146};     // 499.2, 1401.6, 1804.8, 2054.4, 2380.8, 2803.2 MHz
    const unsigned d2L[] = {31, 77, 100, 114, 131, 154};    // 595.2, 1478.4, 1920.0, 2188.8, 2515.2, 2956.8 MHz
    for (unsigned i = 0; i < 6; ++i) gWindows[0][0x100 / 4 + i] = lutRow(d0L[i]);
    gWindows[0][0x100 / 4 + 6] = lutRow(d0L[5]);
    gWindows[0][0x20 / 4] = 105;

    for (unsigned i = 0; i < 6; ++i) gWindows[1][0x100 / 4 + i] = lutRow(d1L[i]);
    gWindows[1][0x100 / 4 + 6] = lutRow(d1L[5]);
    gWindows[1][0x20 / 4] = 146;

    for (unsigned i = 0; i < 6; ++i) gWindows[2][0x100 / 4 + i] = lutRow(d2L[i]);
    gWindows[2][0x100 / 4 + 6] = lutRow(166, 1);            // 3187.2 MHz turbo
    gWindows[2][0x100 / 4 + 7] = lutRow(166);
    gWindows[2][0x20 / 4] = 154;

    configure(4, 0, 0, 1, 0, 0, 0, 0); // default ACK policy: boostMaxC=95, boostResumeC=90, eShed=1
    std::memset((void *)native_thermal_info, 0, sizeof native_thermal_info);
    std::memset((void *)native_thermal_over, 0, sizeof native_thermal_over);
    std::memset((void *)native_thermal_lmh, 0, sizeof native_thermal_lmh);
    native_thermal_info[0] = 2;
    native_thermal_info[1] = 1;
    for (unsigned g = 0; g < 8; ++g) native_thermal_now[g] = 75000;
    sheng_cpufreq_probe();

    auto runN = [&](std::array<uint32_t, 8> busy, unsigned n = 1) {
        gBusySchedule.assign(n, busy);
        gSleepCalls = 0;
        try { governorThread(nullptr, 0); CHECK(false); }
        catch (const StopSampler &) {}
        return snapshot();
    };

    // 1. over_any=1 + unmapped GIC (lmh=2) at 79 C must NOT throttle d0/d1/d2 or block X3 turbo at busy=780.
    native_thermal_over[0] = 0x1;
    native_thermal_lmh[2][7] = 2;
    native_thermal_now[0] = 72000;
    native_thermal_now[1] = 79000;
    native_thermal_now[2] = 79000;
    std::string text = runN({950, 950, 950, 950, 950, 950, 950, 780}, 1);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 2016000);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2803200);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 1);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 3187200);
    gWindows[2][0x20 / 4] = 166;

    // 2. R10: E-cluster (VDD_APC0) decoupled from mild p_hot < 95 C -> stays full 2016 MHz at p_hot=86 C,
    // while d1 stays at full 2803.2 MHz below 98 C and X3 still turbos < 95 C!
    native_thermal_now[1] = 86000;
    native_thermal_now[2] = 86000;
    text = runN({950, 950, 950, 950, 950, 950, 950, 800}, 10);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 2016000); // decoupled from mild p_hot < 95 C
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2803200); // 100% below 98 C
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 1);   // 86 C < 95 C -> turbo active
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 3187200);

    // 3. X3 hits 95 C -> drops turbo immediately to 2956.8 MHz, d0 sheds to 89% (1794.24 -> 1651.2 MHz on mock LUT).
    native_thermal_now[2] = 95000;
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 10);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 1651200);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 2956800);
    gWindows[2][0x20 / 4] = 154;

    // 4. Non-sticky LMh interrupt at 88 C (below 90 C resume): clears 0x308, skips 1 window, then re-enters boost next window.
    native_thermal_now[2] = 88000;
    native_thermal_lmh[2][7] = 1;
    gWindows[2][0x308 / 4] = 0;
    text = runN({100, 100, 100, 950, 950, 950, 950, 850}, 1);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(gWindows[2][0x308 / 4] == 4);
    native_thermal_lmh[2][7] = 0;
    text = runN({100, 100, 100, 950, 950, 950, 950, 850}, 1);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 1);
    gWindows[2][0x20 / 4] = 166;

    // 5. DDR mem-thermal 90 C -> caps d1/d2 to <= 85% and blocks boost; holds at 87 C; clears at 84 C.
    gThermalMemMc = 90000;
    native_thermal_now[1] = 85000;
    native_thermal_now[2] = 85000;
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 10);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") <= 2380800);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") <= 2515200);
    gThermalMemMc = 87000;
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 10);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0); // gMemThermalActive hysteresis still blocks boost at 87 C
    CHECK(field(lineFor(text, "d1 "), "vote_khz") <= 2380800);
    gThermalMemMc = 84000;
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 1);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2803200);

    // 6. PR #171 TRAPPING (3) & SLEEPING (4) enforce immediate drop, while d0 NEVER drops below gEFloorKHz (768 MHz).
    gThermalPressureLevel = 3;
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 1);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 768000);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 1804800); // 65% of 2803.2 = 1822.08 -> 1804.8 MHz
    gThermalPressureLevel = 4;
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 1);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 768000);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 1401600);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 1478400);

    // 6b. Forward-skewed snapshot (+5 ms ahead of reader timestamp) still enforces SLEEPING clamp cleanly,
    // and a fresh -> stale (>2 s) transition inside a single governorThread() run retains the last valid clamp
    // (both SLEEPING pressure_level=4 and DDR gMemThermalActive) instead of failing open to 100%.
    {
        uint64_t baseNs = 0;
        absolutetime_to_nanoseconds(mach_absolute_time(), &baseNs);
        gThermalSampleNsOverride = baseNs + 21000000ull; // +5 ms ahead of 16 ms step
        gThermalFreezeSampleNs = true;
        text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 1);
        CHECK(field(lineFor(text, "d0 "), "vote_khz") == 768000);
        CHECK(field(lineFor(text, "d1 "), "vote_khz") == 1401600);
        CHECK(field(lineFor(text, "d2 "), "vote_khz") == 1478400);
        CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
        gThermalFreezeSampleNs = false;

        // Multi-step single-governor run: step 0 fresh SLEEPING (4), step 1 jumps +3 s with frozen timestamp (stale).
        // Even with 95% busy on all cores, retained lastValidTsnap MUST hold SLEEPING 50% clamp & block boost.
        gStaleJumpAtStep = 1;
        gStaleJumpNs = 3000000000ull;
        text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 2);
        gStaleJumpAtStep = ~size_t(0);
        gStaleJumpNs = 0;
        gThermalFreezeSampleNs = false;
        CHECK(field(lineFor(text, "d0 "), "vote_khz") == 768000);
        CHECK(field(lineFor(text, "d1 "), "vote_khz") == 1401600);
        CHECK(field(lineFor(text, "d2 "), "vote_khz") == 1478400);
        CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);

        // Multi-step single-governor run: step 0 fresh DDR mem_mc=91 C (trips gMemThermalActive), step 1 jumps +3 s (stale).
        // Retained gMemThermalActive MUST keep 85% cap & block boost (never clears to 0 on stale snapshot).
        gThermalPressureLevel = 0;
        gThermalMemMc = 91000;
        gStaleJumpAtStep = 1;
        gStaleJumpNs = 3000000000ull;
        text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 2);
        gStaleJumpAtStep = ~size_t(0);
        gStaleJumpNs = 0;
        gThermalFreezeSampleNs = false;
        CHECK(field(lineFor(text, "d1 "), "vote_khz") <= 2380800);
        CHECK(field(lineFor(text, "d2 "), "vote_khz") <= 2515200);
        CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
        // Fresh cool DDR (< 85 C) clears gMemThermalActive cleanly.
        gThermalMemMc = 80000;
        text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 1);
        CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2803200);
        gThermalMemMc = kThermalNone;
    }

    // 7. Framing via native_adreno_submit_count() (Method 21 path) raises d1/d2 but exempts d0.
    gThermalPressureLevel = 0;
    native_thermal_now[0] = 60000; native_thermal_now[1] = 60000; native_thermal_now[2] = 60000;
    gAdrenoSubmitExtra = 0;
    gIncrementSubmitOnSleep = true;
    text = runN({0, 0, 0, 0, 0, 0, 0, 0}, 10);
    gIncrementSubmitOnSleep = false;
    CHECK(field(lineFor(text, "version="), "frame_floor") == 1);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 768000); // E stays at gEFloorKHz, not lifted to 60% (1228+ MHz)
    CHECK(field(lineFor(text, "d1 "), "vote_khz") >= 1804800); // P lifted >= 60% of 2803.2 MHz
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 2956800); // Prime X3 held at 100% non-turbo max during framing

    cleanup();
    return 0;
}

static int eHeadroomPolicyTest() {
    cleanup();
    initWindows();
    // Realistic SM8550 A510 LUT steps including 768, 1228.8, 1363.2, 1536.0, 2016.0 MHz.
    const unsigned d0L[] = {16, 40, 64, 71, 80, 105};    // 307.2, 768, 1228.8, 1363.2, 1536.0, 2016.0 MHz
    const unsigned d1L[] = {26, 73, 94, 114, 121, 128, 146}; // 499.2, 1401.6, 1804.8, 2188.8, 2323.2, 2457.6, 2803.2 MHz
    const unsigned d2L[] = {31, 77, 100, 114, 131, 154};     // 595.2, 1478.4, 1920.0, 2188.8, 2515.2, 2956.8 MHz
    for (unsigned i = 0; i < 6; ++i) gWindows[0][0x100 / 4 + i] = lutRow(d0L[i]);
    gWindows[0][0x100 / 4 + 6] = lutRow(d0L[5]);
    gWindows[0][0x20 / 4] = 105;

    for (unsigned i = 0; i < 7; ++i) gWindows[1][0x100 / 4 + i] = lutRow(d1L[i]);
    gWindows[1][0x100 / 4 + 7] = lutRow(d1L[6]);
    gWindows[1][0x20 / 4] = 146;

    for (unsigned i = 0; i < 6; ++i) gWindows[2][0x100 / 4 + i] = lutRow(d2L[i]);
    gWindows[2][0x100 / 4 + 6] = lutRow(166, 1);
    gWindows[2][0x100 / 4 + 7] = lutRow(166);
    gWindows[2][0x20 / 4] = 154;

    configure(4, 0, 0, 1, 0, 0, 0, 0);
    std::memset((void *)native_thermal_info, 0, sizeof native_thermal_info);
    std::memset((void *)native_thermal_over, 0, sizeof native_thermal_over);
    std::memset((void *)native_thermal_lmh, 0, sizeof native_thermal_lmh);
    native_thermal_info[0] = 2;
    native_thermal_info[1] = 1;
    for (unsigned g = 0; g < 8; ++g) native_thermal_now[g] = 75000;
    gThermalPressureLevel = 0;
    gThermalMemMc = kThermalNone;
    gAdrenoSubmitExtra = 0;
    sheng_cpufreq_probe();

    auto runN = [&](std::array<uint32_t, 8> busy, unsigned n = 1) {
        gBusySchedule.assign(n, busy);
        gSleepCalls = 0;
        try { governorThread(nullptr, 0); CHECK(false); }
        catch (const StopSampler &) {}
        return snapshot();
    };

    // 1a. During active framing (unclipped d2), d0 caps at 1536.0 MHz efficiency knee,
    //     d1 stays full 2803.2 MHz, and d2 gets single-Gold 3187.2 MHz turbo!
    native_thermal_now[1] = 86000;
    native_thermal_now[2] = 86000;
    gIncrementSubmitOnSleep = true;
    std::string text = runN({950, 950, 950, 950, 100, 100, 100, 950}, 12);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 1536000);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2803200);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 3187200);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 1);

    // 1b. With 2 hot Gold cores at cool 80 C -> d1 trims to 2323.2 MHz AND d2 blocks phantom 3187.2 MHz
    //     (holds clean 2956.8 MHz nonTurboMax so shared VDD_APC1 never lifts Gold into LMh)!
    native_thermal_now[1] = 80000;
    native_thermal_now[2] = 80000;
    text = runN({950, 950, 950, 950, 800, 100, 100, 600}, 2);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2323200);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 2956800);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);

    // 1c. With >= 3 hot Gold cores (or 2 hot Gold cores at >= 85 C) -> d1 steps down to 2188.8 MHz floor!
    text = runN({950, 950, 950, 950, 950, 950, 100, 950}, 2);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2188800);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 2956800);

    // 1d. When d2 is HW-clipped (2515.2 MHz < 2956.8 * 0.98) with gold_shed=1 -> d1 trims 1 OPP to 2054.4 MHz
    //     (mock LUT has 1804.8 -> 2188.8 MHz, so floor guard stops safely at 2188.8 MHz!), and d0 caps at <= 1344 MHz (1228.8 on mock LUT)!
    gWindows[2][0x20 / 4] = 131;
    text = runN({950, 950, 950, 950, 100, 100, 100, 950}, 2);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2188800);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 1228800);
    gWindows[2][0x20 / 4] = 154;

    // 2. At p_hot=95 C with 4 hot Gold cores -> d0 caps at <= 1536 MHz framing efficiency knee,
    //    d1 caps at 2188.8 MHz (unclipped), d2 holds clean 2956.8 MHz (boost=0).
    native_thermal_now[2] = 95000;
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 12);
    gIncrementSubmitOnSleep = false;
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 1536000);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2188800);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 2956800);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);

    // 3a. Thermal hysteresis MUST have latched at 95 C even while 4 Gold cores were active:
    //     at 93 C (> 92 C resume threshold) with 1 Gold core, turbo MUST remain latched off!
    native_thermal_now[2] = 93000;
    gIncrementSubmitOnSleep = true;
    text = runN({100, 100, 100, 950, 100, 100, 100, 950}, 3);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);

    // 3b. Default boostResumeC=92 C: cooling to 91 C during active framing with <= 1 hot Gold core
    //     resumes X3 turbo cleanly (whereas >= 2 hot Gold cores stays at 2956.8 MHz to prevent phantom VDD_APC1 rail lift).
    native_thermal_now[2] = 91000;
    text = runN({100, 100, 100, 950, 950, 950, 950, 950}, 3);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    text = runN({100, 100, 100, 950, 100, 100, 100, 950}, 3);
    gIncrementSubmitOnSleep = false;
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 1);

    // 3c. Fix-1 regression: when cur[0]=1228.8 MHz & cur[1]=2803.2 MHz and load drops (want already <= cap),
    //     normal unclipped tick preserves 64 ms downHoldNs, while onset of d2 severe clip (d0Cap=902.4 MHz,
    //     d1Cap=2188.8 MHz) MUST trigger thermalUrgent and shed BOTH d0 and d1 IMMEDIATELY on 1 tick (< 64 ms)!
    {
        cleanup();
        initWindows();
        for (unsigned i = 0; i < 6; ++i) gWindows[0][0x100 / 4 + i] = lutRow(d0L[i]);
        gWindows[0][0x100 / 4 + 6] = lutRow(d0L[5]);
        gWindows[0][0x20 / 4] = 105;
        for (unsigned i = 0; i < 7; ++i) gWindows[1][0x100 / 4 + i] = lutRow(d1L[i]);
        gWindows[1][0x100 / 4 + 7] = lutRow(d1L[6]);
        gWindows[1][0x20 / 4] = 146;
        for (unsigned i = 0; i < 6; ++i) gWindows[2][0x100 / 4 + i] = lutRow(d2L[i]);
        gWindows[2][0x100 / 4 + 6] = lutRow(166, 1);
        gWindows[2][0x100 / 4 + 7] = lutRow(166);
        gWindows[2][0x20 / 4] = 154; // unclipped initially
        configure(4, 0, 0, 1, 0, 0, 0, 0);
        gGoldShedBootArg = 0;
        std::memset((void *)native_thermal_info, 0, sizeof native_thermal_info);
        std::memset((void *)native_thermal_over, 0, sizeof native_thermal_over);
        std::memset((void *)native_thermal_lmh, 0, sizeof native_thermal_lmh);
        native_thermal_info[0] = 2;
        native_thermal_info[1] = 1;
        for (unsigned g = 0; g < 8; ++g) native_thermal_now[g] = 75000;
        gThermalPressureLevel = 0;
        gThermalMemMc = kThermalNone;
        gAdrenoSubmitExtra = 0;
        sheng_cpufreq_probe();
        gIncrementSubmitOnSleep = true;
        gBusySchedule.clear();
        // 10 unclipped framing ticks (10 * 8 ms = 80 ms >= 64 ms downHoldNs) settle d0=1228.8 MHz, d1=2803.2 MHz.
        for (int i = 0; i < 10; ++i) gBusySchedule.push_back({950, 950, 950, 950, 100, 100, 100, 950});
        // Tick 11 (still unclipped): idle d0 & d1 (want=768 & 1804.8 MHz) -> downNs=8 ms < 64 ms -> MUST hold!
        gBusySchedule.push_back({0, 0, 0, 0, 0, 0, 0, 950});
        // Tick 12 (d2 severe clip injected -> d0Cap=902.4 MHz, d1Cap=2188.8 MHz): want already <= cap (want==prevWant),
        // yet curKHz > cap with downNs=16 ms < 64 ms -> MUST shed IMMEDIATELY!
        gBusySchedule.push_back({0, 0, 0, 0, 0, 0, 0, 950});
        gSleepCalls = 0;
        gSleepGated = true;
        gSleepPermits = 0;
        std::thread worker([] {
            try { governorThread(nullptr, 0); } catch (const StopSampler &) {}
        });
        auto stepAndWait = [&](size_t targetCalls) {
            std::unique_lock<std::mutex> guard(gSleepMutex);
            gSleepCv.wait(guard, [] { return gSleepWaiting; });
            ++gSleepPermits;
            gSleepCv.notify_all();
            gSleepCv.wait(guard, [&] { return gSleepCalls > targetCalls && gSleepWaiting; });
        };
        for (size_t i = 0; i < 10; ++i) stepAndWait(i + 1);
        std::string snap = snapshot();
        CHECK(field(lineFor(snap, "d0 "), "vote_khz") == 1536000);
        CHECK(field(lineFor(snap, "d1 "), "vote_khz") == 2803200);
        // Tick 11: unclipped low load -> preserves 64 ms downHoldNs!
        stepAndWait(11);
        snap = snapshot();
        CHECK(field(lineFor(snap, "d0 "), "vote_khz") == 1536000);
        CHECK(field(lineFor(snap, "d1 "), "vote_khz") == 2803200);
        // Inject severe d2 HW clip (2515.2 MHz < 92% of 2956.8 MHz -> d0Cap=1344 MHz < curKHz=1536 MHz) before Tick 12!
        gWindows[2][0x20 / 4] = 131;
        {
            std::unique_lock<std::mutex> guard(gSleepMutex);
            gSleepCv.wait(guard, [] { return gSleepWaiting; });
            ++gSleepPermits;
            gSleepCv.notify_all();
        }
        worker.join();
        gSleepGated = false;
        gIncrementSubmitOnSleep = false;
        snap = snapshot();
        CHECK(field(lineFor(snap, "d0 "), "vote_khz") == 768000);
        CHECK(field(lineFor(snap, "d1 "), "vote_khz") == 1804800);
        // Restore eHeadroomPolicyTest baseline for step 4.
        cleanup();
        initWindows();
        for (unsigned i = 0; i < 6; ++i) gWindows[0][0x100 / 4 + i] = lutRow(d0L[i]);
        gWindows[0][0x100 / 4 + 6] = lutRow(d0L[5]);
        gWindows[0][0x20 / 4] = 105;
        for (unsigned i = 0; i < 7; ++i) gWindows[1][0x100 / 4 + i] = lutRow(d1L[i]);
        gWindows[1][0x100 / 4 + 7] = lutRow(d1L[6]);
        gWindows[1][0x20 / 4] = 146;
        for (unsigned i = 0; i < 6; ++i) gWindows[2][0x100 / 4 + i] = lutRow(d2L[i]);
        gWindows[2][0x100 / 4 + 6] = lutRow(166, 1);
        gWindows[2][0x100 / 4 + 7] = lutRow(166);
        gWindows[2][0x20 / 4] = 154;
        configure(4, 0, 0, 1, 0, 0, 0, 0);
        std::memset((void *)native_thermal_info, 0, sizeof native_thermal_info);
        std::memset((void *)native_thermal_over, 0, sizeof native_thermal_over);
        std::memset((void *)native_thermal_lmh, 0, sizeof native_thermal_lmh);
        native_thermal_info[0] = 2;
        native_thermal_info[1] = 1;
        for (unsigned g = 0; g < 8; ++g) native_thermal_now[g] = 75000;
        gThermalPressureLevel = 0;
        gThermalMemMc = kThermalNone;
        gAdrenoSubmitExtra = 0;
        sheng_cpufreq_probe();
    }

    // 4. PR #171 TRAPPING (3) still clamps d0 immediately to gEFloorKHz (768 MHz).
    gThermalPressureLevel = 3;
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 1);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 768000);

    // 5a. LUT lacking exact 2188.8 MHz step (2054.4 -> 2323.2 -> 2803.2 MHz) with gold_shed=0:
    //     d1 LMh cap must stop at 2323.2 MHz and never round down below the 2188.8 MHz floor!
    cleanup();
    initWindows();
    for (unsigned i = 0; i < 6; ++i) gWindows[0][0x100 / 4 + i] = lutRow(d0L[i]);
    gWindows[0][0x100 / 4 + 6] = lutRow(d0L[5]);
    gWindows[0][0x20 / 4] = 105;
    const unsigned d1GapL[] = {26, 73, 107, 121, 128, 146}; // 499.2, 1401.6, 2054.4, 2323.2, 2457.6, 2803.2 MHz
    for (unsigned i = 0; i < 6; ++i) gWindows[1][0x100 / 4 + i] = lutRow(d1GapL[i]);
    gWindows[1][0x100 / 4 + 6] = lutRow(d1GapL[5]);
    gWindows[1][0x20 / 4] = 146;
    for (unsigned i = 0; i < 6; ++i) gWindows[2][0x100 / 4 + i] = lutRow(d2L[i]);
    gWindows[2][0x100 / 4 + 6] = lutRow(166, 1);
    gWindows[2][0x100 / 4 + 7] = lutRow(166);
    gWindows[2][0x20 / 4] = 131; // d2 HW-clipped at 2515.2 MHz
    configure(4, 0, 0, 1, 0, 0, 0, 0);
    gGoldShedBootArg = 0;
    std::memset((void *)native_thermal_info, 0, sizeof native_thermal_info);
    std::memset((void *)native_thermal_over, 0, sizeof native_thermal_over);
    std::memset((void *)native_thermal_lmh, 0, sizeof native_thermal_lmh);
    native_thermal_info[0] = 2;
    native_thermal_info[1] = 1;
    for (unsigned g = 0; g < 8; ++g) native_thermal_now[g] = 75000;
    gThermalPressureLevel = 0;
    gThermalMemMc = kThermalNone;
    gAdrenoSubmitExtra = 0;
    sheng_cpufreq_probe();
    gIncrementSubmitOnSleep = true;
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 2);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2323200);
    // 5b. R11: With gold_shed=1 (0xBFu) active AND d2 HW-clipped, d1 cleanly steps down 1 OPP to 2054.4 MHz!
    cleanup();
    initWindows();
    for (unsigned i = 0; i < 6; ++i) gWindows[0][0x100 / 4 + i] = lutRow(d0L[i]);
    gWindows[0][0x100 / 4 + 6] = lutRow(d0L[5]);
    gWindows[0][0x20 / 4] = 105;
    for (unsigned i = 0; i < 6; ++i) gWindows[1][0x100 / 4 + i] = lutRow(d1GapL[i]);
    gWindows[1][0x100 / 4 + 6] = lutRow(d1GapL[5]);
    gWindows[1][0x20 / 4] = 146;
    for (unsigned i = 0; i < 6; ++i) gWindows[2][0x100 / 4 + i] = lutRow(d2L[i]);
    gWindows[2][0x100 / 4 + 6] = lutRow(166, 1);
    gWindows[2][0x100 / 4 + 7] = lutRow(166);
    gWindows[2][0x20 / 4] = 131; // d2 HW-clipped at 2515.2 MHz
    configure(4, 0, 0, 1, 0, 0, 0, 0);
    native_thermal_info[0] = 2;
    native_thermal_info[1] = 1;
    for (unsigned g = 0; g < 8; ++g) native_thermal_now[g] = 75000;
    sheng_cpufreq_probe();
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 3);
    gIncrementSubmitOnSleep = false;
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2054400);

    cleanup();
    return 0;
}

static int goldShedPolicyTest() {
    const unsigned d0L[] = {16, 40, 64, 72, 80, 105};
    const unsigned d1L[] = {26, 73, 114, 121, 128, 146};
    const unsigned d2L[] = {44, 78, 116, 134, 145, 154};
    auto setupFullLuts = [&]() {
        initWindows();
        for (unsigned i = 0; i < 6; ++i) gWindows[0][0x100 / 4 + i] = lutRow(d0L[i]);
        gWindows[0][0x100 / 4 + 6] = lutRow(d0L[5]);
        gWindows[0][0x20 / 4] = 105;
        for (unsigned i = 0; i < 6; ++i) gWindows[1][0x100 / 4 + i] = lutRow(d1L[i]);
        gWindows[1][0x100 / 4 + 6] = lutRow(d1L[5]);
        gWindows[1][0x20 / 4] = 146;
        for (unsigned i = 0; i < 6; ++i) gWindows[2][0x100 / 4 + i] = lutRow(d2L[i]);
        gWindows[2][0x100 / 4 + 6] = lutRow(166, 1);
        gWindows[2][0x100 / 4 + 7] = lutRow(166);
        gWindows[2][0x20 / 4] = 154;
        std::memset((void *)native_thermal_info, 0, sizeof native_thermal_info);
        std::memset((void *)native_thermal_over, 0, sizeof native_thermal_over);
        std::memset((void *)native_thermal_lmh, 0, sizeof native_thermal_lmh);
        native_thermal_info[0] = 2;
        native_thermal_info[1] = 1;
        for (unsigned g = 0; g < 8; ++g) native_thermal_now[g] = 78000;
        gThermalPressureLevel = 0;
        gThermalMemMc = kThermalNone;
        gAdrenoSubmitExtra = 0;
        gRecCoreCalls.store(0u, std::memory_order_relaxed);
        gLastRecCoreMask.store(SHENG_CPU_MASK_ALL, std::memory_order_relaxed);
        gRecCoreSawLockHeld.store(false, std::memory_order_relaxed);
    };

    auto runN = [&](std::array<uint32_t, 8> busy, unsigned n) {
        gBusySchedule.assign(n, busy);
        gSleepCalls = 0;
        gSleepGated = false;
        try { governorThread(nullptr, 0); } catch (const StopSampler &) {}
        return snapshot();
    };

    // 1. Before armcpu_cpu_init_completed == 1, MUST NOT call sched_perfcontrol_update_recommended_cores.
    setupFullLuts();
    configure(4, 0, 0, 1, 0, 0, 0, 0);
    armcpu_cpu_init_completed = 0;
    sheng_cpufreq_probe();
    gIncrementSubmitOnSleep = true;
    std::string text = runN({100, 100, 100, 950, 950, 950, 950, 950}, 4);
    CHECK(gRecCoreCalls.load() == 0u);
    CHECK(lineFor(text, "version=").find("gold_shed=0 rec_mask=0xff") != std::string::npos);

    // 2. Default mode 1: once armcpu_cpu_init_completed == 1, 4 hot Gold cores during framing parks ONLY cpu6
    //    (1xA710 -> 0xbf) STRICTLY outside gLock, stays latched with ZERO redundant calls, AND never lets d1 leak to 2803 MHz!
    armcpu_cpu_init_completed = 1;
    std::vector<std::array<uint32_t, 8>> seq;
    for (int i = 0; i < 3; ++i) seq.push_back({100, 100, 100, 950, 950, 950, 950, 950});
    // 20 windows: cpu6 parked to 0, only 1 hot Gold core (d1HotCores == 1) -> stays 0xbf AND d1 stays capped <= 2323.2 MHz!
    for (int i = 0; i < 20; ++i) seq.push_back({400, 300, 200, 950, 450, 300, 0, 950});
    gBusySchedule = seq;
    gSleepCalls = 0;
    gSleepGated = false;
    try { governorThread(nullptr, 0); } catch (const StopSampler &) {}
    text = snapshot();
    CHECK(!gRecCoreSawLockHeld.load());
    CHECK(gRecCoreCalls.load() == 1u);
    CHECK(gLastRecCoreMask.load() == SHENG_CPU_MASK_SHED_A710_1);
    CHECK(lineFor(text, "version=").find("gold_shed=1 rec_mask=0xbf") != std::string::npos);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2323200);

    // 2a. R12 default (edge-gold-lmh-shed=1, fixed Stage-1 0xBFu): stays in Stage-1 (0xbf, 3 Gold + 1 Prime)
    //     even under > 840 ms deep d2 HW clip (2457.6 MHz < 87%) while d0 sheds immediately to <= 902.4 MHz (768 MHz)!
    cleanup();
    setupFullLuts();
    configure(4, 0, 0, 1, 0, 0, 0, 0);
    sheng_cpufreq_probe();
    gWindows[2][0x20 / 4] = 128; // deep clip: 2457.6 MHz < 87% of 2956.8 MHz
    seq.clear();
    for (int i = 0; i < 3; ++i) seq.push_back({950, 950, 950, 950, 950, 950, 950, 950});
    for (int i = 0; i < 105; ++i) seq.push_back({950, 950, 950, 950, 950, 950, 0, 950});
    gBusySchedule = seq;
    gSleepCalls = 0;
    gSleepGated = false;
    try { governorThread(nullptr, 0); } catch (const StopSampler &) {}
    text = snapshot();
    CHECK(!gRecCoreSawLockHeld.load());
    CHECK(gRecCoreCalls.load() == 1u);
    CHECK(gLastRecCoreMask.load() == SHENG_CPU_MASK_SHED_A710_1);
    CHECK(lineFor(text, "version=").find("gold_shed=1 rec_mask=0xbf") != std::string::npos);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 1228800); // d0 clipped floor <= 1344 MHz -> 1228.8 MHz on mock LUT!

    // 2a-adaptive: Mode 3 (edge-gold-lmh-shed=3, opt-in adaptive 0xbf <-> 0x9f):
    //   - at d2=2592 MHz (87.7% >= 87%), stays in Stage-1 (0xbf) while d0 caps at <= 1344 MHz;
    //   - under >= 800 ms deep clip (2457.6 MHz < 87%), escalates 0xbf -> 0x9f!
    cleanup();
    setupFullLuts();
    configure(4, 0, 0, 1, 0, 0, 0, 0);
    gGoldShedBootArg = 3;
    sheng_cpufreq_probe();
    gWindows[2][0x20 / 4] = 135; // 2592 MHz (< 92% severe d0 shed, >= 87% so stays Stage-1 0xbf!)
    seq.clear();
    for (int i = 0; i < 3; ++i) seq.push_back({950, 950, 950, 950, 950, 950, 950, 950});
    for (int i = 0; i < 120; ++i) seq.push_back({950, 950, 950, 950, 950, 950, 0, 950});
    gBusySchedule = seq;
    gSleepCalls = 0;
    gSleepGated = false;
    try { governorThread(nullptr, 0); } catch (const StopSampler &) {}
    text = snapshot();
    CHECK(!gRecCoreSawLockHeld.load());
    CHECK(gRecCoreCalls.load() == 1u);
    CHECK(gLastRecCoreMask.load() == SHENG_CPU_MASK_SHED_A710_1);
    CHECK(lineFor(text, "version=").find("gold_shed=1 rec_mask=0xbf") != std::string::npos);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 1228800);

    cleanup();
    setupFullLuts();
    configure(4, 0, 0, 1, 0, 0, 0, 0);
    gGoldShedBootArg = 3;
    sheng_cpufreq_probe();
    gWindows[2][0x20 / 4] = 128; // deep clip: 2457.6 MHz < 87% of 2956.8 MHz
    seq.clear();
    for (int i = 0; i < 3; ++i) seq.push_back({950, 950, 950, 950, 950, 950, 950, 950});
    // 105 windows * 8ms = 840 ms >= 800 ms deep clip -> escalates Stage-1 -> Stage-2 (0x9f, call #2)
    for (int i = 0; i < 105; ++i) seq.push_back({950, 950, 950, 950, 950, 950, 0, 950});
    gBusySchedule = seq;
    gSleepCalls = 0;
    gSleepGated = false;
    try { governorThread(nullptr, 0); } catch (const StopSampler &) {}
    text = snapshot();
    CHECK(!gRecCoreSawLockHeld.load());
    CHECK(gRecCoreCalls.load() == 2u);
    CHECK(gLastRecCoreMask.load() == SHENG_CPU_MASK_SHED_A710_2);
    CHECK(lineFor(text, "version=").find("gold_shed=2 rec_mask=0x9f") != std::string::npos);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 1228800);

    // 2b. Mode 2 (edge-gold-lmh-shed=2): parks both A710 cores (cpu5-6 -> 0x9f, gold_shed=2).
    cleanup();
    setupFullLuts();
    configure(4, 0, 0, 1, 0, 0, 0, 0);
    gGoldShedBootArg = 2;
    sheng_cpufreq_probe();
    seq.clear();
    for (int i = 0; i < 3; ++i) seq.push_back({100, 100, 100, 950, 950, 950, 950, 950});
    for (int i = 0; i < 10; ++i) seq.push_back({400, 300, 200, 950, 450, 0, 0, 950});
    gBusySchedule = seq;
    gSleepCalls = 0;
    gSleepGated = false;
    try { governorThread(nullptr, 0); } catch (const StopSampler &) {}
    text = snapshot();
    CHECK(!gRecCoreSawLockHeld.load());
    CHECK(gRecCoreCalls.load() == 1u);
    CHECK(gLastRecCoreMask.load() == SHENG_CPU_MASK_SHED_A710_2);
    CHECK(lineFor(text, "version=").find("gold_shed=2 rec_mask=0x9f") != std::string::npos);

    // 3. Exit grace: stay 0xbf for 500 ms after d2 drops < 400, then restore 0xff after crossing 1.0 s!
    cleanup();
    setupFullLuts();
    configure(4, 0, 0, 1, 0, 0, 0, 0);
    sheng_cpufreq_probe();
    seq.clear();
    for (int i = 0; i < 3; ++i) seq.push_back({100, 100, 100, 950, 950, 950, 950, 950});
    // fastPoll stays true while framing (gFrameMs=300ms): 135 windows * 8ms = 1080 ms >= 1000 ms grace!
    for (int i = 0; i < 135; ++i) seq.push_back({100, 100, 100, 200, 100, 0, 0, 200});
    gBusySchedule = seq;
    gSleepCalls = 0;
    gSleepGated = false;
    try { governorThread(nullptr, 0); } catch (const StopSampler &) {}
    text = snapshot();
    CHECK(!gRecCoreSawLockHeld.load());
    CHECK(gRecCoreCalls.load() == 2u);
    CHECK(gLastRecCoreMask.load() == SHENG_CPU_MASK_ALL);
    CHECK(lineFor(text, "version=").find("gold_shed=0 rec_mask=0xff") != std::string::npos);

    // 4. PR #171 TRAPPING (pressure_level == 3) restores 0xff IMMEDIATELY on the very next window!
    cleanup();
    setupFullLuts();
    configure(4, 0, 0, 1, 0, 0, 0, 0);
    sheng_cpufreq_probe();
    gBusySchedule.clear();
    for (int i = 0; i < 3; ++i) gBusySchedule.push_back({100, 100, 100, 950, 950, 950, 950, 950});
    gBusySchedule.push_back({100, 100, 100, 950, 950, 0, 0, 950});
    gSleepCalls = 0;
    gSleepGated = true;
    gSleepPermits = 0;
    std::thread worker([] {
        try { governorThread(nullptr, 0); } catch (const StopSampler &) {}
    });
    auto stepAndWait = [&](size_t targetCalls) {
        std::unique_lock<std::mutex> guard(gSleepMutex);
        gSleepCv.wait(guard, [] { return gSleepWaiting; });
        ++gSleepPermits;
        gSleepCv.notify_all();
        gSleepCv.wait(guard, [&] { return gSleepCalls > targetCalls && gSleepWaiting; });
    };
    // After 3 sleeps complete and worker pauses at sleep #4, 3 windows have executed!
    for (size_t i = 0; i < 3; ++i) stepAndWait(i + 1);
    CHECK(gLastRecCoreMask.load() == SHENG_CPU_MASK_SHED_A710_1 && gRecCoreCalls.load() == 1u);
    gThermalPressureLevel = 3;
    {
        std::unique_lock<std::mutex> guard(gSleepMutex);
        gSleepCv.wait(guard, [] { return gSleepWaiting; });
        ++gSleepPermits;
        gSleepCv.notify_all();
    }
    worker.join();
    gSleepGated = false;
    text = snapshot();
    CHECK(!gRecCoreSawLockHeld.load());
    CHECK(gRecCoreCalls.load() == 2u);
    CHECK(gLastRecCoreMask.load() == SHENG_CPU_MASK_ALL);
    CHECK(lineFor(text, "version=").find("gold_shed=0 rec_mask=0xff") != std::string::npos);

    // 5. Boot-arg rollback: edge-gold-lmh-shed=0 NEVER calls sched_perfcontrol_update_recommended_cores.
    cleanup();
    setupFullLuts();
    configure(4, 0, 0, 1, 0, 0, 0, 0);
    gGoldShedBootArg = 0;
    sheng_cpufreq_probe();
    gWindows[2][0x20 / 4] = 130; // even with d2 HW-clipped + 4 hot Gold cores
    text = runN({100, 100, 100, 950, 950, 950, 950, 950}, 5);
    CHECK(gRecCoreCalls.load() == 0u);
    CHECK(lineFor(text, "version=").find("gold_shed=0 rec_mask=0xff") != std::string::npos);

    // 6. Opt-in cpufreq-d2-shed-turbo=1 allows 3187.2 MHz when cpu5-6 are parked (< 50 pm) & unclipped,
    //    and immediately falls back to 2956.8 MHz if d2 clips.
    cleanup();
    setupFullLuts();
    configure(4, 0, 0, 1, 0, 0, 0, 0);
    gD2ShedTurboBootArg = 1;
    sheng_cpufreq_probe();
    seq.clear();
    for (int i = 0; i < 3; ++i) seq.push_back({100, 100, 100, 950, 950, 950, 950, 950});
    for (int i = 0; i < 3; ++i) seq.push_back({100, 100, 100, 950, 950, 0, 0, 950});
    gBusySchedule = seq;
    gSleepCalls = 0;
    gSleepGated = false;
    try { governorThread(nullptr, 0); } catch (const StopSampler &) {}
    text = snapshot();
    CHECK(gLastRecCoreMask.load() == SHENG_CPU_MASK_SHED_A710_1);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 1);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 3187200);
    // If d2 clips while goldShed is active, immediately drop back to 2956.8 MHz even with d2-shed-turbo=1.
    cleanup();
    setupFullLuts();
    configure(4, 0, 0, 1, 0, 0, 0, 0);
    gD2ShedTurboBootArg = 1;
    sheng_cpufreq_probe();
    gWindows[2][0x20 / 4] = 130; // clipped at 2496 MHz
    seq.clear();
    for (int i = 0; i < 3; ++i) seq.push_back({100, 100, 100, 950, 950, 950, 950, 950});
    for (int i = 0; i < 3; ++i) seq.push_back({100, 100, 100, 950, 950, 300, 0, 950});
    gBusySchedule = seq;
    gSleepCalls = 0;
    gSleepGated = false;
    try { governorThread(nullptr, 0); } catch (const StopSampler &) {}
    text = snapshot();
    CHECK(gLastRecCoreMask.load() == SHENG_CPU_MASK_SHED_A710_1);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 2956800);

    gIncrementSubmitOnSleep = false;
    cleanup();
    return 0;
}

static int desktopFramingNoChokeTest() {
    const unsigned d0L[] = {16, 40, 64, 72, 80, 105};       // 307.2, 768, 1228.8, 1382.4, 1536, 2016 MHz
    const unsigned d1L[] = {26, 73, 114, 121, 128, 146};    // 499.2, 1401.6, 2188.8, 2323.2, 2457.6, 2803.2 MHz
    const unsigned d2L[] = {44, 78, 116, 134, 145, 154};    // 844.8, 1497.6, 2227.2, 2572.8, 2784, 2956.8 MHz
    auto setup = [&]() {
        cleanup();
        initWindows();
        for (unsigned i = 0; i < 6; ++i) gWindows[0][0x100 / 4 + i] = lutRow(d0L[i]);
        gWindows[0][0x100 / 4 + 6] = lutRow(d0L[5]);
        gWindows[0][0x20 / 4] = 105;
        for (unsigned i = 0; i < 6; ++i) gWindows[1][0x100 / 4 + i] = lutRow(d1L[i]);
        gWindows[1][0x100 / 4 + 6] = lutRow(d1L[5]);
        gWindows[1][0x20 / 4] = 146;
        for (unsigned i = 0; i < 6; ++i) gWindows[2][0x100 / 4 + i] = lutRow(d2L[i]);
        gWindows[2][0x100 / 4 + 6] = lutRow(166, 1);
        gWindows[2][0x100 / 4 + 7] = lutRow(166);
        gWindows[2][0x20 / 4] = 154;
        std::memset((void *)native_thermal_info, 0, sizeof native_thermal_info);
        std::memset((void *)native_thermal_over, 0, sizeof native_thermal_over);
        std::memset((void *)native_thermal_lmh, 0, sizeof native_thermal_lmh);
        native_thermal_info[0] = 2;
        native_thermal_info[1] = 1;
        for (unsigned g = 0; g < 8; ++g) native_thermal_now[g] = 78000;
        gThermalPressureLevel = 0;
        gThermalMemMc = kThermalNone;
        gAdrenoSubmitExtra = 0;
        armcpu_cpu_init_completed = 1;
        gRecCoreCalls.store(0u, std::memory_order_relaxed);
        gLastRecCoreMask.store(SHENG_CPU_MASK_ALL, std::memory_order_relaxed);
        gRecCoreSawLockHeld.store(false, std::memory_order_relaxed);
        configure(4, 0, 0, 1, 0, 0, 0, 0);
        sheng_cpufreq_probe();
    };
    auto runN = [&](std::array<uint32_t, 8> busy, unsigned n) {
        gBusySchedule.assign(n, busy);
        gSleepCalls = 0;
        gSleepGated = false;
        try { governorThread(nullptr, 0); } catch (const StopSampler &) {}
        return snapshot();
    };

    // 1. Pure WindowServer desktop framing (has_gpu_render=0) with 8 saturated cores (post-login app restore):
    //    frame_floor stays active, yet cpu6 MUST NOT park and d0/d1 MUST stay full 2016 / 2803.2 MHz!
    setup();
    gHostGpuRenderActive.store(false, std::memory_order_relaxed);
    gHostPrimeRole.store(2u, std::memory_order_relaxed);
    sheng_gpu_busy_pm = 100u;
    gIncrementSubmitOnSleep = true;
    std::string text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 12);
    CHECK(field(lineFor(text, "version="), "frame_floor") == 1);
    CHECK(lineFor(text, "version=").find("gold_shed=0 rec_mask=0xff") != std::string::npos);
    CHECK(gRecCoreCalls.load() == 0u);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 2016000);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2803200);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 2956800);

    // 2. Non-WS desktop client (ControlCenter/Music/Chrome): has_gpu_render=1, low GPU busy (120 pm),
    //    occasional 1-in-6 Prime hits (~16% duty) and even d2 HW-clipped -> STILL NO Gold park or d0 choke!
    setup();
    gHostGpuRenderActive.store(true, std::memory_order_relaxed);
    sheng_gpu_busy_pm = 120u;
    gWindows[2][0x20 / 4] = 134; // d2 clipped at 2572.8 MHz
    gOnSleepStep = [](size_t step) {
        gHostPrimeRole.store((step % 6 == 0) ? 3u : 2u, std::memory_order_relaxed);
    };
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 24);
    gOnSleepStep = nullptr;
    CHECK(field(lineFor(text, "version="), "frame_floor") == 1);
    CHECK(lineFor(text, "version=").find("gold_shed=0 rec_mask=0xff") != std::string::npos);
    CHECK(gRecCoreCalls.load() == 0u);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 2016000);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2803200);

    // 3. Sustained CPU-bound 3D game (has_gpu_render=1, low GPU busy 100 pm, sustained Prime role==3):
    //    engages renderFraming after 5 framing ticks (+8 ticks unclipped 64 ms d0 downHoldNs) ->
    //    parks cpu6 (0xbf), caps d0 <= 1536 MHz & d1 <= 2188.8 MHz!
    setup();
    gHostGpuRenderActive.store(true, std::memory_order_relaxed);
    gHostPrimeRole.store(3u, std::memory_order_relaxed);
    sheng_gpu_busy_pm = 100u;
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 16);
    CHECK(lineFor(text, "version=").find("gold_shed=1 rec_mask=0xbf") != std::string::npos);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 1536000);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2188800);

    // 4. Multi-threaded GPU-heavy 3D game (gpu_busy_pm=350, Prime running role==1 game thread):
    //    engages renderFraming on tick 2 (+8 ticks unclipped 64 ms d0 downHoldNs) -> parks cpu6 (0xbf), caps d0 & d1!
    setup();
    gHostGpuRenderActive.store(true, std::memory_order_relaxed);
    gHostPrimeRole.store(1u, std::memory_order_relaxed);
    sheng_gpu_busy_pm = 350u;
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 12);
    CHECK(lineFor(text, "version=").find("gold_shed=1 rec_mask=0xbf") != std::string::npos);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 1536000);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2188800);

    // 5. Continuous transition: active 3D game (ticks 0..11) -> return to desktop (has_gpu_render=0 at tick 12):
    //    renderFraming decays in ~56 ms (7 ticks), then 1.0 s gold_shed hold decays cleanly back to 0xff
    //    and restores d0=2016 / d1=2803.2 MHz!
    setup();
    gHostGpuRenderActive.store(true, std::memory_order_relaxed);
    gHostPrimeRole.store(3u, std::memory_order_relaxed);
    sheng_gpu_busy_pm = 350u;
    gOnSleepStep = [](size_t step) {
        if (step == 12) {
            CHECK(gLastRecCoreMask.load(std::memory_order_relaxed) == SHENG_CPU_MASK_SHED_A710_1);
            gHostGpuRenderActive.store(false, std::memory_order_relaxed);
            gHostPrimeRole.store(2u, std::memory_order_relaxed);
            sheng_gpu_busy_pm = 50u;
        }
    };
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 160);
    gOnSleepStep = nullptr;
    CHECK(gRecCoreCalls.load() == 2u);
    CHECK(lineFor(text, "version=").find("gold_shed=0 rec_mask=0xff") != std::string::npos);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 2016000);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2803200);

    gHostGpuRenderActive.store(true, std::memory_order_relaxed);
    gHostPrimeRole.store(3u, std::memory_order_relaxed);
    sheng_gpu_busy_pm = 450u;
    gIncrementSubmitOnSleep = false;
    cleanup();
    return 0;
}

static int d0HidBoostTest() {
    const unsigned d0L[] = {16, 40, 64, 72, 80, 105};       // 307.2, 768, 1228.8, 1382.4, 1536, 2016 MHz
    const unsigned d1L[] = {26, 73, 114, 121, 128, 146};    // 499.2, 1401.6, 2188.8, 2323.2, 2457.6, 2803.2 MHz
    const unsigned d2L[] = {44, 78, 116, 134, 145, 154};    // 844.8, 1497.6, 2227.2, 2572.8, 2784, 2956.8 MHz
    auto setup = [&](int d0HidArg = -1) {
        cleanup();
        initWindows();
        for (unsigned i = 0; i < 6; ++i) gWindows[0][0x100 / 4 + i] = lutRow(d0L[i]);
        gWindows[0][0x100 / 4 + 6] = lutRow(d0L[5]);
        gWindows[0][0x20 / 4] = 105;
        for (unsigned i = 0; i < 6; ++i) gWindows[1][0x100 / 4 + i] = lutRow(d1L[i]);
        gWindows[1][0x100 / 4 + 6] = lutRow(d1L[5]);
        gWindows[1][0x20 / 4] = 146;
        for (unsigned i = 0; i < 6; ++i) gWindows[2][0x100 / 4 + i] = lutRow(d2L[i]);
        gWindows[2][0x100 / 4 + 6] = lutRow(166, 1);
        gWindows[2][0x100 / 4 + 7] = lutRow(166);
        gWindows[2][0x20 / 4] = 154;
        std::memset((void *)native_thermal_info, 0, sizeof native_thermal_info);
        std::memset((void *)native_thermal_over, 0, sizeof native_thermal_over);
        std::memset((void *)native_thermal_lmh, 0, sizeof native_thermal_lmh);
        std::memset((void *)native_hid_input_events, 0, sizeof native_hid_input_events);
        std::memset((void *)native_keyboard_hid_stats, 0, sizeof native_keyboard_hid_stats);
        native_thermal_info[0] = 2;
        native_thermal_info[1] = 1;
        for (unsigned g = 0; g < 8; ++g) native_thermal_now[g] = 65000;
        gThermalPressureLevel = 0;
        gThermalMemMc = kThermalNone;
        gAdrenoSubmitExtra = 0;
        gIncrementSubmitOnSleep = false;
        gD0HidBoostBootArg = d0HidArg;
        gHostGpuRenderActive.store(false, std::memory_order_relaxed);
        gHostPrimeRole.store(0u, std::memory_order_relaxed);
        sheng_gpu_busy_pm = 0u;
        configure(4, 0, 0, 1, 0, 0, 0, 0);
        sheng_cpufreq_probe();
    };
    auto runIdleWithClick = [&](bool useKeyboard, unsigned settleSteps, unsigned afterSteps) {
        gBusySchedule.assign(settleSteps + afterSteps, {0, 0, 0, 0, 0, 0, 0, 0});
        gSleepCalls = 0;
        gSleepGated = false;
        uint32_t preD0 = 0, clickD0 = 0, clickD1 = 0, clickFlag = 0;
        gOnSleepStep = [&](size_t step) {
            if (step == settleSteps) {
                preD0 = gDomain[0].votedKHz;
                if (useKeyboard) native_keyboard_hid_stats[1] = native_keyboard_hid_stats[1] + 1;
                else native_hid_input_events[6] = native_hid_input_events[6] + 1;
            } else if (step == settleSteps + 2) {
                clickD0 = gDomain[0].votedKHz;
                clickD1 = gDomain[1].votedKHz;
                clickFlag = gSnapshot.flags & 1u;
            }
        };
        try { governorThread(nullptr, 0); } catch (const StopSampler &) {}
        gOnSleepStep = nullptr;
        return std::array<uint32_t, 4>{preD0, clickD0, clickD1, clickFlag};
    };

    // 1. Desktop touchpad/keyboard click (!active_gpu_render, AUTO, nominal):
    //    d0 sits at 768 MHz before the 200 ms bright_quiet hold, lifts to >= 75% of 2016 MHz (1536 MHz)
    //    during 1 s HID boost, and settles to 307.2 MHz under Wave B1 bright_save after boost expires.
    setup();
    auto r = runIdleWithClick(true, 10, 150);
    CHECK(r[0] == 768000);
    CHECK(r[3] == 1u);
    CHECK(r[1] == 1536000); // lowest LUT step >= 75% of 2016 MHz (1512 MHz)
    CHECK(r[2] == 2803200);
    CHECK(field(lineFor(snapshot(), "d0 "), "vote_khz") == 307200);

    // 2. Desktop touchscreen tap also lifts d0 to 1536 MHz.
    setup();
    r = runIdleWithClick(false, 10, 4);
    CHECK(r[0] == 768000 && r[3] == 1u && r[1] == 1536000);

    // 3. Active GPU render (gaming: active_gpu_render=true): d0 MUST NOT lift (stays 768 MHz), d1 still boosts.
    setup();
    gHostGpuRenderActive.store(true, std::memory_order_relaxed);
    r = runIdleWithClick(true, 10, 4);
    CHECK(r[0] == 768000 && r[3] == 1u && r[1] == 768000 && r[2] == 2803200);

    // 4. Balanced Low Power Mode (SHENG_PM_LOW_POWER): d0 stays 768 MHz.
    setup();
    sheng_power_mode = SHENG_PM_LOW_POWER;
    r = runIdleWithClick(true, 10, 4);
    CHECK(r[0] == 768000 && r[3] == 1u && r[1] == 768000);

    // 5. Panel-off: no boost at all, d0 drops to 307.2 MHz (Wave E0-2 panel-off E-floor release).
    setup();
    native_legacy_panel_off = 1;
    r = runIdleWithClick(true, 10, 4);
    CHECK(r[0] == 307200 && r[3] == 0u && r[1] == 307200);

    // 6. Thermal pressure level >= 1: d0 HID boost suppressed (stays 768 MHz).
    setup();
    sheng_thermal_pressure_level = 1;
    r = runIdleWithClick(true, 10, 4);
    CHECK(r[0] == 768000 && r[3] == 1u && r[1] == 768000);

    // 7. Rollback boot-arg cpufreq-d0-hid-boost=0: suppresses d0 HID boost on desktop while d1 still boosts.
    setup(0);
    r = runIdleWithClick(true, 10, 4);
    CHECK(r[0] == 768000 && r[3] == 1u && r[1] == 768000 && r[2] == 2803200);

    // 8. Thermal cap strictly clamps d0 HID boost when d0 die is hot (98 C -> 73% = 1471.68 MHz -> 1382.4 MHz).
    setup();
    native_thermal_now[0] = 98000;
    r = runIdleWithClick(true, 10, 4);
    CHECK(r[0] == 768000 && r[3] == 1u && r[1] == 1382400);

    gHostGpuRenderActive.store(true, std::memory_order_relaxed);
    gHostPrimeRole.store(3u, std::memory_order_relaxed);
    sheng_gpu_busy_pm = 450u;
    cleanup();
    return 0;
}

static int gameKneePolicyTest() {
    // SM8550-representative LUTs for d0, d1, d2, and L3 (L * 19.2 MHz).
    const unsigned d0L[] = {16, 40, 64, 70, 80, 105};                   // 307.2, 768, 1228.8, 1344, 1536, 2016 MHz
    const unsigned d1L[] = {26, 86, 93, 100, 107, 114, 121, 146};       // 499.2, 1651.2, 1785.6, 1920, 2054.4, 2188.8, 2323.2, 2803.2 MHz
    const unsigned d2L[] = {44, 100, 109, 121, 131, 154};               // 844.8, 1920, 2092.8, 2323.2, 2515.2, 2956.8 MHz
    const unsigned l3L[] = {20, 60, 76, 80, 86, 89};                    // 384, 1152, 1459.2, 1536, 1651.2, 1708.8 MHz
    auto setup = [&](int gameKneeArg = -1, int32_t tempMc = 75000, int antiLmhArg = -1) {
        cleanup();
        initWindows();
        for (unsigned i = 0; i < 6; ++i) gWindows[0][0x100 / 4 + i] = lutRow(d0L[i]);
        gWindows[0][0x100 / 4 + 6] = lutRow(d0L[5]);
        gWindows[0][0x20 / 4] = 105;
        for (unsigned i = 0; i < 8; ++i) gWindows[1][0x100 / 4 + i] = lutRow(d1L[i]);
        gWindows[1][0x100 / 4 + 8] = lutRow(d1L[7]);
        gWindows[1][0x20 / 4] = 146;
        for (unsigned i = 0; i < 6; ++i) gWindows[2][0x100 / 4 + i] = lutRow(d2L[i]);
        gWindows[2][0x100 / 4 + 6] = lutRow(166, 1);                    // 3187.2 MHz turbo
        gWindows[2][0x100 / 4 + 7] = lutRow(166);
        gWindows[2][0x20 / 4] = 154;
        for (unsigned i = 0; i < 6; ++i) gWindows[3][0x100 / 4 + i] = lutRow(l3L[i]);
        gWindows[3][0x100 / 4 + 6] = lutRow(l3L[5]);
        gWindows[3][0x20 / 4] = 89;
        std::memset((void *)native_thermal_info, 0, sizeof native_thermal_info);
        std::memset((void *)native_thermal_over, 0, sizeof native_thermal_over);
        std::memset((void *)native_thermal_lmh, 0, sizeof native_thermal_lmh);
        std::memset((void *)native_hid_input_events, 0, sizeof native_hid_input_events);
        std::memset((void *)native_keyboard_hid_stats, 0, sizeof native_keyboard_hid_stats);
        native_thermal_info[0] = 2;
        native_thermal_info[1] = 1;
        for (unsigned g = 0; g < 8; ++g) native_thermal_now[g] = tempMc;
        gThermalPressureLevel = 0;
        gThermalMemMc = kThermalNone;
        gAdrenoSubmitExtra = 0;
        gIncrementSubmitOnSleep = true;
        gGameKneeBootArg = gameKneeArg;
        gAntiLmhBootArg = antiLmhArg;
        gHostGpuRenderActive.store(true, std::memory_order_relaxed);
        gHostPrimeRole.store(3u, std::memory_order_relaxed);
        sheng_gpu_busy_pm = 880u;
        configure(4, 0, 0, 1, 0, 0, 0, 0);
        sheng_cpufreq_probe();
    };
    auto runN = [&](std::array<uint32_t, 8> busy, unsigned n, bool withHidClicks = false) {
        gBusySchedule.assign(n, busy);
        gSleepCalls = 0;
        gSleepGated = false;
        gOnSleepStep = withHidClicks ? std::function<void(size_t)>([](size_t) {
            native_keyboard_hid_stats[1] = native_keyboard_hid_stats[1] + 1;
        }) : nullptr;
        try { governorThread(nullptr, 0); } catch (const StopSampler &) {}
        gOnSleepStep = nullptr;
        return snapshot();
    };

    // 1. Truly GPU-bound AAA (gpu_busy_pm=880, P-cores NOT saturated: d1/d2=650 < 750/780, cool 75 C,
    //    even with continuous gaming HID input & cpufreq-boost=1): engages knee -> d2=2515.2, d1=2054.4, L3=1651.2 MHz.
    setup(-1, 75000);
    std::string text = runN({500, 500, 500, 650, 650, 650, 650, 650}, 10, true);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 2515200);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2054400);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 1651200);

    // 2. Warm/hot truly GPU-bound AAA (92 C on d1/d2, P-cores NOT saturated: d1/d2=650):
    //    holds raised floors d2=2323.2 MHz, d1=1920.0 MHz, L3=1536.0 MHz (never crushed to 1843 / 1152 MHz!).
    setup(-1, 92000);
    text = runN({500, 500, 500, 650, 650, 650, 650, 650}, 10, false);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 2323200);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 1920000);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 1536000);

    // 3a. Cool crowd-scene MT P-core saturation (80 C < 86 C, gpu_busy_pm=700, all 8 cores saturated at 950 pm):
    //     bypasses game_knee, anti-LMh stays OFF (< 86 C), AND auto-releases gold_shed (0xBF -> 0xFF = all 8 cores!),
    //     keeping d2=2956.8 MHz, L3=1708.8 MHz, d0 >= 1344 MHz; holds 0xFF when 4 Gold cores spread to 710 pm each!
    setup(-1, 80000);
    sheng_gpu_busy_pm = 700u;
    gWindows[2][0x20 / 4] = 135; // clipped d2 to prove d0 stays >= 1344 MHz even under d2 clip!
    gBusySchedule.clear();
    for (int i = 0; i < 12; ++i) gBusySchedule.push_back({950, 950, 950, 950, 950, 950, 950, 950});
    for (int i = 0; i < 15; ++i) gBusySchedule.push_back({950, 950, 950, 710, 710, 710, 710, 950});
    gSleepCalls = 0;
    gSleepGated = false;
    try { governorThread(nullptr, 0); } catch (const StopSampler &) {}
    text = snapshot();
    CHECK(lineFor(text, "version=").find("gold_shed=0 rec_mask=0xff") != std::string::npos);
    CHECK(gLastRecCoreMask.load() == SHENG_CPU_MASK_ALL);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 2956800);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 1708800);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") >= 1344000);

    // 3b. Wave 1 P3-2: VDD_APC1 smooth anti-LMh soft cap decoupled from gameKneeActive!
    //     Even when CPU is 100% saturated (d1/d2=950, gameKneeActive=0) and gold_shed=0 (0xFF),
    //     hot AAA rendering (gpu_busy_pm=700) smoothly caps d2/d1 across 86/90/94 C steps:
    //       88 C -> d2=2515.2, d1=2188.8; 92 C -> d2=2323.2, d1=2054.4; 94 C -> d2=2092.8, d1=1920.0 MHz.
    setup(-1, 88000);
    sheng_gpu_busy_pm = 700u;
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 12, true);
    CHECK(lineFor(text, "version=").find("gold_shed=0 rec_mask=0xff") != std::string::npos);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 0);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 2515200);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2188800);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 1708800);

    setup(-1, 92000);
    sheng_gpu_busy_pm = 700u;
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 12, true);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 2323200);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2054400);

    setup(-1, 94000);
    sheng_gpu_busy_pm = 700u;
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 12, true);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 2092800);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 1920000);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") >= 1344000);

    // 3c. Rollback boot-arg cpufreq-anti-lmh=0 restores uncapped 2956.8 MHz d2 even at 94 C + gpu_busy_pm=700.
    setup(-1, 94000, 0);
    sheng_gpu_busy_pm = 700u;
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 12, false);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 2956800);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2188800);

    // 3d. Pure CPU non-gaming workload (!active_gpu_render) at 94 C: anti-LMh stays OFF -> full 3187.2 MHz turbo & 2803.2 MHz Gold!
    setup(-1, 94000);
    gHostGpuRenderActive.store(false, std::memory_order_relaxed);
    gHostPrimeRole.store(2u, std::memory_order_relaxed);
    sheng_gpu_busy_pm = 800u;
    gIncrementSubmitOnSleep = false;
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 10, false);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 1);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 3187200);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2803200);

    // 4. Desktop burst & HID_FULL non-regression (!active_gpu_render, low GPU busy):
    //    d2 reaches 3187.2 MHz turbo (single-Gold), d1=2803.2 MHz, L3=1708.8 MHz, d0 HID=1536 MHz.
    setup(-1, 70000);
    gHostGpuRenderActive.store(false, std::memory_order_relaxed);
    gHostPrimeRole.store(2u, std::memory_order_relaxed);
    sheng_gpu_busy_pm = 80u;
    gIncrementSubmitOnSleep = false;
    text = runN({100, 100, 100, 100, 100, 100, 100, 950}, 10, true);
    CHECK(field(lineFor(text, "d2 "), "boost_active") == 1);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 3187200);
    CHECK(field(lineFor(text, "d1 "), "vote_khz") == 2803200);
    CHECK(field(lineFor(text, "d0 "), "vote_khz") == 1536000);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 1708800);

    // 5. 1T CPU-bound 3D game non-regression (MC120: has_gpu_render=true, gpu_busy_pm=350 < 500, even at 94 C):
    //    game knee & anti-LMh stay OFF AND gold_shed STILL parks cpu6 (0xBF), d2=2956.8 MHz, L3=1708.8 MHz.
    setup(-1, 94000);
    sheng_gpu_busy_pm = 350u;
    text = runN({950, 950, 950, 950, 950, 950, 950, 950}, 12, false);
    CHECK(lineFor(text, "version=").find("gold_shed=1 rec_mask=0xbf") != std::string::npos);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 2956800);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 1708800);

    // 6. Boot-arg rollback cpufreq-game-knee=0 even under truly GPU-bound (gpu_busy_pm=900, d1/d2=650, cool 75 C):
    //    game knee stays OFF -> d2 holds full 2956.8 MHz (with HID boost) and L3 stays 1708.8 MHz.
    setup(0, 75000);
    sheng_gpu_busy_pm = 900u;
    text = runN({500, 500, 500, 650, 650, 650, 650, 650}, 12, true);
    CHECK(field(lineFor(text, "d2 "), "vote_khz") == 2956800);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 1708800);

    gHostGpuRenderActive.store(true, std::memory_order_relaxed);
    gHostPrimeRole.store(3u, std::memory_order_relaxed);
    sheng_gpu_busy_pm = 450u;
    gIncrementSubmitOnSleep = false;
    cleanup();
    return 0;
}

static int brightIdleL3Test() {
    auto setup = [&](int idleL3Arg) {
        cleanup();
        initSm8550Windows();
        gIdleL3SaveBootArg = idleL3Arg;
        configure(4, 0, 0, 1, 95, 88);
        sheng_power_mode = SHENG_PM_AUTO;
        native_legacy_panel_off = 0;
        sheng_thermal_pressure_level = 0;
        gHostGpuRenderActive.store(false, std::memory_order_relaxed);
        gHostPrimeRole.store(2u, std::memory_order_relaxed);
        sheng_gpu_busy_pm = 0u;
        gIncrementSubmitOnSleep = false;
        sheng_cpufreq_probe();
    };
    auto runN = [&](const std::array<uint32_t, 8> &busy, size_t n) -> std::string {
        gBusySchedule.assign(n, busy);
        gSleepCalls = 0;
        try { governorThread(nullptr, 0); CHECK(false); }
        catch (const StopSampler &) {}
        return snapshot();
    };

    // 1. Static bright desktop (PM_AUTO, !boost, !framing, !hasGpuRender, gpu_busy=0, cpu<=10%):
    //    After >= 200 ms quiet + 64 ms down-hold (~18 x 16 ms windows), L3 drops from 1708.8 MHz to 300 MHz!
    setup(-1);
    std::string text = runN({50, 50, 50, 50, 50, 50, 50, 50}, 24);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 300000);

    // 2. Touch/HID boost snaps L3 immediately back to max (1708.8 MHz) on the very next window.
    gBusySchedule.assign(2, {50, 50, 50, 50, 50, 50, 50, 50});
    gSleepCalls = 0;
    uint32_t afterTouchL3 = 0;
    gOnSleepStep = [&](size_t step) {
        if (step == 0) native_hid_input_events[6] = native_hid_input_events[6] + 1;
        else if (step == 1) afterTouchL3 = gL3.votedKHz;
    };
    try { governorThread(nullptr, 0); CHECK(false); }
    catch (const StopSampler &) {}
    gOnSleepStep = nullptr;
    CHECK(afterTouchL3 == 1708800);

    // 3. Light single-core background load (20% on 1 core, sum=410 < 600, gpu_busy=0) settles at intermediate step (>300 MHz, <1708.8 MHz).
    setup(-1);
    text = runN({200, 30, 30, 30, 30, 30, 30, 30}, 24);
    const uint32_t midL3 = field(lineFor(text, "l3 "), "vote_khz");
    CHECK(midL3 > 300000 && midL3 < 1708800);

    // 4. Active GPU render (gaming) holds full 1708.8 MHz even if CPU happens to be quiet.
    setup(-1);
    gHostGpuRenderActive.store(true, std::memory_order_relaxed);
    text = runN({50, 50, 50, 50, 50, 50, 50, 50}, 24);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 1708800);

    // 5. High Power mode holds full 1708.8 MHz even when completely idle.
    setup(-1);
    sheng_power_mode = SHENG_PM_HIGH_POWER;
    text = runN({50, 50, 50, 50, 50, 50, 50, 50}, 24);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 1708800);

    // 6. Rollback boot-arg cpufreq-idle-l3-save=0 holds full 1708.8 MHz even on quiet bright desktop.
    setup(0);
    text = runN({50, 50, 50, 50, 50, 50, 50, 50}, 24);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 1708800);


    // 7. Periodic single-window peripheral SPI burst on cpu3 (350 pm, sum=490 < 600) every 8 windows:
    //    does NOT reset quiet_ns and NEVER jumps L3 back to 1708.8 MHz.
    setup(-1);
    gBusySchedule.clear();
    for (unsigned step = 0; step < 36; ++step) {
        if (step % 8 == 5) gBusySchedule.push_back({20, 20, 20, 350, 20, 20, 20, 20});
        else gBusySchedule.push_back({30, 30, 30, 30, 30, 30, 30, 30});
    }
    gSleepCalls = 0;
    uint32_t peakL3AfterQuiet = 0;
    gOnSleepStep = [&](size_t step) {
        if (step >= 20 && gL3.votedKHz > peakL3AfterQuiet) peakL3AfterQuiet = gL3.votedKHz;
    };
    try { governorThread(nullptr, 0); CHECK(false); }
    catch (const StopSampler &) {}
    gOnSleepStep = nullptr;
    CHECK(peakL3AfterQuiet > 0 && peakL3AfterQuiet < 1708800);
    CHECK(field(lineFor(snapshot(), "l3 "), "vote_khz") == 300000);

    // 8. Two consecutive 350 pm windows immediately reset quiet_ns and snap L3 back to 1708.8 MHz.
    gBusySchedule = {
        {20, 20, 20, 350, 20, 20, 20, 20},
        {20, 20, 20, 350, 20, 20, 20, 20},
    };
    gSleepCalls = 0;
    try { governorThread(nullptr, 0); CHECK(false); }
    catch (const StopSampler &) {}
    CHECK(field(lineFor(snapshot(), "l3 "), "vote_khz") == 1708800);

    // 9. Multi-core load (sum_busy_pm >= 600, e.g. 8x200=1600) or single-core >= 500 pm breaks out immediately.
    setup(-1);
    text = runN({200, 200, 200, 200, 200, 200, 200, 200}, 24);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 1708800);
    setup(-1);
    text = runN({50, 50, 50, 50, 50, 50, 50, 50}, 24);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 300000);
    text = runN({10, 10, 10, 500, 10, 10, 10, 10}, 1);
    CHECK(field(lineFor(text, "l3 "), "vote_khz") == 1708800);
    gHostGpuRenderActive.store(true, std::memory_order_relaxed);
    gHostPrimeRole.store(3u, std::memory_order_relaxed);
    sheng_gpu_busy_pm = 450u;
    cleanup();
    return 0;
}

static int panelOffParkTest() {
    // Pure helper checks: 1.0 s debounce, modes 0/1/2, instant wake/sleep/unready restore.
    CHECK(sheng_cpufreq_panel_off_rec_mask(0, 1, 2000000000ull, 0, 1) == 0xffu);
    CHECK(sheng_cpufreq_panel_off_rec_mask(1, 0, 2000000000ull, 0, 1) == 0xffu);
    CHECK(sheng_cpufreq_panel_off_rec_mask(1, 1, 999999999ull, 0, 1) == 0xffu);
    CHECK(sheng_cpufreq_panel_off_rec_mask(1, 1, 1000000000ull, 0, 1) == 0x07u);
    CHECK(sheng_cpufreq_panel_off_rec_mask(2, 1, 1000000000ull, 0, 1) == 0x01u);
    CHECK(sheng_cpufreq_panel_off_rec_mask(2, 1, 2000000000ull, 1, 1) == 0xffu);
    CHECK(sheng_cpufreq_panel_off_rec_mask(2, 1, 2000000000ull, 0, 0) == 0xffu);

    auto setup = [&](int parkArg) {
        cleanup();
        initSm8550Windows();
        gPanelOffParkBootArg = parkArg;
        configure(4, 0, 0, 1, 95, 88);
        sheng_power_mode = SHENG_PM_AUTO;
        native_legacy_panel_off = 1;
        native_external_display_active = 0;
        sheng_thermal_pressure_level = 0;
        sheng_system_sleeping = 0;
        gHostGpuRenderActive.store(false, std::memory_order_relaxed);
        gHostPrimeRole.store(2u, std::memory_order_relaxed);
        sheng_gpu_busy_pm = 0u;
        gIncrementSubmitOnSleep = false;
        sheng_cpufreq_probe();
    };

    // 1. Default boot (park=1): 4 x 200 ms = 800 ms stays unparked; 5th window (1000 ms) parks in strict order:
    //    spi:1 -> rec:0x7 -> psci:0xf8.
    //    Runtime switch 1 -> 2 narrows: rec:0x1 -> psci:0xfe.
    //    Runtime switch 2 -> 1 widens: psci:0xf8 -> rec:0x7 (PSCI cleared before returning CPU 1-2 to scheduler!).
    //    Wake (panel_off=0) unparks in 0 ms: psci:0x0 -> rec:0xff -> spi:0.
    setup(-1);
    CHECK(sheng_cpufreq_panel_off_park_control(0, 0) == 1);
    CHECK(sheng_cpufreq_panel_off_park_control(1, 3) == -2);
    CHECK(sheng_cpufreq_panel_off_park_control(1, -1) == -2);
    gBusySchedule.assign(10, {10, 10, 10, 10, 10, 10, 10, 10});
    gSleepCalls = 0;
    size_t eventsBeforePark = 0;
    std::vector<std::string> evPark1, evNarrow2, evWiden1, evWake;
    gOnSleepStep = [&](size_t step) {
        if (step == 4) {
            // After 4 x 200 ms = 800 ms (< 1000 ms), must still be unparked.
            eventsBeforePark = gParkEvents.size();
        } else if (step == 6) {
            evPark1 = gParkEvents;
            gParkEvents.clear();
            CHECK(sheng_cpufreq_panel_off_park_control(1, 2) == 0);
        } else if (step == 7) {
            evNarrow2 = gParkEvents;
            gParkEvents.clear();
            CHECK(sheng_cpufreq_panel_off_park_control(1, 1) == 0);
        } else if (step == 8) {
            evWiden1 = gParkEvents;
            gParkEvents.clear();
            native_legacy_panel_off = 0;
        }
    };
    try { governorThread(nullptr, 0); CHECK(false); }
    catch (const StopSampler &) {}
    gOnSleepStep = nullptr;
    evWake = gParkEvents;
    CHECK(eventsBeforePark == 0u);
    CHECK(evPark1 == (std::vector<std::string>{"spi:1", "rec:0x7", "psci:0xf8"}));
    CHECK(evNarrow2 == (std::vector<std::string>{"rec:0x1", "psci:0xfe"}));
    CHECK(evWiden1 == (std::vector<std::string>{"psci:0xf8", "rec:0x7"}));
    CHECK(evWake == (std::vector<std::string>{"psci:0x0", "rec:0xff", "spi:0"}));
    CHECK(!gRecCoreSawLockHeld.load() && !gPsciParkedSawLockHeld.load() && !gSpiParkSawLockHeld.load());
    CHECK(lineFor(snapshot(), "version=").find("rec_mask=0xff panel_park=1") != std::string::npos);

    // 2. System sleep while parked: quiesceForSleep() clears PSCI & restores rec_mask=0xff but skips spi:0;
    //    post-sleep awake tick restores spi:0 once panel_off=0.
    setup(2);
    gBusySchedule.assign(9, {10, 10, 10, 10, 10, 10, 10, 10});
    gSleepCalls = 0;
    std::vector<std::string> evSleepQuiesce, evPostSleepWake;
    gOnSleepStep = [&](size_t step) {
        if (step == 6) {
            CHECK(gParkEvents == (std::vector<std::string>{"spi:1", "rec:0x1", "psci:0xfe"}));
            gParkEvents.clear();
            sheng_system_sleeping = 1;
        } else if (step == 7) {
            evSleepQuiesce = gParkEvents;
            gParkEvents.clear();
            sheng_system_sleeping = 0;
            native_legacy_panel_off = 0;
        }
    };
    try { governorThread(nullptr, 0); CHECK(false); }
    catch (const StopSampler &) {}
    gOnSleepStep = nullptr;
    evPostSleepWake = gParkEvents;
    CHECK(evSleepQuiesce == (std::vector<std::string>{"psci:0x0", "rec:0xff"}));
    CHECK(evPostSleepWake == (std::vector<std::string>{"spi:0"}));

    // 3. Boot-arg rollback cpufreq-panel-off-park=0 never parks cores or SPIs.
    setup(0);
    gBusySchedule.assign(8, {10, 10, 10, 10, 10, 10, 10, 10});
    gSleepCalls = 0;
    try { governorThread(nullptr, 0); CHECK(false); }
    catch (const StopSampler &) {}
    CHECK(gParkEvents.empty());
    CHECK(lineFor(snapshot(), "version=").find("rec_mask=0xff panel_park=0") != std::string::npos);

    // 4. Clamshell mode (internal panel off, external DP display active):
    //    must report panel_off=0, never park big/prime cores (rec_mask=0xff), keep DDR BCM unclamped,
    //    and once external display sleeps/unplugs (native_external_display_active=0), park normally.
    setup(-1);
    native_legacy_panel_off = 1;
    native_external_display_active = 1;
    gBusySchedule.assign(14, {10, 10, 10, 10, 10, 10, 10, 10});
    gSleepCalls = 0;
    size_t clamshellEvents = 0;
    std::string clamshellSnap;
    gOnSleepStep = [&](size_t step) {
        if (step == 6) {
            clamshellEvents = gParkEvents.size();
            clamshellSnap = snapshot();
            native_external_display_active = 0;
        }
    };
    try { governorThread(nullptr, 0); CHECK(false); }
    catch (const StopSampler &) {}
    gOnSleepStep = nullptr;
    CHECK(clamshellEvents == 0u);
    CHECK(lineFor(clamshellSnap, "version=").find("panel_off=0") != std::string::npos);
    CHECK(lineFor(clamshellSnap, "version=").find("rec_mask=0xff") != std::string::npos);
    CHECK(gParkEvents == (std::vector<std::string>{"spi:1", "rec:0x7", "psci:0xf8"}));
    native_external_display_active = 0;

    gHostGpuRenderActive.store(true, std::memory_order_relaxed);
    gHostPrimeRole.store(3u, std::memory_order_relaxed);
    sheng_gpu_busy_pm = 450u;
    cleanup();
    return 0;
}

static int brightSavePolicyTest() {
    // 1. Pure-C Wave B1 helpers: bright_quiet hold, E-floor drop, P-domain quiet_floor unlock, DDR debounce.
    uint64_t qNs = 0;
    uint8_t bursts = 0;
    // Requires >= 200 ms quiet before entering bright_quiet.
    for (unsigned i = 0; i < 12; ++i) {
        CHECK(sheng_cpufreq_bright_quiet_step(&qNs, &bursts, 16000000ull, 1u, 0u, SHENG_CPUFREQ_PM_AUTO, 0, 0, 0, 0u, 40u, 120u) == 0);
    }
    CHECK(sheng_cpufreq_bright_quiet_step(&qNs, &bursts, 16000000ull, 1u, 0u, SHENG_CPUFREQ_PM_AUTO, 0, 0, 0, 0u, 40u, 120u) == 1);
    CHECK(sheng_cpufreq_effective_e_floor_khz_ex(768000u, 0u, 1u, 1u, 1) == 0u);
    CHECK(sheng_cpufreq_effective_e_floor_khz_ex(768000u, 0u, 1u, 0u, 1) == 768000u);
    // Single peripheral burst (300 pm) tolerated without dropping out of bright_quiet; 2nd resets.
    CHECK(sheng_cpufreq_bright_quiet_step(&qNs, &bursts, 16000000ull, 1u, 0u, SHENG_CPUFREQ_PM_AUTO, 0, 0, 0, 0u, 300u, 350u) == 1);
    CHECK(sheng_cpufreq_bright_quiet_step(&qNs, &bursts, 16000000ull, 1u, 0u, SHENG_CPUFREQ_PM_AUTO, 0, 0, 0, 0u, 300u, 350u) == 0);
    CHECK(qNs == 0ull);
    // HID boost or active GPU render immediately resets bright_quiet.
    qNs = 200000000ull; bursts = 0;
    CHECK(sheng_cpufreq_bright_quiet_step(&qNs, &bursts, 16000000ull, 1u, 0u, SHENG_CPUFREQ_PM_AUTO, 1, 0, 0, 0u, 10u, 20u) == 0);
    qNs = 200000000ull; bursts = 0;
    CHECK(sheng_cpufreq_bright_quiet_step(&qNs, &bursts, 16000000ull, 1u, 0u, SHENG_CPUFREQ_PM_AUTO, 0, 0, 1, 0u, 10u, 20u) == 0);

    // 2. P-domain 50% quiet_floor suppressed on light bright desktop (busy < 150 pm), kept during load/framing/boost.
    CHECK(sheng_cpufreq_use_p_quiet_floor(1u, 1u, 0, 0, 0, 45ull, 32000000ull) == 0);
    CHECK(sheng_cpufreq_use_p_quiet_floor(1u, 0u, 0, 0, 0, 45ull, 32000000ull) == 1);
    CHECK(sheng_cpufreq_use_p_quiet_floor(1u, 1u, 1, 0, 0, 45ull, 32000000ull) == 1);
    CHECK(sheng_cpufreq_use_p_quiet_floor(1u, 1u, 0, 1, 0, 45ull, 32000000ull) == 1);
    CHECK(sheng_cpufreq_use_p_quiet_floor(1u, 1u, 0, 0, 1, 45ull, 32000000ull) == 1);
    CHECK(sheng_cpufreq_use_p_quiet_floor(1u, 1u, 0, 0, 0, 150ull, 32000000ull) == 1);

    // 3. DDR mem_bcm desktop debounce: single 16 ms spike caps at tier=1 with 240 ms hold; 2nd consecutive enters tier=2;
    //    gaming/framing keeps instant tier=2 + 960 ms hold.
    uint8_t hi = 0; uint64_t holdNs = 0;
    CHECK(sheng_mem_bcm_want_tier_ex(&hi, 1u, 0, 0, 750ull, 10ull, 800u, &holdNs) == 1u && holdNs == 240000000ull);
    CHECK(sheng_mem_bcm_want_tier_ex(&hi, 1u, 0, 0, 750ull, 10ull, 800u, &holdNs) == 2u && holdNs == 240000000ull);
    CHECK(sheng_mem_bcm_want_tier_ex(&hi, 1u, 0, 0, 40ull, 10ull, 80u, &holdNs) == 0u && hi == 0u);
    // Gaming / framing: immediate tier=2 + 960 ms hold.
    CHECK(sheng_mem_bcm_want_tier_ex(&hi, 1u, 1, 0, 40ull, 10ull, 80u, &holdNs) == 2u && holdNs == 960000000ull);
    CHECK(sheng_mem_bcm_want_tier_ex(&hi, 1u, 0, 1, 750ull, 10ull, 800u, &holdNs) == 2u && holdNs == 960000000ull);
    // Rollback bright_save=0: immediate tier=2 + 960 ms hold.
    hi = 0;
    CHECK(sheng_mem_bcm_want_tier_ex(&hi, 0u, 0, 0, 750ull, 10ull, 800u, &holdNs) == 2u && holdNs == 960000000ull);

    // 4. Runtime control API bounds check.
    gMode = 4;
    CHECK(sheng_cpufreq_bright_save_control(1, 0) == 0 && sheng_cpufreq_bright_save_control(0, 0) == 0);
    CHECK(sheng_cpufreq_bright_save_control(1, 1) == 0 && sheng_cpufreq_bright_save_control(0, 0) == 1);
    CHECK(sheng_cpufreq_bright_save_control(1, 2) == -2 && sheng_cpufreq_bright_save_control(1, -1) == -2);
    gMode = 0;
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const std::string scenario(argv[1]);
    int result = 1;
    if (scenario == "disabled") result = disabledTest();
    else if (scenario == "lock-failure") result = lockFailureTest();
    else if (scenario == "mode1") result = mode1Test();
    else if (scenario == "mode2") result = mode2Test();
    else if (scenario == "mode3") result = mode3Test();
    else if (scenario == "no-thread") result = noThreadTest();
    else if (scenario == "mode4") result = mode4Test();
    else if (scenario == "lut-full-preserved") result = fullLutPreservedTest();
    else if (scenario == "boost-default-off") result = boostDefaultOffTest();
    else if (scenario == "boost-thermal-gate") result = boostThermalGateTest();
    else if (scenario == "mem-bcm-completion") result = memBcmCompletionTest();
    else if (scenario == "power-policy-lpm") result = powerPolicyLpmTest();
    else if (scenario == "panel-off-policy") result = panelOffPolicyTest();
    else if (scenario == "thermal-derating") result = thermalDeratingTest();
    else if (scenario == "sleep-quiesce") result = sleepQuiesceTest();
    else if (scenario == "ack-thermal-policy") result = ackThermalPolicyTest();
    else if (scenario == "e-headroom-policy") result = eHeadroomPolicyTest();
    else if (scenario == "gold-shed-policy") result = goldShedPolicyTest();
    else if (scenario == "desktop-framing-no-choke") result = desktopFramingNoChokeTest();
    else if (scenario == "d0-hid-boost") result = d0HidBoostTest();
    else if (scenario == "game-knee-policy") result = gameKneePolicyTest();
    else if (scenario == "bright-idle-l3") result = brightIdleL3Test();
    else if (scenario == "panel-off-park") result = panelOffParkTest();
    else if (scenario == "bright-save-policy") result = brightSavePolicyTest();
    else { std::fprintf(stderr, "unknown scenario: %s\n", argv[1]); return 2; }
    std::printf("PASS cpufreq snapshot %s: %u checks\n", scenario.c_str(), checks.load(std::memory_order_relaxed));
    return result;
}
