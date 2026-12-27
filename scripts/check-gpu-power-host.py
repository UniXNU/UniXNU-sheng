#!/usr/bin/env python3
"""Host test for the gated GPU power observation sequence (GpuPowerBoard.h) and GPU sleep/DCVS invariants.

Run without the cross-compiler on PATH. A model test; nothing here touches hardware.
"""
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'gpb'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-fsanitize=address,undefined',
                    '-I', str(PACKAGE), str(PACKAGE / 'GpuPowerBoardTests.c'), '-o', str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip())

    llcc_exe = Path(tmp) / 'gpu_llcc_host'
    subprocess.run(['clang++', '-std=gnu++2b', '-Wall', '-Wextra', '-Werror', '-O2', '-g', '-fsanitize=address,undefined',
                    '-I', str(PACKAGE), str(PACKAGE / 'tests' / 'gpu_llcc_host.cpp'), '-o', str(llcc_exe)], check=True)
    print(subprocess.run([str(llcc_exe)], check=True, capture_output=True, text=True).stdout.strip())

    ifpc_exe = Path(tmp) / 'gpu_ifpc_host'
    subprocess.run(['clang++', '-std=gnu++2b', '-Wall', '-Wextra', '-Werror', '-O2', '-g', '-fsanitize=address,undefined',
                    '-pthread', '-I', str(PACKAGE), str(PACKAGE / 'tests' / 'gpu_ifpc_host.cpp'), '-o', str(ifpc_exe)], check=True)
    print(subprocess.run([str(ifpc_exe)], check=True, capture_output=True, text=True).stdout.strip())

# Exercise the real production board OOB / drain / pause-resume / SFINAE code extracted from GpuPowerProbe.cpp.
probe = (PACKAGE / 'GpuPowerProbe.cpp').read_text()

def extract_block(src, signature):
    start = src.index(signature)
    opening = src.index('{', start)
    depth, end = 1, opening + 1
    while depth:
        depth += (src[end] == '{') - (src[end] == '}')
        end += 1
    return src[start:end]

def extract_fn(src, signature):
    return extract_block(src, signature)

with tempfile.TemporaryDirectory() as tmp:
    t = Path(tmp)
    prod_inc = '\n\n'.join([
        extract_block(probe, 'enum : uint8_t {') + ';',
        extract_block(probe, 'struct IfpcRuntime {') + ';',
        'static thread_call_t gIfpcDrainCall;\nIfpcRuntime gIfpc;',
        extract_fn(probe, 'bool ifpcFlag(uint8_t bit)'),
        extract_fn(probe, 'void ifpcSetFlag(uint8_t bit, bool on)'),
        extract_fn(probe, 'void gmuClearOobGpuSet()'),
        extract_fn(probe, 'bool gmuSetOobGpuSet()'),
        extract_fn(probe, 'int ifpcOobAcquire(void *, int *didSetOob)'),
        extract_fn(probe, 'void ifpcOobRelease(void *, int didSetOob)'),
        extract_fn(probe, 'bool boardOobAcquire(void *)'),
        extract_fn(probe, 'void boardOobRelease(void *)'),
        extract_fn(probe, 'template <typename T>\nauto installPreemptOobHooks('),
        extract_fn(probe, 'template <typename T>\nbool installPreemptOobHooks('),
        extract_fn(probe, 'static inline void rawReaderRelease()'),
        extract_fn(probe, 'static void ifpcDrainFinish('),
        extract_fn(probe, 'void ifpcDrainRawReadersAndReleaseOob()'),
        extract_fn(probe, 'void ifpcPauseForLoad()'),
        extract_fn(probe, 'void ifpcResumeFromLoad()'),
    ])
    (t / 'board_oob_prod.inc').write_text(prod_inc + '\n')
    oob_cpp = t / 'board_oob_host.cpp'
    oob_cpp.write_text(r'''#include <cassert>
#include <cstdint>
#include <cstdio>
#include <climits>
#include "GpuIfpc.h"

namespace {
struct IOLock { int depth = 0; };
using thread_call_param_t = void *;
using thread_call_t = void (*)(thread_call_param_t, thread_call_param_t);
enum { ShengGmuCore = 0 };
constexpr uint32_t kGmuReg(uint32_t d) { return d * 4u - 0x6a000u; }
constexpr uint32_t kG2hClr = kGmuReg(0x1f991u), kG2hInfo = kGmuReg(0x1f992u), kH2gSet = kGmuReg(0x1f994u);
volatile uint32_t native_gpu_ifpc[12];
struct MockGmu {
    int ackAtPoll = 0;     // <0 = never ACK (timeout); >=0 = ACK on poll index ackAtPoll
    int pollCount = 0;
    uint32_t gxStatus = 0u; // bit0|1 == 0 -> GX on
    uint32_t ahbStatus = 0u;
    uint32_t fenceCtrl = 0u;
    unsigned setReqs = 0, clrReqs = 0, ackClrs = 0, drainEnters = 0;
    int hwVotes = 0;
    bool canSleep = true;
} gMock;
struct MockIo {
    void *cookie = nullptr;
    int (*read32)(void *, unsigned, size_t, uint32_t *);
    int (*write32)(void *, unsigned, size_t, uint32_t);
};
struct MockDev { MockIo io; } gColdDevice;
int mockRead32(void *, unsigned, size_t off, uint32_t *out) {
    if (off == kG2hInfo) {
        const bool ack = (gMock.ackAtPoll >= 0 && gMock.pollCount >= gMock.ackAtPoll);
        ++gMock.pollCount;
        *out = ack ? SHENG_GMU_OOB_GPU_SET_ACK : 0u;
        return 0;
    }
    if (off == kGmuReg(SHENG_GMU_REG_GX_STATUS)) { *out = gMock.gxStatus; return 0; }
    if (off == kGmuReg(SHENG_GMU_REG_AHB_FENCE_STATUS)) { *out = gMock.ahbStatus; return 0; }
    if (off == kGmuReg(SHENG_GMU_REG_AO_AHB_FENCE_CTRL)) { *out = gMock.fenceCtrl; return 0; }
    *out = 0u;
    return 0;
}
int mockWrite32(void *, unsigned, size_t off, uint32_t val) {
    if (off == kH2gSet && (val & SHENG_GMU_OOB_GPU_SET_REQ)) {
        ++gMock.setReqs;
        ++gMock.hwVotes;
        gMock.pollCount = 0;
    } else if (off == kH2gSet && (val & SHENG_GMU_OOB_GPU_SET_CLR)) {
        ++gMock.clrReqs;
        --gMock.hwVotes;
    } else if (off == kG2hClr && (val & SHENG_GMU_OOB_GPU_SET_ACK)) {
        ++gMock.ackClrs;
    } else if (off == kGmuReg(SHENG_GMU_REG_AHB_FENCE_STATUS_CLR)) {
        gMock.ahbStatus &= ~val;
    } else if (off == kGmuReg(SHENG_GMU_REG_AO_AHB_FENCE_CTRL)) {
        gMock.fenceCtrl = val;
    }
    return 0;
}
int gmuRdAt(void *, uint32_t dword, uint32_t *out) { return mockRead32(nullptr, ShengGmuCore, kGmuReg(dword), out); }
void gmuWr(uint32_t dword, uint32_t v) { (void)mockWrite32(nullptr, ShengGmuCore, kGmuReg(dword), v); }
int rawRd(void *, uint32_t, uint32_t *v) { *v = 0u; return 0; }
int rawWr(void *, uint32_t, uint32_t) { return 0; }
void ifpcBarrier(void *) {}
void ifpcDelayUs(void *, uint32_t) {}
void IODelay(unsigned) {}
void IOLockLock(IOLock *l) { assert(l->depth == 0); ++l->depth; }
void IOLockUnlock(IOLock *l) { assert(l->depth == 1); --l->depth; }
bool ifpcCanSleep() { return gMock.canSleep; }
void ifpcKeepaliveClearIfIdle() {}
void thread_call_enter(thread_call_t) { ++gMock.drainEnters; }
const sheng_gpu_ifpc_ops kIfpcOps = {rawRd, rawWr, gmuRdAt, ifpcBarrier, ifpcDelayUs};
#include "board_oob_prod.inc"
struct PreemptIo6 { void *cookie; int (*write32)(void *, uint32_t, uint32_t); };
struct PreemptIo9 {
    void *cookie; int (*write32)(void *, uint32_t, uint32_t);
    void *oob_cookie; bool (*oob_acquire)(void *); void (*oob_release)(void *);
};
} // namespace

int main() {
    gColdDevice.io = {nullptr, mockRead32, mockWrite32};
    IOLock lock{};
    gIfpcDrainCall = ifpcDrainFinish;
    auto reset = [&] {
        gMock = {};
        gIfpc = {};
        gIfpc.lock = &lock;
        ifpcSetFlag(kIfpcFlagWanted, true);
        ifpcSetFlag(kIfpcFlagEnabled, true);
        __atomic_store_n(&gIfpc.active, 1u, __ATOMIC_SEQ_CST);
    };

    // 1. Nested boardOobAcquire / boardOobRelease: 1 hw SET, 1 hw CLR, exact refcount balance.
    reset();
    assert(boardOobAcquire(nullptr) && gIfpc.board_oob_refs == 1u && gIfpc.board_oob_hw_held && gMock.hwVotes == 1);
    assert(boardOobAcquire(nullptr) && gIfpc.board_oob_refs == 2u && gMock.setReqs == 1u && gMock.hwVotes == 1);
    boardOobRelease(nullptr);
    assert(gIfpc.board_oob_refs == 1u && gIfpc.board_oob_hw_held && gMock.hwVotes == 1);
    boardOobRelease(nullptr);
    assert(gIfpc.board_oob_refs == 0u && !gIfpc.board_oob_hw_held && gMock.hwVotes == 0 && gMock.clrReqs == 1u);

    // 2. GMU ACKs GPU_SET but GX remains collapsed -> returns false, unwinds fresh vote, refs stay 0.
    reset();
    gMock.gxStatus = 0x3u;
    assert(!boardOobAcquire(nullptr));
    assert(gIfpc.board_oob_refs == 0u && !gIfpc.board_oob_hw_held && gMock.setReqs == 1u && gMock.clrReqs == 1u && gMock.hwVotes == 0);

    // 3. Borrowed drain_pending OOB with collapsed GX -> returns false, preserves borrowed vote (no CLR).
    reset();
    gMock.hwVotes = 1;
    __atomic_store_n(&gIfpc.drain_pending, 1u, __ATOMIC_SEQ_CST);
    gMock.gxStatus = 0x3u;
    assert(!boardOobAcquire(nullptr));
    assert(gIfpc.board_oob_refs == 0u && !gIfpc.board_oob_hw_held && gMock.setReqs == 0u && gMock.clrReqs == 0u && gMock.hwVotes == 1);

    // 4. Nested acquire when GX collapses mid-window -> fails without dropping outer holder vote.
    reset();
    assert(boardOobAcquire(nullptr) && gMock.hwVotes == 1);
    gMock.gxStatus = 0x3u;
    assert(!boardOobAcquire(nullptr));
    assert(gIfpc.board_oob_refs == 1u && gIfpc.board_oob_hw_held && gMock.hwVotes == 1);
    gMock.gxStatus = 0u;
    boardOobRelease(nullptr);
    assert(gIfpc.board_oob_refs == 0u && gMock.hwVotes == 0);

    // 5. Late ACK on final poll (index 100) succeeds; timeout reconciles with GPU_SET_CLR + extra ACK clear.
    reset();
    gMock.ackAtPoll = 100;
    assert(boardOobAcquire(nullptr) && gMock.hwVotes == 1);
    boardOobRelease(nullptr);
    assert(gMock.hwVotes == 0);
    reset();
    gMock.ackAtPoll = -1;
    assert(!boardOobAcquire(nullptr));
    assert(gMock.setReqs == 1u && gMock.clrReqs == 1u && gMock.hwVotes == 0 && gMock.ackClrs >= 3u);
    assert(gIfpc.board_oob_refs == 0u && !gIfpc.board_oob_hw_held);

    // 6. Pause / resume + raw_readers deferred drain -> ifpcDrainFinish releases OOB once last reader exits.
    reset();
    ifpcPauseForLoad();
    assert(ifpcFlag(kIfpcFlagPaused) && __atomic_load_n(&gIfpc.active, __ATOMIC_SEQ_CST) == 0u && gMock.hwVotes == 1);
    __atomic_store_n(&gIfpc.raw_readers, 1u, __ATOMIC_SEQ_CST);
    ifpcResumeFromLoad();
    assert(!ifpcFlag(kIfpcFlagPaused) && __atomic_load_n(&gIfpc.drain_pending, __ATOMIC_SEQ_CST) == 1u && gMock.hwVotes == 1);
    rawReaderRelease();
    assert(gMock.drainEnters == 1u);
    ifpcDrainFinish(nullptr, nullptr);
    assert(__atomic_load_n(&gIfpc.drain_pending, __ATOMIC_SEQ_CST) == 0u && gMock.hwVotes == 0);

    // 7. ifpcOobAcquire/ifpcOobRelease: fresh SET/CLR when idle, no duplicate SET when board_oob_hw_held or drain_pending.
    reset();
    int didSet = -1;
    assert(ifpcOobAcquire(nullptr, &didSet) == 0 && didSet == 1 && gMock.hwVotes == 1);
    ifpcOobRelease(nullptr, didSet);
    assert(gMock.hwVotes == 0);
    assert(boardOobAcquire(nullptr) && gMock.hwVotes == 1);
    didSet = -1;
    assert(ifpcOobAcquire(nullptr, &didSet) == 0 && didSet == 0 && gMock.hwVotes == 1);
    ifpcOobRelease(nullptr, didSet);
    assert(gMock.hwVotes == 1);
    boardOobRelease(nullptr);
    assert(gMock.hwVotes == 0);

    // 8. kIfpcFlagFailed and UINT32_MAX overflow reject cleanly; SFINAE distinguishes 6-field vs 9-field.
    reset();
    ifpcSetFlag(kIfpcFlagFailed, true);
    assert(!boardOobAcquire(nullptr) && gMock.setReqs == 0u);
    reset();
    gIfpc.board_oob_refs = UINT32_MAX;
    assert(!boardOobAcquire(nullptr) && gMock.setReqs == 0u);
    PreemptIo6 io6{};
    PreemptIo9 io9{};
    assert(!installPreemptOobHooks(io6, boardOobAcquire, boardOobRelease, 0));
    assert(installPreemptOobHooks(io9, boardOobAcquire, boardOobRelease, 0));
    assert(io9.oob_cookie == nullptr && io9.oob_acquire == boardOobAcquire && io9.oob_release == boardOobRelease);

    std::printf("PASS: GpuPowerProbe production board OOB / drain / late-ACK / live-GX / SFINAE host test\n");
    return 0;
}
''')
    oob_exe = t / 'board_oob_host'
    subprocess.run(['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    '-fsanitize=address,undefined', '-I', str(PACKAGE), '-I', str(t),
                    str(oob_cpp), '-o', str(oob_exe)], check=True)
    print(subprocess.run([str(oob_exe)], check=True, capture_output=True, text=True).stdout.strip())

# Verify GpuPowerProbe.cpp exports sleep quiesce, gates heartbeat MMIO during sleep, computes runtime DCVS config,
# and wires SM8550 GPU LLCC + DCVS CPUSS cap rollback + IFPC/GMU safety guards in __DATA_CONST,__const.
required = [
    'extern "C" void sheng_gpu_sleep_quiesce(void)',
    'gpuVote(1u)',
    'sheng_gpu_dcvs_effective_config_ex(&baseCfg, powerMode, panelOff, thermLevel, activeGpuRender)',
    'sheng_gpu_dcvs_set_display_wake_mode(&baseCfg, displayWakeMode)',
    'sheng_gpu_dcvs_set_cpuss_thermal_cap(&baseCfg, bootArg(kArgCpussCap, 0) != 0)',
    'static const char kArgCpussCap[] GP_RO_CONST = "gpu-dcvs-cpuss-cap";',
    'static const char kArgGpuLlcc[] GP_RO_CONST = "gpu-llcc";',
    '#include "GpuLlcc.h"',
    'volatile uint32_t native_gpu_llcc[SHENG_LLCC_TEL_COUNT];',
    'gpuConfigureLlcc(restarting);',
    'gpuHwInit(true);',
    'SHENG_GPU_DISPLAY_WAKE_DESKTOP',
    'gDcvsDisplayWake = cfg.display_wake;',
    'sheng_gpu_dcvs_poll_ms(',
    'sheng_power_read_mode()',
    'native_legacy_panel_off',
    'sheng_thermal_pressure_level',
    'extern volatile int32_t native_keyboard_hid_stats[6] __attribute__((weak_import));',
    'bool sheng_sched_has_active_gpu_render(void) __attribute__((weak_import));',
    'static const char kArgHidBoost[] GP_RO_CONST = "gpu-dcvs-hid-boost";',
    'native_hid_input_events[4] + native_hid_input_events[5]',
    'static_cast<uint32_t>(native_keyboard_hid_stats[1])',
    'volatile uint32_t sheng_gpu_busy_pm;',
    '__atomic_store_n(&sheng_gpu_busy_pm, 0u, __ATOMIC_RELAXED);',
    'unsigned preempt = 1; PE_parse_boot_argn("gpu-preempt", &preempt, sizeof preempt);',
    'sheng_gpu_ifpc_keepalive_acquire(',
    'sheng_gpu_ifpc_keepalive_release(',
    'sheng_gpu_ifpc_fenced_mmio(',
    'sheng_gpu_ifpc_evaluate_restart(',
    'SHENG_GPU_RESTART_ALLOW_SW_RESET',
    'NativeAdrenoGpuContextSetOobHooks',
    'boardOobAcquire',
    'boardOobRelease',
    'ifpcDrainRawReadersAndReleaseOob',
    'installPreemptOobHooks',
    'kIfpcFlagNoActivate',
    'kIfpcFlagFailed',
]
for needle in required:
    if needle not in probe:
        raise SystemExit(f'FAIL: GpuPowerProbe.cpp missing {needle!r}')
for forbidden in ('gmuWr(SHENG_GMU_REG_KEEPALIVE', '(void)gmuSetOobGpuSet()', 'restoreIfpc'):
    if forbidden in probe:
        raise SystemExit(f'FAIL: GpuPowerProbe.cpp must not contain unsafe IFPC pattern {forbidden!r}')

export = (PACKAGE / 'BootDiagExport.c').read_text()
for needle in ('extern volatile uint32_t native_gpu_llcc[16] __attribute__((weak_import));',
               'static const char f_llcc[] BL_DC_STR =',
               '[gpu llcc] en=%u gpu=%u htw=%u'):
    if needle not in export:
        raise SystemExit(f'FAIL: BootDiagExport.c missing {needle!r}')

watchdog = (PACKAGE / 'BootWatchdogPolicy.c').read_text()
if 'gop-timed-present=1' not in watchdog:
    raise SystemExit('FAIL: BootWatchdogPolicy.c missing gop-timed-present=1 in macOS PE_builtin_boot_args')

# Compile and execute PE_builtin_boot_args (macOS vs iPadOS) and the production gpu-preempt parse line.
builtin_decl = watchdog[watchdog.index('char PE_builtin_boot_args[]'):watchdog.index(';\n', watchdog.index('char PE_builtin_boot_args[]')) + 2]
preempt_line = next(line.strip() for line in probe.splitlines() if 'PE_parse_boot_argn("gpu-preempt"' in line)
with tempfile.TemporaryDirectory() as tmp:
    t = Path(tmp)
    c_src = t / 'boot_args_check.c'
    c_src.write_text(f'''#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
{builtin_decl}
static int mock_has_preempt = 0;
static unsigned mock_preempt_val = 0;
static int PE_parse_boot_argn(const char *k, void *out, int sz) {{
    assert(strcmp(k, "gpu-preempt") == 0 && sz == 4);
    if (!mock_has_preempt) return 0;
    memcpy(out, &mock_preempt_val, 4);
    return 1;
}}
int main(void) {{
    assert(sizeof(PE_builtin_boot_args) < 1024);
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    assert(strstr(PE_builtin_boot_args, " gop-timed-present=1") != NULL);
#else
    assert(strstr(PE_builtin_boot_args, "gop-timed-present") == NULL);
#endif
    bool gPreemptWanted = false;
    unsigned gPreemptMode = 0;
    /* Default (no boot-arg): mode 1 (foreground Ring 0 FIFO, background Ring 1). */
    mock_has_preempt = 0;
    {preempt_line}
    assert(gPreemptWanted && gPreemptMode == 1);
    /* Override gpu-preempt=2: legacy mode 2. */
    mock_has_preempt = 1; mock_preempt_val = 2;
    {preempt_line}
    assert(gPreemptWanted && gPreemptMode == 2);
    /* Override gpu-preempt=0: single-ring off. */
    mock_has_preempt = 1; mock_preempt_val = 0;
    {preempt_line}
    assert(!gPreemptWanted && gPreemptMode == 1);
    return 0;
}}
''')
    for os_flag in ('-DXNU_TARGET_OS_OSX=1', '-DXNU_TARGET_OS_OSX=0'):
        bin_path = t / ('boot_args_' + os_flag[-1])
        subprocess.run(['clang', '-std=c11', os_flag, '-Wall', '-Wextra', '-Werror', '-O1',
                        '-fsanitize=address,undefined', str(c_src), '-o', str(bin_path)], check=True)
        subprocess.run([str(bin_path)], check=True)

hb_start = probe.index('void heartbeat() {')
hb_mmio = probe.index('gColdDevice.io.read32', hb_start)
hb_sleep = probe.index('sheng_system_sleeping', hb_start)
if not (hb_start < hb_sleep < hb_mmio):
    raise SystemExit('FAIL: heartbeat() must gate on sheng_system_sleeping before any GMU/GPU MMIO')

rst_start = probe.index('IOReturn gpuRestart(')
rst_eval = probe.index('sheng_gpu_ifpc_evaluate_restart(', rst_start)
rst_gate_expr = probe[rst_start:rst_eval]
for needle in ('ifpcFlag(kIfpcFlagWanted)', 'ifpcFlag(kIfpcFlagEnabled)',
               'gVoteInputs.enable_ifpc != 0u', 'gVoteInputs.enable_acd != 0u'):
    if needle not in rst_gate_expr:
        raise SystemExit(f'FAIL: gpuRestart() liveGmuBlocksSwReset missing {needle!r}')
if 'gGpuHfiReady' in rst_gate_expr:
    raise SystemExit('FAIL: gpuRestart() must not unconditionally block RBBM_SW_RESET_CMD on gGpuHfiReady when gpu-ifpc=0 gpu-acd=0')

print('PASS: GpuPowerProbe sleep quiesce, heartbeat MMIO gating, GPU LLCC, gpu-preempt=1, gop-timed-present=1, and runtime DCVS wiring')

