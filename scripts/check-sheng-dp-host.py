#!/usr/bin/env python3
"""Host ASan/UBSan and wiring checks for ShengDp (USB-C DisplayPort Alt-Mode)."""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

with tempfile.TemporaryDirectory(prefix='sheng-dp-host-') as tmp:
    tmp_path = Path(tmp)
    for compiler, extra_flags, name in (
        ('cc', ['-std=c11'], 'sheng-dp-core-c'),
        ('c++', ['-x', 'c++', '-std=c++17'], 'sheng-dp-core-cxx'),
    ):
        exe = tmp_path / name
        build = subprocess.run(
            [compiler, *extra_flags, '-Wall', '-Wextra', '-Werror', '-O1', '-g',
             '-fsanitize=address,undefined', str(PACKAGE / 'tests/sheng_dp_core_host.c'),
             '-o', str(exe)],
            capture_output=True, text=True)
        if build.returncode != 0:
            sys.stderr.write(build.stderr)
            raise SystemExit(f'FAIL: sheng dp host tests ({compiler} build)')
        res = subprocess.run([str(exe)], capture_output=True, text=True)
        sys.stderr.write(res.stderr)
        if res.returncode != 0:
            raise SystemExit(f'FAIL: sheng dp host tests ({compiler} run)')
        print(f'{compiler}: {res.stdout.strip()}')

# Verify Phase 1 & Phase 2 wiring and safety invariants across board files.
dp_src = (PACKAGE / 'ShengDp.cpp').read_text()
for marker in (
    'PE_parse_boot_argn("dp"',
    'SHENG_DP_RO_CONST',
    'SHENG_GCC_USB3_COM_AUX_OFF',
    'SHENG_DP_MMIO_BASE',
    'SHENG_DISPCC_DPTX0_AUX_CBCR',
    'SHENG_DISPCC_DPTX0_LINK_CBCR',
    'SHENG_DISPCC_DPTX0_PIXEL0_CBCR',
    'SHENG_DP_HBR2_SCRAM_RESET',
    '0x00002000u',
    'SHENG_QMP_DP_PHY_PD_CTL',
    'SHENG_DP_P0_TPG_MAIN_CTRL',
    'kShengQmpV6DpSerdes',
    'kShengDpSwingHbrRbr',
    'dpTrainAt',
    'dpProgramStream',
    'wr32(ahb, SHENG_DP_INTR_STATUS, 0u)',
    'wr32(aux, SHENG_DP_HPD_INT_MASK, 0u)',
    'sheng_i2c_hub2_xfer',
    'qcom_ps5169_set_mode',
    'qcom_qmp_set_dp_mode',
    'sheng_dp_altmode_start',
    'sheng_dp_altmode_receive',
):
    if marker not in dp_src:
        raise SystemExit(f'FAIL: ShengDp.cpp missing {marker!r}')

qmp_tbl = (PACKAGE / 'ShengQmpDpTables.h').read_text()
for marker in ('kShengQmpV6DpSerdes', 'kShengDpSwingHbrRbr', 'kShengDpSwingHbr23', '__DATA_CONST,__const'):
    if marker not in qmp_tbl:
        raise SystemExit(f'FAIL: ShengQmpDpTables.h missing {marker!r}')

bat_src = (PACKAGE / 'ShengBattery.cpp').read_text()
for marker in ('sheng_dp_altmode_start', 'sheng_dp_altmode_receive', '32780u', 'sheng_dp_is_active'):
    if marker not in bat_src:
        raise SystemExit(f'FAIL: ShengBattery.cpp missing {marker!r}')

sleep_src = (PACKAGE / 'ShengSleep.cpp').read_text()
for marker in ('sheng_dp_sleep_quiesce', 'sheng_dp_sleep_wake'):
    if marker not in sleep_src:
        raise SystemExit(f'FAIL: ShengSleep.cpp missing {marker!r}')
if sleep_src.index('sheng_dp_sleep_quiesce()') > sleep_src.index('sheng_display_standby_sleep_quiesce()'):
    raise SystemExit('FAIL: ShengSleep.cpp must call sheng_dp_sleep_quiesce() BEFORE sheng_display_standby_sleep_quiesce()')

bl_src = (PACKAGE / 'AppleARMBacklight.cpp').read_text()
for marker in ('sheng_i2c_hub2_xfer', 'addr == kAddress', 'hub2XferAction', 'loop->runAction'):
    if marker not in bl_src:
        raise SystemExit(f'FAIL: AppleARMBacklight.cpp missing {marker!r}')

ldp_src = (PACKAGE / 'LegacyDisplayProbe.cpp').read_text()
for marker in ('sheng_dp_probe', 'sheng_external_display_static_init', 'sheng_ext_display_attach', 'dispext0'):
    if marker not in ldp_src:
        raise SystemExit(f'FAIL: LegacyDisplayProbe.cpp missing {marker!r}')

# Verify Phase 3 DPU 9.0, INTF_0 IRQ, ShengExternalDisplay, and SMMU 8-slot invariants.
for marker in (
    'SHENG_DPU_CTL1',
    'SHENG_DPU_DMA4',
    'SHENG_DPU_INTF0',
    'SHENG_DPU_MERGE3D2',
    'sheng_dp_dpu_plan_mode',
    'sheng_dp_dpu_start',
    'sheng_dp_dpu_flip',
    'sheng_dp_dpu_flip_ubwc',
    'sheng_dp_dpu_stop',
    'sheng_dp_compute_sspp_frame',
    'dpDpuResetUbwcPipe',
    'dpDpuObserveUbwcErrors',
    'native_dpu_ubwc_ready',
    'native_dpu_ubwc_hbb',
    'sheng_dp_dpu_is_active',
    'sheng_dp_is_active',
    'sheng_dp_sleep_quiesce',
    'sheng_dp_sleep_wake',
    'sheng_dp_sink_ready_for_display',
    'sheng_ext_underrun_count',
    '0x00000011u',
    'dpQuiesceLinkLocked',
    'wr32(p0, SHENG_DP_P0_TIMING_ENG_EN, 0u)',
    'wr32(m, SHENG_DPU_MERGE3D2 + 0x004u, 0u)',
    'sheng_dp_hotplug_owner',
    'sheng_dp_hotplug_token',
    'sheng_dp_hotplug_current',
    'sheng_dp_clear_hotplug_cb',
    'dbg ctl1=%x/%x/%x/%x i0=%x/%x',
):
    if marker not in dp_src:
        raise SystemExit(f'FAIL: ShengDp.cpp missing Phase 3 {marker!r}')
stop_fn = dp_src[dp_src.index('bool dpDpuStopLocked('):dp_src.index('bool dpQuiesceLinkLocked(ShengDpState *st, bool keepAux) {')]
for stop_marker in (
    'SHENG_DPU_CTL1 + 0x030u',
    'SHENG_DPU_CTL1 + 0x01cu',
    'SHENG_DPU_CTL1 + 0x128u',
    'SHENG_DPU_FLUSH_PERIPH',
    'dispccEnablePixelClk(',
):
    if stop_marker not in stop_fn:
        raise SystemExit(f'FAIL: dpDpuStopLocked() missing {stop_marker!r}')
phy_aux_fn = dp_src[dp_src.index('bool phyAuxInit('):dp_src.index('void phyCalibrateAux(')]
if 'dpQuiesceLinkLocked(st, true)' not in phy_aux_fn:
    raise SystemExit('FAIL: phyAuxInit() must quiesce active link/pixel clocks before DP_PHY_CTRL SW_RESET_PLL')
if phy_aux_fn.index('dpQuiesceLinkLocked(st, true)') > phy_aux_fn.index('SHENG_DP_PHY_CTRL, 0x5u'):
    raise SystemExit('FAIL: phyAuxInit() must call dpQuiesceLinkLocked() BEFORE SHENG_DP_PHY_CTRL SW_RESET_PLL')
if '+ 0x700u' in dp_src:
    raise SystemExit('FAIL: ShengDp.cpp must NOT write SM8650 UCSC +0x700u on SM8550 DPU 9.0 (SSPP len=0x344)')
if '0x01000011u' in dp_src or '(1u << 23)' in dp_src:
    raise SystemExit('FAIL: ShengDp.cpp must NOT write non-Linux INTF_CONFIG bit 23 or INTF_CONFIG2 bit 24')

standby_src = (PACKAGE / 'ShengDisplayStandby.cpp').read_text()
for marker in (
    'SHENG_DISP_MDP_IRQ_INTF0_VSYNC',
    'SHENG_DISP_MDP_IRQ_INTF0_UNDERRUN',
    'sheng_ext_vblank_register',
    'sheng_ext_vblank_enable',
    'sheng_ext_vblank_count',
    'sheng_ext_underrun_count',
    'sheng_dp_dpu_is_active',
):
    if marker not in standby_src:
        raise SystemExit(f'FAIL: ShengDisplayStandby.cpp missing {marker!r}')

ext_src = (PACKAGE / 'ShengExternalDisplay.cpp').read_text()
for marker in (
    'kExtSmmuSlotBase = 4',
    'kExtScratchSlot  = 7',
    'kExtMaxPages     = 8192',
    'colorRemapMode = 0',
    'isMainDisplay() override { return false; }',
    'native_legacy_relbufinfo_notify_dispatch',
    'native_legacy_hotplug_notify',
    'sheng_dp_hotplug_token',
    'sheng_dp_hotplug_current',
    'sheng_dp_set_hotplug_cb_ex',
    'sheng_dp_clear_hotplug_cb',
    'tryStopDpuAndReleaseSlots',
    'directSlotMatchesUbwc',
    'extCleanDcachePoC',
    'sheng_external_display_allocate',
    'native_legacy_ioav_color(2, 8, 0, 0, 0, 1,',
    'extBackgroundOnlyState',
    'native_legacy_surface_bounds_bpp',
    'sheng_display_standby_wait_awake',
    'sheng_system_sleeping',
    'dispClockReady',
    'native_dpu_ubwc_ready',
    'native_dpu_set_scanout_slot',
    'native_dpu_retain_ubwc_companion',
    'native_dpu_ubwc_companion_matches',
    'sheng_dp_ubwc_covers',
    'sheng_dp_dpu_flip_ubwc',
):
    if marker not in ext_src:
        raise SystemExit(f'FAIL: ShengExternalDisplay.cpp missing {marker!r}')
board_toml = (ROOT / 'board.toml').read_text()
if '"dp=3"' not in board_toml:
    raise SystemExit('FAIL: board.toml macOS kernel_args missing "dp=3"')
# Querying timing during a flip cannot clear either timer. Clearing twice
# releases the family request once, while the hardware flip remains pinned.
latch = ext_src[ext_src.index('    void checkLatchComplete()'):ext_src.index('    void finishTransfer(')]
queue = ext_src[ext_src.index('    void resetSwapQueue('):ext_src.index('    IOReturn collectCompletionReports(')]
hooks = r'''
#include <cassert>
#include <cstdint>
#define NATIVE_LEGACY_CLEAR_SWAP_QUEUE 1
struct Timer {
    unsigned cancels=0, arms=0;
    void cancelTimeout() { ++cancels; }
    void setTimeoutUS(unsigned) { ++arms; }
};
struct OriginalLegacySwapRequest {};
struct IOMobileFramebufferLegacy {
    unsigned clears=0;
    virtual bool are_timings_enabled() const=0;
    virtual void clear_up_swap_queue_gated() { ++clears; }
};
struct Test : IOMobileFramebufferLegacy {
    bool pendingDpuStop=false, connected=true, transferred=true, detachedLatch=false, fenceCaptured=true;
    bool pending=true;
    int shownSlot=0, pendingSlot=1;
    unsigned fenceTarget=1, fenceSince=1, latchFrameCount=20, count=20, kicks=0;
    uint64_t latchStart=0;
    Timer fence, latch;
    Timer *fenceTimer=&fence, *latchTimer=&latch;
    OriginalLegacySwapRequest request;
    const OriginalLegacySwapRequest *latchRequest=&request, *fenceFor=&request;
    uint64_t mach_absolute_time() { return 1000; }
    void absolutetime_to_nanoseconds(uint64_t n, uint64_t *out) { *out=n; }
    bool sheng_dp_dpu_flush_pending() { return pending; }
    uint32_t sheng_dp_dpu_frame_count() { return count; }
    void clearValidated() {}
    void kickSwapQueue() { ++kicks; }
    void finishTransfer(const OriginalLegacySwapRequest *) { assert(false); }
''' + latch + queue + r'''
};
int main() {
    Test t;
    assert(!t.are_timings_enabled() && t.latchRequest && !t.fence.cancels && !t.latch.cancels);
    t.clear_up_swap_queue_gated();
    t.clear_up_swap_queue_gated();
    assert(t.clears==2 && t.detachedLatch && !t.latchRequest && !t.fenceFor);
    assert(t.fence.cancels==2 && !t.latch.cancels && t.shownSlot==0 && t.pendingSlot==1);
    t.checkLatchComplete();
    t.pending=false;
    t.checkLatchComplete();
    assert(t.latch.arms==2 && !t.kicks && t.pendingSlot==1);
    ++t.count;
    t.checkLatchComplete();
    t.checkLatchComplete();
    assert(!t.detachedLatch && t.shownSlot==1 && t.pendingSlot==-1 && t.kicks==1);
}
'''
with tempfile.TemporaryDirectory(prefix='sheng-dp-queue-') as tmp:
    exe = Path(tmp) / 'queue'
    subprocess.run(['c++', '-x', 'c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-', '-o', exe], input=hooks, text=True, check=True)
    subprocess.run([exe], check=True)
    print('PASS external timing query and repeated cancellation with an outstanding CTL_1 flush')

if 'native_legacy_ioav_color(2, 8, 0, 0, 0, 16,' in ext_src:
    raise SystemExit('FAIL: ShengExternalDisplay.cpp must NOT use Colorimetry=16 (triggers b3a8/mtlFmt=550 crash on external display)')

bld_src = (ROOT / 'scripts/build-gop-legacy-display-27.py').read_text()
for marker in ('ShengExternalDisplay.cpp', '__ZTV20ShengExternalDisplay', '__GLOBAL__sub_I_ShengExternalDisplay.cpp'):
    if marker not in bld_src:
        raise SystemExit(f'FAIL: build-gop-legacy-display-27.py missing {marker!r}')

# Compile the display's declarations against the actual UFS window when available.
# Standalone device checks still validate the external allocation without submodules.
slot_check = '#include <stdint.h>\n#include <stddef.h>\n'
for name in ('kExtSourcePages', 'kExtSmmuSlotBase', 'kExtDirectSlots', 'kExtScratchSlot', 'kExtMaxPages'):
    declaration = re.search(rf'^constexpr unsigned {name}\s*=\s*[^;]+;', ext_src, re.M)
    if not declaration:
        raise SystemExit(f'FAIL: missing external display constant {name}')
    slot_check += declaration.group() + '\n'
slot_check += '''
static_assert(kExtSmmuSlotBase == 4 && kExtDirectSlots == 3);
static_assert(kExtScratchSlot == kExtSmmuSlotBase + kExtDirectSlots);
static_assert(kExtMaxPages == 8192 && kExtSourcePages == 16384);
'''
ufs = ROOT / 'drivers/ShengUfs'
includes = ['-I', str(ufs)]
if (ufs / 'NativeUfs.cpp').is_file():
    slot_check += '''
#include "SmmuTakeover.h"
static_assert(kDpuSmmuSlots > kDpuSmmuWritebackSlot && kDpuSmmuWritebackSlot == 12);
static_assert(kExtScratchSlot < kDpuSmmuWritebackSlot);
static_assert(kExtMaxPages <= kDpuSmmuSlotPages && kExtSourcePages <= kDpuSmmuSlotPages);
'''
    for gop in (ROOT / 'drivers/GopFramebuffer', ROOT.parent / 'GopFramebuffer',
                ROOT.parent / 'UniXNU/drivers/GopFramebuffer'):
        if (gop / 'NativeDpuBackend.h').is_file():
            includes += ['-I', str(gop)]
            slot_check += '''
#include "NativeDpuBackend.h"
constexpr unsigned dpSlots = ((1u << (kExtDirectSlots + 1)) - 1) << kExtSmmuSlotBase;
static_assert((native_dpu::kDefaultSlotMaskMultiDpSafe & dpSlots) == 0);
static_assert(native_dpu::kMaxDirectSlots <= kDpuSmmuWritebackSlot);
static_assert(native_dpu::kMaxSlotPages <= kDpuSmmuSlotPages);
'''
            break
subprocess.run(['c++', '-std=c++17', '-fsyntax-only', '-x', 'c++', *includes, '-'],
               input=slot_check, text=True, check=True)

bde_src = (PACKAGE / 'BootDiagExport.c').read_text()
for marker in ('unixnu_dp_status', 'unixnu_dp_ctrl', 'd_dp_status[] BDE_DC', 'd_dp_ctrl[] BDE_DC'):
    if marker not in bde_src:
        raise SystemExit(f'FAIL: BootDiagExport.c missing {marker!r}')

dwc3_path = ROOT / 'drivers/QcomDwc3/QcomDwc3.cpp'
if dwc3_path.is_file():
    dwc3_src = dwc3_path.read_text()
    for marker in ('qcom_ps5169_set_mode', 'qcom_qmp_set_dp_mode', 'gPhyMuxLock', 'gDpModeActive', 'gDpFourLane', 'gDpReverse'):
        if marker not in dwc3_src:
            raise SystemExit(f'FAIL: QcomDwc3.cpp missing {marker!r}')

def extract_brace_block(src, signature):
    start = src.index(signature)
    opening = src.index('{', start)
    depth, end = 1, opening + 1
    while depth:
        depth += (src[end] == '{') - (src[end] == '}')
        end += 1
    return src[start:end]

# Exercise real ShengExternalDisplay stop-pin (B1) and UBWC slot-matching/selection (M7/M8) methods.
with tempfile.TemporaryDirectory() as tmp:
    t = Path(tmp)
    if ext_src.count("= extSurfaceStride(surface, fmt, planes);") != 2:
        raise SystemExit("external validation and submission must agree on the pitch")
    ext_inc = '\n\n'.join([
        extract_brace_block(ext_src, 'inline uint64_t extSurfaceStride(').replace(
            '&native_legacy_surface_plane_stride', 'native_legacy_surface_plane_stride'),
        extract_brace_block(ext_src, 'void releaseDirectSlots()'),
        extract_brace_block(ext_src, 'bool tryStopDpuAndReleaseSlots()'),
        extract_brace_block(ext_src, 'bool directSlotMatchesUbwc('),
        extract_brace_block(ext_src, 'int mapDirectSlot('),
    ])
    (t / 'ext_methods.inc').write_text(ext_inc + '\n')
    ext_cpp = t / 'ext_slot_stop_host.cpp'
    ext_cpp.write_text(r'''#include <cassert>
#include <cstdint>
#include <cstdio>
#include "ShengDpCore.h"

using addr64_t = uint64_t;
using IOByteCount = uint64_t;
using IOReturn = int;
constexpr IOReturn kIOReturnSuccess = 0;
constexpr unsigned kIOMemoryMapperNone = 0;
constexpr unsigned kExtDirectSlots = 3;
constexpr unsigned kExtSmmuSlotBase = 4;
constexpr unsigned kExtSourcePages = 16384;

struct OSObject {
    int refs = 1;
    void retain() { ++refs; }
    void release() { assert(refs > 0); --refs; }
};
static uint64_t planePitch = 15360u;
static uint64_t native_legacy_surface_stride(OSObject *) { return 3840u; }
static uint64_t (*native_legacy_surface_plane_stride)(OSObject *, uint32_t) =
    [](OSObject *, uint32_t i) { assert(i == 0u); return planePitch; };
struct IOMemoryDescriptor : OSObject {
    uint64_t pa = 0;
    uint64_t len = 4096;
    int prepares = 0;
    IOReturn prepare() { ++prepares; return kIOReturnSuccess; }
    void complete() { assert(prepares > 0); --prepares; }
    IOByteCount getLength() const { return len; }
    addr64_t getPhysicalSegment(IOByteCount off, IOByteCount *outLen, unsigned) const {
        if (off >= len) { if (outLen) *outLen = 0; return 0; }
        if (outLen) *outLen = len - off;
        return pa + off;
    }
};
#define OSSafeReleaseNULL(p) do { if (p) { (p)->release(); (p) = nullptr; } } while (0)
struct IOTimerEventSource {
    unsigned cancels = 0, timeouts = 0, lastMs = 0;
    void cancelTimeout() { ++cancels; }
    void setTimeoutMS(unsigned ms) { ++timeouts; lastMs = ms; }
};

static volatile uint32_t native_ufs_dpu_state = 0x80000000u;
static uint32_t gSlotMapped[8];
static uint64_t gSlotAnchor[8];
static unsigned gUnmaps = 0;
static bool gStopSucceeds = true;
static IOMemoryDescriptor *gRegComp = nullptr;
static bool gRegReady = false;
static uint32_t gRegTotal = 0, gRegOff = 0, gRegPitch = 0, gRegFlag = 0;

static uint32_t native_ufs_dpu_map(unsigned slot, const uint64_t *pages, unsigned count) {
    assert(slot < 8);
    if (!pages || !count) {
        if (gSlotMapped[slot]) ++gUnmaps;
        gSlotMapped[slot] = 0u;
        return 1u;
    }
    gSlotMapped[slot] = 0x40000000u + slot * 0x04000000u;
    return gSlotMapped[slot];
}
static void native_dpu_set_scanout_slot(unsigned slot, uint64_t pa) {
    assert(slot < 8);
    gSlotAnchor[slot] = pa;
}
static bool sheng_dp_dpu_stop(void) { return gStopSucceeds; }
static bool native_dpu_ubwc_ready(void) { return true; }
static bool native_dpu_retain_ubwc_companion(uint64_t, IOMemoryDescriptor **out_comp,
                                             uint32_t *tot, uint32_t *off, uint32_t *pitch, uint32_t *flag) {
    if (!gRegReady || !out_comp) return false;
    *out_comp = gRegComp;
    if (gRegComp) { gRegComp->retain(); gRegComp->prepare(); }
    if (tot) *tot = gRegTotal;
    if (off) *off = gRegOff;
    if (pitch) *pitch = gRegPitch;
    if (flag) *flag = gRegFlag;
    return true;
}
static bool native_dpu_query_ubwc_surface(uint64_t, uint32_t *tot, uint32_t *off, uint32_t *pitch, uint32_t *flag) {
    if (!gRegReady) return false;
    if (tot) *tot = gRegTotal;
    if (off) *off = gRegOff;
    if (pitch) *pitch = gRegPitch;
    if (flag) *flag = gRegFlag;
    return true;
}
static bool native_dpu_ubwc_companion_matches(uint64_t, const IOMemoryDescriptor *comp_desc, bool cur_active) {
    return (gRegReady == cur_active) && (!gRegReady || gRegComp == comp_desc);
}

struct ExtHarness {
    struct DirectSlot {
        OSObject *surface;
        IOMemoryDescriptor *memory;
        IOMemoryDescriptor *compMemory;
        uint32_t iova;
        uint64_t used;
        uint64_t anchorPhysical;
        ShengDpUbwc ubwc;
    };
    DirectSlot directSlots[kExtDirectSlots]{};
    uint64_t pageListBuf[kExtSourcePages]{};
    uint64_t *pageList = pageListBuf;
    uint64_t directClock = 0;
    int shownSlot = -1;
    int pendingSlot = -1;
    uint32_t activeWidth = 1920u;
    uint32_t activeHeight = 1080u;
    bool pendingDpuStop = false, detachedLatch = true;
    IOTimerEventSource timer{};
    IOTimerEventSource *stopRetryTimer = &timer;
#include "ext_methods.inc"
};

int main() {
    ExtHarness h{};
    OSObject surf{};
    // One-plane &BGA on 26C5035r reports width as its top-level stride.
    assert(h.extSurfaceStride(&surf, 0x26424741u, 1u) == 15360u);
    assert(h.extSurfaceStride(&surf, 0x26424741u, 0u) == 3840u);
    assert(h.extSurfaceStride(&surf, 0x42475241u, 0u) == 3840u);
    assert(h.extSurfaceStride(&surf, 0x52476841u, 0u) == 3840u);
    planePitch = 0u;
    assert(h.extSurfaceStride(&surf, 0x26424741u, 1u) == 3840u);
    native_legacy_surface_plane_stride = nullptr;
    assert(h.extSurfaceStride(&surf, 0x26424741u, 1u) == 3840u);
    IOMemoryDescriptor linMem{}; linMem.pa = 0x80000000ull; linMem.len = 1920u * 1080u * 4u;
    const uint32_t off1 = 0x10000u, pitch1 = 1920u * 4u, flag1 = 192u, tot1 = off1 + pitch1 * 1088u;
    IOMemoryDescriptor compA{}; compA.pa = 0x90000000ull; compA.len = tot1;
    IOMemoryDescriptor compB{}; compB.pa = 0x92000000ull; compB.len = tot1;

    // 1. Map surface with UBWC companion A into a direct slot, mark it as shownSlot.
    gRegReady = true; gRegComp = &compA; gRegTotal = tot1; gRegOff = off1; gRegPitch = pitch1; gRegFlag = flag1;
    const int s0 = h.mapDirectSlot(&surf, &linMem, h.activeWidth, h.activeHeight);
    assert(s0 >= 0 && s0 < int(kExtDirectSlots));
    assert(h.directSlots[s0].compMemory == &compA && gSlotMapped[kExtSmmuSlotBase + s0] != 0u);
    h.shownSlot = s0;

    // 2. Replace companion A with companion B while s0 is live (shownSlot).
    //    mapDirectSlot() MUST NOT return stale s0; it must keep s0 pinned and map B into another slot!
    gRegComp = &compB;
    const int s1 = h.mapDirectSlot(&surf, &linMem, h.activeWidth, h.activeHeight);
    assert(s1 >= 0 && s1 != s0 && h.directSlots[s0].compMemory == &compA && h.directSlots[s1].compMemory == &compB);
    assert(gSlotMapped[kExtSmmuSlotBase + s0] != 0u && gSlotMapped[kExtSmmuSlotBase + s1] != 0u);
    assert(compA.refs == 2 && compB.refs == 2);

    // 3. Same descriptor compB with changed layout metadata must fail directSlotMatchesUbwc() and remap!
    h.shownSlot = s1; // s1 live with old layout; s0 is now retired!
    gRegOff = off1 + 0x4000u; gRegTotal = gRegOff + pitch1 * 1088u; compB.len = gRegTotal;
    assert(!h.directSlotMatchesUbwc(h.directSlots[s1]));
    const int s2 = h.mapDirectSlot(&surf, &linMem, h.activeWidth, h.activeHeight);
    assert(s2 >= 0 && s2 != s1 && h.directSlots[s2].ubwc.pixel_offset == gRegOff);
    assert(h.directSlots[s1].compMemory == &compB); // live stale slot s1 kept pinned

    // 4. Failed sheng_dp_dpu_stop() MUST NOT unmap or release direct slots and MUST arm retry timer.
    gStopSucceeds = false;
    const unsigned unmapsBefore = gUnmaps;
    assert(!h.tryStopDpuAndReleaseSlots());
    assert(h.pendingDpuStop && h.detachedLatch && h.timer.timeouts == 1u && h.timer.lastMs == 100u);
    assert(gUnmaps == unmapsBefore && h.directSlots[s1].surface == &surf && gSlotMapped[kExtSmmuSlotBase + s1] != 0u);

    // 5. Once stop succeeds, tryStopDpuAndReleaseSlots() cancels retry and cleanly releases all slots.
    gStopSucceeds = true;
    assert(h.tryStopDpuAndReleaseSlots());
    assert(!h.pendingDpuStop && !h.detachedLatch && h.timer.cancels == 1u && h.shownSlot == -1 && h.pendingSlot == -1);
    assert(gSlotMapped[4] == 0u && gSlotMapped[5] == 0u && gSlotMapped[6] == 0u);
    assert(surf.refs == 1 && linMem.refs == 1 && linMem.prepares == 0);
    assert(compA.refs == 1 && compA.prepares == 0 && compB.refs == 1 && compB.prepares == 0);

    std::printf("PASS: ShengExternalDisplay stop-pin and UBWC slot match/selection host test\n");
    return 0;
}
''')
    ext_exe = t / 'ext_slot_stop_host'
    subprocess.run(['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                    '-Wno-tautological-pointer-compare', '-Wno-address', '-Wno-unknown-warning-option',
                    '-O1', '-g', '-fsanitize=address,undefined',
                    '-I', str(PACKAGE), '-I', str(t), str(ext_cpp), '-o', str(ext_exe)], check=True)
    print(subprocess.run([str(ext_exe)], check=True, capture_output=True, text=True).stdout.strip())

print('PASS: sheng USB-C DP host tests and wiring invariants')
