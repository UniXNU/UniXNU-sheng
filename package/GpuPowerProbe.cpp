// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "BootLatencyTrace.h"
#include "GpuDcvsPolicy.h"
#include "ThermalProbe.h"
#include "ThermalPolicy.h"
#include "GpuIfpc.h"
#include "GpuLlcc.h"
#include "ShengPowerPolicy.h"
#include "ShengScm.h"
// Default-off, staged read-only observation of the Adreno power and clock state. `gpu-power=<n>`:
//   1  read GCC GPU branches, GPUCC gdscr/branches, GPU SMMU global space 0 and RBBM_STATUS, each only when the previous stage
//      showed its prerequisite on (GpuPowerBoard.h); no register is written
//   2  as 1, plus the one write Linux's gcc-sm8550 probe makes: enable gcc_gpu_cfg_ahb_clk if its enable bit is clear
//   3  as 2, plus, if GPUCC shows the CX power domain off: the gdsc.c enable sequence for gpu_cc_cx_gdsc and the gpu_cc_ahb_clk and
//      gpu_cc_hlos1_vote_gpu_smmu_clk enables, so the SMMU global space can be read; GX and the SMMU are never programmed
//   4  as 3, then, if the SMMU global space read cleanly with CX on and the vote clock running and no SMR valid: map the
//      whole adreno SMMU window and build the GMU's own context through NativeAdreno (NativeAdrenoGmuContextBringup):
//      fixed a6xx_gmu.c payload addresses, native4K TTBR0 tables, context bank 1 / ASID 1, SMR+S2CR slot 2 for the GMU
//      stream 5 (iommus of gmu@3d6a000 at the pinned tree). Bank, ASID and slot are this probe's own choice: Linux gives
//      bank 0 to the GPU and takes the first free SMR. The GMU itself is not booted, so no transaction uses the context.
//      Rows 5 and 7 then show that result instead of the clock words and SMMU IDs mode 3 already recorded (int-005).
//   5  as 4, then, only if the GMU context reached Ready, read-only GMU cold-start prerequisites: the GMU clock tree
//      (gpb_read_gmu_clocks) in row 6; the AOP command DB (reserved-memory aop-cmd-db-region@81c60000, also reserved in
//      the sheng UEFI memory map, so outside the DarwinBoot window) copied with aligned reads, parsed by
//      ShengGmuCommandDbInputs and turned into the HFI vote table by ShengGmuBuildStartup (ACD and IFPC off), plus the
//      GMU reset/retention/RSC/HFI words when gpu_cc_cx_gmu_clk already runs, in row 7. Nothing is written. The version
//      passed to the parser is the word just read, so a pass shows the layout, not a qualified version.
//   6  as 5, then, between the clock snapshot and the GMU state read, the GMU clock bring-up of gpb_gmu_clocks_on (GPLL0
//      GPU votes, gpucc PLL0/PLL1 configuration, PLL1 enable, hub 200 MHz / gmu 220 MHz, the GMU branches). Row 5 shows its
//      result, row 6 the clock tree after it. The GMU itself stays in reset; no GMU or GPU register is written.
//   7  as 6, then, only if the clocks came up (s7 f0), the command DB gave a startup table (p0 s0) and the GMU reads
//      in reset and idle (1/0/0/0): the GMU cold start. a6xx_gmu_resume's interrupt clear/mask, a write-combine CPU view
//      of the five context payloads (the GMU maps them Normal non-cacheable), then ShengGmuColdStart with the embedded
//      gmu_gen70200.bin (hash-checked in full before any write) and the command-DB startup table: RSC/PDC setup,
//      firmware load and readback, CM3 release, FW and HFI ready, then the HFI startup messages with their ACKs. Row 6
//      shows the HFI protocol result, row 7 the load result, row 4 the GMU state before and after.
//   8  as 7, then, only after a complete cold start, the first GPU steps of a6xx_gmu_resume / hw_init: GMU2HOST interrupt
//      clear and mask, the HFI GX_BW_PERF_VOTE (a6xx_hfi_set_freq; perf index 1 = 220 MHz and bandwidth index 1, the
//      lowest real levels of the command-DB tables, where Linux starts at the top one) and the OOB GPU_SET request
//      (set bit 30, ack bit 31) that makes the GMU power GX. Row 5 shows the GX state before/after, and RBBM_STATUS /
//      GBIF_HALT only when GX reports on. Nothing in the GPU register space is written.
//   9  as 8, then, only when GX reports on, the rest of a6xx hw_init up to a7xx_cp_init, in Linux order: the GPU's own
//      native-4K SMMU context (bank 0, SIDs 0/1 on SMR 0/1, as arm-smmu-qcom gives the GPU bank 0) with the SQE, ring,
//      memptrs, power-up list and scratch buffers; the SQE copy (a740_sqe.fw minus its first dword); GBIF halt release,
//      SECVID TSB, hwcg (a740_hwcg), QoS, UCHE, AHB, hang detect, CP protect (a730_protect), APRIV, interrupt mask; SQE
//      base, ring, rptr shadows, SQE start; the power-up list; CP_THREAD_CONTROL + CP_ME_INIT with a timestamp fence;
//      then one CP_MEM_WRITE to the scratch page with a second fence. UBWC and the zap shader / secure-mode exit are
//      not done yet (sheng uses a zap shader, so RBBM_SECVID_TRUST_CNTL is never written). Row 6 shows the GPU
//      context, row 7 the CP result. From mode 8 on, row 4 becomes a heartbeat every two seconds once the run ends.
//      hw_init also programs UBWC (a6xx_set_ubwc_config with the sm8550 qcom_ubwc_cfg_data). After the scratch write:
//      the zap shader (zap_shader_load_mdt / qcom_mdt_load: PAS 13 init_image with the ELF header + hash segment,
//      mem_setup over gpu_micro_code_mem 0x9b09a000, segment copy, auth_and_reset, all as SIP SMC calls) and, only if TZ
//      accepted it, CP_SET_SECURE_MODE 0 with a fence (row 2); then the GPU interrupt line SPI 300 in the GIC
//      distributor before and after RBBM_INT_CLEAR_CMD, and the CP always-on counter rate (row 3).
// The result is drawn in diagnostic extension rows 4-7 (the GPU slots) so one photo carries the whole chain. It runs in a thread
// about ten seconds after the desktop is up so the page already exists if a read faults. Nothing here is validated on the device
// until a boot has shown it.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <string.h>
extern "C" {
#include "GpuPowerBoard.h"
}

#include "NativeAdrenoGmuContext.h"
#include "NativeAdrenoGpuContext.h"
#include "NativeAdrenoRing.h"
#include "NativeAdrenoMemory.h"
#include "NativeAdrenoVm.h"
#include "NativeAdrenoUserClient.h"
#include <IOKit/IOUserClient.h>
#include <IOKit/IOMemoryDescriptor.h>
#include "NativeAdrenoCpInit.h"
#include "NativeAdrenoPwrup.h"
#include "NativeAdrenoA740HwInit.h"
#include "NativeGpuPerfCounters.h"
extern "C" bool native_adreno_preempt_stats(uint32_t *) __attribute__((weak_import));
#include "AdrenoPM4.h"
// Weak: an image that does not link NativeAdreno reports "nolink" instead of failing to link.
extern "C" IOReturn NativeAdrenoGmuContextBringup(volatile uint8_t *smmu, size_t bytes, unsigned bank, unsigned asid,
    unsigned slot, unsigned sid, void (*progress)(uint32_t), NativeAdrenoGmuContextReport *report) __attribute__((weak));
#include "ShengGmuCommandDb.h"
#include "ShengGmu.h"
#include <libkern/crypto/sha2.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <mach/mach_time.h>
extern "C" ShengGmuStatus ShengGmuColdStart(ShengGmuDevice *, const ShengGmuConfig *, const AdrenoHfiStartupConfig *,
    const ShengGmuStartupLimits *, ShengGmuStartupResult *) __attribute__((weak));
extern "C" ShengGmuStatus ShengGmuBindMmio(ShengGmuMmio *, ShengGmuIo *) __attribute__((weak));
extern "C" IOReturn NativeAdrenoGmuContextPayloads(NativeAdrenoGmuPayload out[5]) __attribute__((weak));
static volatile uint32_t gCtxOobStubHit;
extern "C" void NativeAdrenoGpuContextSetOobHooks(bool (*acquire)(void *), void (*release)(void *), void *cookie)
    __attribute__((weak, noinline));
extern "C" void NativeAdrenoGpuContextSetOobHooks(bool (*)(void *), void (*)(void *), void *) {
    __atomic_store_n(&gCtxOobStubHit, 1u, __ATOMIC_RELAXED);
}
extern "C" IOReturn NativeAdrenoGpuContextBringup(volatile uint8_t *, size_t, unsigned, unsigned, unsigned, unsigned, unsigned,
    unsigned, void (*)(uint32_t), NativeAdrenoGmuContextReport *) __attribute__((weak));
extern "C" IOReturn NativeAdrenoGpuContextBuffers(NativeAdrenoGpuBuffer out[GpuBufferCount]) __attribute__((weak));
extern "C" NativeAdrenoVm *NativeAdrenoGpuContextVm() __attribute__((weak));
extern "C" unsigned NativeAdrenoGpuContextInputBits() __attribute__((weak));
extern "C" volatile uint32_t native_adreno_diag;   // NativeAdrenoSubmit.cpp
extern "C" IOReturn native_adreno_publish(NativeAdrenoVm *, NativeAdrenoSubmit *, NativeAdrenoRing *, const NativeAdrenoRingClock *,
    const NativeAdrenoTimer *, const NativeAdrenoAbiDeviceInfo *, uint32_t, uint32_t) __attribute__((weak));
extern "C" uint32_t native_adreno_publish_stats(uint32_t *) __attribute__((weak));
extern "C" void native_adreno_set_restart(NativeAdrenoRestart, void *) __attribute__((weak));
// The staged AGXAccelerator (drivers/Adreno740/NativeAdrenoAccelerator.cpp): its static initializer runs only after the
// original IOGPUFamily kext has loaded, because the parent metaclass does not exist before that.
extern "C" void native_adreno_accelerator_static_init(void) __asm__("__GLOBAL__sub_I_NativeAdrenoAccelerator.cpp") __attribute__((weak));
extern "C" IOService *native_adreno_accelerator_allocate(void) __attribute__((weak));
extern "C" unsigned native_adreno_accelerator_instance_size(void) __attribute__((weak));
extern "C" kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" volatile int native_gpu_addon_stage, native_gpu_addon_status, native_gpu_addon2_stage, native_gpu_addon2_status;
struct NativeAdrenoMetalDiagView {
    uint32_t opens, busy, bad, closes, reports, property_reads, foreign_opens, foreign_type, name_reads, calls, last_selector, last_status, ext_entries, ext_selector, ext_status, ext_in, ext_out, tunnel_calls, probes, sel_bits[8], mb_maps, mb_calls, marks_total, marks[16], chk_macf, chk_res, chk_type, type_pass_lo, type_pass_hi, attach_status, inflight, inflight_since_calls, forced_unmaps;
    char opener[3][17];
    char reader[3][17];
    char name_reader[17];
    char starter[3][17];
    char report[64];
    char report2[64];
};
extern "C" NativeAdrenoMetalDiagView native_adreno_metal_diag;
struct NativeAdrenoOpenRecordView {char name[20]; uint32_t type, macf, res, attach, foreign;};
extern "C" NativeAdrenoOpenRecordView native_adreno_open_log[8];
extern "C" volatile uint32_t native_adreno_trace_stage;
extern "C" volatile uint32_t native_adreno_open_log_count;
extern "C" int proc_iterate(unsigned flags, int (*callout)(void *, void *), void *arg, int (*filter)(void *, void *), void *filterarg);
extern "C" const char *proc_name_address(void *p);
extern "C" volatile uint64_t armcpu_ipi_interrupts __attribute__((weak));
extern "C" volatile uint64_t armcpu_ipi_sent __attribute__((weak));
extern "C" volatile uint64_t armcpu_ipi_selftest_sent __attribute__((weak));
extern "C" void armcpu_ipi_selftest(uint64_t aff) __attribute__((weak));
extern "C" void armcpu_gic_diag(uint64_t aff, uint32_t *out) __attribute__((weak));
extern "C" volatile uint32_t armcpu_gic_diag_stage __attribute__((weak));
extern "C" void armcpu_sgi_selfprobe(uint64_t *out) __attribute__((weak));
extern "C" volatile uint32_t armcpu_core_timer[8], armcpu_core_sgi[8], armcpu_gic_boot[8];
extern "C" IOService *native_adreno_published_service() __attribute__((weak));
extern "C" volatile uint32_t native_adreno_wc_enabled, native_adreno_owned_coherent;
extern "C" volatile uint64_t native_adreno_fence_phys;
extern "C" const uint8_t native_adreno_sqe_firmware_image[] __attribute__((weak));
extern "C" const uint64_t native_adreno_sqe_firmware_image_size __attribute__((weak));
extern "C" const uint8_t native_adreno_zap_image[] __attribute__((weak));
extern "C" const uint64_t native_adreno_zap_image_size __attribute__((weak));
extern "C" const uint8_t native_adreno_firmware_image[] __attribute__((weak));
extern "C" const uint64_t native_adreno_firmware_image_size __attribute__((weak));
extern "C" ShengGmuDbStatus ShengGmuCommandDbInputs(const uint8_t *, size_t, uint32_t, ShengGmuVoteInputs *) __attribute__((weak));
extern "C" AdrenoHfiStartupStatus ShengGmuBuildStartup(const ShengGmuVoteInputs *, AdrenoHfiStartupConfig *) __attribute__((weak));
extern "C" unsigned ShengGmuPerfVote(unsigned, unsigned *) __attribute__((weak));

extern "C" {
extern char boot_progress_ext[8][48];
extern char boot_progress_ext_wide[2][112];
struct gpb_result native_gpu_power_result;
struct NativeAdrenoGmuContextReport native_gpu_gmu_context;
volatile uint32_t native_gpu_power_stage;
}

namespace {
#ifdef __APPLE__
#define GP_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define GP_RO_CONST
#endif
unsigned mode() {
    static unsigned cached = ~0u;
    if (cached == ~0u) {unsigned m = 0; PE_parse_boot_argn("gpu-power", &m, sizeof m); cached = m > 9 ? 9 : m;}
    return cached;
}
void delayUs(void *, unsigned us) {IODelay(us);}
static const uint64_t kPhys[5] GP_RO_CONST = {GPB_GCC_GPU_PAGE, GPB_GCC_VOTE_PAGE, GPB_GPUCC_BASE, GPB_SMMU_BASE, GPB_GPU_BASE};
static const uint64_t kLen[5] GP_RO_CONST = {0x1000, 0x1000, GPB_GPUCC_SIZE, GPB_SMMU_GR0_SIZE, GPB_GPU_WINDOW};
OSSharedPtr<IOMemoryMap> gMaps[5];
uintptr_t gVa[5];

int rd(void *, unsigned w, uint32_t off, uint32_t *out) {
    if (w > 4 || !gVa[w] || off >= kLen[w] || (off & 3)) return -1;
    *out = *reinterpret_cast<volatile uint32_t *>(gVa[w] + off);
    return 0;
}
bool clockWrite(unsigned w, uint32_t off) {
    // Mode 6 only: the registers gpb_gmu_clocks_on names (GCC GPU votes/branches, gpucc PLL0/PLL1, the two RCGs, branches).
    if (w == GPB_WIN_GCC_VOTE) return off == GPB_GCC_PLL_VOTE;
    if (w == GPB_WIN_GCC_GPU) return off == GPB_GCC_DDRSS_GPU_AXI || off == GPB_GCC_GPU_MEMNOC_GFX;
    if (w != GPB_WIN_GPUCC) return false;
    return off < GPB_CC_PLL1 + 0x40 || off == GPB_CC_GMU_RCGR || off == GPB_CC_GMU_RCGR + 4 || off == GPB_CC_HUB_RCGR ||
           off == GPB_CC_HUB_RCGR + 4 || off == GPB_CC_CXO_AON_CLK || off == GPB_CC_DEMET_CLK || off == GPB_CC_CX_GMU_CLK ||
           off == GPB_CC_CXO_CLK || off == GPB_CC_HUB_CX_INT_CLK;
}
int wr(void *, unsigned w, uint32_t off, uint32_t value) {
    // Writes: the GCC cfg AHB enable (mode 2), the GPUCC CX gdsc / clock enables (mode 3), the GMU clocks (mode 6).
    const bool gcc = w == GPB_WIN_GCC_GPU && off == GPB_GCC_GPU_CFG_AHB;
    const bool cc = w == GPB_WIN_GPUCC && (off == GPB_CC_CX_GDSCR || off == GPB_CC_AHB_CLK || off == GPB_CC_SMMU_VOTE_CLK);
    if (w > 4 || !gVa[w] || off >= kLen[w] || (off & 3)) return -1;
    if (!((gcc && mode() >= 2) || (cc && mode() >= 3) || (mode() >= 6 && clockWrite(w, off)))) return -1;
    *reinterpret_cast<volatile uint32_t *>(gVa[w] + off) = value;
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}
// Every row the probe ever set, in order (the eight shown rows are shared and overwritten): the first 40, each "<slot> <text>".
extern "C" {volatile char native_gpu_row_log[40][52]; volatile uint32_t native_gpu_row_count;}
void setRow(unsigned slot, const char *text) {
    const uint32_t n = __atomic_fetch_add(&native_gpu_row_count, 1, __ATOMIC_RELAXED);
    if (n < 40) {
        char *line = const_cast<char *>(native_gpu_row_log[n]);
        line[0] = static_cast<char>('0' + (slot & 7)); line[1] = ' ';
        unsigned k = 0;
        for (; k < 48 && text[k]; ++k) line[2 + k] = text[k];
        line[2 + k] = 0;
    }
    unsigned i = 0;
    for (; i < 47 && text[i]; ++i) boot_progress_ext[slot][i] = text[i];
    for (; i < 47; ++i) boot_progress_ext[slot][i] = ' ';
    boot_progress_ext[slot][47] = 0;
}
void publish(const gpb_result &r) {
    static const char kF4[] GP_RO_CONST = "GPU m%u gcc=%s cc=%s sm=%s gp=%s io=%d pw%u%u";
    static const char kF5[] GP_RO_CONST = "ahb=%08x>%08x mem=%08x dvm=%08x";
    static const char kF6[] GP_RO_CONST = "cx=%08x>%08x gx=%08x sv=%08x";
    static const char kF7[] GP_RO_CONST = "SM %08x %08x %08x v%u R%08x";
    char row[64];
    snprintf(row, sizeof row, kF4, r.mode, gpb_state_text(r.gcc), gpb_state_text(r.cc),
             gpb_state_text(r.smmu), gpb_state_text(r.gpu), r.io_error, r.powered_cx, r.powered_clocks);
    setRow(4, row);
    snprintf(row, sizeof row, kF5, r.cfg_ahb, r.cfg_ahb_after, r.memnoc, r.dvm);
    setRow(5, row);
    snprintf(row, sizeof row, kF6, r.cx_before, r.cx_gdscr, r.gx_gdscr, r.cc_smmu);
    setRow(6, row);
    snprintf(row, sizeof row, kF7, r.scr0, r.id0, r.id1, r.smr_valid, r.rbbm_status);
    setRow(7, row);
}
constexpr unsigned kGmuBank = 1, kGmuAsid = 1, kGmuSlot = 2, kGmuSid = 5;
constexpr uint64_t kSmmuWindow = 0x40000;   // adreno_smmu reg size at the pinned tree; ID1 says 32 x 4 KiB pages x 2
OSSharedPtr<IOMemoryMap> gSmmuMap;
void gmuProgress(uint32_t step) {
    // Before each step, so a hang or abort leaves the step on screen.
    char row[64];
    snprintf(row, sizeof row, "GMUCTX step %u running", step);
    setRow(5, row);
    native_gpu_power_stage = 0x40 + step;
}
void gmuContext(const gpb_result &r) {
    char row[64];
    const bool ready = r.smmu == GPB_DONE && !r.io_error && gpb_gdsc_on(r.cx_gdscr) && !r.smr_valid;
    if (!ready || !NativeAdrenoGmuContextBringup) {
        snprintf(row, sizeof row, "GMUCTX %s", !NativeAdrenoGmuContextBringup ? "nolink" : "skip prereq");
        setRow(5, row);
        return;
    }
    IODeviceMemory *memory = IODeviceMemory::withRange(GPB_SMMU_BASE, kSmmuWindow);
    if (memory) {
        gSmmuMap = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
        memory->release();
    }
    if (!gSmmuMap) {setRow(5, "GMUCTX nomap"); return;}
    NativeAdrenoGmuContextReport &g = native_gpu_gmu_context;
    const IOReturn status = NativeAdrenoGmuContextBringup(reinterpret_cast<volatile uint8_t *>(gSmmuMap->getVirtualAddress()),
        kSmmuWindow, kGmuBank, kGmuAsid, kGmuSlot, kGmuSid, gmuProgress, &g);
    // B s<step> st<IOReturn> k<kit program status>/<kit attach status> i<ID2> p<phase>w<writes>r<readback>e<enabled>
    //   r<route phase>w<writes>v<verified>; spans are always 5 on success and left out for room
    static const char kFmtB[] GP_RO_CONST = "B s%u st%x k%u/%u i%x p%uw%ur%ue%u r%uw%uv%u";
    static const char kFmtM[] GP_RO_CONST = "M%03x a2%x m%x/%x T1%llx";
    static const char kFmtCb[] GP_RO_CONST = "cb%08x tc%08x t2%08x s%x";
    static const char kFmtT[] GP_RO_CONST = "T%016llx S%08x C%08x R%08x";
    snprintf(row, sizeof row, kFmtB, g.step, static_cast<unsigned>(status),
             g.program_status, g.route_status, g.id2, g.program_phase, g.program_writes, g.program_readback_valid,
             g.program_enabled, g.route_phase, g.route_writes, g.routes_verified);
    setRow(5, row);
    if (g.step == 3 && g.program_phase >= 3) {
        // Program refused after its readback (int-007: kit status 7 with TTBR0 stored): show which context fields
        // differ (mask, NativeAdrenoGmuContextReport) and the read-back values; TTBR0 is in GPU4 of int-007.
        const ArmSmmu4KContextImage &v = g.image;
        snprintf(row, sizeof row, kFmtM, g.mismatch, v.cba2r, v.mair0, v.mair1,
                 static_cast<unsigned long long>(v.ttbr1));
        setRow(6, row);
        snprintf(row, sizeof row, kFmtCb, v.cbar, v.tcr, v.tcr2, v.sctlr);
        setRow(7, row);
    } else {
        snprintf(row, sizeof row, kFmtT, static_cast<unsigned long long>(g.ttbr0), g.sctlr,
                 g.s2cr, g.smr);
        setRow(7, row);
    }
    native_gpu_power_stage = status ? 0x4f : 0x47;
}

// Mode 5 (read-only). Physical blocks from the pinned DT: gmu reg 0x3d6a000 size 0x35000, rscc 0x3d50000, cx_misc
// 0x3d9e000 (gpu reg-names "cx_mem"); register dword offsets from a6xx_gmu.xml / a6xx.xml. The gmu block starts at dword
// 0x1a800 of the GPU register space (SHENG_GMU_CORE_GPU_DELTA 0x6a000 bytes), so CM3_SYSRESET 0x1f800 is byte 0x14000.
constexpr uint64_t kCmdDbBase = 0x81c60000, kCmdDbBytes = 0x20000;
constexpr uint64_t kGmuPhys[3] = {0x03d6a000, 0x03d50000, 0x03d9e000};
constexpr uint64_t kGmuLen[3] = {0x35000, 0x10000, 0x1000};
constexpr uint32_t kGmuSysReset = 0x1f800 * 4 - 0x6a000, kGmuHfiStatus = 0x1f980 * 4 - 0x6a000;
constexpr uint32_t kRsccSeqBusy = 0x101 * 4, kCxMiscTcmRet = 0x39 * 4;
// The command DB snapshot. gVoteInputs keeps pointers into it, so it lives for the rest of the boot; it is allocated at its first
// use rather than being a static array, which would sit in the kernel's __DATA.
uint8_t *gCmdDb;
ShengGmuVoteInputs gVoteInputs;
AdrenoHfiStartupConfig gStartup;
OSSharedPtr<IOMemoryMap> gCmdDbMap, gGmuMaps[3];

extern "C" {
struct gpb_gmu_clocks native_gpu_gmu_clocks;
struct gpb_gmu_clock_on native_gpu_gmu_clock_on;
uint32_t native_gpu_gmu_state[4];   // SYSRESET, TCM_RET_CNTL, RSCC SEQ_BUSY_DRV0, HFI_CTRL_STATUS
}

volatile uint32_t *mapWords(uint64_t phys, uint64_t len, OSSharedPtr<IOMemoryMap> &keep) {
    IODeviceMemory *memory = IODeviceMemory::withRange(phys, len);
    if (!memory) return nullptr;
    keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly), OSNoRetain);
    memory->release();
    return keep ? reinterpret_cast<volatile uint32_t *>(keep->getVirtualAddress()) : nullptr;
}
// Mode 7. Windows in ShengGmu order (core, rscc, pdc, gpu, cx_misc): the pinned DT gmu reg-names gmu/rscc/gmu_pdc, gpu
// reg 0x3d00000 size 0x40000 and its cx_mem 0x3d9e000; ShengGmuBindMmio refuses any other address or size.
static const uint64_t kColdPhys[5] GP_RO_CONST = {0x03d6a000, 0x03d50000, 0x0b280000, 0x03d00000, 0x03d9e000};
static const uint64_t kColdLen[5] GP_RO_CONST = {0x35000, 0x10000, 0x10000, 0x40000, 0x1000};
constexpr uint32_t kAoIrqClr = 0x23b04 * 4 - 0x6a000, kAoIrqMask = 0x23b06 * 4 - 0x6a000;   // a6xx_gmu.xml
constexpr uint32_t kAoFatal = (1u << 0) | (1u << 3) | (1u << 5);   // A6XX_GMU_IRQ_MASK: WDOG_BITE, FENCE_ERR, AHB_BUS_ERROR
OSSharedPtr<IOMemoryMap> gColdMaps[5], gPayloadMaps[5];
ShengGmuMmio gColdMmio;
ShengGmuDevice gColdDevice;
ShengGmuConfig gColdConfig;
ShengGmuStartupResult gColdResult;
extern "C" {
ShengGmuStartupResult *native_gpu_gmu_cold = &gColdResult;
}
int coldSha256(void *, const void *data, size_t bytes, uint8_t digest[32]) {
    if (!data || !bytes || !digest) return 1;
    SHA256_CTX ctx;
    SHA256_Init(&ctx);
    SHA256_Update(&ctx, data, bytes);
    SHA256_Final(digest, &ctx);
    return 0;
}
int coldNow(void *, uint64_t *us) {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    *us = ns / 1000;
    return 0;
}
int coldWait(void *, unsigned us) {IODelay(us); return 0;}
void readGmuState(uint32_t out[4]) {
    // The same four words gmuPrerequisites reads, through the cold-start windows.
    volatile uint8_t *core = gColdMmio.windows[0].cpu, *rscc = gColdMmio.windows[1].cpu, *misc = gColdMmio.windows[4].cpu;
    out[0] = *reinterpret_cast<volatile uint32_t *>(core + kGmuSysReset);
    out[1] = *reinterpret_cast<volatile uint32_t *>(misc + kCxMiscTcmRet);
    out[2] = *reinterpret_cast<volatile uint32_t *>(rscc + kRsccSeqBusy);
    out[3] = *reinterpret_cast<volatile uint32_t *>(core + kGmuHfiStatus);
}
// Mode 8. GMU dword offsets from a6xx_gmu.xml; GPU dword offsets from a6xx.xml (A6XX-A7XX variants).
constexpr uint32_t kGmuReg(uint32_t dword) {return dword * 4 - 0x6a000;}
constexpr uint32_t kG2hClr = kGmuReg(0x1f991), kG2hInfo = kGmuReg(0x1f992), kG2hMask = kGmuReg(0x1f993);
constexpr uint32_t kH2gSet = kGmuReg(0x1f994), kGxStatus = kGmuReg(0x1f8d0);   // GMU_SPTPRAC_PWR_CLK_STATUS (A7XX)
constexpr uint32_t kRbbmStatus = 0x0210 * 4, kGbifHalt = 0x3c45 * 4;
extern "C" {
uint32_t native_gpu_perf_vote[2];   // OPP and bandwidth index of the initial HFI vote
uint32_t native_gpu_gx[8];   // vote status, fw error, oob ack polls, gx before, gx after, gx gdscr, RBBM_STATUS, GBIF_HALT
// [0] gpu-ifpc requested, [1] state (0=off, 1=IFPC active, 2=load-paused OOB held), [2] latest kGxStatus,
// [3] gx-off DCVS samples, [4] gx-on DCVS samples, [5] fenced CP_RB_WPTR writes,
// [6] fenced write retries, [7] fenced write failures, [8] IRQ fence timeouts, [9] IFPC pwrup reg count,
// [10] load-pause transitions, [11] load-resume transitions.
volatile uint32_t native_gpu_ifpc[12];
extern volatile uint32_t sheng_bright_save __attribute__((weak_import));
}
enum : uint8_t {
    kIfpcFlagWanted = 1u << 0,
    kIfpcFlagEnabled = 1u << 1,
    kIfpcFlagPaused = 1u << 2,
    kIfpcFlagRecovering = 1u << 3,
    kIfpcFlagLoadKeepalive = 1u << 4,
    kIfpcFlagFailed = 1u << 5,
    kIfpcFlagNoActivate = 1u << 6,
};
struct IfpcRuntime {
    IOLock *lock;
    volatile uint32_t active;
    volatile uint32_t raw_readers;
    volatile uint32_t drain_pending;
    uint32_t board_oob_refs;
    bool board_oob_hw_held;
    bool ctx_oob_hooks_installed;
    bool preempt_oob_hooks_installed;
    bool preempt_setup_ok;
    sheng_gpu_ifpc_keepalive_t ka;
    uint8_t flags;
    uint8_t fail_logs;
};
static thread_call_t gIfpcDrainCall;
IfpcRuntime gIfpc;
bool ifpcFlag(uint8_t bit) { return (__atomic_load_n(&gIfpc.flags, __ATOMIC_ACQUIRE) & bit) != 0u; }
void ifpcSetFlag(uint8_t bit, bool on) {
    if (on) (void)__atomic_fetch_or(&gIfpc.flags, bit, __ATOMIC_RELEASE);
    else (void)__atomic_fetch_and(&gIfpc.flags, static_cast<uint8_t>(~bit), __ATOMIC_RELEASE);
}
int hfiWait(void *) {IODelay(100); return 0;}
// Mode 9. GPU register access through the cold-start GPU window (dword offsets), and the GMU core window.
uint32_t gpuRd(uint32_t reg) {
    uint32_t v = 0xdeadbeef;
    gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuGpu, size_t(reg) * 4, &v);
    return v;
}
void gpuWr(uint32_t reg, uint32_t value) {
    gColdDevice.io.write32(gColdDevice.io.cookie, ShengGmuGpu, size_t(reg) * 4, value);
}
void gpuWr64(uint32_t reg, uint64_t value) {gpuWr(reg, uint32_t(value)); gpuWr(reg + 1, uint32_t(value >> 32));}
void gmuWr(uint32_t dword, uint32_t value) {gColdDevice.io.write32(gColdDevice.io.cookie, ShengGmuCore, kGmuReg(dword), value);}
int gmuRdAt(void *, uint32_t dword, uint32_t *value) {
    return gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuCore, size_t(kGmuReg(dword)), value);
}
// The GMU's window for the preemption keepalive vote: the same window gmuWr writes, addressed by the register's dword offset (the one
// a6xx_gmu.xml gives, as NativeAdrenoPreempt passes it). Dividing it by four again put the write below the window and the switch never
// started (i-run 2eae28775: 1092 triggers refused).
int gmuWrAt(void *, uint32_t dword, uint32_t value) {
    return gColdDevice.io.write32(gColdDevice.io.cookie, ShengGmuCore, size_t(kGmuReg(dword)), value);
}
bool gxOn() {
    uint32_t v = 3;
    gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuCore, kGxStatus, &v);
    return !(v & 3);
}
bool gmuAhbClean() {
    uint32_t status = 0;
    if (gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuCore, kGmuReg(0x23b13), &status)) return false;
    return (status & 3u) == 0u;
}
int rawRingWrite(void *, uint32_t reg, uint32_t value) {
    return gColdDevice.io.write32(gColdDevice.io.cookie, ShengGmuGpu, size_t(reg) * 4, value);
}
int rawRingRead(void *, uint32_t reg, uint32_t *value) {
    return gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuGpu, size_t(reg) * 4, value);
}
void ifpcBarrier(void *) {__asm__ volatile("dsb sy" ::: "memory");}
void ifpcDelayUs(void *, uint32_t us) {IODelay(us);}
const sheng_gpu_ifpc_ops kIfpcOps = {rawRingRead, rawRingWrite, gmuRdAt, ifpcBarrier, ifpcDelayUs};
void gmuClearOobGpuSet() {
    gColdDevice.io.write32(gColdDevice.io.cookie, ShengGmuCore, kH2gSet, SHENG_GMU_OOB_GPU_SET_CLR);
    ifpcBarrier(nullptr);
}
bool gmuSetOobGpuSet() {
    // Clear any stale ACK before starting a fresh OOB GPU_SET request.
    gColdDevice.io.write32(gColdDevice.io.cookie, ShengGmuCore, kG2hClr, SHENG_GMU_OOB_GPU_SET_ACK);
    ifpcBarrier(nullptr);
    gColdDevice.io.write32(gColdDevice.io.cookie, ShengGmuCore, kH2gSet, SHENG_GMU_OOB_GPU_SET_REQ);
    ifpcBarrier(nullptr);
    bool acked = false;
    for (unsigned i = 0; i <= 100u; ++i) {
        uint32_t info = 0;
        if (!gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuCore, kG2hInfo, &info) &&
            (info & SHENG_GMU_OOB_GPU_SET_ACK)) {
            acked = true;
            break;
        }
        if (i < 100u) IODelay(100);
    }
    gColdDevice.io.write32(gColdDevice.io.cookie, ShengGmuCore, kG2hClr, SHENG_GMU_OOB_GPU_SET_ACK);
    ifpcBarrier(nullptr);
    if (!acked) {
        // Reconcile timed-out request so a late ACK cannot leave an unowned hardware vote.
        gmuClearOobGpuSet();
        IODelay(100);
        gColdDevice.io.write32(gColdDevice.io.cookie, ShengGmuCore, kG2hClr, SHENG_GMU_OOB_GPU_SET_ACK);
        ifpcBarrier(nullptr);
    }
    return acked;
}
extern "C" int get_preemption_level(void);
bool ifpcCanSleep() {
    return ml_get_interrupts_enabled() && !ml_at_interrupt_context() && get_preemption_level() == 0;
}
uint32_t ifpcIrqDisable(void *) { return ml_set_interrupts_enabled(FALSE) ? 1u : 0u; }
void ifpcIrqRestore(void *, uint32_t state) { (void)ml_set_interrupts_enabled(state != 0u ? TRUE : FALSE); }
int ifpcOobAcquire(void *, int *didSetOob) {
    if (didSetOob) *didSetOob = 0;
    if (!ifpcCanSleep() || !gIfpc.lock) return -1;
    IOLockLock(gIfpc.lock);
    if (!ifpcFlag(kIfpcFlagEnabled) || ifpcFlag(kIfpcFlagPaused) ||
        __atomic_load_n(&gIfpc.active, __ATOMIC_ACQUIRE) == 0u ||
        gIfpc.board_oob_hw_held ||
        __atomic_load_n(&gIfpc.drain_pending, __ATOMIC_SEQ_CST) != 0u) {
        return 0;
    }
    if (!gmuSetOobGpuSet()) {
        IOLockUnlock(gIfpc.lock);
        return -2;
    }
    if (didSetOob) *didSetOob = 1;
    return 0;
}
void ifpcOobRelease(void *, int didSetOob) {
    if (didSetOob) gmuClearOobGpuSet();
    if (gIfpc.lock) IOLockUnlock(gIfpc.lock);
}
bool boardOobAcquire(void *) {
    if (!ifpcFlag(kIfpcFlagWanted)) return true;
    if (!ifpcCanSleep() || !gIfpc.lock) return false;
    IOLockLock(gIfpc.lock);
    if (ifpcFlag(kIfpcFlagFailed) || gIfpc.board_oob_refs == UINT32_MAX) {
        IOLockUnlock(gIfpc.lock);
        return false;
    }
    const bool ifpcEnabled = ifpcFlag(kIfpcFlagEnabled);
    const bool ifpcLive = ifpcEnabled && !ifpcFlag(kIfpcFlagPaused) &&
                          __atomic_load_n(&gIfpc.active, __ATOMIC_ACQUIRE) != 0u;
    bool tookFreshOob = false;
    bool borrowedDrain = false;
    if (ifpcLive && !gIfpc.board_oob_hw_held) {
        if (__atomic_load_n(&gIfpc.drain_pending, __ATOMIC_SEQ_CST) == 0u) {
            if (!gmuSetOobGpuSet()) {
                IOLockUnlock(gIfpc.lock);
                return false;
            }
            tookFreshOob = true;
        } else {
            borrowedDrain = true;
        }
    }
    if (ifpcEnabled || ifpcFlag(kIfpcFlagNoActivate)) {
        if (tookFreshOob) {
            (void)sheng_gpu_ifpc_irq_poll_fence(&kIfpcOps, nullptr);
            gmuWr(SHENG_GMU_REG_AHB_FENCE_STATUS_CLR, 0x7u);
            ifpcBarrier(nullptr);
        }
        if (sheng_gpu_ifpc_gx_live_ready(&kIfpcOps, nullptr) != 0) {
            // Unwind only a newly acquired vote; leave borrowed or outer holds intact.
            if (tookFreshOob) gmuClearOobGpuSet();
            IOLockUnlock(gIfpc.lock);
            return false;
        }
    }
    if (tookFreshOob || borrowedDrain) {
        gIfpc.board_oob_hw_held = true;
    }
    ++gIfpc.board_oob_refs;
    IOLockUnlock(gIfpc.lock);
    return true;
}
void boardOobRelease(void *) {
    if (!ifpcFlag(kIfpcFlagWanted) || !gIfpc.lock) return;
    IOLockLock(gIfpc.lock);
    if (gIfpc.board_oob_refs > 0u) --gIfpc.board_oob_refs;
    if (gIfpc.board_oob_refs == 0u && gIfpc.board_oob_hw_held) {
        gIfpc.board_oob_hw_held = false;
        if (__atomic_load_n(&gIfpc.drain_pending, __ATOMIC_SEQ_CST) != 0u) {
            if (__atomic_load_n(&gIfpc.raw_readers, __ATOMIC_SEQ_CST) == 0u) {
                __atomic_store_n(&gIfpc.drain_pending, 0u, __ATOMIC_SEQ_CST);
                if (ifpcFlag(kIfpcFlagEnabled) && !ifpcFlag(kIfpcFlagPaused) &&
                    !ifpcFlag(kIfpcFlagFailed) &&
                    __atomic_load_n(&gIfpc.active, __ATOMIC_ACQUIRE) != 0u) {
                    gmuClearOobGpuSet();
                }
            }
        } else if (ifpcFlag(kIfpcFlagEnabled) && !ifpcFlag(kIfpcFlagPaused) &&
                   !ifpcFlag(kIfpcFlagFailed) &&
                   __atomic_load_n(&gIfpc.active, __ATOMIC_ACQUIRE) != 0u) {
            gmuClearOobGpuSet();
        }
    }
    IOLockUnlock(gIfpc.lock);
}
template <typename T>
auto installPreemptOobHooks(T &io, bool (*acq)(void *), void (*rel)(void *), int)
    -> decltype((io.oob_cookie = nullptr), (io.oob_acquire = acq), (io.oob_release = rel), true) {
    io.oob_cookie = nullptr;
    io.oob_acquire = acq;
    io.oob_release = rel;
    return true;
}
template <typename T>
bool installPreemptOobHooks(T &, bool (*)(void *), void (*)(void *), long) {
    return false;
}
__attribute__((noinline)) int ifpcKeepaliveAcquire() {
    const sheng_gpu_ifpc_guard_ops ops{&kIfpcOps, gmuWrAt, ifpcIrqDisable, ifpcIrqRestore, nullptr, nullptr};
    return sheng_gpu_ifpc_keepalive_acquire(&ops, nullptr, &gIfpc.ka);
}
__attribute__((noinline)) int ifpcKeepaliveRelease() {
    const sheng_gpu_ifpc_guard_ops ops{&kIfpcOps, gmuWrAt, ifpcIrqDisable, ifpcIrqRestore, nullptr, nullptr};
    return sheng_gpu_ifpc_keepalive_release(&ops, nullptr, &gIfpc.ka);
}
__attribute__((noinline)) void ifpcKeepaliveClearIfIdle() {
    const sheng_gpu_ifpc_guard_ops ops{&kIfpcOps, gmuWrAt, ifpcIrqDisable, ifpcIrqRestore, nullptr, nullptr};
    (void)sheng_gpu_ifpc_keepalive_clear_if_idle(&ops, nullptr, &gIfpc.ka);
}
__attribute__((noinline)) void logIfpcMmioFail(bool isWrite, uint32_t reg, int rc) {
    native_gpu_ifpc[7] = native_gpu_ifpc[7] + 1u;
    if (!ifpcCanSleep()) return;
    uint8_t cur = __atomic_load_n(&gIfpc.fail_logs, __ATOMIC_RELAXED);
    if (cur < 8u && __atomic_compare_exchange_n(&gIfpc.fail_logs, &cur, uint8_t(cur + 1u), false,
                                                __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        uint32_t gx = 0xdeadbeefu, ahb = 0xdeadbeefu, fc = 0xdeadbeefu;
        (void)gmuRdAt(nullptr, SHENG_GMU_REG_GX_STATUS, &gx);
        (void)gmuRdAt(nullptr, SHENG_GMU_REG_AHB_FENCE_STATUS, &ahb);
        (void)gmuRdAt(nullptr, SHENG_GMU_REG_AO_AHB_FENCE_CTRL, &fc);
        IOLog("[adreno ifpc] fail-closed %c reg=0x%x rc=%d gx=%x ahb=%x fc=%x\n",
              isWrite ? 'W' : 'R', reg, rc, gx, ahb, fc);
    }
}
static inline void rawReaderRelease() {
    if (__atomic_sub_fetch(&gIfpc.raw_readers, 1u, __ATOMIC_SEQ_CST) == 0u &&
        __atomic_load_n(&gIfpc.drain_pending, __ATOMIC_SEQ_CST) != 0u && gIfpcDrainCall) {
        thread_call_enter(gIfpcDrainCall);
    }
}
static void ifpcDrainFinish(thread_call_param_t, thread_call_param_t) {
    if (!gIfpc.lock) return;
    IOLockLock(gIfpc.lock);
    if (__atomic_load_n(&gIfpc.drain_pending, __ATOMIC_SEQ_CST) != 0u &&
        __atomic_load_n(&gIfpc.raw_readers, __ATOMIC_SEQ_CST) == 0u) {
        __atomic_store_n(&gIfpc.drain_pending, 0u, __ATOMIC_SEQ_CST);
        if (gIfpc.board_oob_refs == 0u && !gIfpc.board_oob_hw_held &&
            ifpcFlag(kIfpcFlagEnabled) && !ifpcFlag(kIfpcFlagPaused) &&
            !ifpcFlag(kIfpcFlagFailed) &&
            __atomic_load_n(&gIfpc.active, __ATOMIC_ACQUIRE) != 0u) {
            gmuClearOobGpuSet();
        }
    }
    IOLockUnlock(gIfpc.lock);
}
void ifpcDrainRawReadersAndReleaseOob() {
    bool drained = false;
    for (unsigned i = 0; i < 5000u; ++i) {
        if (__atomic_load_n(&gIfpc.raw_readers, __ATOMIC_SEQ_CST) == 0u) {
            drained = true;
            break;
        }
        IODelay(1);
    }
    if (!drained) {
        __atomic_store_n(&gIfpc.drain_pending, 1u, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&gIfpc.raw_readers, __ATOMIC_SEQ_CST) == 0u) {
            __atomic_store_n(&gIfpc.drain_pending, 0u, __ATOMIC_SEQ_CST);
            drained = true;
        }
    }
    if (!drained) {
        gIfpc.board_oob_hw_held = (gIfpc.board_oob_refs > 0u);
    } else {
        __atomic_store_n(&gIfpc.drain_pending, 0u, __ATOMIC_SEQ_CST);
        if (gIfpc.board_oob_refs > 0u) {
            gIfpc.board_oob_hw_held = true;
        } else {
            gIfpc.board_oob_hw_held = false;
            gmuClearOobGpuSet();
        }
    }
}
void ifpcPauseForLoad() {
    if (!gIfpc.lock) return;
    IOLockLock(gIfpc.lock);
    if (ifpcFlag(kIfpcFlagEnabled) && !ifpcFlag(kIfpcFlagPaused) && !ifpcFlag(kIfpcFlagRecovering)) {
        const bool tookPauseOob = !gIfpc.board_oob_hw_held &&
                                  (__atomic_load_n(&gIfpc.drain_pending, __ATOMIC_SEQ_CST) == 0u);
        if (!tookPauseOob || gmuSetOobGpuSet()) {
            (void)sheng_gpu_ifpc_irq_poll_fence(&kIfpcOps, nullptr);
            gmuWr(SHENG_GMU_REG_AHB_FENCE_STATUS_CLR, 0x7u);
            ifpcBarrier(nullptr);
            if (sheng_gpu_ifpc_gx_ready(&kIfpcOps, nullptr) == 0) {
                __atomic_store_n(&gIfpc.active, 0u, __ATOMIC_SEQ_CST);
                __atomic_store_n(&gIfpc.drain_pending, 0u, __ATOMIC_SEQ_CST);
                gIfpc.board_oob_hw_held = false;
                ifpcSetFlag(kIfpcFlagPaused, true);
                native_gpu_ifpc[1] = 2u;
                native_gpu_ifpc[10] = native_gpu_ifpc[10] + 1u;
            } else if (tookPauseOob) {
                gmuClearOobGpuSet();
            }
        }
    }
    IOLockUnlock(gIfpc.lock);
}
void ifpcResumeFromLoad() {
    if (!gIfpc.lock) return;
    IOLockLock(gIfpc.lock);
    if (ifpcFlag(kIfpcFlagEnabled) && ifpcFlag(kIfpcFlagPaused) && !ifpcFlag(kIfpcFlagRecovering)) {
        // Clear KEEPALIVE only when no active holder holds a refcount, then re-arm IFPC.
        ifpcKeepaliveClearIfIdle();
        gmuWr(SHENG_GMU_REG_AHB_FENCE_STATUS_CLR, 0x7u);
        gmuWr(SHENG_GMU_REG_AO_AHB_FENCE_CTRL, 0u);
        ifpcBarrier(nullptr);
        __atomic_store_n(&gIfpc.active, 1u, __ATOMIC_SEQ_CST);
        ifpcDrainRawReadersAndReleaseOob();
        ifpcSetFlag(kIfpcFlagPaused, false);
        native_gpu_ifpc[1] = 1u;
        native_gpu_ifpc[11] = native_gpu_ifpc[11] + 1u;
    }
    IOLockUnlock(gIfpc.lock);
}
__attribute__((noinline)) int ringMmioIfpc(bool isWrite, uint32_t reg, uint32_t writeVal, uint32_t *readOut) {
    if (isWrite && reg == A740_CP_RB_WPTR) {
        uint32_t retries = 0;
        const int rc = sheng_gpu_ifpc_fenced_write(&kIfpcOps, nullptr, reg, writeVal, 1u, &retries);
        native_gpu_ifpc[5] = native_gpu_ifpc[5] + 1u;
        if (retries) native_gpu_ifpc[6] = native_gpu_ifpc[6] + retries;
        if (rc != 0) native_gpu_ifpc[7] = native_gpu_ifpc[7] + 1u;
        return rc != 0 ? 1 : 0;
    }
    const sheng_gpu_ifpc_guard_ops ops{&kIfpcOps, gmuWrAt, ifpcIrqDisable, ifpcIrqRestore,
                                       ifpcOobAcquire, ifpcOobRelease};
    const int rc = sheng_gpu_ifpc_fenced_mmio(&ops, nullptr, &gIfpc.ka, isWrite ? 1 : 0, reg, writeVal, readOut);
    if (rc != 0) {
        logIfpcMmioFail(isWrite, reg, rc);
        return 1;
    }
    return 0;
}
extern "C" void boot_log_flush_now(void) __attribute__((weak));
static volatile uint32_t gGpuIrqMasked;
static volatile uint32_t gGpuIrqMaskLock;
static inline boolean_t gpuIrqMaskLockAcquire() {
    const boolean_t prev = ml_set_interrupts_enabled(FALSE);
    while (__atomic_exchange_n(&gGpuIrqMaskLock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        __asm__ volatile("yield");
    }
    return prev;
}
static inline void gpuIrqMaskLockRelease(boolean_t prev) {
    __atomic_store_n(&gGpuIrqMaskLock, 0u, __ATOMIC_RELEASE);
    (void)ml_set_interrupts_enabled(prev);
}
static volatile uint32_t gGpuUserPublished;
static inline void flushBootLogNow() {
    if (&boot_log_flush_now) boot_log_flush_now();
}
static inline void unmaskGpuIrqPaired();
int ringWrite(void *, uint32_t reg, uint32_t value) {
    __atomic_fetch_add(&gIfpc.raw_readers, 1u, __ATOMIC_SEQ_CST);
    int rc = 0;
    if (__atomic_load_n(&gIfpc.active, __ATOMIC_SEQ_CST) != 0u) {
        rawReaderRelease();
        rc = ringMmioIfpc(true, reg, value, nullptr);
    } else {
        const int grc = sheng_gpu_ifpc_guarded_mmio(&kIfpcOps, nullptr, 1, reg, value, nullptr);
        rawReaderRelease();
        if (grc != 0) {
            logIfpcMmioFail(true, reg, grc);
            rc = 1;
        }
    }
    if (rc == 0 && reg == A740_CP_RB_WPTR) {
        if (__builtin_expect(__atomic_load_n(&gGpuIrqMasked, __ATOMIC_RELAXED) != 0u, 0)) unmaskGpuIrqPaired();
    }
    return rc;
}
int ringRead(void *, uint32_t reg, uint32_t *value) {
    __atomic_fetch_add(&gIfpc.raw_readers, 1u, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&gIfpc.active, __ATOMIC_SEQ_CST) != 0u) {
        rawReaderRelease();
        return ringMmioIfpc(false, reg, 0u, value);
    }
    const int grc = sheng_gpu_ifpc_guarded_mmio(&kIfpcOps, nullptr, 0, reg, 0u, value);
    rawReaderRelease();
    if (grc != 0) {
        logIfpcMmioFail(false, reg, grc);
        return 1;
    }
    return 0;
}
int ringBarrier(void *) {__asm__ volatile("dsb sy" ::: "memory"); return 0;}
// AHB fence bit 1 reports dropped context-switch register writes. The keepalive
// vote is already held; retry for at most 2 ms while the GPU domain wakes.
int preemptWrite(void *, uint32_t reg, uint32_t value) {
    for (unsigned attempt = 0; attempt < 200; ++attempt) {
        if (ringWrite(nullptr, reg, value)) return 1;
        ringBarrier(nullptr);
        uint32_t status = 0;
        if (gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuCore, kGmuReg(0x23b13), &status)) return 1;
        if (!(status & 2)) return 0;
        gmuWr(SHENG_GMU_REG_AHB_FENCE_STATUS_CLR, 0x2u);
        ringBarrier(nullptr);
        IODelay(10);
    }
    return 1;
}
// The CP's preemption, as the board sees it: [0] set up (0 yes), [1] CP_SW interrupts seen, [2] the last such RBBM_INT_0_STATUS word.
extern "C" {volatile uint32_t native_gpu_preempt[8];}
// Fatal/error RBBM_INT_0_STATUS interrupts captured immediately in gpuIrq (before GX AHB can lock up):
// [0] count, [1] last status, [2] OR of all seen fault statuses, [3] GMU kGxStatus, [4] GMU AO_IRQ_STATUS,
// [5] GMU AHB_FENCE_STATUS, [6] Ring0 DRAM shadow rptr, [7] Ring0 DRAM completed fence.
extern "C" {volatile uint32_t native_gpu_fault_irq[8];}
extern "C" void native_gpu_trace_record(uint32_t event, uint32_t pid, const uint64_t *values, uint32_t count) __attribute__((weak));
extern "C" bool native_adreno_preempt_irq() __attribute__((weak));   // NativeAdrenoPublish.cpp
extern "C" void native_adreno_gpu_interrupt(uint32_t status) __attribute__((weak));   // NativeAdrenoPublish.cpp: asks for the completion pass
// The ring, memptrs and lists are Normal non-cacheable on both sides (GPU PTE MAIR 0, CPU write-combine): no cache
// maintenance, only ordering.
int ringPublish(void *, const volatile uint32_t *, size_t) {__asm__ volatile("dsb sy" ::: "memory"); return 0;}
int ringAcquire(void *, volatile uint32_t *, size_t) {__asm__ volatile("dsb sy" ::: "memory"); return 0;}
uint64_t ringNow(void *) {uint64_t us = 0; coldNow(nullptr, &us); return us;}
// The fence waits' pause. Once the GPU line is attached (irqAndTimer) a waiter that may block sleeps until the next GPU interrupt or
// `gpu-pause-us=<us>` (default 1000), whichever is first; before that, or where it may not block, it spins 20 us. int-143's
// waiters spun through every frame's GPU time (35 ms a commit) on CPUs that were already the bottleneck. Every fence is a
// CACHE_FLUSH_TS with its interrupt bit (unmasked in RBBM_INT_0_MASK), so the interrupt ends the sleep; i566's 100 us cap woke the
// waiters 274105 times in 318 s, a context switch each, on cores that could otherwise idle.
volatile bool gIrqAttached;
volatile uint32_t gIrqCount;
unsigned gPauseUs = 1000;
extern "C" {volatile uint64_t native_gpu_idle_sleeps, native_gpu_idle_spins, native_gpu_idle_timeouts;}
int ringIdle(void *) {
    if (gIrqAttached && ifpcCanSleep()) {
        assert_wait_timeout(event_t(&gIrqCount), THREAD_UNINT, gPauseUs, NSEC_PER_USEC);
        if (thread_block(THREAD_CONTINUE_NULL) == THREAD_TIMED_OUT) native_gpu_idle_timeouts = native_gpu_idle_timeouts + 1;
        native_gpu_idle_sleeps = native_gpu_idle_sleeps + 1;
    } else {
        IODelay(20);
        native_gpu_idle_spins = native_gpu_idle_spins + 1;
    }
    return 0;
}
OSSharedPtr<IOMemoryMap> gGpuMaps[GpuBufferCount];
volatile uint8_t *gGpuCpu[GpuBufferCount];
NativeAdrenoGpuBuffer gGpuBuffers[GpuBufferCount];
NativeAdrenoRing gRing;
NativeAdrenoRing gRing1;   // the second ring of the CP's preemption (gpu-preempt=1)
bool gTimelineWanted = false;
bool gPreemptWanted;
unsigned gPreemptMode = 1;   // gpu-preempt=1: only the low and disabled queues take the second ring; =2: the normal ones too
NativeAdrenoCpInit gCpInit;
extern "C" {
NativeAdrenoGmuContextReport native_gpu_context;
// stage, copy, cp init status, fence1 result, fence1 seen, mem-write status, fence2 result, scratch word
uint32_t native_gpu_cp[8];
}
void gpuCtxProgress(uint32_t step) {
    char row[64];
    snprintf(row, sizeof row, "Q step %u running", step);
    setRow(6, row);
    native_gpu_power_stage = 0x90 + step;
}
// Context bank 0 ACTLR (MMU-500: bit 0 CMTLB, bit 1 CPRE, bits 9:8 prefetch depth) and sACR. The bootloader leaves ACTLR 0x3 (CPRE on,
// depth 0). Linux clears CPRE in every bank (arm_mmu500_reset, MMU-500 errata 841119/826419: the next-page prefetcher can keep stale
// translations after a TLB invalidation), and the Linux reference session on this tablet read the Adreno bank as 0x301 (CMTLB |
// PREFETCH_DEEP, CPRE off) with Linux's own driver running. The GPU bank is set to that value before any GPU buffer is mapped, then
// its TLB is invalidated (TLBIALL +0x618, TLBSYNC +0x7f0, TLBSTATUS +0x7f4). gActlr keeps the value found, gActlrSet the readback.
uint32_t gActlr = 0xdead, gActlrSet = 0xdead, gSacr = 0xdead;
void gpuSetActlr() {
    const uint32_t id1 = native_gpu_context.id1;
    if (!gSmmuMap || !id1) return;
    const size_t page = (id1 >> 31) ? 0x10000 : 0x1000, bank0 = page << (((id1 >> 28) & 7) + 1);
    if (bank0 + 0x800 > kSmmuWindow) return;
    volatile uint32_t *base = reinterpret_cast<volatile uint32_t *>(gSmmuMap->getVirtualAddress());
    gActlr = base[(bank0 + 0x4) / 4];
    gSacr = base[0x10 / 4];
    base[(bank0 + 0x4) / 4] = 0x301;
    __asm__ volatile("dsb sy" ::: "memory");
    base[(bank0 + 0x618) / 4] = 0;
    base[(bank0 + 0x7f0) / 4] = 0;
    for (unsigned i = 0; i < 1000 && (base[(bank0 + 0x7f4) / 4] & 1); ++i) IODelay(1);
    gActlrSet = base[(bank0 + 0x4) / 4];
}
// Reads one 64-bit word of physical memory through a fresh uncached mapping (page tables and buffer contents as DRAM holds them).
// A throwaway uncached kernel mapping (io_map with VM_WIMG_IO). Not IOMemoryDescriptor::map: its kernel path (IOMapPages) sets the page's
// own cache attribute to the requested mode, which changed every mapping of the page, a client's view of its BO included (int-098).
extern "C" vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, unsigned int flags);
extern "C" void ml_io_unmap(vm_offset_t addr, vm_size_t size);
bool physRead64(uint64_t pa, uint64_t *out) {
    const uint64_t pageMask = uint64_t(PAGE_SIZE) - 1u;
    const vm_offset_t va = ml_io_map_unmappable(vm_offset_t(pa & ~pageMask), PAGE_SIZE, 0x7 /* VM_WIMG_IO */);
    if (!va) return false;
    *out = *reinterpret_cast<volatile uint64_t *>(va + ((pa & pageMask) & ~uint64_t(7)));
    ml_io_unmap(va, PAGE_SIZE);
    return true;
}
// NativeAdrenoVm::sampleWord's cached reader: one aligned word through the kernel's cacheable physical aperture, so a line a client's
// cacheable view left dirty is seen whatever the cache mode of the BO's own mappings.
extern "C" vm_offset_t phystokv(uint64_t pa);
// Memory the kernel manages and phystokv covers: its own range, and DRAM outside it that it adopted.
extern "C" boolean_t pmap_valid_address(uint64_t pa);
int cachedRead32(uint64_t pa, uint32_t *value) {
    if ((pa & 3) || !pmap_valid_address(pa)) return 1;
    const vm_offset_t va = phystokv(pa);
    if (!va) return 1;
    *value = *reinterpret_cast<volatile uint32_t *>(va);
    // Drop the line this read brought in: a stale clean copy would later differ from DRAM and look like a dirty one.
    __asm__ volatile("dsb sy\n\tdc civac, %0\n\tdsb sy" :: "r"(va) : "memory");
    return 0;
}
// NativeAdrenoVm::auditRange's line comparer (int-100): whole lines of one page as the cacheable aperture and DRAM (a fresh uncached
// mapping) read them. A differing line is cleaned and invalidated, then DRAM is read again: holding the cached copy now, the line was
// dirty; unchanged, it was a stale clean copy (now dropped). int-099's single-word check wrote its line back before reading DRAM.
// The time spent and the attribute XNU keeps for the first page that held a dirty line go to the banner (GPUW).
extern "C" unsigned int pmap_cache_attributes(unsigned int pn);
extern "C" {volatile uint64_t native_adreno_audit_ticks; volatile uint32_t native_adreno_audit_attr;}
int lineAudit(uint64_t pa, size_t bytes, uint32_t *dirty, uint32_t *stale) {
    const uint64_t pageMask = uint64_t(PAGE_SIZE) - 1u;
    if (!bytes || ((pa | bytes) & 63) || (pa & pageMask) + bytes > PAGE_SIZE || !pmap_valid_address(pa)) return 1;
    const uint64_t began = mach_absolute_time();
    const vm_offset_t page = ml_io_map_unmappable(vm_offset_t(pa & ~pageMask), PAGE_SIZE, 0x7 /* VM_WIMG_IO */);
    const vm_offset_t cached = phystokv(pa);
    if (!page || !cached) {if (page) ml_io_unmap(page, PAGE_SIZE); return 1;}
    const vm_offset_t dram = page + vm_offset_t(pa & pageMask);
    for (size_t at = 0; at < bytes; at += 64) {
        const volatile uint64_t *c = reinterpret_cast<const volatile uint64_t *>(cached + at);
        const volatile uint64_t *d = reinterpret_cast<const volatile uint64_t *>(dram + at);
        uint64_t copy[8];
        bool differs = false;
        for (unsigned i = 0; i < 8; ++i) {copy[i] = c[i]; if (copy[i] != d[i]) differs = true;}
        if (!differs) continue;
        __asm__ volatile("dsb sy\n\tdc civac, %0\n\tdsb sy" :: "r"(cached + at) : "memory");
        bool written = true;
        for (unsigned i = 0; i < 8; ++i) if (d[i] != copy[i]) written = false;
        if (written) {
            if (!*dirty && !native_adreno_audit_attr) native_adreno_audit_attr = 0x100 | (pmap_cache_attributes(unsigned(pa >> PAGE_SHIFT)) & 0xff);
            ++*dirty;
        } else {
            ++*stale;
        }
    }
    ml_io_unmap(page, PAGE_SIZE);
    native_adreno_audit_ticks += mach_absolute_time() - began;
    return 0;
}
// NativeAdrenoVm::sampleWord's DRAM reader (int-070): one aligned word through a fresh uncached mapping.
int dramRead32(uint64_t pa, uint32_t *value) {
    uint64_t w = 0;
    if (!physRead64(pa & ~uint64_t(7), &w)) return 1;
    *value = uint32_t(w >> ((pa & 4) * 8));
    return 0;
}
// Software walk of the GPU context's TTBR0 table (bank 0 TTBR0 +0x20, TCR +0x30: T0SZ bits 5:0, 4 KiB granule) for one GPU address.
// The SMMU here has no address translation operations (IDR0.ATOSNS), so this shows what the table says, not what the TLB holds.
// Returns the leaf descriptor (0 when absent) and the physical address it maps the address to.
[[maybe_unused]] uint64_t gpuWalk(uint64_t va, uint64_t *pa) {
    *pa = 0;
    const uint32_t id1 = native_gpu_context.id1;
    if (!gSmmuMap || !id1) return 0;
    const size_t page = (id1 >> 31) ? 0x10000 : 0x1000, bank0 = page << (((id1 >> 28) & 7) + 1);
    const volatile uint32_t *base = reinterpret_cast<const volatile uint32_t *>(gSmmuMap->getVirtualAddress());
    const uint64_t ttbr = (uint64_t(base[(bank0 + 0x24) / 4]) << 32) | base[(bank0 + 0x20) / 4];
    const unsigned bits = 64 - (base[(bank0 + 0x30) / 4] & 0x3f);
    if (bits < 25 || bits > 48) return 0;
    int level = 4 - int((bits - 12 + 8) / 9);
    uint64_t table = ttbr & 0x0000fffffffff000ull, desc = 0;
    for (; level <= 3; ++level) {
        const unsigned shift = 12 + 9 * unsigned(3 - level);
        if (!physRead64(table + ((va >> shift) & 0x1ff) * 8, &desc) || !(desc & 1)) return 0;
        if (level == 3 || !(desc & 2)) {*pa = (desc & 0x0000fffffffff000ull & ~((uint64_t(1) << shift) - 1)) | (va & ((uint64_t(1) << shift) - 1)); return desc;}
        table = desc & 0x0000fffffffff000ull;
    }
    return 0;
}
uint32_t gpuFsr() {
    // Context bank 0 FSR (ARM SMMUv2: banks follow 2^(NUMPAGENDXB+1) global pages; FSR at +0x58).
    const uint32_t id1 = native_gpu_context.id1;
    if (!gSmmuMap || !id1) return 0xdead;
    const size_t page = (id1 >> 31) ? 0x10000 : 0x1000, bank0 = page << (((id1 >> 28) & 7) + 1);
    if (bank0 + 0x60 > kSmmuWindow) return 0xdead;
    return *reinterpret_cast<volatile uint32_t *>(gSmmuMap->getVirtualAddress() + bank0 + 0x58);
}
void gpuSmmuFault(uint32_t *fsr, uint64_t *far, uint32_t *fsynr) {
    if (fsr) *fsr = 0xdeadu;
    if (far) *far = 0ull;
    if (fsynr) *fsynr = 0u;
    const uint32_t id1 = native_gpu_context.id1;
    if (!gSmmuMap || !id1) return;
    const size_t page = (id1 >> 31) ? 0x10000 : 0x1000, bank0 = page << (((id1 >> 28) & 7) + 1);
    if (bank0 + 0x6c > kSmmuWindow) return;
    const uintptr_t cb = gSmmuMap->getVirtualAddress() + bank0;
    const uint32_t rFsr = *reinterpret_cast<volatile uint32_t *>(cb + 0x58);
    const uint32_t rFarLo = *reinterpret_cast<volatile uint32_t *>(cb + 0x60);
    const uint32_t rFarHi = *reinterpret_cast<volatile uint32_t *>(cb + 0x64);
    const uint32_t rFsynr = *reinterpret_cast<volatile uint32_t *>(cb + 0x68);
    if (fsr) *fsr = rFsr;
    if (far) *far = (uint64_t(rFarHi) << 32) | rFarLo;
    if (fsynr) *fsynr = rFsynr;
}
void cpRow(const char *what) {
    // C<stage><what> R<RBBM_STATUS> I<INT_0_STATUS> F<CP_HW_FAULT> r<RPTR>/<WPTR> m<shadow rptr>/<fence> s<CB0 FSR>
    static const char kFmtCp[] GP_RO_CONST = "C%u%s R%x I%x F%x r%x/%x m%x/%x s%x";
    char row[64];
    const volatile uint32_t *mem = reinterpret_cast<const volatile uint32_t *>(gGpuCpu[2]);
    snprintf(row, sizeof row, kFmtCp, native_gpu_cp[0], what, gpuRd(A740_RBBM_STATUS),
             gpuRd(A740_RBBM_INT_0_STATUS), gpuRd(A740_CP_HW_FAULT), gpuRd(A740_CP_RB_RPTR), gpuRd(A740_CP_RB_WPTR),
             mem ? mem[0] : 0, mem ? mem[1] : 0, gpuFsr());
    setRow(7, row);
}
// SIP SMC (qcom_scm-smc.c): x0 function, x1 arginfo, x2.. arguments. QCOM_SCM_INTERRUPTED (1) resumes with x0 = 1 and
// the returned x6 (ARM_SMCCC_QUIRK_QCOM_A6); QCOM_SCM_V2_EBUSY (-12) retries after 30 ms, at most 20 times. WAITQ_SLEEP
// (2) needs the SCM wait-queue interrupt, which is not wired here, so it is returned to the caller as is. A yielding call holds
// the board's SCM lock (ShengScm.h) from its first SMC through its resumes, dropped for the busy pause.
struct ScmRes {int64_t a0; uint64_t a1; uint32_t ms, resumes;};
ScmRes scmCall(uint64_t fn, uint64_t arginfo, uint64_t p0, uint64_t p1, uint64_t p2, uint64_t p3 = 0) {
    uint64_t first = fn, a6 = 0;
    const uint64_t start = ringNow(nullptr);
    const bool yielding = sheng_scm_yielding(fn);
    auto done = [&](int64_t a0, uint64_t a1, unsigned resumes) {
        if (yielding) sheng_scm_unlock();
        return ScmRes{a0, a1, uint32_t((ringNow(nullptr) - start) / 1000), resumes};
    };
    if (yielding) sheng_scm_lock();
    for (unsigned resume = 0, busy = 0; resume < 10000;) {
        register uint64_t x0 asm("x0") = first, x1 asm("x1") = arginfo, x2 asm("x2") = p0, x3 asm("x3") = p1;
        register uint64_t x4 asm("x4") = p2, x5 asm("x5") = p3, x6 asm("x6") = a6, x7 asm("x7") = 0;
        asm volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                     :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
        if (x0 == 1) {first = 1; a6 = x6; ++resume; continue;}
        if (int64_t(x0) == -12 && busy++ < 20) {
            first = fn; a6 = 0;
            if (yielding) sheng_scm_unlock();
            IOSleep(30);
            if (yielding) sheng_scm_lock();
            continue;
        }
        return done(int64_t(x0), x1, resume);
    }
    return done(-1000, 0, 10000);
}
// ARM_SMCCC_CALL_VAL(STD, SMC_64, OWNER_SIP, svc << 8 | cmd).
constexpr uint64_t kScmPil(uint32_t cmd) {return 0x42000000u | (0x02u << 8) | cmd;}
constexpr uint32_t kGpuPasId = 13;                                     // a6xx_gpu.h GPU_PAS_ID
constexpr uint64_t kZapPhys = 0x9b09a000, kZapBytes = 0x2000;          // sm8550.dtsi gpu_micro_code_mem
NativeAdrenoMemory gZapMetadata;
extern "C" {
// stage, init a0/result, mem_setup a0/result, auth a0/result, secure-mode fence result
int32_t native_gpu_zap[8];
// per SMC (init, mem_setup, auth): milliseconds and INTERRUPTED resumes; free pages before the zap and 2 s after its last step
uint32_t native_gpu_zap_cost[6], native_gpu_zap_free[2];
extern unsigned int vm_page_free_count __attribute__((weak));
}
uint32_t rd32le(const uint8_t *p) {return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;}
uint16_t rd16le(const uint8_t *p) {return uint16_t(p[0] | p[1] << 8);}
unsigned zapLimit() {
    // gpu-zap: 0 off, 1 through init_image, 2 through mem_setup and the segment copy, 3 through auth_and_reset,
    // 4 (default) also CP_SET_SECURE_MODE 0. int-019 (0) reached the desktop and int-017 (4) did not.
    unsigned zap = 4;
    PE_parse_boot_argn("gpu-zap", &zap, sizeof zap);
    return zap;
}
void zapRow() {
    // Z<stage>/<limit> i<init a0>.<ms>.<resumes> m<mem_setup ...> a<auth ...> s<secure fence> f<free pages delta>
    static const char kFmtZap[] GP_RO_CONST = "Z%d/%u i%d.%u.%u m%d.%u.%u a%d.%u.%u s%d f%d";
    char row[64];
    const int32_t *z = native_gpu_zap;
    const uint32_t *c = native_gpu_zap_cost;
    snprintf(row, sizeof row, kFmtZap, z[0], zapLimit(), z[1], c[0] & 0xffff,
             c[0] >> 16, z[3], c[1] & 0xffff, c[1] >> 16, z[5], c[2] & 0xffff, c[2] >> 16, z[7],
             int32_t(native_gpu_zap_free[1] - native_gpu_zap_free[0]));
    setRow(2, row);
}
void zapEnd() {
    /* Do not stall GPU/Display publication for 2 s after CP_SET_SECURE_MODE 0. */
    native_gpu_zap_free[1] = &vm_page_free_count ? vm_page_free_count : 0;
    zapRow();
}
void zapAndSecure() {
    int32_t *z = native_gpu_zap;
    native_gpu_zap_free[0] = native_gpu_zap_free[1] = &vm_page_free_count ? vm_page_free_count : 0;
    z[0] = 1; zapRow();
    const uint8_t *fw = &native_adreno_zap_image_size ? native_adreno_zap_image : nullptr;
    const uint64_t size = fw ? native_adreno_zap_image_size : 0;
    // mdt_header_valid: ELF32 magic, 32-byte program headers inside the file; qcom_mdt_read_metadata: >= 2 headers, the
    // first not PT_LOAD, a hash segment (p_flags type 2 in bits 24..26).
    if (size < 52 || fw[0] != 0x7f || fw[1] != 'E' || fw[2] != 'L' || fw[3] != 'F' || fw[4] != 1) {z[0] = -1; zapRow(); return;}
    const uint32_t phoff = rd32le(fw + 28);
    const unsigned phent = rd16le(fw + 42), phnum = rd16le(fw + 44);
    if (phent != 32 || phnum < 2 || phnum > 16 || phoff + uint64_t(phnum) * 32 > size) {z[0] = -2; zapRow(); return;}
    auto ph = [&](unsigned i, unsigned field) {return rd32le(fw + phoff + i * 32 + field * 4);};   // type off va pa filesz memsz flags
    if (ph(0, 0) == 1) {z[0] = -3; zapRow(); return;}
    unsigned hash = 0;
    for (unsigned i = 1; i < phnum && !hash; ++i) if (((ph(i, 6) >> 24) & 7) == 2) hash = i;
    if (!hash) {z[0] = -4; zapRow(); return;}
    uint64_t lo = ~0ull, hi = 0;
    bool relocate = false;
    for (unsigned i = 0; i < phnum; ++i) {
        if (ph(i, 0) != 1 || ((ph(i, 6) >> 24) & 7) == 2 || !ph(i, 5)) continue;   // mdt_phdr_loadable
        if (ph(i, 6) & (1u << 27)) relocate = true;
        lo = lo < ph(i, 3) ? lo : ph(i, 3);
        const uint64_t end = (uint64_t(ph(i, 3)) + ph(i, 5) + 0xfff) & ~0xfffull;
        hi = hi > end ? hi : end;
    }
    if (lo >= hi || hi - lo > kZapBytes) {z[0] = -5; zapRow(); return;}
    const uint64_t ehdr = ph(0, 4), hashBytes = ph(hash, 4), hashOff = ph(hash, 1);
    if (ehdr > size || hashOff + hashBytes > size || ehdr + hashBytes > 0x4000) {z[0] = -6; zapRow(); return;}
    // Metadata: physically contiguous, PAGE_SIZE aligned, pushed to the point of coherency (Linux: dma_alloc_coherent).
    z[0] = 2; zapRow();
    const size_t metaBytes = size_t((ehdr + hashBytes + uint64_t(PAGE_SIZE) - 1u) & ~(uint64_t(PAGE_SIZE) - 1u));
    if (gZapMetadata.allocate(metaBytes, 40, true, metaBytes) || gZapMetadata.spanCount() != 1) {z[0] = -7; zapRow(); return;}
    uint8_t *meta = static_cast<uint8_t *>(gZapMetadata.mapping());
    for (uint64_t i = 0; i < ehdr; ++i) meta[i] = fw[i];
    for (uint64_t i = 0; i < hashBytes; ++i) meta[ehdr + i] = fw[hashOff + i];
    if (gZapMetadata.publishForDevice(0, metaBytes, true)) {z[0] = -8; zapRow(); return;}
    // qcom_scm_pas_init_image: ARGS(2, VAL, RW).
    z[0] = 3; zapRow();
    ScmRes r = scmCall(kScmPil(0x01), 2 | (2u << 6), kGpuPasId, gZapMetadata.spans()[0].physical, 0);
    z[1] = int32_t(r.a0 ? r.a0 : int64_t(r.a1)); native_gpu_zap_cost[0] = (r.ms & 0xffff) | (r.resumes << 16);
    if (r.a0 || r.a1 || zapLimit() < 2) {zapEnd(); return;}
    if (!relocate) z[3] = -99;   // m-99: no relocatable segment, so mem_setup was not called
    if (relocate) {
        // qcom_scm_pas_mem_setup: ARGS(3).
        z[0] = 4; zapRow();
        r = scmCall(kScmPil(0x02), 3, kGpuPasId, kZapPhys, hi - lo);
        z[3] = int32_t(r.a0 ? r.a0 : int64_t(r.a1)); native_gpu_zap_cost[1] = (r.ms & 0xffff) | (r.resumes << 16);
        if (r.a0 || r.a1) {zapEnd(); return;}
    }
    // qcom_mdt_load_no_init into the reserved region (relocatable: offsets from the lowest segment address).
    z[0] = 5; zapRow();
    {
        const uint64_t zapPageOff = kZapPhys & (uint64_t(PAGE_SIZE) - 1u);
        const uint64_t zapMapSize = (kZapBytes + zapPageOff + uint64_t(PAGE_SIZE) - 1u) & ~(uint64_t(PAGE_SIZE) - 1u);
        IODeviceMemory *m = IODeviceMemory::withRange(kZapPhys - zapPageOff, zapMapSize);
        OSSharedPtr<IOMemoryMap> map;
        if (m) {map = OSSharedPtr<IOMemoryMap>(m->map(kIOMapAnywhere | kIOMapWriteCombineCache), OSNoRetain); m->release();}
        if (!map) {z[0] = -9; zapRow(); return;}
        volatile uint8_t *region = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress() + zapPageOff);
        const uint64_t base = relocate ? lo : kZapPhys;
        for (unsigned i = 0; i < phnum; ++i) {
            if (ph(i, 0) != 1 || ((ph(i, 6) >> 24) & 7) == 2 || !ph(i, 5)) continue;
            const uint64_t at = uint64_t(ph(i, 3)) - base, file = ph(i, 4), mem = ph(i, 5), off = ph(i, 1);
            if (ph(i, 3) < base || at + mem > kZapBytes || file > mem || off + file > size) {z[0] = -10; zapRow(); return;}
            for (uint64_t b = 0; b < file; ++b) region[at + b] = fw[off + b];
            for (uint64_t b = file; b < mem; ++b) region[at + b] = 0;
        }
        __asm__ volatile("dsb sy" ::: "memory");
    }   // the CPU view is gone before TZ takes the region
    if (zapLimit() < 3) {zapEnd(); return;}
    // qcom_scm_pas_auth_and_reset: ARGS(1).
    z[0] = 6; zapRow();
    r = scmCall(kScmPil(0x05), 1, kGpuPasId, 0, 0);
    z[5] = int32_t(r.a0 ? r.a0 : int64_t(r.a1)); native_gpu_zap_cost[2] = (r.ms & 0xffff) | (r.resumes << 16);
    if (r.a0 || r.a1 || zapLimit() < 4) {zapEnd(); return;}
    // hw_init after a successful zap load: CP_SET_SECURE_MODE (0x66) 0, then idle.
    z[0] = 7; zapRow();
    uint32_t words[2] = {};
    uint32_t fence = 0, seen = 0;
    if (AdrenoPM4Type7(0x66, 1, &words[0]) != AdrenoPM4Success || gRing.submit(words, 2, &fence)) {z[0] = -11; zapRow(); return;}
    const NativeAdrenoRingClock clock{nullptr, ringNow, ringIdle};
    z[7] = int32_t(gRing.wait(fence, &clock, 200000, &seen));
    z[0] = z[7] ? 8 : 9;   // 9: TZ authenticated the zap shader and the CP left secure mode
    zapEnd();
}
extern "C" {
// GPU interrupt (row 3): attach status, GICD readback, handled interrupts, OR of the INT_0_STATUS words they cleared
uint32_t native_gpu_irq[6];
IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context, uint32_t *readback,
                           uint64_t *router) __attribute__((weak));
IOReturn armcpu_spi_mask(uint32_t intid, bool masked) __attribute__((weak));
extern volatile uint64_t armcpu_spi_unhandled __attribute__((weak));
}
volatile uint32_t gIrqLast, gIrqSeen, gIrqEmpty;
static thread_call_t gPreemptCall;
static thread_call_t gFaultLogCall;
bool gFaultIrqEnabled = true;
// Fault/error bits in A7XX_INT_MASK (0x33d283c2): AHB(1), ATB_ASYNC(6), GPC(7), CP_HW(9),
// ATB_BUS(22), HANG(23), UCHE_OOB(24), UCHE_TRAP(25), TSB_WRITE(28), FUSE(29).
constexpr uint32_t kGpuFaultIrqMask =
    (1u << 1) | (1u << 6) | (1u << 7) | (1u << 9) |
    (1u << 22) | (1u << 23) | (1u << 24) | (1u << 25) | (1u << 28) | (1u << 29);
static void finishPreemption(thread_call_param_t, thread_call_param_t) {
    (void)native_adreno_preempt_irq();
}
static void logFaultIrq(thread_call_param_t, thread_call_param_t) {
    const uint32_t cnt = native_gpu_fault_irq[0];
    const uint32_t st = native_gpu_fault_irq[1];
    const uint32_t gx = native_gpu_fault_irq[3];
    const uint32_t ao = native_gpu_fault_irq[4];
    const uint32_t ahb = native_gpu_fault_irq[5];
    const uint32_t rp = native_gpu_fault_irq[6];
    const uint32_t fn = native_gpu_fault_irq[7];
    uint32_t rbbm = 0xdeadbeefu, cpInt = 0xdeadbeefu, cpFault = 0xdeadbeefu, cpProt = 0xdeadbeefu;
    uint32_t fsr = 0xdeadu, fsynr = 0u;
    uint64_t far = 0ull;
    const bool needOob = ifpcFlag(kIfpcFlagWanted);
    const bool oobHeld = !needOob || boardOobAcquire(nullptr);
    if (oobHeld && sheng_gpu_ifpc_gx_live_ready(&kIfpcOps, nullptr) == 0) {
        rbbm = gpuRd(A740_RBBM_STATUS);
        cpInt = gpuRd(0x0823);
        cpFault = gpuRd(A740_CP_HW_FAULT);
        cpProt = gpuRd(0x0824);
        gpuSmmuFault(&fsr, &far, &fsynr);
    }
    if (needOob && oobHeld) boardOobRelease(nullptr);
    static const char kFmtFault[] GP_RO_CONST =
        "fault-irq #%u st=%x gx=%x ao=%x ahb=%x r0=%x/%x f=%x R=%x cpi=%x cpf=%x prot=%x";
    char text[160];
    snprintf(text, sizeof text, kFmtFault, cnt, st, gx, ao, ahb, rp, gRing.writePointer(), fn,
             rbbm, cpInt, cpFault, cpProt);
    IOLog("[adreno fault-irq] %s\n", text);
    if (&native_gpu_trace_record) {
        uint64_t values[12] = {};
        strlcpy(reinterpret_cast<char *>(&values[1]), text, sizeof(values) - sizeof(values[0]));
        native_gpu_trace_record(65u /* GpuTraceProblem */, 0, values, 12);
    }
    static const char kFmtFaultSmmu[] GP_RO_CONST =
        "fault-irq #%u smmu fsr=%x far=%llx fsynr=%x";
    char smmuText[88];
    snprintf(smmuText, sizeof smmuText, kFmtFaultSmmu, cnt, fsr, (unsigned long long)far, fsynr);
    IOLog("[adreno fault-irq] %s\n", smmuText);
    if (&native_gpu_trace_record) {
        uint64_t values[12] = {};
        strlcpy(reinterpret_cast<char *>(&values[1]), smmuText, sizeof(values) - sizeof(values[0]));
        native_gpu_trace_record(65u /* GpuTraceProblem */, 0, values, 12);
    }
    flushBootLogNow();
}
static uint32_t gBlockedIrqStreak;
static inline void unmaskGpuIrqPaired() {
    if (__atomic_load_n(&gGpuIrqMasked, __ATOMIC_ACQUIRE) == 0u) return;
    if (sheng_gpu_ifpc_gx_live_ready(&kIfpcOps, nullptr) != 0) return;
    const boolean_t irqPrev = gpuIrqMaskLockAcquire();
    gBlockedIrqStreak = 0u;
    if (__atomic_load_n(&gGpuIrqMasked, __ATOMIC_RELAXED) != 0u) {
        __atomic_store_n(&gGpuIrqMasked, 0u, __ATOMIC_RELEASE);
        if (gIrqAttached && armcpu_spi_mask) (void)armcpu_spi_mask(332u, false);
    }
    gpuIrqMaskLockRelease(irqPrev);
}
static void recordFaultIrqBlocked(uint32_t sentinel) {
    const uint32_t drops = native_gpu_ifpc[8] + 1u;
    native_gpu_ifpc[8] = drops;
    const boolean_t irqPrev = gpuIrqMaskLockAcquire();
    const uint32_t streak = gBlockedIrqStreak + 1u;
    gBlockedIrqStreak = streak;
    if (streak >= 4u && armcpu_spi_mask) {
        // SPI 332 is level-triggered; once GX/AHB stays fenced/collapsed across 4 consecutive
        // deliveries, mask it in GICD so EL1 does not livelock re-entering gpuIrq() before logs flush.
        __atomic_store_n(&gGpuIrqMasked, 1u, __ATOMIC_RELEASE);
        (void)armcpu_spi_mask(332u, true);
    }
    gpuIrqMaskLockRelease(irqPrev);
    if (!gFaultIrqEnabled || drops > 4u) return;
    uint32_t gx = 0xdeadbeefu, ao = 0xdeadbeefu, ahb = 0xdeadbeefu;
    gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuCore, kGxStatus, &gx);
    gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuCore, kGmuReg(0x23b03), &ao);
    gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuCore, kGmuReg(0x23b13), &ahb);
    native_gpu_fault_irq[0] = native_gpu_fault_irq[0] + 1u;
    native_gpu_fault_irq[1] = sentinel;
    native_gpu_fault_irq[3] = gx;
    native_gpu_fault_irq[4] = ao;
    native_gpu_fault_irq[5] = ahb;
    const volatile uint32_t *m0 = reinterpret_cast<const volatile uint32_t *>(gGpuCpu[2]);
    native_gpu_fault_irq[6] = m0 ? m0[0] : 0u;
    native_gpu_fault_irq[7] = m0 ? m0[1] : 0u;
    __asm__ volatile("dsb sy" ::: "memory");
    if (gFaultLogCall) thread_call_enter(gFaultLogCall);
}
bool ringPendingNoMmio() {
    const volatile uint32_t *m0 = reinterpret_cast<const volatile uint32_t *>(gGpuCpu[2]);
    if (m0 && (m0[0] != gRing.writePointer() || m0[1] != gRing.lastSubmitted())) return true;
    if (gPreemptWanted) {
        const volatile uint32_t *m1 = reinterpret_cast<const volatile uint32_t *>(gGpuCpu[10]);
        if (m1 && (m1[0] != gRing1.writePointer() || m1[1] != gRing1.lastSubmitted())) return true;
    }
    return false;
}
void gpuIrq(void *) {
    // a6xx_irq: verify live GX power/clock and live AO AHB fence status even when gIfpc.active == 0
    // (gpu-ifpc=0 or load-paused IFPC) so a wedged/fenced GX bus never stalls this CPU core in EL1.
    __atomic_fetch_add(&gIfpc.raw_readers, 1u, __ATOMIC_SEQ_CST);
    const bool ifpc = __atomic_load_n(&gIfpc.active, __ATOMIC_SEQ_CST) != 0u;
    if (ifpc) {
        rawReaderRelease();
        if (ifpcKeepaliveAcquire() != 0) {
            recordFaultIrqBlocked(0xdead0001u);
            return;
        }
        if (sheng_gpu_ifpc_gx_live_ready(&kIfpcOps, nullptr) != 0) {
            (void)ifpcKeepaliveRelease();
            recordFaultIrqBlocked(0xdead0002u);
            return;
        }
    } else if (sheng_gpu_ifpc_gx_live_ready(&kIfpcOps, nullptr) != 0) {
        rawReaderRelease();
        recordFaultIrqBlocked(0xdead0003u);
        return;
    }
    const uint32_t status = gpuRd(A740_RBBM_INT_0_STATUS);
    gBlockedIrqStreak = 0u;
    if (status) gpuWr(A740_RBBM_INT_CLEAR_CMD, status);
    gIrqLast = status;
    gIrqSeen = gIrqSeen | status;
    gIrqCount = gIrqCount + 1;
    gIrqEmpty = status ? 0 : gIrqEmpty + 1;
    if (gIrqEmpty > 100000) gpuWr(A740_RBBM_INT_0_MASK, 0);
    bool scheduleFaultLog = false;
    if (gFaultIrqEnabled && (status & kGpuFaultIrqMask)) {
        const uint32_t n = native_gpu_fault_irq[0] + 1u;
        native_gpu_fault_irq[0] = n;
        native_gpu_fault_irq[1] = status;
        native_gpu_fault_irq[2] = native_gpu_fault_irq[2] | status;
        uint32_t gx = 0xdeadbeefu, ao = 0xdeadbeefu, ahb = 0xdeadbeefu;
        gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuCore, kGxStatus, &gx);
        gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuCore, kGmuReg(0x23b03), &ao);
        gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuCore, kGmuReg(0x23b13), &ahb);
        native_gpu_fault_irq[3] = gx;
        native_gpu_fault_irq[4] = ao;
        native_gpu_fault_irq[5] = ahb;
        const volatile uint32_t *m0 = reinterpret_cast<const volatile uint32_t *>(gGpuCpu[2]);
        native_gpu_fault_irq[6] = m0 ? m0[0] : 0u;
        native_gpu_fault_irq[7] = m0 ? m0[1] : 0u;
        __asm__ volatile("dsb sy" ::: "memory");
        if (n >= 4u) gpuWr(A740_RBBM_INT_0_MASK, 0x33d283c2u & ~kGpuFaultIrqMask);
        scheduleFaultLog = (gFaultLogCall != nullptr);
    }
    if (ifpc) (void)ifpcKeepaliveRelease();
    else rawReaderRelease();
    if (scheduleFaultLog) thread_call_enter(gFaultLogCall);
    // The CP finished a context switch (RBBM_INT_0_MASK bit 8, CP_SW, as a6xx_irq's a6xx_preempt_irq): the driver gives the ring the
    // CP moved to its write pointer. Every other source keeps the fence waiters' own polling.
    if (status & (1u << 8)) {
        native_gpu_preempt[1] = native_gpu_preempt[1] + 1;   // CP_SW interrupts seen, whether or not a switch was in flight
        native_gpu_preempt[2] = status;
        // Completing a switch takes the submission mutex. Even its unlock can
        // wake a waiter and use the interrupted thread's turnstile state.
        if (gPreemptCall) thread_call_enter(gPreemptCall);
    }
    // The driver's completion pass retires finished jobs and wakes the waiters whose fence the CP wrote (bit 20) or whose ring
    // switch ended (bit 8). The wakeup below serves this file's own waits and the driver's timed pause (gpu-fence-wake=0).
    if (native_adreno_gpu_interrupt) native_adreno_gpu_interrupt(status);
    thread_wakeup(event_t(&gIrqCount));
}
bool cpFence(const uint32_t *words, size_t count) {
    uint32_t fence = 0, seen = 0;
    if (gRing.submit(words, count, &fence)) return false;
    const NativeAdrenoRingClock clock{nullptr, ringNow, ringIdle};
    return !gRing.wait(fence, &clock, 200000, &seen);
}
void irqAndTimer() {
    // int-017..022 qualified the always-on counter (19.2 MHz against CNTVCT) and found SPI 300 disabled in GICD: ArmCpu's
    // distributor init disables every SPI. Now the line is attached for real.
    char row[64];
    uint32_t *q = native_gpu_irq;
    // GPU bulk copy: CP_MEMCPY (0x75: dwords, src lo/hi, dst lo/hi) of 1023 dwords of the SQE buffer to scratch+4, then
    // CP_WAIT_MEM_WRITES (0x12) and the fence; the CPU compares every dword. M<matching dwords> or M-1 when the fence failed.
    uint32_t words[8] = {};
    const uint64_t src = gGpuBuffers[0].iova, dst = gGpuBuffers[4].iova + 4;
    volatile uint32_t *scratch = reinterpret_cast<volatile uint32_t *>(gGpuCpu[4]);
    for (unsigned i = 1; i < 1024; ++i) scratch[i] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    int matched = -100;
    if (AdrenoPM4Type7(0x75, 5, &words[0]) == AdrenoPM4Success && AdrenoPM4Type7(0x12, 0, &words[6]) == AdrenoPM4Success) {
        words[1] = 1023; words[2] = uint32_t(src); words[3] = uint32_t(src >> 32); words[4] = uint32_t(dst);
        words[5] = uint32_t(dst >> 32);
        if (!cpFence(words, 7)) matched = -1;
        else {
            const volatile uint32_t *sqe = reinterpret_cast<const volatile uint32_t *>(gGpuCpu[0]);
            matched = 0;
            for (unsigned i = 0; i < 1023; ++i) matched += scratch[1 + i] == sqe[i];
        }
    }
    // SPI 300 (sm8550.dtsi gpu interrupts, IRQ_TYPE_LEVEL_HIGH) = INTID 332. The memcpy fence left CP_CACHE_FLUSH_TS (bit 20)
    // set, so a working line fires as soon as it is enabled; one more fence (CP_NOP) must fire it again.
    uint32_t readback = 0;
    uint64_t router = ~0ull;
    if (&native_adreno_preempt_irq && !gPreemptCall)
        gPreemptCall = thread_call_allocate_with_options(finishPreemption, nullptr,
            THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE);
    if (!gFaultLogCall)
        gFaultLogCall = thread_call_allocate_with_options(logFaultIrq, nullptr,
            THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE);
    if (!gIfpcDrainCall)
        gIfpcDrainCall = thread_call_allocate_with_options(ifpcDrainFinish, nullptr,
            THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE);
    {
        unsigned faultIrq = 1;
        static const char kArgFaultIrq[] GP_RO_CONST = "gpu-fault-irq";
        PE_parse_boot_argn(kArgFaultIrq, &faultIrq, sizeof faultIrq);
        gFaultIrqEnabled = (faultIrq != 0);
    }
    q[0] = armcpu_spi_attach ? uint32_t(armcpu_spi_attach(332, false, gpuIrq, nullptr, &readback, &router)) : 0xdead;
    gIrqAttached = q[0] == 0;
    q[1] = readback;
    IOSleep(20);
    q[2] = gIrqCount;
    uint32_t nop = 0;
    const bool fenced = AdrenoPM4Type7(0x10, 0, &nop) == AdrenoPM4Success && cpFence(&nop, 1);
    IOSleep(20);
    q[3] = gIrqCount;
    q[4] = gIrqSeen;
    q[5] = gpuRd(A740_RBBM_INT_0_STATUS);
    // I a<attach IOReturn> b<group|enabled<<1|edge<<2|prio<<8> r<IROUTER> n<after attach>/<after a fence><fence ok>
    //   l<seen status> s<status now> M<copied dwords>
    snprintf(row, sizeof row, "I a%x b%x r%llx n%u/%u%c l%x s%x M%d", q[0], q[1], (unsigned long long)router, q[2], q[3],
             fenced ? '+' : '-', q[4], q[5], matched);
    setRow(3, row);
}

// Heap-allocated rather than file-scope globals so their non-zero default member initializers do not bloat native __DATA.
NativeAdrenoSubmit *gSubmit = nullptr;
NativeAdrenoUserClient *gClient = nullptr;
NativeAdrenoSubmit *ensureSubmit() {
    if (!gSubmit) gSubmit = new NativeAdrenoSubmit;
    return gSubmit;
}
// NativeAdrenoAbiSubmit is about 3.9 KiB at 160 buffers: as a local it pushed the self-test frames (userClientTest with the
// inlined ucRound/ucStress, wrapperRound) past 4 KiB and into ___chkstk_darwin. Each use takes a zeroed heap copy (the same
// value as `NativeAdrenoAbiSubmit submit{}`), freed when it goes out of scope.
struct AbiSubmitScratch {
    NativeAdrenoAbiSubmit *p = static_cast<NativeAdrenoAbiSubmit *>(IOMallocZeroData(sizeof(NativeAdrenoAbiSubmit)));
    AbiSubmitScratch() = default;
    AbiSubmitScratch(const AbiSubmitScratch &) = delete;
    AbiSubmitScratch &operator=(const AbiSubmitScratch &) = delete;
    ~AbiSubmitScratch() {if (p) IOFreeData(p, sizeof(NativeAdrenoAbiSubmit));}
};
extern "C" {
// open, query, then per round: alloc/map status, submit, wait, verified words (of 4), cpu map/unmap, frees, GFSR
uint32_t native_gpu_uc[16];
}
volatile uint32_t gUcCalls, gWCalls;
IOReturn ucCall(uint32_t method, const void *in, void *out) {
    // Position marker before each call, so a stall leaves the call on screen: U m<method> n<call number>
    char mark[64];
    gUcCalls = gUcCalls + 1;
    snprintf(mark, sizeof mark, "U run m%u n%u", method, gUcCalls);
    setRow(6, mark);
    if (!gClient) return kIOReturnNotOpen;
    const NativeAdrenoRingClock clock{nullptr, ringNow, ringIdle};
    const size_t os = NativeAdrenoUserClient::outputSize(method);
    return gClient->dispatch(method, in, NativeAdrenoUserClient::inputSize(method), os ? out : nullptr, os, &clock);
}
// One round through the user-client dispatch only: two buffer objects (an indirect buffer, a target), mapped at fresh GPU
// addresses, the IB writing three known dwords into the target with CP_MEM_WRITE, submitted, waited on by the CP timestamp
// fence, read back by the CPU, cpu-mapped/unmapped, then unmapped and freed (live SMMU unmap + TLB invalidate).
// Returns the matching dwords (of 4: three written, one untouched) or -1.
int ucRound(unsigned round, uint64_t ibIova, uint64_t tgtIova, uint32_t pattern, IOReturn &err, int &errAt, int &ok, int &n) {
    auto step = [&](IOReturn s) {
        const int idx = n++;
        if (!s) ++ok;
        else if (!err) {err = s; errAt = idx;}
        return !s;
    };
    NativeAdrenoAbiBoAlloc alloc{4096, 12, 0};
    NativeAdrenoAbiBoAllocReply ib{}, tgt{};
    if (!step(ucCall(NativeAdrenoMethodBoAlloc, &alloc, &ib)) || !step(ucCall(NativeAdrenoMethodBoAlloc, &alloc, &tgt))) return -1;
    NativeAdrenoAbiBoMap mapIb{ib.handle, ibIova, 1, 0, 2, 0}, mapTgt{tgt.handle, tgtIova, 3, 0, 2, 0};
    NativeAdrenoAbiBoMapReply r1{}, r2{};
    if (!step(ucCall(NativeAdrenoMethodBoMap, &mapIb, &r1)) || !step(ucCall(NativeAdrenoMethodBoMap, &mapTgt, &r2))) return -1;
    NativeAdrenoMemory *ibMem = gClient ? gClient->memoryOf(ib.handle) : nullptr;
    NativeAdrenoMemory *tgtMem = gClient ? gClient->memoryOf(tgt.handle) : nullptr;
    if (!ibMem || !tgtMem) {step(kIOReturnNotFound); return -1;}
    volatile uint32_t *iw = static_cast<volatile uint32_t *>(ibMem->mapping()), *tw = static_cast<volatile uint32_t *>(tgtMem->mapping());
    for (unsigned i = 0; i < 1024; ++i) tw[i] = 0xdeadbeef;
    const uint32_t values[3] = {pattern, ~pattern, 0x600d0000u | round};
    uint32_t words[12];
    for (unsigned i = 0; i < 3; ++i) {
        if (AdrenoPM4Type7(0x3d, 3, &words[i * 4]) != AdrenoPM4Success) {step(kIOReturnInternalError); return -1;}
        words[i * 4 + 1] = uint32_t(tgtIova + i * 4); words[i * 4 + 2] = uint32_t(tgtIova >> 32); words[i * 4 + 3] = values[i];
    }
    for (unsigned i = 0; i < 12; ++i) iw[i] = words[i];
    if (!step(ibMem->publishForDevice(0, 4096, false)) || !step(tgtMem->publishForDevice(0, 4096, true))) return -1;
    AbiSubmitScratch scratch;
    NativeAdrenoAbiSubmitReply sr{};
    int matched = -1;
    if (scratch.p) {
        scratch.p->buffer_count = 1;
        scratch.p->buffers[0] = {ib.handle, ibIova, sizeof words};
    }
    if ((scratch.p || step(kIOReturnNoMemory)) && step(ucCall(NativeAdrenoMethodSubmit, scratch.p, &sr))) {
        NativeAdrenoAbiWaitFence wait{sr.fence, 200000000ull};
        if (step(ucCall(NativeAdrenoMethodWaitFence, &wait, nullptr)) && step(tgtMem->acquireDeviceWrites(0, 4096))) {
            matched = (tw[0] == values[0]) + (tw[1] == values[1]) + (tw[2] == values[2]) + (tw[3] == 0xdeadbeef);
        }
    }
    NativeAdrenoAbiBoCpuMap cm{tgt.handle};
    NativeAdrenoAbiBoCpuMapReply cr{};
    if (step(ucCall(NativeAdrenoMethodBoCpuMap, &cm, &cr))) {
        NativeAdrenoAbiBoCpuUnmap cu{tgt.handle, cr.token, 0};
        step(ucCall(NativeAdrenoMethodBoCpuUnmap, &cu, nullptr));
    }
    NativeAdrenoAbiBoFree f1{ib.handle}, f2{tgt.handle};
    step(ucCall(NativeAdrenoMethodBoFree, &f1, nullptr));
    step(ucCall(NativeAdrenoMethodBoFree, &f2, nullptr));
    return matched;
}
// Limits and paths the Vulkan driver depends on, driven through the same dispatch entry: many live objects (the table was 64),
// one big buffer spread over many physical spans, a burst of submissions with no waits (the kernel has eight job slots and
// must retire finished ones itself; the userspace backend waits on the oldest fence when it sees Busy), and a wait on a fence
// whose job was already retired. Row 7 (48 bytes): "K a<mapped of 200> f<freed> L<large alloc status> s<spans of the 16 MiB BO>
// v<big words ok of 2> J<jobs of 20> y<busy retries> m<burst result matches> r<retired-fence wait status> t<big map ms>".
void ucStress() {
    char row[64];
    constexpr unsigned kMany = 200;
    static uint64_t handles[kMany];
    unsigned mapped = 0, freed = 0;
    NativeAdrenoAbiBoAlloc alloc{4096, 12, 0};
    for (unsigned i = 0; i < kMany; ++i) {
        NativeAdrenoAbiBoAllocReply reply{};
        if (ucCall(NativeAdrenoMethodBoAlloc, &alloc, &reply) || !reply.handle) break;
        handles[i] = reply.handle;
        NativeAdrenoAbiBoMap map{reply.handle, 0x30000000ull + uint64_t(i) * 0x2000, 3, 0, 2, 0};
        NativeAdrenoAbiBoMapReply mr{};
        if (ucCall(NativeAdrenoMethodBoMap, &map, &mr)) {
            NativeAdrenoAbiBoFree f{reply.handle};
            ucCall(NativeAdrenoMethodBoFree, &f, nullptr);
            break;
        }
        ++mapped;
    }
    for (unsigned i = 0; i < mapped; ++i) {
        NativeAdrenoAbiBoFree f{handles[i]};
        if (!ucCall(NativeAdrenoMethodBoFree, &f, nullptr)) ++freed;
    }
    // One 16 MiB buffer: IB writes the first and last dword through the GPU's own translation of a many-span mapping.
    NativeAdrenoAbiBoAlloc bigAlloc{16ull << 20, 12, 0}, small{4096, 12, 0};
    NativeAdrenoAbiBoAllocReply big{}, ib{};
    IOReturn bigStatus = ucCall(NativeAdrenoMethodBoAlloc, &bigAlloc, &big);
    unsigned spans = 0, mapMs = 0;
    int bigWords = -1;
    constexpr uint64_t kBigIova = 0x40000000ull, kIbIova = 0x10010000ull;
    if (!bigStatus && !ucCall(NativeAdrenoMethodBoAlloc, &small, &ib)) {
        NativeAdrenoAbiBoMap mb{big.handle, kBigIova, 3, 0, 2, 0}, mi{ib.handle, kIbIova, 1, 0, 2, 0};
        NativeAdrenoAbiBoMapReply r{};
        NativeAdrenoMemory *bm = gClient ? gClient->memoryOf(big.handle) : nullptr;
        NativeAdrenoMemory *im = gClient ? gClient->memoryOf(ib.handle) : nullptr;
        if (bm) spans = unsigned(bm->spanCount());
        const uint64_t mapStart = ringNow(nullptr);
        const IOReturn bigMap = bm && im ? ucCall(NativeAdrenoMethodBoMap, &mb, &r) : kIOReturnNotReady;
        mapMs = unsigned((ringNow(nullptr) - mapStart) / 1000);
        if (bm && im && !bigMap && !ucCall(NativeAdrenoMethodBoMap, &mi, &r)) {
            volatile uint32_t *bw = static_cast<volatile uint32_t *>(bm->mapping());
            volatile uint32_t *iw = static_cast<volatile uint32_t *>(im->mapping());
            const size_t last = ((16u << 20) / 4) - 1;
            bw[0] = 0xdeadbeef;
            bw[last] = 0xdeadbeef;
            const uint64_t addrs[2] = {kBigIova, kBigIova + (16ull << 20) - 4};
            const uint32_t vals[2] = {0x11112222u, 0x33334444u};
            uint32_t words[8];
            bool built = true;
            for (unsigned i = 0; i < 2; ++i) {
                built = built && AdrenoPM4Type7(0x3d, 3, &words[i * 4]) == AdrenoPM4Success;
                words[i * 4 + 1] = uint32_t(addrs[i]); words[i * 4 + 2] = uint32_t(addrs[i] >> 32); words[i * 4 + 3] = vals[i];
            }
            for (unsigned i = 0; i < 8; ++i) iw[i] = words[i];
            AbiSubmitScratch scratch;
            if (scratch.p && built && !im->publishForDevice(0, 4096, false) && !bm->publishForDevice(0, 16u << 20, true)) {
                NativeAdrenoAbiSubmit &submit = *scratch.p;
                submit.buffer_count = 1;
                submit.buffers[0] = {ib.handle, kIbIova, sizeof words};
                NativeAdrenoAbiSubmitReply sr{};
                if (!ucCall(NativeAdrenoMethodSubmit, &submit, &sr)) {
                    NativeAdrenoAbiWaitFence wait{sr.fence, 200000000ull};
                    if (!ucCall(NativeAdrenoMethodWaitFence, &wait, nullptr) && !bm->acquireDeviceWrites(0, 16u << 20))
                        bigWords = (bw[0] == vals[0]) + (bw[last] == vals[1]);
                }
            }
        }
    }
    // Burst: n submissions of the same IB with no wait calls in between.
    constexpr unsigned kJobs = 20;
    unsigned submitted = 0, busy = 0;
    int burstMatch = -1;
    IOReturn retiredWait = kIOReturnNotReady;
    NativeAdrenoAbiBoAllocReply tgt{};
    if (!ucCall(NativeAdrenoMethodBoAlloc, &small, &tgt)) {
        constexpr uint64_t kTgtIova = 0x10020000ull;
        NativeAdrenoAbiBoMap mt{tgt.handle, kTgtIova, 3, 0, 2, 0};
        NativeAdrenoAbiBoMapReply r{};
        NativeAdrenoMemory *tm = gClient ? gClient->memoryOf(tgt.handle) : nullptr;
        NativeAdrenoMemory *im = gClient ? gClient->memoryOf(ib.handle) : nullptr;
        if (tm && im && !ucCall(NativeAdrenoMethodBoMap, &mt, &r)) {
            volatile uint32_t *tw = static_cast<volatile uint32_t *>(tm->mapping());
            volatile uint32_t *iw = static_cast<volatile uint32_t *>(im->mapping());
            tw[0] = 0;
            // the IB (still mapped at kIbIova) now writes 0xb0057000 to the burst target; its content is rewritten once
            uint32_t words[4];
            if (AdrenoPM4Type7(0x3d, 3, &words[0]) == AdrenoPM4Success) {
                words[1] = uint32_t(kTgtIova); words[2] = uint32_t(kTgtIova >> 32); words[3] = 0xb0057000u;
                for (unsigned i = 0; i < 4; ++i) iw[i] = words[i];
                AbiSubmitScratch scratch;
                if (scratch.p && !im->publishForDevice(0, 4096, false) && !tm->publishForDevice(0, 4096, true)) {
                    NativeAdrenoAbiSubmit &submit = *scratch.p;
                    submit.buffer_count = 1;
                    submit.buffers[0] = {ib.handle, kIbIova, sizeof words};
                    uint64_t fences[kJobs] = {};
                    for (unsigned j = 0; j < kJobs; ++j) {
                        NativeAdrenoAbiSubmitReply sr{};
                        IOReturn st = ucCall(NativeAdrenoMethodSubmit, &submit, &sr);
                        for (unsigned tries = 0; st == kIOReturnBusy && tries < 64; ++tries) {
                            ++busy;
                            // the userspace backend's answer to Busy: wait for the oldest fence it still knows
                            NativeAdrenoAbiWaitFence w{fences[j > 8 ? j - 8 : 0], 200000000ull};
                            ucCall(NativeAdrenoMethodWaitFence, &w, nullptr);
                            st = ucCall(NativeAdrenoMethodSubmit, &submit, &sr);
                        }
                        if (st) break;
                        fences[j] = sr.fence;
                        ++submitted;
                    }
                    if (submitted) {
                        NativeAdrenoAbiWaitFence last{fences[submitted - 1], 200000000ull};
                        if (!ucCall(NativeAdrenoMethodWaitFence, &last, nullptr) && !tm->acquireDeviceWrites(0, 4096))
                            burstMatch = tw[0] == 0xb0057000u;
                        // an early fence whose job the kernel retired long ago must still read as complete
                        NativeAdrenoAbiWaitFence early{fences[0], 0};
                        retiredWait = ucCall(NativeAdrenoMethodWaitFence, &early, nullptr);
                    }
                }
            }
        }
    }
    // Drain and free what the stress made (the caller closes the client afterwards).
    const NativeAdrenoRingClock clock{nullptr, ringNow, ringIdle};
    if (gSubmit) gSubmit->waitAll(&clock, 200000);
    const uint64_t leftovers[3] = {big.handle, ib.handle, tgt.handle};
    for (const uint64_t h : leftovers) {
        if (!h) continue;
        NativeAdrenoAbiBoFree f{h};
        ucCall(NativeAdrenoMethodBoFree, &f, nullptr);
    }
    static const char kFmtK[] GP_RO_CONST = "K a%u f%u L%x s%u v%d J%u y%u m%d r%x t%u";
    snprintf(row, sizeof row, kFmtK, mapped, freed, unsigned(bigStatus) & 0xfff, spans,
             bigWords, submitted, busy, burstMatch, unsigned(retiredWait) & 0xfff, mapMs);
    setRow(7, row);
}
void userClientTest() {
    uint32_t *u = native_gpu_uc;
    char row[64];
    NativeAdrenoVm *vm = NativeAdrenoGpuContextVm ? NativeAdrenoGpuContextVm() : nullptr;
    if (!vm) {setRow(6, "U novm"); return;}
    NativeAdrenoSubmit *submit = ensureSubmit();
    if (!submit) {setRow(6, "U nomem"); return;}
    if (!gClient) gClient = new NativeAdrenoUserClient;
    if (!gClient) {setRow(6, "U nomem"); return;}
    IOReturn err = 0;
    int errAt = -1, ok = 0, n = 0;
    const IOReturn attached = submit->attach(vm, &gRing);
    // input_bits 32: the 4 GiB TTBR0 aperture; output_bits 40 for the BO allocations
    const IOReturn opened = attached ? attached : gClient->open(NativeAdrenoAbiVersion, vm, submit, &gRing, 32, 40);
    u[0] = uint32_t(attached);
    u[1] = uint32_t(opened);
    if (opened) {
        delete gClient;
        gClient = nullptr;
        snprintf(row, sizeof row, "U open a%x o%x", u[0], u[1]);
        setRow(6, row);
        return;
    }
    NativeAdrenoAbiParams params{};
    if (!ucCall(NativeAdrenoMethodQuery, nullptr, &params)) ok += params.input_bits == 32 && params.output_bits == 40;
    ++n;
    const uint32_t irq0 = gIrqCount;
    // Round 2 reuses the IB address with a new object (a stale TLB entry would run the old IB, which writes to the now
    // unmapped round-1 target and faults) and maps its target at a fresh address, so a stale entry cannot write freed memory.
    const int v1 = ucRound(1, 0x10000000, 0x10001000, 0x5e9a7400u, err, errAt, ok, n);
    const int v2 = ucRound(2, 0x10000000, 0x10002000, 0xa740b0b0u, err, errAt, ok, n);
    u[2] = uint32_t(v1);
    u[3] = uint32_t(v2);
    u[4] = uint32_t(err);
    u[5] = uint32_t(errAt);
    u[6] = gIrqCount - irq0;
    u[7] = gSmmuMap ? *reinterpret_cast<volatile uint32_t *>(gSmmuMap->getVirtualAddress() + 0x48) : 0xdead;
    setRow(6, "U ok.. (stress running)");
    ucStress();
    const IOReturn closed = gClient->close();
    if (closed == kIOReturnSuccess) {delete gClient; gClient = nullptr;}
    u[8] = uint32_t(closed);
    u[9] = uint32_t(submit->stats().completed);
    // U ok<steps ok>/<steps> e<first error>@<step> v<round1>/<round2 dwords of 4> q<GPU irqs> c<close> s<CB0 FSR> G<GFSR>
    static const char kFmtU[] GP_RO_CONST = "U ok%d/%d e%x@%d v%d/%d q%u c%x s%x G%x";
    snprintf(row, sizeof row, kFmtU, ok, n, unsigned(err), errAt, v1, v2, u[6],
             unsigned(closed), gpuFsr(), u[7]);
    setRow(6, row);
}
NativeAdrenoTimer gTimer;
// Constant facts for the Vulkan driver, each from a pinned source: chip id and gmem from a6xx_catalog.c (a740, "C510v2"),
// UBWC 4.0 / swizzle levels 2+3 / bank bit 16 / macrotile from ubwc_config.c sm8550_data, the GMEM window and trap base from the
// values hw_init programs above. The VA window is msm's per-process one: from ADRENO_VM_START (4 GiB, clear of the kernel buffers
// below 0x302000+ and the GMEM window 0x1000000..0x12fffff) to the end of the bank's aperture (adreno_private_vm_size: BIT(ias) -
// ADRENO_VM_START), set at publication from the GPU context's ias.
NativeAdrenoAbiDeviceInfo gDeviceInfo = {0x43050a01u, 3u << 20, 0x1000000ull, 0x1fffffffff000ull, GpuClientVaStart,
                                         0, 16, 6, 1, 4, NativeAdrenoDeviceClientIova, 0};
int timerRead(void *, uint32_t reg, uint32_t *value) {*value = gpuRd(reg); return 0;}
const NativeAdrenoTimeIo gTimerIo{nullptr, timerRead};
int gmuTimerRead(void *, uint32_t byteOffset, uint32_t *value) {
    return gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuCore, byteOffset, value);
}
const NativeAdrenoTimeIo gGmuTimerIo{nullptr, gmuTimerRead};
IOReturn wcall(IOUserClient *uc, uint32_t method, const void *in, void *out) {
    char mark[64];
    gWCalls = gWCalls + 1;
    snprintf(mark, sizeof mark, "P run m%u n%u", method, gWCalls);
    setRow(5, mark);
    IOExternalMethodArguments a{};
    a.version = kIOExternalMethodArgumentsCurrentVersion;
    a.selector = method;
    const size_t is = NativeAdrenoUserClient::inputSize(method), os = NativeAdrenoUserClient::outputSize(method);
    a.structureInput = is ? in : nullptr;
    a.structureInputSize = uint32_t(is);
    a.structureOutput = os ? out : nullptr;
    a.structureOutputSize = uint32_t(os);
    return uc->externalMethod(method, &a, nullptr, nullptr, nullptr);
}
// Exactly the path a userspace client takes, minus the Mach trap: newUserClient, the external-method table and its lock,
// BoCpuMap -> clientMemoryForType -> a write-combined mapping (the GPU's PTEs are non-cacheable, so no cache maintenance),
// the IB written and the result read through that mapping only, then clientClose (drain, unmap, free) and a second
// connection to prove the slot recycles. Returns the matching dwords (of 4) or -1.
int wrapperRound(IOService *svc, int &ok, int &n, IOReturn &err, int &errAt, uint32_t &memStatus) {
    auto step = [&](IOReturn s) {
        const int idx = n++;
        if (!s) ++ok;
        else if (!err) {err = s; errAt = idx;}
        return !s;
    };
    IOUserClient *uc = nullptr;
    if (!step(svc->newUserClient(kernel_task, nullptr, 0, nullptr, &uc)) || !uc) return -1;
    IOUserClient *second = nullptr;
    step(svc->newUserClient(kernel_task, nullptr, 0, nullptr, &second) == kIOReturnBusy ? 0 : kIOReturnError);
    if (second) second->release();
    NativeAdrenoAbiParams params{};
    step(wcall(uc, NativeAdrenoMethodQuery, nullptr, &params));
    NativeAdrenoAbiDeviceInfo info{};
    step(wcall(uc, NativeAdrenoMethodGetDeviceInfo, nullptr, &info));
    step(info.chip_id == 0x43050a01u && info.gmem_bytes == (3u << 20) ? 0 : kIOReturnError);
    NativeAdrenoAbiBoAlloc alloc{4096, 12, 0};
    NativeAdrenoAbiBoAllocReply ib{}, tgt{};
    int matched = -1;
    IOMemoryDescriptor *desc[2] = {};
    IOMemoryMap *maps[2] = {};
    if (step(wcall(uc, NativeAdrenoMethodBoAlloc, &alloc, &ib)) && step(wcall(uc, NativeAdrenoMethodBoAlloc, &alloc, &tgt))) {
        const uint64_t ibIova = 0x10004000, tgtIova = 0x10005000;
        NativeAdrenoAbiBoMap mapIb{ib.handle, ibIova, 1, 0, 2, 0}, mapTgt{tgt.handle, tgtIova, 3, 0, 2, 0};
        NativeAdrenoAbiBoMapReply r{};
        NativeAdrenoAbiBoCpuMap cmIb{ib.handle}, cmTgt{tgt.handle};
        NativeAdrenoAbiBoCpuMapReply crIb{}, crTgt{};
        if (step(wcall(uc, NativeAdrenoMethodBoMap, &mapIb, &r)) && step(wcall(uc, NativeAdrenoMethodBoMap, &mapTgt, &r)) &&
            step(wcall(uc, NativeAdrenoMethodBoCpuMap, &cmIb, &crIb)) && step(wcall(uc, NativeAdrenoMethodBoCpuMap, &cmTgt, &crTgt))) {
            IOOptionBits opt[2] = {};
            const uint32_t tokens[2] = {crIb.token, crTgt.token};
            bool mapped = true;
            for (int i = 0; i < 2; ++i) {
                const IOReturn s = uc->clientMemoryForType(tokens[i], &opt[i], &desc[i]);
                if (!memStatus) memStatus = uint32_t(s);
                if (s || !desc[i]) {mapped = false; continue;}
                maps[i] = desc[i]->createMappingInTask(kernel_task, 0, opt[i]);
                if (!maps[i]) {mapped = false; if (!memStatus) memStatus = 0xbad;}
            }
            // type 0 and a stale token must be refused
            IOMemoryDescriptor *none = nullptr;
            IOOptionBits o = 0;
            step(uc->clientMemoryForType(0, &o, &none) != kIOReturnSuccess && !none ? 0 : kIOReturnError);
            step(mapped ? 0 : kIOReturnNoMemory);
            if (mapped) {
                volatile uint32_t *iw = reinterpret_cast<volatile uint32_t *>(maps[0]->getVirtualAddress());
                volatile uint32_t *tw = reinterpret_cast<volatile uint32_t *>(maps[1]->getVirtualAddress());
                for (unsigned i = 0; i < 1024; ++i) tw[i] = 0xdeadbeef;
                const uint32_t values[3] = {0x0badc0deu, 0xfeed0001u, 0x600d0003u};
                uint32_t words[12];
                bool built = true;
                for (unsigned i = 0; i < 3; ++i) {
                    built = built && AdrenoPM4Type7(0x3d, 3, &words[i * 4]) == AdrenoPM4Success;
                    words[i * 4 + 1] = uint32_t(tgtIova + i * 4); words[i * 4 + 2] = uint32_t(tgtIova >> 32);
                    words[i * 4 + 3] = values[i];
                }
                for (unsigned i = 0; i < 12; ++i) iw[i] = words[i];
                __asm__ volatile("dsb sy" ::: "memory");
                AbiSubmitScratch scratch;
                if (scratch.p) {
                    scratch.p->buffer_count = 1;
                    scratch.p->buffers[0] = {ib.handle, ibIova, sizeof words};
                }
                NativeAdrenoAbiSubmitReply sr{};
                if (step(built ? 0 : kIOReturnInternalError) && (scratch.p || step(kIOReturnNoMemory)) &&
                    step(wcall(uc, NativeAdrenoMethodSubmit, scratch.p, &sr))) {
                    NativeAdrenoAbiWaitFence wait{sr.fence, 200000000ull};
                    if (step(wcall(uc, NativeAdrenoMethodWaitFence, &wait, nullptr))) {
                        __asm__ volatile("dsb sy" ::: "memory");
                        matched = (tw[0] == values[0]) + (tw[1] == values[1]) + (tw[2] == values[2]) + (tw[3] == 0xdeadbeef);
                    }
                }
                NativeAdrenoAbiTimestamp ts{};
                step(wcall(uc, NativeAdrenoMethodGetTimestamp, nullptr, &ts));
            }
        }
    }
    for (auto *m : maps) if (m) m->release();
    for (auto *d : desc) if (d) d->release();
    // clientClose drains the CP, unmaps and frees everything (including the leases still held), then terminates.
    step(uc->clientClose());
    uc->release();
    return matched;
}
// IO coherence (gpu-coherent, default 1), before any client: the A740 is ADRENO_QUIRK_HAS_CACHED_COHERENT behind the
// dma-coherent GPU SMMU (a6xx_catalog.c, sm8550.dtsi), and Linux maps its cached BOs with IOMMU_CACHE (write-back, inner shareable).
// A page of kernel memory is imported and mapped that way, and both directions are proved against DRAM:
//   read:  the CPU stores new values over lines DRAM still holds old (counted dirty through an uncached mapping), the GPU copies the
//          page, and the copy DRAM holds must be the new values, which only the CPU's caches had;
//   write: the CPU keeps clean lines of a page it read, the GPU copies other values over it, and plain cached loads (no
//          invalidate) must return the GPU's values.
// Only both proofs turn native_adreno_io_coherent on; imported user memory is then mapped write-back inner-shareable and no longer
// cleaned and invalidated around every submission (int-143: about 12 ms each, every imported IOSurface page every time).
// Row: H d<dirty lines of 64> r<GPU read new>/<old> w<CPU saw GPU>/<DRAM> s<status> -> on/off/skip
extern "C" volatile uint32_t native_adreno_io_coherent __attribute__((weak));
extern "C" {char native_gpu_coherence_row[120]; uint32_t native_gpu_coherence[8];}
bool dramPage(uint64_t pa, uint32_t *out) {
    const uint64_t pageMask = uint64_t(PAGE_SIZE) - 1u;
    const vm_offset_t page = ml_io_map_unmappable(vm_offset_t(pa & ~pageMask), PAGE_SIZE, 0x7 /* VM_WIMG_IO */);
    if (!page) return false;
    const volatile uint32_t *src = reinterpret_cast<const volatile uint32_t *>(page + vm_offset_t(pa & pageMask));
    for (unsigned i = 0; i < 1024; ++i) out[i] = src[i];
    ml_io_unmap(page, PAGE_SIZE);
    return true;
}
bool gpuCopyPage(uint64_t src, uint64_t dst) {
    uint32_t words[8] = {};
    if (AdrenoPM4Type7(0x75, 5, &words[0]) != AdrenoPM4Success || AdrenoPM4Type7(0x12, 0, &words[6]) != AdrenoPM4Success) return false;
    words[1] = 1024; words[2] = uint32_t(src); words[3] = uint32_t(src >> 32); words[4] = uint32_t(dst); words[5] = uint32_t(dst >> 32);
    return cpFence(words, 7);
}
unsigned gCoherenceAttempts;
// Table walk coherence, after the data proofs: a page is mapped while table pages are published by ordering alone (no clean), the new
// leaf descriptor must still be dirty in a CPU cache (DRAM holding an invalid descriptor), and the GPU copies through the mapping; the copy
// is right only if the SMMU's walk read the descriptor from the CPU's cache. Only then do later maps clean no table line
// (native_adreno_walk_coherent). A wrong walk faults the context: the fault is cleared and every table page is cleaned as before.
// Row: W d<attempt with a dirty descriptor> c<words copied right> f<FSR seen> -> on/off
extern "C" volatile uint32_t native_adreno_walk_coherent[3];
extern "C" {char native_gpu_walk_row[80];}
static bool walkProbe(NativeAdrenoVm *vm) {
    constexpr uint64_t kBase = 0x18100000;
    constexpr size_t kBytes = 2 * 4096;
    const size_t kAllocBytes = (kBytes + PAGE_SIZE - 1u) & ~(size_t(PAGE_SIZE) - 1u);
    uint8_t *buf = static_cast<uint8_t *>(IOMallocAligned(kAllocBytes, PAGE_SIZE));
    if (!buf) {snprintf(native_gpu_walk_row, sizeof native_gpu_walk_row, "W nomem -> off"); return false;}
    volatile uint32_t *A = reinterpret_cast<volatile uint32_t *>(buf), *B = A + 1024;
    for (unsigned i = 0; i < 1024; ++i) {A[i] = 0x66660000u | i; B[i] = 0;}
    (void)NativeAdrenoMaintainOwnedPages(buf, kBytes, NativeAdrenoCleanInvalidate);
    NativeAdrenoMemory mem;
    IOReturn st = mem.importTask(kernel_task, uint64_t(uintptr_t(buf)), kBytes, 40, kBytes);
    uint64_t phys[2] = {};
    for (size_t j = 0; !st && j < mem.spanCount(); ++j)
        for (size_t at = 0; at < mem.spans()[j].bytes; at += 4096) phys[(mem.spans()[j].offset + at) / 4096] = mem.spans()[j].physical + at;
    static uint32_t words[1024];
    unsigned dirtyAt = 0, copied = 0;
    uint32_t fault[4] = {};
    bool pass = false;
    for (unsigned attempt = 0; attempt < 8 && !st && phys[0] && phys[1] && !dirtyAt; ++attempt) {
        uint64_t handle = 0, pte = 0;
        native_adreno_walk_coherent[0] = 1;   // this map's table pages: ordering only
        st = vm->map(&mem, 0, kBase + attempt * 0x200000ull, 3, 1, 3, &handle);
        native_adreno_walk_coherent[0] = 0;
        if (st) break;
        // the descriptor of page A must still differ in DRAM from what the CPU stored
        if (vm->leafPhysical(phys[0], &pte) && dramPage(pte & ~0xfffull, words)) {
            const uint64_t inDram = uint64_t(words[(pte & 0xfff) / 4]) | uint64_t(words[(pte & 0xfff) / 4 + 1]) << 32;
            if ((inDram & 0x0000fffffffff000ull) != phys[0]) {
                dirtyAt = attempt + 1;
                const uint64_t iova = kBase + attempt * 0x200000ull;
                if (gpuCopyPage(iova, iova + 4096) && dramPage(phys[1], words))
                    for (unsigned i = 0; i < 1024; ++i) copied += words[i] == (0x66660000u | i);
                (void)vm->faultState(fault);
            }
        }
        (void)vm->unmap(handle);
    }
    if (fault[0]) {
        uint32_t far[3] = {};
        if (NativeAdrenoGpuContext *context = NativeAdrenoGpuContextObject()) (void)context->clearFault(fault[0], far);
    }
    pass = !st && dirtyAt && copied == 1024 && !fault[0];
    (void)NativeAdrenoMaintainOwnedPages(buf, kBytes, NativeAdrenoCleanInvalidate);
    (void)mem.release();
    IOFreeAligned(buf, kAllocBytes);
    snprintf(native_gpu_walk_row, sizeof native_gpu_walk_row, "W d%u c%u f%x s%x -> %s", dirtyAt, copied, fault[0], uint32_t(st),
             pass ? "on" : "off");
    return pass;
}
void coherenceProbe(NativeAdrenoVm *vm) {
    uint32_t *k = native_gpu_coherence;
    unsigned wanted = 1;
    PE_parse_boot_argn("gpu-coherent", &wanted, sizeof wanted);
    if (!wanted || !vm || !&native_adreno_io_coherent) {
        snprintf(native_gpu_coherence_row, sizeof native_gpu_coherence_row, "H skip (arg %u vm %d)", wanted, vm != nullptr);
        return;
    }
    constexpr uint64_t kIova = 0x18000000;
    constexpr size_t kBytes = 4 * 4096;
    const size_t kAllocBytes = (kBytes + PAGE_SIZE - 1u) & ~(size_t(PAGE_SIZE) - 1u);
    uint8_t *buf = static_cast<uint8_t *>(IOMallocAligned(kAllocBytes, PAGE_SIZE));
    NativeAdrenoMemory mem;
    uint64_t handle = 0;
    IOReturn st = buf ? mem.importTask(kernel_task, uint64_t(uintptr_t(buf)), kBytes, 40, kBytes) : kIOReturnNoMemory;
    k[0] = 1;
    if (!st) {k[0] = 2; st = vm->map(&mem, 0, kIova, 3, 1, 3, &handle);}
    uint64_t phys[4] = {};
    for (size_t j = 0; !st && j < mem.spanCount(); ++j)
        for (size_t at = 0; at < mem.spans()[j].bytes; at += 4096) phys[(mem.spans()[j].offset + at) / 4096] = mem.spans()[j].physical + at;
    static uint32_t words[1024];
    bool pass = false;
    if (!st && phys[0] && phys[1] && phys[2] && phys[3]) {
        k[0] = 3;
        volatile uint32_t *S = reinterpret_cast<volatile uint32_t *>(buf), *D = S + 1024, *R = S + 2048, *T = S + 3072;
        // read direction. The proof needs S's new words still dirty in a CPU cache (DRAM still holding the old ones, k[1] >= 48 of 64
        // lines) when the GPU copies S. int-150 found every line already written back once (d0/64) while both directions were right
        // (r1024/0 w1024/1024): the precondition, not the snoop, had failed, and the whole boot ran with per-submission maintenance.
        // So the setup repeats until the lines are seen dirty, up to eight times (attempts in the row), and only then does the GPU copy.
        bool dirty = false;
        for (unsigned attempt = 0; attempt < 8 && !st && !dirty; ++attempt) {
            gCoherenceAttempts = attempt + 1;
            for (unsigned i = 0; i < 1024; ++i) {S[i] = 0x11110000u | i; D[i] = 0; R[i] = 0x33330000u | i; T[i] = 0x44440000u | i;}
            st = NativeAdrenoMaintainOwnedPages(buf, kBytes, NativeAdrenoCleanInvalidate);
            for (unsigned i = 0; i < 1024; ++i) S[i] = 0x22220000u | i;
            __asm__ volatile("dsb sy" ::: "memory");
            k[1] = 0;
            if (!st && dramPage(phys[0], words)) for (unsigned i = 0; i < 1024; i += 16) k[1] += words[i] == (0x11110000u | i);
            dirty = k[1] >= 48;
        }
        if (!st && dirty) {
            k[0] = 4;
            if (gpuCopyPage(kIova, kIova + 4096) && dramPage(phys[1], words)) {
                k[0] = 5;
                for (unsigned i = 0; i < 1024; ++i) {k[2] += words[i] == (0x22220000u | i); k[3] += words[i] == (0x11110000u | i);}
            }
        }
        // write direction: T written back and kept (clean, resident), then read so its lines are present when the GPU writes
        if (!st && k[0] == 5) st = NativeAdrenoMaintainOwnedPages(const_cast<uint32_t *>(T), 4096, NativeAdrenoClean);
        uint32_t touch = 0;
        for (unsigned i = 0; i < 1024; ++i) touch += T[i];
        __asm__ volatile("dsb sy" ::: "memory");
        if (!st && k[0] == 5 && gpuCopyPage(kIova + 8192, kIova + 12288)) {
            k[0] = 6;
            for (unsigned i = 0; i < 1024; ++i) k[4] += T[i] == (0x33330000u | i);
            if (dramPage(phys[3], words)) for (unsigned i = 0; i < 1024; ++i) k[5] += words[i] == (0x33330000u | i);
        }
        (void)touch;   /* the loads are volatile; the sum only keeps them one expression */
        pass = k[0] == 6 && k[1] >= 48 && k[2] == 1024 && k[4] == 1024 && k[5] == 1024;
    }
    k[6] = uint32_t(st);
    if (handle) (void)vm->unmap(handle);
    // Whatever the result, no line of these pages stays in a CPU cache (a stale clean copy would outlive the free).
    if (buf) (void)NativeAdrenoMaintainOwnedPages(buf, kBytes, NativeAdrenoCleanInvalidate);
    (void)mem.release();
    if (buf) IOFreeAligned(buf, kAllocBytes);
    k[7] = pass;
    native_adreno_io_coherent = pass ? 1 : 0;
    // The walk proof needs the data path proved (it reads the copy through it); gpu-walk=0 keeps every table page cleaned.
    unsigned walk = 1;
    PE_parse_boot_argn("gpu-walk", &walk, sizeof walk);
    native_adreno_walk_coherent[0] = pass && walk && walkProbe(vm) ? 1 : 0;
    static const char kFmtH[] GP_RO_CONST = "H d%u/64 a%u r%u/%u w%u/%u s%x k%u -> %s";
    snprintf(native_gpu_coherence_row, sizeof native_gpu_coherence_row, kFmtH, k[1], gCoherenceAttempts,
             k[2], k[3], k[4], k[5], k[6], k[0], pass ? "on" : "off");
}
// qcom_scm_set_gpu_smmu_aperture(0): the secure world opens the CP's aperture to the GPU's context bank 0, so CP_SMMU_TABLE_UPDATE in
// the ring can switch the bank's page table (per-process GPU address spaces, NativeAdrenoSubmit table mode 2). Asked first whether the
// call exists (QCOM_SCM_INFO_IS_CALL_AVAIL). native_adreno_cp_aperture: [0] availability (x1, or 0x80000000|x0 on error), [1] the call's x0.
extern "C" volatile uint32_t native_adreno_cp_aperture[4];
void openCpAperture() {
    // ARM_SMCCC_CALL_VAL(STD, SMC_64, OWNER_SIP, svc << 8 | cmd): SVC_INFO 0x06 / IS_CALL_AVAIL 0x01, SVC_MP 0x0c / CP_SMMU_APERTURE_ID 0x1b.
    const ScmRes avail = scmCall(0x42000601u, 1, 0x02000000u | (0x0cu << 8) | 0x1bu, 0, 0);
    native_adreno_cp_aperture[0] = avail.a0 ? 0x80000000u | uint32_t(avail.a0) : uint32_t(avail.a1);
    if (avail.a0 || !avail.a1) {native_adreno_cp_aperture[1] = 0xffffffffu; return;}
    // args[0] = 0xffff0000 | QCOM_SCM_CP_APERTURE_REG (0) << 8 | context bank; the other three 0xffffffff. ARGS(4), all values.
    const ScmRes r = scmCall(0x42000c1bu, 4, 0xffff0000u | (0u << 8) | 0u, 0xffffffffu, 0xffffffffu, 0xffffffffu);
    native_adreno_cp_aperture[1] = uint32_t(r.a0);
}
void publishAndWrapperTest(bool rounds) {
    char row[64];
    if (!native_adreno_publish || !native_adreno_published_service || !native_adreno_publish_stats) {setRow(5, "P nolink"); return;}
    NativeAdrenoSubmit *submit = ensureSubmit();
    if (!submit) {setRow(5, "P nomem"); return;}
    NativeAdrenoVm *vm = NativeAdrenoGpuContextVm ? NativeAdrenoGpuContextVm() : nullptr;
    const NativeAdrenoRingClock clock{nullptr, ringNow, ringIdle};
    // userClientTest attaches the submit object; with the self-tests skipped it still has to be attached before a client opens.
    if (vm) submit->attach(vm, &gRing);
    // The CP's switch between the two rings, when the board asked for it: the trigger registers through the GPU's window and the GMU's
    // keepalive vote, each ring's record and SMMU info page (their GPU addresses and CPU mappings), and the clock the switches are
    // timed with.
    if (vm && gPreemptWanted) {
        NativeAdrenoSubmit::PreemptSetup setup{};
        setup.io = NativeAdrenoPreemptIo{};
        setup.io.write32 = preemptWrite;
        setup.io.read32 = ringRead;
        setup.io.barrier = ringBarrier;
        setup.io.gmu_write32 = gmuWrAt;
        gIfpc.preempt_oob_hooks_installed = ifpcFlag(kIfpcFlagWanted)
            ? installPreemptOobHooks(setup.io, boardOobAcquire, boardOobRelease, 0)
            : false;
        setup.pages.record[0] = gGpuBuffers[5].iova; setup.pages.record[1] = gGpuBuffers[6].iova;
        setup.pages.smmu_info[0] = gGpuBuffers[7].iova; setup.pages.smmu_info[1] = gGpuBuffers[8].iova;
        setup.pages.record_cpu[0] = const_cast<uint8_t *>(gGpuCpu[5]); setup.pages.record_cpu[1] = const_cast<uint8_t *>(gGpuCpu[6]);
        setup.pages.smmu_cpu[0] = const_cast<uint8_t *>(gGpuCpu[7]); setup.pages.smmu_cpu[1] = const_cast<uint8_t *>(gGpuCpu[8]);
        setup.now = ringNow; setup.clock = nullptr; setup.mode = gPreemptMode;
        const IOReturn on = submit->setPreemption(&gRing, &gRing1, setup, true);
        gIfpc.preempt_setup_ok = (on == kIOReturnSuccess);
        native_gpu_preempt[0] = uint32_t(on);
    }
    native_adreno_dram_read32 = dramRead32;
    native_adreno_cached_read32 = cachedRead32;
    native_adreno_line_audit = lineAudit;
    coherenceProbe(vm);
    const IOReturn timer = ifpcFlag(kIfpcFlagWanted)
        ? gTimer.attach(&gGmuTimerIo, NativeAdrenoTimeGmu)
        : gTimer.attach(&gTimerIo, NativeAdrenoTimeCp);
    {unsigned wc = 1; PE_parse_boot_argn("gpu-wc", &wc, sizeof wc); native_adreno_wc_enabled = wc ? 1 : 0;}
    openCpAperture();
    const unsigned ias = NativeAdrenoGpuContextInputBits ? NativeAdrenoGpuContextInputBits() : 0;
    gDeviceInfo.va_size = ias > 32 ? (1ull << ias) - GpuClientVaStart : 0;
    const IOReturn published = native_adreno_publish(vm, submit, &gRing, &clock, timer ? nullptr : &gTimer, &gDeviceInfo, ias, 40);
    IOService *svc = published ? nullptr : native_adreno_published_service();
    int ok = 0, n = 0, errAt = -1, v1 = -1, v2 = -1;
    IOReturn err = 0;
    uint32_t memStatus = 0;
    if (svc && rounds) {
        v1 = wrapperRound(svc, ok, n, err, errAt, memStatus);
        v2 = wrapperRound(svc, ok, n, err, errAt, memStatus);   // the slot must recycle; the IOVAs were unmapped by the close
    }
    uint32_t closed = 0;
    const uint32_t opened = native_adreno_publish_stats(&closed);
    // P s<publish IOReturn> w<steps ok>/<steps> e<first error>@<step> v<r1>/<r2 dwords of 4> m<clientMemoryForType> o<opened>/<closed>
    static const char kFmtP[] GP_RO_CONST = "P s%x w%d/%d e%x@%d v%d/%d m%x o%u/%u s%x";
    static const char kPubSkip[] GP_RO_CONST = "P published (rounds skipped)";
    snprintf(row, sizeof row, kFmtP, unsigned(published), ok, n, unsigned(err), errAt, v1, v2,
             memStatus, opened, closed, gpuFsr());
    setRow(5, rounds ? row : kPubSkip);
}
// gpu-metal=1 publishes the Adreno accelerator for the original Metal discovery (the plugin bundle itself arrives through the
// boot-time addon mount, gpu-addon=1, and the trust cache). gpu-selftest=1 runs the kernel-driven user-client tests that
// int-024..031 already qualified, which frees the diagnostic rows for the plugin's own result.
unsigned bootArg(const char *name, unsigned fallback) {
    unsigned value = fallback;
    PE_parse_boot_argn(name, &value, sizeof value);
    return value;
}
volatile uint32_t gMetalStage = 0, gMetalRegistered = 0;
volatile int gMetalKext = -99, gMetalStatus = 0;
// Stages: 1 kext load attempted, 2 parent metaclass found, 3 own class registered, 4 object created and initialised, 5 published.
void publishMetal() {
    gMetalStage = 1;
    if (!native_adreno_accelerator_static_init || !native_adreno_accelerator_allocate || !native_adreno_accelerator_instance_size) {
        gMetalStatus = kIOReturnUnsupported;
        return;
    }
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    // macOS: Metal finds accelerators by IOServiceMatching("IOAccelerator"); the base class is IOGraphicsFamily's IOAccelerator
    // (drivers/AdrenoMetal/OriginalAcceleratorABI.h, the same 136 bytes without operational overrides).
    gMetalKext = OSKextLoadKextWithIdentifier("com.apple.iokit.IOGraphicsFamily");
    if (gMetalKext) {gMetalStatus = gMetalKext; return;}
    const OSSymbol *name = OSSymbol::withCString("IOAccelerator");
#else
    gMetalKext = OSKextLoadKextWithIdentifier("com.apple.iokit.IOGPUFamily");
    if (gMetalKext) {gMetalStatus = gMetalKext; return;}
    const OSSymbol *name = OSSymbol::withCString("IOAcceleratorES");
#endif
    const OSMetaClass *parent = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    OSSafeReleaseNULL(name);
    if (!parent || parent->getClassSize() != 136) {gMetalStatus = kIOReturnNotFound; return;}
    gMetalStage = 2;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {gMetalStatus = kIOReturnNoResources; return;}
    native_adreno_accelerator_static_init();
    gMetalStatus = OSMetaClass::postModLoad(handle);
    if (gMetalStatus) return;
    if (native_adreno_accelerator_instance_size() != 136) {gMetalStatus = kIOReturnInvalid; return;}
    gMetalStage = 3;
    IOService *accelerator = native_adreno_accelerator_allocate();
    if (!accelerator) {gMetalStatus = kIOReturnNoMemory; return;}
    if (!accelerator->init()) {accelerator->release(); gMetalStatus = kIOReturnError; return;}
    // The two keys the original _MTLRegisterDevices helper reads. The plugin name is ours: the bundle exists only through the
    // addon mount, and no Apple device identity (gpu,t8011 and the like) is claimed.
    accelerator->setProperty("MetalPluginName", "NativeAdrenoMetal");
    // Every process that opens this accelerator gets it in place of the sandbox verdict ("*", patches/xnu/zzw-native-adreno-sandbox-grant.patch):
    // the original profiles name no class of this driver, and any Metal client (the wallpaper's poster extensions, widgets, icons) runs the plugin.
    accelerator->setProperty("NativeSandboxGrantProcess", "*");
    accelerator->setProperty("MetalPluginClassName", "NativeAdrenoMetalDevice");
    accelerator->setProperty("IOGLBundleName", "AppleMetalOpenGLRenderer");
    gMetalStage = 4;
    IOService *attachParent = native_adreno_published_service ? native_adreno_published_service() : nullptr;
    if (!attachParent) attachParent = IOService::getPlatform();
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    // System Information lists the GPU that is the first child of a service named "sgx", by these two properties. The node carries no
    // device_type "sgx": with it the report names Apple as the vendor and the chip as the GPU.
    accelerator->setProperty("model", "Adreno 740");
    accelerator->setProperty("gpu-core-count", 6, 32);   // shader processors
    IOService *gpuNode = new IOService;
    if (gpuNode && gpuNode->init()) {
        gpuNode->setName("sgx");
        if (gpuNode->attach(attachParent)) attachParent = gpuNode;
    }
    const bool gpuNodeUp = attachParent == gpuNode;
    OSSafeReleaseNULL(gpuNode);   // the registry holds it
#endif
    if (!accelerator->attach(attachParent)) {accelerator->release(); gMetalStatus = kIOReturnNotAttached; return;}
    accelerator->registerService();
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    if (gpuNodeUp) attachParent->registerService();
#endif
    gMetalRegistered = 1;
    gMetalStage = 5;
}
// Rows refreshed by the heartbeat thread: 6 = the stage chain, 7 = who reached the driver, 5 = the plugin's own report.
// M a<addon stage>.<status> k<kext load> s<publish stage>/<status> r<registered>
// D o<opened>/<busy>/<closed> p<property reads> <latest reader>><latest opener>   R<plugin report>
// Is the launchd job's process alive? proc_iterate over every process, looking for the daemon by name (12 characters, "adrenoprobed").
volatile uint32_t gProcTotal, gDaemonSeen, gDaemonAlive, gDaemonPid;
int scanProcess(void *proc, void *) {
    gProcTotal = gProcTotal + 1;
    const char *name = proc_name_address(proc);
    if (name && !strncmp(name, "adrenoprobed", 12)) {gDaemonAlive = 1; gDaemonSeen = 1; gDaemonPid = gDaemonPid + 1;}   // pid not read: the header's proc_pid prototype differs
    return 0;   // PROC_RETURNED: keep iterating
}
void metalRows() {
    if (!gMetalStage && !native_gpu_addon_stage) return;
    char row[64];
    const NativeAdrenoMetalDiagView &d = native_adreno_metal_diag;
    gProcTotal = 0;
    gDaemonAlive = 0;
    proc_iterate(1 /* PROC_ALLPROCLIST */, scanProcess, nullptr, nullptr, nullptr);
    // Row 6: both overlay mounts (stage.status; 5 = mounted and our own file visible), IOGPUFamily load, publication stage, plugin opens
    // granted/refused/closed, MetalPluginName reads, and the daemon process: d<ever seen><alive now>:<pid> of <process count>.
    static const char kFmtMRow[] GP_RO_CONST = "M a%d.%x/%d.%x k%x s%u/%x r%u o%u/%u/%u n%u d%u%u:%u/%u";
    snprintf(row, sizeof row, kFmtMRow, native_gpu_addon_stage,
             unsigned(native_gpu_addon_status), native_gpu_addon2_stage, unsigned(native_gpu_addon2_status), unsigned(gMetalKext),
             gMetalStage, unsigned(gMetalStatus), gMetalRegistered, d.opens, d.busy, d.closes, d.name_reads, gDaemonSeen, gDaemonAlive,
             gDaemonPid, gProcTotal);
    setRow(6, row);
    // Row 7: the plugin's progress markers (open types 0x4147xxxx), oldest first: 1 started, 2 symbols, 3 opened, 1xxx probe
    // (xxx admitted selectors), 2000/2001 mailbox failed/ok, 3xxx step xxx done, 4xxx step failed (xxx = status), 5xxx reported;
    // after 4F01 the two halves of the failed open's kern_return_t.
    char tail[48] = {};
    const unsigned total = d.marks_total, shown = total < 7 ? total : 7;
    size_t at = 0;
    for (unsigned i = 0; i < shown && at < sizeof tail - 6; ++i)
        at += snprintf(tail + at, sizeof tail - at, " %x", d.marks[(total - shown + i) & 15]);
    snprintf(row, sizeof row, "K%u%s", total, tail);
    setRow(7, row);
    // GPU7/GPU8 (wide): the raw test's report line and the Turnip phase's line (T result or W watchdog sample).
    if (d.report[0]) snprintf(boot_progress_ext_wide[0], sizeof boot_progress_ext_wide[0], "R %.63s", d.report);
    if (d.report2[0]) snprintf(boot_progress_ext_wide[1], sizeof boot_progress_ext_wide[1], "%.63s", d.report2);
    {
        // Row 5: the newest four IOServiceOpen attempts as <process><P plugin type|F other type><MACF result of the sandbox>; 0 = admitted.
        char list[48] = {};
        const unsigned count = native_adreno_open_log_count, show = count < 1 ? count : 1;   // one, so the call counters fit the 47 columns
        size_t used = 0;
        for (unsigned i = 0; i < show && used < sizeof list - 12; ++i) {
            const NativeAdrenoOpenRecordView &r = native_adreno_open_log[(count - 1 - i) & 7];
            used += snprintf(list + used, sizeof list - used, " %.6s%c%x", r.name, r.foreign ? 'F' : 'P', r.macf);
        }
        // ... a<attach> x<selectors that reached the driver> c<calls done> f<method running now + 1, 0 = none> l<last method>/<its status>
        // ... c<calls done> f<method running now + 1> l<last method>/<status> g<stage reached in the free/unmap path: 1-4 freeBo, 10-14 VM unmap, 30-34 release>
        static const char kFmtSRow[] GP_RO_CONST = "S%s x%u c%u f%u l%u/%x g%u u%u";
        snprintf(row, sizeof row, kFmtSRow, list, d.ext_entries, d.calls, d.inflight, d.last_selector,
                 d.last_status & 0xfff, native_adreno_trace_stage, d.forced_unmaps);
        setRow(5, row);
    }
}
// Exec observer: every successful exec is announced to kauth fileop listeners after the image was activated (code signature accepted).
// This shows whether launchd ever started the owner job /private/var/ngpu/bin/adrenoprobed, and the last few programs it started.
extern "C" void *kauth_listen_scope(const char *identifier,
    int (*callback)(void *cred, void *idata, unsigned action, uintptr_t arg0, uintptr_t arg1, uintptr_t arg2, uintptr_t arg3), void *idata);
extern "C" const char *vnode_getname(void *vp);
extern "C" void vnode_putname(const char *name);
volatile uint32_t gExecTotal, gExecDaemon;
char gExecNames[6][9];
volatile void *gExecListener;
int execObserver(void *, void *, unsigned action, uintptr_t vnode, uintptr_t, uintptr_t, uintptr_t) {
    if (action != 6 /* KAUTH_FILEOP_EXEC */ || !vnode) return 3;   // KAUTH_RESULT_DEFER
    const char *name = vnode_getname(reinterpret_cast<void *>(vnode));
    if (name) {
        if (!strncmp(name, "adrenoprobed", 12)) gExecDaemon = gExecDaemon + 1;
        const uint32_t slot = gExecTotal % 6;
        strlcpy(gExecNames[slot], name, sizeof gExecNames[slot]);
        vnode_putname(name);
    }
    gExecTotal = gExecTotal + 1;
    return 3;
}
// Vnode authorization observer, from the first moment of the probe thread: names the files the boot chain touches before any process can report.
// e: execute authorizations of adrenoprobed (an exec attempt, before the code signature check), p: any access to our job plist / the shadowed bluetoothd /
// iomfb_fdr_loader plists (did launchd read them), b: accesses to the plugin binary NativeAdrenoMetal / the original AGXMetalA10 binary, with the
// name of the last process that touched the plugin binary.
extern "C" int proc_selfname(char *buf, int size);
volatile uint32_t gVnE, gVnAny, gVnPlist[3], gVnPlugin, gVnOriginal, gVnBundle;
char gVnPluginProc[17], gVnPlistProc[17];
volatile void *gVnodeListener;
int vnodeObserver(void *, void *, unsigned action, uintptr_t, uintptr_t vnode, uintptr_t, uintptr_t) {
    if (!vnode) return 3;
    const char *name = vnode_getname(reinterpret_cast<void *>(vnode));
    if (!name) return 3;
    switch (name[0]) {
    case 'a':
        if (!strcmp(name, "adrenoprobed")) {
            gVnAny = gVnAny + 1;
            if (action & 4 /* KAUTH_VNODE_EXECUTE */) gVnE = gVnE + 1;
        } else if (!strcmp(name, "AGXMetalA10")) gVnOriginal = gVnOriginal + 1;
        break;
    case 'A':
        if (!strcmp(name, "AGXMetalA10")) gVnOriginal = gVnOriginal + 1;
        break;
    case 'o':
        if (!strcmp(name, "org.blu-sharky.adrenoprobed.plist")) {gVnPlist[0] = gVnPlist[0] + 1; proc_selfname(gVnPlistProc, sizeof gVnPlistProc - 1);}
        break;
    case 'c':
        if (!strcmp(name, "com.apple.bluetoothd.plist")) {gVnPlist[1] = gVnPlist[1] + 1; proc_selfname(gVnPlistProc, sizeof gVnPlistProc - 1);}
        else if (!strcmp(name, "com.apple.iomfb_fdr_loader.plist")) {gVnPlist[2] = gVnPlist[2] + 1; proc_selfname(gVnPlistProc, sizeof gVnPlistProc - 1);}
        break;
    case 'N':
        if (!strcmp(name, "NativeAdrenoMetal")) {
            gVnPlugin = gVnPlugin + 1;
            proc_selfname(gVnPluginProc, sizeof gVnPluginProc - 1);
        } else if (!strcmp(name, "NativeAdrenoMetal.bundle")) gVnBundle = gVnBundle + 1;
        break;
    default:
        break;
    }
    vnode_putname(name);
    return 3;
}
void registerExecObserver() {
    if (!gExecListener) gExecListener = kauth_listen_scope("com.apple.kauth.fileop", execObserver, nullptr);
    if (!gVnodeListener) gVnodeListener = kauth_listen_scope("com.apple.kauth.vnode", vnodeObserver, nullptr);
}
// Does the interrupt controller deliver SGI 0 between cores? The kernel sends IPIs through ArmCpu::signalCPU, but every boot page has shown
// ipi=0 received, and the restartable-ranges panic (a thread waiting for an IPI acknowledgement) says delivery may be broken. This sends
// one SGI from this core to each other core with the same ICC_SGI1R_EL1 encoding signalCPU uses and counts what arrives. Row 2:
// IPI k<sent by the kernel> t<self-test sent> r<received in total> m<cores that answered, bit = core index>
extern "C" unsigned int processor_avail_count;
volatile unsigned gIpiRuns;
// Self-SGI probe: row 2 ends with s<cores that ran a probe> p<owned SGIs pending as Group 1>/<as Group 0>,
// accumulated over every IPI test run. Row 3 is the boot core's GIC readback after enabling: g<IGROUPR0> e<ISENABLER0> c<GICD_CTLR> t<GICD_TYPER>
// m<IGRPMODR0> and the ICC registers of the last probing core P<PMR> I<IGRPEN1> S<SRE> C<CTLR> R<RPR>.
unsigned gSelfTried, gSelfPend1, gSelfPend0;
uint64_t gSelfLast[10];
void selfProbe() {
    if (!armcpu_sgi_selfprobe) return;
    for (unsigned i = 0; i < 8; ++i) {
        uint64_t out[10] = {};
        armcpu_sgi_selfprobe(out);
        gSelfTried |= 1u << unsigned((out[0] >> 8) & 7);
        gSelfPend1 |= unsigned(out[1]); gSelfPend0 |= unsigned(out[2]);
        for (unsigned k = 0; k < 10; ++k) gSelfLast[k] = out[k];
        IOSleep(25);
    }
}
void gicRow() {
    static const char kFmtL[] GP_RO_CONST = "L e%u/%u p%u/%u/%u %.6s b%u/%u B%u %.6s";
    char row[64];
    // L e<execute authorizations>/<any access of adrenoprobed> p<our plist>/<bluetoothd plist>/<fdr plist reads> b<plugin binary>/<original AGXMetalA10> B<bundle dir> <last plugin toucher>
    snprintf(row, sizeof row, kFmtL, gVnE, gVnAny, gVnPlist[0], gVnPlist[1], gVnPlist[2], gVnPlistProc,
             gVnPlugin, gVnOriginal, gVnBundle, gVnPluginProc);
    setRow(3, row);
}
void ipiSelfTest() {
    if (!armcpu_ipi_selftest || !&armcpu_ipi_interrupts) {setRow(2, "IPI nolink"); return;}
    unsigned mask = 0;
    for (unsigned cpu = 0; cpu < 8; ++cpu) {
        const uint64_t received = armcpu_ipi_interrupts;
        armcpu_ipi_selftest(uint64_t(cpu) << 8);
        for (unsigned wait = 0; wait < 20 && armcpu_ipi_interrupts == received; ++wait) IOSleep(1);
        if (armcpu_ipi_interrupts != received) mask |= 1u << cpu;
    }
    char row[64];
    gIpiRuns = gIpiRuns + 1;
    // Row 2: IPI r<received> m<cores that answered> #<round> X<execs> a<adrenoprobed execs> s<tried> p<pending G1>/<pending G0>
    static const char kFmtIpi1[] GP_RO_CONST = "IPI k%llu r%llu m%x #%u X%u a%u";
    static const char kFmtIpi2[] GP_RO_CONST = "IPI k%llu r%llu m%x #%u X%u a%u p%x/%x";
    snprintf(row, sizeof row, kFmtIpi1, (unsigned long long)armcpu_ipi_sent, (unsigned long long)armcpu_ipi_interrupts, mask,
             gIpiRuns, gExecTotal, gExecDaemon);
    setRow(2, row);
    selfProbe();
    snprintf(row, sizeof row, kFmtIpi2, (unsigned long long)armcpu_ipi_sent, (unsigned long long)armcpu_ipi_interrupts,
             mask, gIpiRuns, gExecTotal, gExecDaemon, gSelfPend1, gSelfPend0);
    setRow(2, row);
    gicRow();
}
void startHeartbeatThread();
void startGpuDcvs();
// SM8550 GPU LLCC (SCID 9 Graphics 3,096 KiB + SCID 11 HTW 512 KiB + GBIF_SCACHE_CNTL0/1).
// Boot-arg `gpu-llcc=1` (default ON; `gpu-llcc=0` rollback disables all LLCC/GBIF writes).
extern "C" {
volatile uint32_t native_gpu_llcc[SHENG_LLCC_TEL_COUNT];
}
ShengGpuLlccSliceState gLlccGpuState, gLlccHtwState;
uint32_t gLlccReprograms;
struct LlccMapCache {
    static constexpr unsigned kCap = 20u;
    uint64_t phys[kCap];
    uintptr_t va[kCap];
    OSSharedPtr<IOMemoryMap> maps[kCap];
    unsigned count = 0u;
    uintptr_t lookup(uint64_t addr, bool forWrite) {
        const uint64_t pageMask = uint64_t(PAGE_SIZE) - 1u;
        const uint64_t page = addr & ~pageMask;
        const bool isBroadcast = page >= SHENG_LLCC_BROADCAST && page < SHENG_LLCC_BROADCAST + 0x200000ull;
        const bool isBank = page >= SHENG_LLCC_BASE && page < SHENG_LLCC_BROADCAST;
        if (forWrite && !isBroadcast) return 0u;
        if (!isBroadcast && !isBank) return 0u;
        for (unsigned i = 0u; i < count; ++i) {
            if (phys[i] == page) return va[i];
        }
        if (count >= kCap) return 0u;
        IODeviceMemory *mem = IODeviceMemory::withRange(page, PAGE_SIZE);
        if (!mem) return 0u;
        const IOOptionBits opts = kIOMapAnywhere | kIOMapInhibitCache | (isBroadcast ? 0u : kIOMapReadOnly);
        maps[count] = OSSharedPtr<IOMemoryMap>(mem->map(opts), OSNoRetain);
        mem->release();
        if (!maps[count]) return 0u;
        const uintptr_t baseVa = static_cast<uintptr_t>(maps[count]->getVirtualAddress());
        phys[count] = page;
        va[count] = baseVa;
        ++count;
        return baseVa;
    }
};
int llccRead32(void *cookie, uint64_t phys, uint32_t *out) {
    if (!cookie || !out || (phys & 3u)) return -1;
    const uintptr_t base = static_cast<LlccMapCache *>(cookie)->lookup(phys, false);
    if (!base) return -1;
    *out = *reinterpret_cast<volatile uint32_t *>(base + (phys & (uint64_t(PAGE_SIZE) - 1u)));
    return 0;
}
int llccWrite32(void *cookie, uint64_t phys, uint32_t value) {
    if (!cookie || (phys & 3u)) return -1;
    const uintptr_t base = static_cast<LlccMapCache *>(cookie)->lookup(phys, true);
    if (!base) return -1;
    *reinterpret_cast<volatile uint32_t *>(base + (phys & (uint64_t(PAGE_SIZE) - 1u))) = value;
    return 0;
}
int llccGpuRead32(void *, uint32_t regDword, uint32_t *out) {
    return gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuGpu, size_t(regDword) * 4u, out);
}
int llccGpuWrite32(void *, uint32_t regDword, uint32_t value) {
    return gColdDevice.io.write32(gColdDevice.io.cookie, ShengGmuGpu, size_t(regDword) * 4u, value);
}
void llccBarrier(void *) { __asm__ volatile("dsb sy" ::: "memory"); }
void llccDelayUs(void *, unsigned us) { IODelay(us); }
void gpuConfigureLlcc(bool restarting) {
    static const char kArgGpuLlcc[] GP_RO_CONST = "gpu-llcc";
    const bool enabled = bootArg(kArgGpuLlcc, 1) != 0;
    if (restarting) {
        const ShengGpuLlccIo io{nullptr, nullptr, nullptr, llccGpuRead32, llccGpuWrite32, llccBarrier, llccDelayUs};
        (void)sheng_gpu_llcc_reprogram_on_restart(&io, enabled, &gLlccGpuState, &gLlccHtwState,
                                                  &gLlccReprograms, native_gpu_llcc);
        return;
    }
    LlccMapCache cache{};
    const ShengGpuLlccIo io{&cache, llccRead32, llccWrite32, llccGpuRead32, llccGpuWrite32, llccBarrier, llccDelayUs};
    sheng_gpu_llcc_configure(&io, enabled, &gLlccGpuState, &gLlccHtwState, &gLlccReprograms, native_gpu_llcc);
}
// hw_init (a6xx_gpu.c), A740 branches only, up to CP_SQE_INSTR_BASE; OOB GPU_SET is already held (mode 8). The restart after a hang runs
// it again, as a6xx_recover's msm_gpu_hw_init does.
void gpuHwInit(bool restarting = false) {
    gpuWr(A740_GBIF_HALT, 0); (void)gpuRd(A740_GBIF_HALT);
    gpuWr(A740_RBBM_GBIF_HALT, 0); (void)gpuRd(A740_RBBM_GBIF_HALT);
    gpuWr(A740_RBBM_SECVID_TSB_CNTL, 0);
    gpuWr64(A740_RBBM_SECVID_TSB_TRUSTED_BASE, 0);
    gpuWr(A740_RBBM_SECVID_TSB_TRUSTED_SIZE, 0);
    // a6xx_set_hwcg(true): gmu_cgc_mode 0x00020202, cgc delay 0x10111, hyst 0x5555, then the table unless already on.
    gmuWr(A740_GPU_GMU_AO_GMU_CGC_MODE_CNTL, 0x00020202);
    gmuWr(A740_GPU_GMU_AO_GMU_CGC_DELAY_CNTL, 0x10111);
    gmuWr(A740_GPU_GMU_AO_GMU_CGC_HYST_CNTL, 0x5555);
    if (gpuRd(A740_RBBM_CLOCK_CNTL) != 0x8aa8aa82) {
        for (unsigned i = 0; i < NATIVE_ADRENO_A740_HWCG_COUNT; ++i) gpuWr(NativeAdrenoA740Hwcg[i][0], NativeAdrenoA740Hwcg[i][1]);
        gpuWr(A740_RBBM_CLOCK_CNTL, 0x8aa8aa82);
    }
    gpuWr(A740_RBBM_GBIF_CLIENT_QOS_CNTL, 0x2120212);
    gpuWr(A740_UCHE_GBIF_GX_CONFIG, 0x10240e0);
    gpuWr(A740_RBBM_PERFCTR_GPU_BUSY_MASKED, 0xffffffff);
    gpuWr64(A740_UCHE_TRAP_BASE, 0x1fffffffff000ull);
    gpuWr64(A740_UCHE_WRITE_THRU_BASE, 0x1fffffffff000ull);
    gpuWr64(A740_UCHE_GMEM_RANGE_MIN, 0x1000000);                    // a740 family: SZ_16M
    gpuWr64(A740_UCHE_GMEM_RANGE_MAX, 0x1000000 + 3 * 0x100000 - 1);  // gmem 3 MiB
    gpuWr(A740_UCHE_CACHE_WAYS, 1u << 23);
    gpuWr(A740_CP_AHB_CNTL, 0x1);
    gpuWr(A740_RBBM_PERFCTR_CNTL, 0x1);
    gpuWr(A740_RBBM_INTERFACE_HANG_INT_CNTL, (1u << 30) | 0xcfffff);
    gpuWr(A740_UCHE_CLIENT_PF, (1u << 7) | 0x1);
    // a6xx_set_cp_protect: ACCESS_PROT_EN | ACCESS_FAULT_ON_VIOL_EN | LAST_SPAN_INF_RANGE, then a730_protect.
    gpuWr(A740_CP_PROTECT_CNTL, (1u << 0) | (1u << 1) | (1u << 3));
    for (unsigned i = 0; i < NATIVE_ADRENO_A740_PROTECT_COUNT; ++i)
        gpuWr(A740_CP_PROTECT + NativeAdrenoA740Protect[i][0], NativeAdrenoA740Protect[i][1]);
    gpuWr(A740_UCHE_CMDQ_CONFIG, (6u << 16) | (6u << 12) | (9u << 8) | (1u << 3) | (1u << 2) | 2u);
    // hw_apriv: A7XX_BR_APRIVMASK (ICACHE|RBFETCH|RBPRIVLEVEL|RBRPWB|CDREAD|CDWRITE) and A7XX_APRIV_MASK.
    gpuWr(A740_CP_APRIV_CNTL, 0x6f);
    gpuWr(A740_CP_BV_APRIV_CNTL, 0x0f);
    gpuWr(A740_CP_LPAC_APRIV_CNTL, 0x0f);
    gpuWr(A740_RB_CMP_DBG_ECO_CNTL, gpuRd(A740_RB_CMP_DBG_ECO_CNTL) | (1u << 11));
    // a6xx_set_ubwc_config, sm8550_data: UBWC 4.0 encoder, swizzle levels 2+3, highest bank bit 16 (hbb_lo 3, hbb_hi 0),
    // AMSBC on (>= 3.0), rgb565 predicator on (>= 4.0), min_acc_len_64b off, ubwc_mode off, uavflagprd_inv 2,
    // macrotile mode on.
    gpuWr(A740_RB_NC_MODE_CNTL, (1u << 11) | (1u << 4) | (3u << 1));
    gpuWr(A740_TPL1_NC_MODE_CNTL, 3u << 1);
    gpuWr(A740_SP_NC_MODE_CNTL, (2u << 4) | (3u << 1));
    for (uint32_t pipe = 1; pipe <= 2; ++pipe) {   // PIPE_BR, PIPE_BV
        gpuWr(A740_CP_APERTURE_CNTL_HOST, pipe << 12);
        gpuWr(A740_GRAS_NC_MODE_CNTL, 3u << 5);
    }
    gpuWr(A740_CP_APERTURE_CNTL_HOST, 0);           // PIPE_NONE
    gpuWr(A740_UCHE_MODE_CNTL, 3u << 21);
    gpuWr(A740_RBBM_NC_MODE_CNTL, 1);
    gpuConfigureLlcc(restarting);
    // A7XX_INT_MASK: bits 1,6,7,8,9,15,17,20,22,23,24,25,28,29. Nothing services the GPU interrupt yet; status is polled.
    gpuWr(A740_RBBM_INT_0_MASK, 0x33d283c2);
    gpuWr64(A740_CP_SQE_INSTR_BASE, gGpuBuffers[0].iova);
}
// The GPU restart after a hang (NativeAdrenoSubmit::recover, under the publish lock).
// When live GMU firmware runs with IFPC or ACD (gpu-ifpc=1 or gpu-acd=1), ShengGmu has no GMU
// stop/warm-boot path and AOSS has lowered the GX rail droop margin for ACD; firing
// A740_RBBM_SW_RESET_CMD beneath a live IFPC/ACD GMU triggers an instant SM8550 hardware reset.
// We therefore fail closed in that mode: wake/verify GX, log full fault/CP/SMMU state via
// IFPC-safe ringRead(), quiesce IFPC permanently, and never re-arm IFPC on failure.
// When gpu-ifpc=0 && gpu-acd=0, verify GX is powered and AHB unfenced before running the
// non-IFPC/non-ACD reset + hw_init sequence.
// [0] restarts, [1] the step a failed one stopped at (7=wake/GX not ready, 8=fail-closed live GMU),
// [2] its status, [3] RBBM_STATUS observed.
extern "C" {uint32_t native_gpu_restart[4];}
IOReturn gpuRestart(void *, NativeAdrenoRing *ring, uint32_t completed) {
    uint32_t *r = native_gpu_restart;
    r[0] = r[0] + 1;
    if (!ring) {
        r[1] = 1u; r[2] = uint32_t(kIOReturnBadArgument);
        return kIOReturnBadArgument;
    }
    bool ifpcWasEnabled = false, ifpcWasActive = false, oobWakeOk = true;
    const bool liveGmuBlocksSwReset =
        ifpcFlag(kIfpcFlagWanted) || ifpcFlag(kIfpcFlagEnabled) ||
        gVoteInputs.enable_ifpc != 0u || gVoteInputs.enable_acd != 0u;
    sheng_gpu_restart_gate_result gate{};
    if (gIfpc.lock) IOLockLock(gIfpc.lock);
    ifpcSetFlag(kIfpcFlagRecovering, true);
    ifpcWasEnabled = ifpcFlag(kIfpcFlagEnabled);
    ifpcWasActive = ifpcWasEnabled && !ifpcFlag(kIfpcFlagPaused) &&
                    __atomic_load_n(&gIfpc.active, __ATOMIC_ACQUIRE) != 0u;
    if (ifpcWasActive && !gIfpc.board_oob_hw_held &&
        __atomic_load_n(&gIfpc.drain_pending, __ATOMIC_SEQ_CST) == 0u) {
        oobWakeOk = gmuSetOobGpuSet();
    }
    sheng_gpu_ifpc_evaluate_restart(
        &kIfpcOps, nullptr, ifpcWasActive ? 1 : 0, oobWakeOk ? 1 : 0,
        (liveGmuBlocksSwReset || ifpcWasEnabled) ? 1 : 0, &gate);
    if (gate.verdict != SHENG_GPU_RESTART_ALLOW_SW_RESET) {
        ifpcSetFlag(kIfpcFlagEnabled, false);
        ifpcSetFlag(kIfpcFlagPaused, false);
        ifpcSetFlag(kIfpcFlagRecovering, false);
        ifpcSetFlag(kIfpcFlagNoActivate, true);
        if (!gate.gx_readable || !oobWakeOk || gate.keep_ifpc_active) ifpcSetFlag(kIfpcFlagFailed, true);
        __atomic_store_n(&gIfpc.drain_pending, 0u, __ATOMIC_SEQ_CST);
        gIfpc.board_oob_hw_held = false;
        native_gpu_ifpc[1] = 0u;
        __atomic_store_n(&gIfpc.active, gate.keep_ifpc_active ? 1u : 0u, __ATOMIC_SEQ_CST);
    } else {
        ifpcSetFlag(kIfpcFlagFailed, false);
        __atomic_store_n(&gIfpc.drain_pending, 0u, __ATOMIC_SEQ_CST);
        gIfpc.board_oob_hw_held = false;
        __atomic_store_n(&gIfpc.active, 0u, __ATOMIC_SEQ_CST);
    }
    if (gIfpc.lock) IOLockUnlock(gIfpc.lock);

    if (gate.verdict != SHENG_GPU_RESTART_ALLOW_SW_RESET) {
        uint32_t ao = 0xdeadbeefu;
        (void)gmuRdAt(nullptr, 0x23b03u, &ao);
        static const uint16_t kDiagRegs[7] GP_RO_CONST = {
            A740_RBBM_STATUS, A740_RBBM_INT_0_STATUS, A740_CP_HW_FAULT,
            A740_CP_RB_RPTR, A740_CP_RB_WPTR, 0x0823u, 0x0824u
        };
        uint32_t d[7];
        for (unsigned i = 0; i < 7u; ++i) {
            d[i] = 0xdeadbeefu;
            uint32_t v = 0;
            if (gate.gx_readable && ringRead(nullptr, kDiagRegs[i], &v) == 0) d[i] = v;
        }
        const uint32_t step = (gate.verdict == SHENG_GPU_RESTART_FAIL_CLOSED_GMU) ? 8u : 7u;
        const IOReturn st = (gate.verdict == SHENG_GPU_RESTART_FAIL_CLOSED_GMU)
            ? kIOReturnUnsupported : kIOReturnNotReady;
        r[1] = step; r[2] = uint32_t(st); r[3] = d[0];
        uint32_t fsr = 0xdeadu, fsynr = 0u;
        uint64_t far = 0ull;
        if (gate.gx_readable) gpuSmmuFault(&fsr, &far, &fsynr);
        static const char kFmtRecFc[] GP_RO_CONST =
            "gpuRestart fail-closed v=%u ifpc=%u acd=%u gx=%x ahb=%x fc=%x ao=%x R=%x I=%x F=%x r=%x/%x cpi=%x prot=%x";
        char text[224];
        snprintf(text, sizeof text, kFmtRecFc, unsigned(gate.verdict),
                 (ifpcFlag(kIfpcFlagWanted) || ifpcWasEnabled || gVoteInputs.enable_ifpc != 0u) ? 1u : 0u,
                 gVoteInputs.enable_acd != 0u ? 1u : 0u,
                 gate.gx_status, gate.ahb_status, gate.fence_ctrl, ao,
                 d[0], d[1], d[2], d[3], d[4], d[5], d[6]);
        IOLog("[adreno recovery] %s\n", text);
        if (&native_gpu_trace_record) {
            uint64_t values[12] = {};
            strlcpy(reinterpret_cast<char *>(&values[1]), text, sizeof(values) - sizeof(values[0]));
            native_gpu_trace_record(65u /* GpuTraceProblem */, 0, values, 12);
        }
        static const char kFmtRecSmmu[] GP_RO_CONST =
            "gpuRestart smmu fsr=%x far=%llx fsynr=%x";
        char smmuText[88];
        snprintf(smmuText, sizeof smmuText, kFmtRecSmmu, fsr, (unsigned long long)far, fsynr);
        IOLog("[adreno recovery] %s\n", smmuText);
        if (&native_gpu_trace_record) {
            uint64_t values[12] = {};
            strlcpy(reinterpret_cast<char *>(&values[1]), smmuText, sizeof(values) - sizeof(values[0]));
            native_gpu_trace_record(65u /* GpuTraceProblem */, 0, values, 12);
        }
        if (gate.gx_readable) {
            (void)ringWrite(nullptr, A740_RBBM_INT_0_MASK, 0x33d283c2u & ~kGpuFaultIrqMask);
            (void)ringWrite(nullptr, A740_RBBM_INT_CLEAR_CMD, ~0u);
            unmaskGpuIrqPaired();
        }
        flushBootLogNow();
        return st;
    }

    IOLog("[adreno recovery] gpuRestart pre-reset v=%u gx=%x ahb=%x fc=%x c=%u\n",
          unsigned(gate.verdict), gate.gx_status, gate.ahb_status, gate.fence_ctrl, completed);
    flushBootLogNow();

    auto fail = [&](uint32_t step, IOReturn status) {
        r[1] = step; r[2] = uint32_t(status);
        if (gIfpc.lock) IOLockLock(gIfpc.lock);
        ifpcSetFlag(kIfpcFlagEnabled, false);
        ifpcSetFlag(kIfpcFlagPaused, false);
        ifpcSetFlag(kIfpcFlagRecovering, false);
        ifpcSetFlag(kIfpcFlagNoActivate, true);
        if (sheng_gpu_ifpc_gx_live_ready(&kIfpcOps, nullptr) != 0) ifpcSetFlag(kIfpcFlagFailed, true);
        native_gpu_ifpc[1] = 0u;
        if (gIfpc.lock) IOLockUnlock(gIfpc.lock);
        if (sheng_gpu_ifpc_gx_live_ready(&kIfpcOps, nullptr) == 0) {
            (void)ringWrite(nullptr, A740_RBBM_INT_0_MASK, 0x33d283c2u & ~kGpuFaultIrqMask);
            (void)ringWrite(nullptr, A740_RBBM_INT_CLEAR_CMD, ~0u);
            unmaskGpuIrqPaired();
        }
        IOLog("[adreno recovery] gpuRestart fail step=%u st=%x c=%u\n", step, uint32_t(status), completed);
        flushBootLogNow();
        return status ? status : kIOReturnIOError;
    };
    gpuWr(A740_CP_SQE_CNTL, 3);
    // spin_until is bounded by ADRENO_IDLE_TIMEOUT (1 s); a GBIF register read is well under a microsecond, so 1000000 reads stay inside it.
    IOReturn status = ring->busHalt(true, 1000000);
    if (status) return fail(2, status);
    gpuWr(A740_RBBM_SW_RESET_CMD, 1); (void)gpuRd(A740_RBBM_SW_RESET_CMD); IODelay(1);
    IODelay(100);
    gpuWr(A740_RBBM_SW_RESET_CMD, 0); (void)gpuRd(A740_RBBM_SW_RESET_CMD); IODelay(1);
    r[3] = gpuRd(A740_RBBM_STATUS);
    gpuHwInit(true);
    IOLog("[adreno recovery] gpuRestart post-hwinit rbbm=%x c=%u\n", r[3], completed);
    flushBootLogNow();
    status = ring->restart(completed);
    if (status) return fail(3, status);
    gpuWr64(A740_CP_BV_RB_RPTR_ADDR, gGpuBuffers[2].iova + 8);
    gpuWr(A740_CP_SQE_CNTL, 1);
    // The power-up list stays as a7xx_patch_pwrup_reglist wrote it at bring-up (pwrup_reglist_emitted).
    const NativeAdrenoRingIo rio{nullptr, ringWrite, ringRead, ringBarrier, nullptr, nullptr};
    const NativeAdrenoCpInitConfig config{gGpuBuffers[0].iova, gGpuBuffers[3].iova, 1};
    const NativeAdrenoRingClock clock{nullptr, ringNow, nullptr};
    NativeAdrenoCpInit init;
    uint32_t fence = 0;
    status = init.run(&rio, ring, &config, &fence, false);
    if (status) return fail(4, status);
    status = ring->idle(&clock, 1000000);
    if (status) return fail(5, status);
    if (native_gpu_zap[0] == 9) {
        uint32_t words[2] = {};
        if (AdrenoPM4Type7(0x66, 1, &words[0]) != AdrenoPM4Success) return fail(6, kIOReturnInternalError);
        status = ring->submitUnfenced(words, 2);
        if (!status) status = ring->idle(&clock, 1000000);
        if (status) return fail(6, status);
    }
    r[1] = 0; r[2] = 0;
    if (gIfpc.lock) IOLockLock(gIfpc.lock);
    ifpcSetFlag(kIfpcFlagRecovering, false);
    if (gIfpc.lock) IOLockUnlock(gIfpc.lock);
    {
        const boolean_t irqPrev = gpuIrqMaskLockAcquire();
        gBlockedIrqStreak = 0u;
        __atomic_store_n(&gGpuIrqMasked, 0u, __ATOMIC_RELEASE);
        if (gIrqAttached && armcpu_spi_mask) (void)armcpu_spi_mask(332u, false);
        gpuIrqMaskLockRelease(irqPrev);
    }
    IOLog("[adreno recovery] gpuRestart done rbbm=%x c=%u\n", r[3], completed);
    flushBootLogNow();
    return kIOReturnSuccess;
}
void gpuStart() {
    char row[64];
    uint32_t *c = native_gpu_cp;
    if (!NativeAdrenoGpuContextBringup || !NativeAdrenoGpuContextBuffers || !gSmmuMap) {setRow(6, "Q nolink"); return;}
    // 1. The GPU's own context bank and buffers (arm-smmu-qcom: the GPU always gets bank 0; DT iommus SIDs 0 and 1).
    NativeAdrenoGmuContextReport &q = native_gpu_context;
    // Before the bring-up: owned BOs on the IO-coherent path are not write-combined (the mode applies once the coherence proof passes).
    {unsigned owned = 0; PE_parse_boot_argn("gpu-owned-coherent", &owned, sizeof owned); native_adreno_owned_coherent = owned ? 1 : 0;}
    if (ifpcFlag(kIfpcFlagWanted)) {
        if (!gIfpc.lock) gIfpc.lock = IOLockAlloc();
        if (gIfpc.lock) {
            __atomic_store_n(&gCtxOobStubHit, 0u, __ATOMIC_RELAXED);
            NativeAdrenoGpuContextSetOobHooks(boardOobAcquire, boardOobRelease, nullptr);
            gIfpc.ctx_oob_hooks_installed = (__atomic_load_n(&gCtxOobStubHit, __ATOMIC_RELAXED) == 0u);
        }
    }
    const IOReturn ctx = NativeAdrenoGpuContextBringup(reinterpret_cast<volatile uint8_t *>(gSmmuMap->getVirtualAddress()),
        kSmmuWindow, 0, 2, 0, 0, 1, 1, gpuCtxProgress, &q);
    // Q s<step> st<IOReturn> k<program>/<attach kit status> p<phase>e<enabled> r<route phase>v<verified> n<spans>
    snprintf(row, sizeof row, "Q s%u st%x k%u/%u p%ue%u r%uv%u n%u", q.step, unsigned(ctx), q.program_status, q.route_status,
             q.program_phase, q.program_enabled, q.route_phase, q.routes_verified, q.spans);
    setRow(6, row);
    if (ctx) return;
    gpuSetActlr();
    c[0] = 1;
    if (NativeAdrenoGpuContextBuffers(gGpuBuffers)) {setRow(7, "C1 buffers refused"); return;}
    for (unsigned i = 0; i < GpuBufferCount; ++i) {
        IODeviceMemory *m = IODeviceMemory::withRange(gGpuBuffers[i].physical, gGpuBuffers[i].bytes);
        if (m) {
            gGpuMaps[i] = OSSharedPtr<IOMemoryMap>(m->map(kIOMapAnywhere | kIOMapWriteCombineCache), OSNoRetain);
            m->release();
        }
        if (!gGpuMaps[i]) {setRow(7, "C1 nomap buffer"); return;}
        gGpuCpu[i] = reinterpret_cast<volatile uint8_t *>(gGpuMaps[i]->getVirtualAddress());
    }
    // 2. SQE: adreno_fw_create_bo copies the firmware without its first dword.
    c[0] = 2;
    const uint64_t sqe = &native_adreno_sqe_firmware_image_size ? native_adreno_sqe_firmware_image_size : 0;
    if (sqe < 8 || sqe - 4 > gGpuBuffers[0].bytes) {setRow(7, "C2 no sqe image"); return;}
    for (uint64_t i = 4; i < sqe; ++i) gGpuCpu[0][i - 4] = native_adreno_sqe_firmware_image[i];
    __asm__ volatile("dsb sy" ::: "memory");
    for (uint64_t i = 4; i < sqe; ++i) if (gGpuCpu[0][i - 4] != native_adreno_sqe_firmware_image[i]) {c[1] = uint32_t(i); break;}
    if (c[1]) {snprintf(row, sizeof row, "C2 sqe readback differs at %x", c[1]); setRow(7, row); return;}
    // 3. hw_init (a6xx_gpu.c), A740 branches only. OOB GPU_SET is already held (mode 8).
    c[0] = 3;
    gpuHwInit();
    // Clear any stale boot-time AHB fence state before ringRead()/ringWrite() run.
    gmuWr(SHENG_GMU_REG_AHB_FENCE_STATUS_CLR, 0x7u);
    gmuWr(SHENG_GMU_REG_AO_AHB_FENCE_CTRL, 0u);
    ifpcBarrier(nullptr);
    // 4. Ring 0 (MSM_GPU_RB_CNTL_DEFAULT: 32 KiB, block 32; hw_apriv uses the hardware rptr shadow at memptrs+0).
    c[0] = 4;
    const NativeAdrenoRingIo rio{nullptr, ringWrite, ringRead, ringBarrier, nullptr, nullptr};
    const NativeAdrenoRingCache cache{nullptr, ringPublish, ringAcquire};
    native_adreno_fence_phys = gGpuBuffers[2].physical;   // the page the CP writes its timestamps to, for the UFS log
    const IOReturn attached = gRing.attach(&rio, &cache, const_cast<uint8_t *>(gGpuCpu[1]), gGpuBuffers[1].bytes,
        gGpuBuffers[1].iova, const_cast<uint8_t *>(gGpuCpu[2]), gGpuBuffers[2].bytes, gGpuBuffers[2].iova);
    if (attached) {snprintf(row, sizeof row, "C4 ring attach %x", unsigned(attached)); setRow(7, row); return;}
    // The CP counter stamps around each job's buffers and the jobs' timeline are diagnostics (diag=1; the board's ring is this one,
    // not the service's); gpu-timeline=0 or 1 overrides the stamps.
    {unsigned timeline = 0, diag = 0; PE_parse_boot_argn("diag", &diag, sizeof diag); native_adreno_diag = diag == 1;
     if (!PE_parse_boot_argn("gpu-timeline", &timeline, sizeof timeline)) timeline = diag == 1;
     gRing.setTimeline(timeline != 0); gTimelineWanted = timeline != 0;}
    gpuWr64(A740_CP_BV_RB_RPTR_ADDR, gGpuBuffers[2].iova + 8);   // rbmemptr(bv_rptr)
    // Mode 1 (default, cf. SM8550/A740 xigua 0304bbc0): foreground interactive apps share Ring 0
    // FIFO behind the compositor (eliminating Ring 1 preemption stalls and enabling scheduledPresent),
    // while low/background work (priority=2/3) stays isolated on Ring 1.
    // Boot overrides: 0 one ring, 1 low/background on ring 1 (default), 2 normal work on ring 1 too.
    {unsigned preempt = 1; PE_parse_boot_argn("gpu-preempt", &preempt, sizeof preempt); gPreemptWanted = preempt == 1 || preempt == 2; gPreemptMode = preempt == 2 ? 2 : 1;}
    if (gPreemptWanted) {
        const IOReturn second = gRing1.attachSecondary(&rio, &cache, const_cast<uint8_t *>(gGpuCpu[9]), gGpuBuffers[9].bytes,
            gGpuBuffers[9].iova, const_cast<uint8_t *>(gGpuCpu[10]), gGpuBuffers[10].bytes, gGpuBuffers[10].iova);
        if (second) {snprintf(row, sizeof row, "C4 ring1 attach %x", unsigned(second)); setRow(7, row); return;}
        gRing1.setTimeline(gTimelineWanted);   // the second ring's jobs are stamped too: their GPU time says what runs there
        const IOReturn p0 = gRing.setPreempt(gGpuBuffers[5].iova, gGpuBuffers[7].iova, gGpuBuffers[2].iova + 8);
        const IOReturn p1 = gRing1.setPreempt(gGpuBuffers[6].iova, gGpuBuffers[8].iova, gGpuBuffers[10].iova + 8);
        if (p0 || p1) {snprintf(row, sizeof row, "C4 preempt %x/%x", unsigned(p0), unsigned(p1)); setRow(7, row); return;}
        gpuWr64(A740_CP_BV_RB_RPTR_ADDR, gGpuBuffers[2].iova + 8);
    }
    gpuWr(A740_CP_SQE_CNTL, 1);
    // 5. a7xx_patch_pwrup_reglist and a7xx_cp_init through the ring.
    // When gpu-ifpc=1, pack the full A740 IFPC (58) + preemption (16) + dynamic pipe (2) restore list
    // and pre-enable RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE (0x8e50) before reading it, matching Linux a6xx_gpu.c.
    c[0] = 5;
    size_t written = 0;
    IOReturn list = kIOReturnSuccess;
    if (ifpcFlag(kIfpcFlagWanted)) {
        if (gPreemptWanted) gpuWr(SHENG_A740_REG_RB_GMEM_SAVE_RESTORE, 1u);
        const int rc = sheng_gpu_ifpc_build_pwrup(rawRingRead, rawRingWrite, nullptr,
            const_cast<uint8_t *>(gGpuCpu[3]), gGpuBuffers[3].bytes, &written);
        list = rc == 0 ? kIOReturnSuccess : kIOReturnIOError;
        if (rc == 0) native_gpu_ifpc[9] = SHENG_A740_IFPC_REG_COUNT;
    } else {
        list = NativeAdrenoPwrupList::buildA740(ringRead, nullptr, const_cast<uint8_t *>(gGpuCpu[3]),
            gGpuBuffers[3].bytes, &written);
    }
    if (list) {snprintf(row, sizeof row, "C5 pwrup list %x", unsigned(list)); setRow(7, row); return;}
    __asm__ volatile("dsb sy" ::: "memory");
    const NativeAdrenoCpInitConfig config{gGpuBuffers[0].iova, gGpuBuffers[3].iova, 1};   // base written above, before SQE_CNTL
    uint32_t fence = 0;
    c[2] = uint32_t(gCpInit.run(&rio, &gRing, &config, &fence));
    if (c[2]) {cpRow("ref"); return;}
    c[0] = 6;
    cpRow("sent");
    const NativeAdrenoRingClock clock{nullptr, ringNow, ringIdle};
    c[3] = gRing.wait(fence, &clock, 200000, &c[4]);
    if (c[3]) {cpRow(c[3] == NativeAdrenoRingFenceTimeout ? "to" : "flt"); return;}
    // 6. First real command: CP_MEM_WRITE (opcode 0x3d: address lo/hi, data) into the scratch page, then its fence.
    c[0] = 7;
    volatile uint32_t *scratch = reinterpret_cast<volatile uint32_t *>(gGpuCpu[4]);
    scratch[0] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    uint32_t words[4] = {};
    if (AdrenoPM4Type7(0x3d, 3, &words[0]) != AdrenoPM4Success) {cpRow("pm4"); return;}
    words[1] = uint32_t(gGpuBuffers[4].iova); words[2] = uint32_t(gGpuBuffers[4].iova >> 32); words[3] = 0x5e9a740;
    c[5] = uint32_t(gRing.submit(words, 4, &fence));
    if (c[5]) {cpRow("wref"); return;}
    c[6] = gRing.wait(fence, &clock, 200000, &c[4]);
    c[7] = scratch[0];
    c[0] = c[6] ? 8 : (c[7] == 0x5e9a740 ? 10 : 9);
    // C10 = the GPU wrote the scratch word through its own 4K context and signalled the fence.
    cpRow(c[0] == 10 ? "ok" : c[6] ? "wto" : "wmiss");
    // gpu-zap=0 skips the zap/secure-mode step (int-019 bisect: int-017 stalled userspace at the logo, int-018 with
    // the probe off reached the desktop). The CP then stays in secure mode, as in int-016.
    if (c[0] == 10) {
        setRow(6, "S zap");
        if (zapLimit()) zapAndSecure();
        else setRow(2, "Z off");
        startHeartbeatThread();
        setRow(6, "S irq");
        irqAndTimer();
        const bool selftest = bootArg("gpu-selftest", 0) != 0;
        if (selftest) userClientTest();
        setRow(5, "P start");
        if (native_adreno_set_restart) native_adreno_set_restart(gpuRestart, nullptr);
        publishAndWrapperTest(selftest);
        __atomic_store_n(&gGpuUserPublished, 1u, __ATOMIC_RELEASE);
        if (bootArg("gpu-metal", 0) == 1) publishMetal();
        if (ifpcFlag(kIfpcFlagWanted) && gPreemptWanted && gIfpc.preempt_setup_ok &&
            gIfpc.preempt_oob_hooks_installed && gIfpc.ctx_oob_hooks_installed &&
            gIfpc.lock && bootArg("gpu-perf", 0) != 1) {
            static const char kArgIfpcKeepalive[] GP_RO_CONST = "gpu-ifpc-load-keepalive";
            ifpcSetFlag(kIfpcFlagLoadKeepalive, bootArg(kArgIfpcKeepalive, 1) != 0);
            IOLockLock(gIfpc.lock);
            if (!ifpcFlag(kIfpcFlagNoActivate) && !ifpcFlag(kIfpcFlagFailed)) {
                ifpcKeepaliveClearIfIdle();
                gmuWr(SHENG_GMU_REG_AHB_FENCE_STATUS_CLR, 0x7u);
                gmuWr(SHENG_GMU_REG_AO_AHB_FENCE_CTRL, 0u);
                ifpcBarrier(nullptr);
                __atomic_store_n(&gIfpc.active, 1u, __ATOMIC_SEQ_CST);
                ifpcSetFlag(kIfpcFlagEnabled, true);
                ifpcSetFlag(kIfpcFlagPaused, false);
                native_gpu_ifpc[1] = 1u;
                ifpcDrainRawReadersAndReleaseOob();
            }
            IOLockUnlock(gIfpc.lock);
        }
        if (bootArg("gpu-dcvs", 0)) startGpuDcvs();
    }
}
// GPU frequency governor (`gpu-dcvs=1`, after the Metal service is published): the GMU's XO power counter 0 counts 19.2 MHz
// ticks while the GPU is busy (a6xx_gpu.c hw_init: GPU_GMU_AO_GPU_CX_BUSY_MASK 0xff000000, countable 5 on counter 0, enable). Every
// 16 ms it sums the last `gpu-dcvs-span` windows and takes the frequency that would have kept that span 50 % busy (msm_gpu_devfreq's
// upthreshold 50). A window's work is its busy time times the frequency it ran at, so the sum holds across a level change. The
// governor goes up at once to the lowest level at or above 1.1 x of that frequency, to the top when the span was over 85 % busy or
// after 50 ms busy without a break; it goes down one level after 4 windows in a row (5 right after a step up) that would have needed
// at most 0.8 x the next lower level, and back to the floor after 80 ms without work. `gpu-dcvs-min` is the floor level (default 1,
// 220 MHz). Each change is the same HFI GX_BW_PERF_VOTE as the boot vote, with that level's bandwidth. OPP MHz in sheng-gmu's table
// order.
// The span is 1 window by default: every window is judged by itself, and a load that starts in full reaches the top one window
// later. A window is shorter than the gap between two jobs of a sparse load, so its busy share is the length of the one job in it:
// at 680 MHz a job over 5.8 ms (36.2 % = 0.8 x 615 / (2 x 680)) clears the step-down count, and at 615 MHz a job over 7.3 ms
// (45.5 % = 1 / (2 x 1.1)) asks for more than 615 MHz. A few such jobs a second hold the top two levels at 10 to 13 % busy.
// `gpu-dcvs-span=3` judges about 50 ms instead, the interval msm_gpu_devfreq applies its threshold to. With a span above 1 the way
// down uses the busiest span of the last 16 windows (260 ms): between two jobs the span is empty for 3 or 4 windows, enough for
// the 4 windows of a step down, which the next job would undo. The span costs time on the frame (a job runs longer at the lower
// level before its fence signals, and the top is reached after three windows instead of one), so it is an option.
// native_gpu_dcvs_windows[4] is the measured length of the longest job, which decides whether the span rule applies to a load.
constexpr uint32_t kGpuMHz[9] = {0, 220, 295, 348, 401, 475, 550, 615, 680};
constexpr unsigned kGpuTop = 8;
constexpr unsigned kGpuSpanMax = 8;   // `gpu-dcvs-span` at most
constexpr unsigned kGpuKeep = 16;     // windows whose busiest span decides a step down
extern "C" {
// [0] 1 running, [1] level now, [2] changes, [3] failed votes, [4] busy % over the last 10 s, [5..12] % of those 10 s at levels 1..8,
// [13] touch boosts, [14] wake boosts
volatile uint32_t native_gpu_dcvs[15];
// Every level change, the newest 256: [0] time (us since boot), [1] from << 56 | to << 48 | reason << 40 | span busy % << 32 | the MHz the span
// would have needed (32 bits). Reasons: 1 busy over 85 % or 50 ms without a break, 2 more frequency needed, 3 one step down, 4 idle for 80 ms,
// 5 touch boost, 6 wake boost, 7 raised to the floor, 8 the vote failed.
volatile uint64_t native_gpu_dcvs_log[256][2];
volatile uint32_t native_gpu_dcvs_log_count;
// Level changes since boot by the reason above ([1..8], [0] unused): which rule moves the level.
volatile uint32_t native_gpu_dcvs_reasons[9];
// The windows of the last 10 s: [0] how many, [1] with busy time, [2] of those under 1 % busy, [3] without busy time but with ring
// words pending, [4] the longest busy time in one window (us), [5] the MHz it ran at; [6] rests since boot (80 ms without work),
// [7] the span in windows. macOS runs 55 to 61 never counted a wake boost, also not after 10 s without a submission (run61, 181 to
// 191 s), so some window in every 80 ms shows work there and the GPU never counts as rested; [1] to [3] tell which kind of work.
volatile uint32_t native_gpu_dcvs_windows[8];
// Display-wait early governor wakeup & thermal protection telemetry:
// [0] display wait hints, [1] early wakes, [2] display-bound boosts, [3] warm thermal-cap windows, [4] cooling windows.
volatile uint32_t native_gpu_dcvs_extra[5];
// Live 3-window (~48 ms) GPU busy share in per mille (0..1000) for CpuFreqProbe workload classification.
volatile uint32_t sheng_gpu_busy_pm;
extern volatile uint32_t native_hid_input_events[8] __attribute__((weak_import));
extern volatile int32_t native_keyboard_hid_stats[6] __attribute__((weak_import));
extern volatile uint32_t native_adreno_method_stats[22][4] __attribute__((weak_import));
uint32_t native_adreno_submit_count(void) __attribute__((weak_import));
bool sheng_sched_has_active_gpu_render(void) __attribute__((weak_import));
extern volatile uint32_t native_thermal_info[9] __attribute__((weak_import));
extern volatile int32_t native_thermal_now[8] __attribute__((weak_import));
extern volatile uint32_t sheng_system_sleeping __attribute__((weak_import));
extern volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
extern volatile uint32_t native_external_display_active __attribute__((weak_import));
extern volatile uint32_t sheng_thermal_pressure_level __attribute__((weak_import));
bool sheng_thermal_boost_snapshot(ShengThermalBoostSnapshot *out) __attribute__((weak_import));
void sheng_gpu_note_display_wait(void);
}
uint64_t gDcvsLastDisplayWait = 0, gDcvsPendingDisplayWait = 0;
uint32_t gDcvsArmed = 0;
bool gDcvsDisplayWake = true;
IOLock *gGpuHfiLock = nullptr;
volatile uint32_t gGpuHfiReady = 0;
extern "C" void sheng_gpu_note_display_wait(void) {
    const uint64_t now = mach_absolute_time();
    __atomic_store_n(&gDcvsLastDisplayWait, now, __ATOMIC_RELAXED);
    uint64_t empty = 0;
    if (__atomic_compare_exchange_n(&gDcvsPendingDisplayWait, &empty, now, false,
            __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
        __atomic_fetch_add(&native_gpu_dcvs_extra[0], 1u, __ATOMIC_RELAXED);
        if (__atomic_load_n(&gDcvsArmed, __ATOMIC_SEQ_CST))
            thread_wakeup(event_t(&gDcvsArmed));
    }
}
bool waitForGpuDemand(bool eligible, unsigned sleepMs, uint64_t lastT) {
    if (!eligible || !gDcvsDisplayWake) {
        IOSleep(sleepMs);
        return false;
    }
    uint64_t deadline = 0;
    clock_interval_to_deadline(sleepMs, kMillisecondScale, &deadline);
    if (assert_wait_deadline(event_t(&gDcvsArmed), THREAD_UNINT, deadline) != THREAD_WAITING)
        return false;
    __atomic_store_n(&gDcvsArmed, 1u, __ATOMIC_SEQ_CST);
    bool early = true;
    if (__atomic_load_n(&gDcvsPendingDisplayWait, __ATOMIC_SEQ_CST))
        clear_wait(current_thread(), THREAD_AWAKENED);
    else
        early = thread_block(THREAD_CONTINUE_NULL) == THREAD_AWAKENED;
    __atomic_store_n(&gDcvsArmed, 0u, __ATOMIC_RELEASE);
    if (!early || mach_absolute_time() >= deadline) return false;
    // Preserve >= 2 ms integration interval for the 19.2 MHz XO busy counter.
    uint64_t minAbs = 0;
    nanoseconds_to_absolutetime(2000000ull, &minAbs);
    const uint64_t now = mach_absolute_time();
    if (now - lastT < minAbs &&
        assert_wait_deadline(event_t(&gDcvsPendingDisplayWait), THREAD_UNINT, lastT + minAbs) == THREAD_WAITING)
        thread_block(THREAD_CONTINUE_NULL);
    __atomic_fetch_add(&native_gpu_dcvs_extra[1], 1u, __ATOMIC_RELAXED);
    return true;
}
uint64_t gpuBusyTicks() {
    ShengGmuIo &io = gColdDevice.io;
    uint32_t hi = 0, lo = 0, hi2 = 0;
    io.read32(io.cookie, ShengGmuCore, kGmuReg(0x1f845), &hi);
    io.read32(io.cookie, ShengGmuCore, kGmuReg(0x1f844), &lo);
    io.read32(io.cookie, ShengGmuCore, kGmuReg(0x1f845), &hi2);
    if (hi2 != hi) io.read32(io.cookie, ShengGmuCore, kGmuReg(0x1f844), &lo);
    return (uint64_t)hi2 << 32 | lo;
}
bool gpuVote(unsigned level) {
    unsigned bw = 1;
    level = ShengGmuPerfVote ? ShengGmuPerfVote(level, &bw) : level;
    const uint32_t vote[3] = {1, level, bw};
    uint32_t out[16], error = 0;
    size_t count = 0;
    if (gGpuHfiLock) IOLockLock(gGpuHfiLock);
    const bool ok = !(AdrenoHfiExchange(&gColdDevice.hfi, 30, vote, 3, 1000, hfiWait, out, 16, &count, &error) || error);
    if (ok) {
        native_gpu_perf_vote[0] = level;
        native_gpu_perf_vote[1] = bw;
    }
    if (gGpuHfiLock) IOLockUnlock(gGpuHfiLock);
    return ok;
}
extern "C" void sheng_gpu_sleep_quiesce(void) {
    __atomic_store_n(&sheng_gpu_busy_pm, 0u, __ATOMIC_RELAXED);
    ifpcResumeFromLoad();
    if (!__atomic_load_n(&gGpuHfiReady, __ATOMIC_ACQUIRE)) return;
    if (native_gpu_perf_vote[0] != 1u) {
        if (gpuVote(1u)) {
            native_gpu_dcvs[1] = 1u;
            native_gpu_dcvs[2] = native_gpu_dcvs[2] + 1;
        } else {
            native_gpu_dcvs[3] = native_gpu_dcvs[3] + 1;
        }
    }
    if (__atomic_load_n(&gDcvsArmed, __ATOMIC_SEQ_CST))
        thread_wakeup(event_t(&gDcvsArmed));
}
void gpuPerfTick(uint64_t busyTicks) {
 static NativeGpuPerfCounters counters;static bool configured=false;
 static uint64_t sample=0,lastBusy=0;
 if(!boot_latency_enabled())return;
 if(!configured) {
  counters.configure([](uint32_t reg,uint32_t value){gpuWr(reg,value);});
  __asm__ volatile("dsb sy" ::: "memory");configured=true;
  for(unsigned i=0;i<NativeGpuPerfCount;++i) {
   const auto &c=NativeGpuPerfPlan[i];boot_latency_record(16,i,c.select,c.value,c.low,7,gpuRd(c.select));
  }
 }
 uint32_t before[26]={},after[26]={};
 const bool preempt=bootArg("gpu-preempt",2)!=0;
 const bool gotBefore=!preempt || (&native_adreno_preempt_stats && native_adreno_preempt_stats(before));
 uint64_t began=0;absolutetime_to_nanoseconds(mach_absolute_time(),&began);
 const auto values=counters.capture([](uint32_t reg){return gpuRd(reg);});
 uint64_t ended=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ended);
 const bool gotAfter=!preempt || (&native_adreno_preempt_stats && native_adreno_preempt_stats(after));
 uint32_t flags=values.first?1u:0u;
 if(before[0]!=after[0] || before[1]!=after[1])flags|=2;
 if(before[8] || after[8])flags|=4;
 if(!gotBefore || !gotAfter)flags|=8;
 if(values.reset)flags|=16;if(values.mismatch)flags|=32;if(values.unstable)flags|=64;
 const uint64_t id=++sample;
 for(unsigned first=0;first<NativeGpuPerfCount;first+=4) {
  uint64_t v[4]={};for(unsigned n=0;n<4 && first+n<NativeGpuPerfCount;++n)v[n]=values.values[first+n];
  boot_latency_record(17,id,first,v[0],v[1],v[2],v[3]);
 }
 boot_latency_record(18,id,began/1000,ended/1000,busyTicks-lastBusy,flags,(uint64_t)after[0]<<32|after[1]);
 boot_latency_record(19,id,values.mismatch,values.unstable,values.reset,(uint64_t)before[0]<<32|before[1],(uint64_t)after[0]<<32|after[1]);
 lastBusy=busyTicks;
}
void gpuDcvsThread(void *, wait_result_t) {
    ShengGmuIo &io = gColdDevice.io;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    const unsigned defaultDisplayWake = SHENG_GPU_DISPLAY_WAKE_OFF;
    const unsigned defaultMaxC = 74u;
    const unsigned defaultHystC = 6u;
    const unsigned defaultCpussCap = 1u;
    const unsigned defaultMaxLevel = 6u; // L6 = 550 MHz (cuts Adreno 740 peak heat/wattage vs 680 MHz)
#else
    const unsigned defaultDisplayWake = SHENG_GPU_DISPLAY_WAKE_DESKTOP;
    const unsigned defaultMaxC = 95u;
    const unsigned defaultHystC = 5u;
    const unsigned defaultCpussCap = 0u;
    const unsigned defaultMaxLevel = SHENG_GPU_TOP;
#endif
    const unsigned displayWakeMode = bootArg("gpu-dcvs-display-wake", defaultDisplayWake);
    ShengGpuDcvsConfig baseCfg = sheng_gpu_dcvs_make_config(
        bootArg("gpu-dcvs-min", 1),
        bootArg("gpu-dcvs-active-min", 1),
        bootArg("gpu-dcvs-idle-ms", 80),
        displayWakeMode != SHENG_GPU_DISPLAY_WAKE_OFF,
        bootArg("gpu-dcvs-max-c", defaultMaxC),
        bootArg("gpu-dcvs-hyst-c", defaultHystC));
    static const char kArgGpuMax[] GP_RO_CONST = "gpu-dcvs-max";
    unsigned maxLevel = bootArg(kArgGpuMax, defaultMaxLevel);
    if (maxLevel < baseCfg.floor) maxLevel = baseCfg.floor;
    if (maxLevel > SHENG_GPU_TOP) maxLevel = SHENG_GPU_TOP;
    baseCfg.max_level = maxLevel;
    if (baseCfg.active_floor > baseCfg.max_level) baseCfg.active_floor = baseCfg.max_level;
    sheng_gpu_dcvs_set_display_wake_mode(&baseCfg, displayWakeMode);
    static const char kArgCpussCap[] GP_RO_CONST = "gpu-dcvs-cpuss-cap";
    sheng_gpu_dcvs_set_cpuss_thermal_cap(&baseCfg, bootArg(kArgCpussCap, defaultCpussCap) != 0);
    ShengGpuDcvsConfig cfg = baseCfg;
    gDcvsDisplayWake = cfg.display_wake;
    io.write32(io.cookie, ShengGmuCore, kGmuReg(0x23b0e), 0xff000000u);
    uint32_t sel = 0;
    io.read32(io.cookie, ShengGmuCore, kGmuReg(0x1f841), &sel);
    io.write32(io.cookie, ShengGmuCore, kGmuReg(0x1f841), (sel & ~0xffu) | 1u << 5);
    io.write32(io.cookie, ShengGmuCore, kGmuReg(0x1f840), 1);
    io.barrier(io.cookie);
    unsigned cur = native_gpu_perf_vote[0] ? native_gpu_perf_vote[0] : kGpuTop;
    native_gpu_dcvs[0] = 1; native_gpu_dcvs[1] = cur;
    uint64_t lastBusy = gpuBusyTicks(), lastT = mach_absolute_time(), idleSince = lastT;
    uint64_t runNs = 0, winBusy = 0, winNs = 0, atLevel[kGpuTop + 1] = {};
    ShengGpuDcvsState dcvsState = {};
    unsigned hold = 0;
    unsigned span = bootArg("gpu-dcvs-span", 3);
    if (span < 1) span = 1;
    if (span > kGpuSpanMax) span = kGpuSpanMax;
    const unsigned keep = span > 1 ? kGpuKeep : 1;
    native_gpu_dcvs_windows[7] = span;
    // The last `span` windows (busy time, length, busy time x MHz), one bit per window that had work, and the last `keep` span needs.
    uint64_t spanBusy[kGpuSpanMax] = {}, spanNs[kGpuSpanMax] = {}, spanWork[kGpuSpanMax] = {}, kept[kGpuKeep] = {};
    unsigned spanAt = 0, keptAt = 0, spanActive = 0;
    uint32_t seen = 0, seenBusy = 0, seenFaint = 0, seenRing = 0, longestUs = 0, longestMHz = 0;
    uint64_t boostAbs = 0, touchEnd = 0, wakeEnd = 0, wakeAbs = 0;
    nanoseconds_to_absolutetime((uint64_t)bootArg("gpu-dcvs-boost-ms", 0) * 1000000, &boostAbs);
    nanoseconds_to_absolutetime(50000000ull, &wakeAbs);
    static const char kArgHidBoost[] GP_RO_CONST = "gpu-dcvs-hid-boost";
    const bool hidBoost = bootArg(kArgHidBoost, 0) != 0;
    // Mirror CpuFreqProbe.cpp hidActivity(): touchscreen reports ([6]), plus when gpu-dcvs-hid-boost=1 (off by default):
    // hardware/home button HID events ([4], [5]; excluding [3] idle tick) and keyboard/touchpad reports (native_keyboard_hid_stats[1]).
    auto hidActivity = [&]() -> uint32_t {
        uint32_t count = &native_hid_input_events ? native_hid_input_events[6] : 0u;
        if (hidBoost) {
            if (&native_hid_input_events) count += native_hid_input_events[4] + native_hid_input_events[5];
            if (&native_keyboard_hid_stats) count += static_cast<uint32_t>(native_keyboard_hid_stats[1]);
        }
        return count;
    };
    uint32_t hidCount = hidActivity();
    auto gpuSubmits = []() -> uint32_t {
        if (&native_adreno_submit_count) return native_adreno_submit_count();
        if (!&native_adreno_method_stats) return 0;
        return native_adreno_method_stats[5][0] + native_adreno_method_stats[19][0] + native_adreno_method_stats[21][0];
    };
    uint32_t lastSubmits = gpuSubmits();
    bool idle = false, eligible = false, wasSleeping = false;
    static const char kArgDcvsMmioRptr[] GP_RO_CONST = "gpu-dcvs-mmio-rptr";
    const bool dcvsMmioRptr = bootArg(kArgDcvsMmioRptr, 0) != 0;
    const bool tracePerf=bootArg("gpu-perf",0)==1;unsigned perfTick=0;
    uint64_t floorIdleSince = lastT;
    unsigned sleepMs = 16;
    for (;;) {
        if (&sheng_system_sleeping && __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE)) {
            if (!wasSleeping) {
                sheng_gpu_sleep_quiesce();
                cur = native_gpu_perf_vote[0] ? native_gpu_perf_vote[0] : 1u;
                wasSleeping = true;
            }
            eligible = false;
            IOSleep(50);
            continue;
        }
        if (wasSleeping) {
            wasSleeping = false;
            cur = native_gpu_perf_vote[0] ? native_gpu_perf_vote[0] : 1u;
            native_gpu_dcvs[1] = cur;
            dcvsState.down = 0;
            lastBusy = gpuBusyTicks();
            lastT = mach_absolute_time();
            idleSince = lastT;
            floorIdleSince = lastT;
            lastSubmits = gpuSubmits();
        }
        (void)waitForGpuDemand(eligible, sleepMs, lastT);
        (void)__atomic_exchange_n(&gDcvsPendingDisplayWait, uint64_t(0), __ATOMIC_ACQ_REL);
        if (&sheng_system_sleeping && __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE))
            continue;
        const uint64_t busy = gpuBusyTicks(), t = mach_absolute_time();
        {
            uint32_t gxSt = 3u;
            if (!gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuCore, kGxStatus, &gxSt)) {
                native_gpu_ifpc[2] = gxSt;
                if (gxSt & 3u) native_gpu_ifpc[3] = native_gpu_ifpc[3] + 1u;
                else native_gpu_ifpc[4] = native_gpu_ifpc[4] + 1u;
            }
        }
        if(tracePerf && !(++perfTick&1))gpuPerfTick(busy);
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(t - lastT, &ns);
        uint64_t busyNs = (busy - lastBusy) * 625 / 12;   // 52.083 ns per XO tick
        if (busyNs > ns) busyNs = ns;
        lastBusy = busy; lastT = t;
        if (!ns) continue;
        winBusy += busyNs; winNs += ns; atLevel[cur] += ns;
        const uint32_t nowSubmits = gpuSubmits();
        const bool submitsChanged = nowSubmits != lastSubmits;
        lastSubmits = nowSubmits;
        // Work in this window: >= 1% busy, ring pending (DRAM shadow by default to avoid 16 ms GX AHB stalls), or new submits.
        const bool ringPending = (dcvsMmioRptr && !ifpcFlag(kIfpcFlagWanted))
            ? (gxOn() && gmuAhbClean() && gpuRd(A740_CP_RB_RPTR) != gpuRd(A740_CP_RB_WPTR))
            : ringPendingNoMmio();
        const bool active = busyNs * 100 >= ns || ringPending || submitsChanged;
        const bool busyActive = busyNs * 100 >= ns * 3 || ringPending || submitsChanged;
        ++seen;
        if (busyNs) {
            ++seenBusy;
            if (busyNs * 100 < ns) ++seenFaint;
            if (busyNs / 1000 > longestUs) {longestUs = (uint32_t)(busyNs / 1000); longestMHz = kGpuMHz[cur];}
        } else if (active) {
            ++seenRing;
        }
        spanBusy[spanAt] = busyNs; spanNs[spanAt] = ns; spanWork[spanAt] = busyNs * kGpuMHz[cur];
        spanAt = (spanAt + 1) % span;
        spanActive = (spanActive << 1 | (active ? 1u : 0u)) & ((1u << span) - 1);
        uint64_t sumBusy = 0, sumNs = 0, sumWork = 0;
        for (unsigned i = 0; i < span; ++i) {sumBusy += spanBusy[i]; sumNs += spanNs[i]; sumWork += spanWork[i];}
        __atomic_store_n(&sheng_gpu_busy_pm, sumNs ? (uint32_t)(sumBusy * 1000ull / sumNs) : 0u, __ATOMIC_RELAXED);
        // The MHz that would have kept the span 50 % busy, and the highest such value of the last `keep` windows.
        const uint64_t need = sumWork * 2 / sumNs;
        kept[keptAt] = need;
        keptAt = (keptAt + 1) % keep;
        uint64_t peak = 0;
        for (unsigned i = 0; i < keep; ++i) if (kept[i] > peak) peak = kept[i];
        runNs = busyNs * 100 >= ns * 95 ? runNs + ns : 0;
        const uint32_t powerMode = sheng_power_read_mode();
        const bool extActive = &native_external_display_active &&
            __atomic_load_n(&native_external_display_active, __ATOMIC_ACQUIRE) != 0;
        const bool panelOff = (&native_legacy_panel_off &&
            __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) != 0) && !extActive;
        const uint32_t thermLevel = &sheng_thermal_pressure_level
            ? __atomic_load_n(&sheng_thermal_pressure_level, __ATOMIC_ACQUIRE) : 0u;
        const bool activeGpuRender = (&sheng_sched_has_active_gpu_render != nullptr) &&
            sheng_sched_has_active_gpu_render();
        cfg = sheng_gpu_dcvs_effective_config_ex(&baseCfg, powerMode, panelOff, thermLevel, activeGpuRender);
        const bool brightSaveOn = (&sheng_bright_save != nullptr &&
            __atomic_load_n(&sheng_bright_save, __ATOMIC_ACQUIRE) != 0u);
        sheng_gpu_dcvs_apply_bright_save(&cfg, powerMode, panelOff, activeGpuRender, brightSaveOn);
        gDcvsDisplayWake = cfg.display_wake;
        if (active) {
            idleSince = t;
            if (idle) {
                idle = false;
                if (cfg.allow_boost) {
                    wakeEnd = t + wakeAbs;
                    native_gpu_dcvs[14] = native_gpu_dcvs[14] + 1;
                }
            }
        }
        const uint32_t nowHid = hidActivity();
        if (nowHid != hidCount) {
            hidCount = nowHid;
            if (boostAbs && cfg.allow_boost) {
                if (t >= touchEnd) native_gpu_dcvs[13] = native_gpu_dcvs[13] + 1;
                touchEnd = t + boostAbs;
            }
        }
        uint64_t quietNs = 0;
        if (!spanActive && t >= idleSince) absolutetime_to_nanoseconds(t - idleSince, &quietNs);
        const uint64_t dispWait = __atomic_load_n(&gDcvsLastDisplayWait, __ATOMIC_RELAXED);
        uint64_t dispAgeNs = UINT64_MAX;
        if (dispWait && t >= dispWait) absolutetime_to_nanoseconds(t - dispWait, &dispAgeNs);
        int32_t gpuMc = SHENG_GPU_THERMAL_NONE;
        if (&sheng_thermal_boost_snapshot) {
            ShengThermalBoostSnapshot tsnap = {};
            if (sheng_thermal_boost_snapshot(&tsnap)) {
                uint64_t nowNs = 0;
                absolutetime_to_nanoseconds(t, &nowNs);
                if (nowNs < tsnap.sample_ns) nowNs = tsnap.sample_ns;
                if (sheng_thermal_snapshot_fresh(tsnap.sample_count, tsnap.sample_ns, nowNs, 2000000000ull))
                    gpuMc = tsnap.gpu_mc;
                else if (dcvsState.cooling)
                    gpuMc = cfg.max_mc; /* hold active cooldown on stale sampler snapshot */
            }
        } else if (&native_thermal_info && native_thermal_info[0] == 2 && &native_thermal_now) {
            gpuMc = native_thermal_now[SHENG_GPU_THERMAL_GROUP_GPU];
        }
        const ShengGpuDcvsInput dcvsIn = {
            cur, hold, spanActive, active, busyActive,
            sumBusy, sumNs, need, peak, runNs, quietNs, dispAgeNs,
            t < touchEnd, t < wakeEnd, gpuMc
        };
        const ShengGpuDcvsDecision dec = sheng_gpu_dcvs_decide(&cfg, &dcvsIn, &dcvsState);
        if (dec.display_boosted) __atomic_fetch_add(&native_gpu_dcvs_extra[2], 1u, __ATOMIC_RELAXED);
        if (dec.warm_capped) __atomic_fetch_add(&native_gpu_dcvs_extra[3], 1u, __ATOMIC_RELAXED);
        if (dec.cooling_sample) __atomic_fetch_add(&native_gpu_dcvs_extra[4], 1u, __ATOMIC_RELAXED);
        // Idle only after `idleNs` (400 ms default): prevents CPU stutters or inter-frame gaps from sawtoothing GPU/DDR down to L3.
        if (dec.rested && !idle) native_gpu_dcvs_windows[6] = native_gpu_dcvs_windows[6] + 1;
        if (dec.rested) idle = true;
        const unsigned want = dec.want, reason = dec.reason;
        if (want != cur) {
            const bool voted = gpuVote(want);
            const uint32_t slot = native_gpu_dcvs_log_count & 255;
            uint64_t tns = 0;
            absolutetime_to_nanoseconds(t, &tns);
            native_gpu_dcvs_log[slot][0] = tns / 1000;
            native_gpu_dcvs_log[slot][1] = (uint64_t)cur << 56 | (uint64_t)want << 48 | (uint64_t)(voted ? reason : 8) << 40 |
                                           (uint64_t)(sumBusy * 100 / sumNs) << 32 | (uint32_t)need;
            boot_latency_record(4,cur,want,voted?reason:8,sumBusy*100/sumNs,need,voted?want:cur);
            native_gpu_dcvs_log_count = native_gpu_dcvs_log_count + 1;
            native_gpu_dcvs_reasons[voted ? reason : 8] = native_gpu_dcvs_reasons[voted ? reason : 8] + 1;
            if (voted) {hold = want > cur; cur = want; native_gpu_dcvs[1] = cur; native_gpu_dcvs[2] = native_gpu_dcvs[2] + 1;}
            else native_gpu_dcvs[3] = native_gpu_dcvs[3] + 1;
            dcvsState.down = 0;
        }
        if (ifpcFlag(kIfpcFlagEnabled) && ifpcFlag(kIfpcFlagLoadKeepalive)) {
            const uint32_t gpuBusyNowPm = sumNs ? (uint32_t)(sumBusy * 1000ull / sumNs) : 0u;
            const bool pausedNow = ifpcFlag(kIfpcFlagPaused);
            const bool wantPause = sheng_gpu_ifpc_should_pause(
                cur, cfg.floor, gpuBusyNowPm, activeGpuRender ? 1 : 0,
                panelOff ? 1 : 0, quietNs, pausedNow ? 1 : 0) != 0;
            if (wantPause && !pausedNow) ifpcPauseForLoad();
            else if (!wantPause && pausedNow) ifpcResumeFromLoad();
        }
        eligible = sheng_gpu_dcvs_eligible(&cfg, dcvsState.cooling, gpuMc, cur);
        if (tracePerf || cur != cfg.floor || active || ringPending || (cfg.allow_boost && (t < touchEnd || t < wakeEnd)) ||
            (sleepMs > 16 && busyNs >= 160000ull)) {
            floorIdleSince = t;
            sleepMs = sheng_gpu_dcvs_poll_ms(panelOff, false, tracePerf);
        } else {
            uint64_t floorQuietNs = 0;
            absolutetime_to_nanoseconds(t - floorIdleSince, &floorQuietNs);
            sleepMs = sheng_gpu_dcvs_poll_ms(panelOff, floorQuietNs >= 500000000ull, tracePerf);
        }
        if (winNs >= 10000000000ull) {
            native_gpu_dcvs[4] = (uint32_t)(winBusy * 100 / winNs);
            for (unsigned l = 1; l <= kGpuTop; ++l) {native_gpu_dcvs[4 + l] = (uint32_t)(atLevel[l] * 100 / winNs); atLevel[l] = 0;}
            winBusy = winNs = 0;
            native_gpu_dcvs_windows[0] = seen; native_gpu_dcvs_windows[1] = seenBusy; native_gpu_dcvs_windows[2] = seenFaint;
            native_gpu_dcvs_windows[3] = seenRing; native_gpu_dcvs_windows[4] = longestUs; native_gpu_dcvs_windows[5] = longestMHz;
            seen = seenBusy = seenFaint = seenRing = longestUs = longestMHz = 0;
        }
    }
}
void startGpuDcvs() {
    thread_t thread = nullptr;
    if (kernel_thread_start(gpuDcvsThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
void heartbeat();
volatile bool gHeartbeatThread;
void heartbeatThread(void *, wait_result_t) {heartbeat();}
// The heartbeat runs on its own thread from the end of the zap, so the GPU rows keep refreshing even if a self-test below
// stalls (int-027's first BoAlloc never returned and froze rows 4..7).
void startHeartbeatThread() {
    thread_t thread = nullptr;
    if (kernel_thread_start(heartbeatThread, nullptr, &thread) == KERN_SUCCESS) {thread_deallocate(thread); gHeartbeatThread = true;}
}
void heartbeat() {
    // Row 4 from now on: seconds since the run ended, GX state, and (only with GX on) the GPU status words, so a photo
    // tells a live kernel from a hung one and shows whether the GPU stays idle.
    char row[64];
    static const char kArgHbMmio[] GP_RO_CONST = "gpu-hb-mmio";
    const bool hbMmioAllowed = bootArg(kArgHbMmio, 0) != 0;
    for (unsigned t = 0;; t += 2) {
        if (&sheng_system_sleeping && __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE)) {
            IOSleep(200);
            continue;
        }
        uint32_t info = 0;
        gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuCore, kG2hInfo, &info);
        const bool userPublished = __atomic_load_n(&gGpuUserPublished, __ATOMIC_ACQUIRE) != 0u;
        const bool gxSafe = (!userPublished || hbMmioAllowed) &&
                            !ifpcFlag(kIfpcFlagWanted) && gxOn() && gmuAhbClean() &&
                            native_gpu_fault_irq[0] == 0u && native_gpu_restart[1] == 0u;
        if (gxSafe && gpuRd(A740_CP_RB_RPTR) != gpuRd(A740_CP_RB_WPTR)) {
            // The ring is not drained: where each CP thread is (a6xx.xml A7XX: BV RB_RPTR 0xa66, IB1/IB2 base and remaining dwords
            // 0x928/0x92a and 0x92b/0x92d, BV IB1 0xa6d/0xa70), so a photograph tells which IB and how far into it the CP stopped.
            // Rows are 47 characters, so IB bases show their low 24 bits.
            static const char kFmtHbStall[] GP_RO_CONST = "H%u R%x r%x/%x b%x i%x/%x j%x v%x/%x";
            static const char kFmtHbStat[] GP_RO_CONST = "S%x/%x/%x I%x P%x/%x f%x a%x/%x c%x";
            static const char kFmtHbSqe[] GP_RO_CONST = "Q br %x %08x bv %x %08x";
            snprintf(row, sizeof row, kFmtHbStall, t, gpuRd(A740_RBBM_STATUS), gpuRd(A740_CP_RB_RPTR),
                     gpuRd(A740_CP_RB_WPTR), gpuRd(0x0a66), gpuRd(0x0928) & 0xffffff, gpuRd(0x092a), gpuRd(0x092d),
                     gpuRd(0x0a6d) & 0xffffff, gpuRd(0x0a70));
            // Row 3 (the load trace, finished by now): RBBM_STATUS1..3 (0x211..0x213; STATUS3 bit 24 SMMU stalled on fault),
            // CP_INTERRUPT_STATUS 0x823, CP_PROTECT_STATUS for BR/BV (0x824 / 0xa61) and the GPU context bank FSR (a terminated
            // translation fault does not stall the SMMU, so STATUS3 alone cannot rule one out).
            char stall[64];
            snprintf(stall, sizeof stall, kFmtHbStat, gpuRd(0x0211), gpuRd(0x0212),
                     gpuRd(0x0213), gpuRd(0x0823), gpuRd(0x0824), gpuRd(0x0a61), gpuFsr(), gActlr, gActlrSet, gSacr);
            setRow(3, stall);
            // Row 2: each thread's SQE PC and the header of the packet it is on. a6xx_cp_hw_err_irq() reads CP_SQE_STAT_DATA after
            // selecting index 1 for the current opcode; index 0 is the PC and successive reads advance (crashdec).
            uint32_t sqe[4];
            gpuWr(0x0908, 0); sqe[0] = gpuRd(0x0909); sqe[1] = gpuRd(0x0909);
            gpuWr(0x0a87, 0); sqe[2] = gpuRd(0x0a88); sqe[3] = gpuRd(0x0a88);
            snprintf(stall, sizeof stall, kFmtHbSqe, sqe[0], sqe[1], sqe[2], sqe[3]);
            setRow(2, stall);
            // int-070..099 showed the last submission's coherence sample here once per hang; int-100: the banner's GPUC/GPUW rows carry the write-combine audit, so row 2 keeps the SQE row: PC 0x222/0x1c3 with a zero
            // header is the stale-IB trap of int-065..069, anything else a wait inside the IB.
        } else if (gxSafe) {
            // Without a stall, row 2 shows the coherence samples, so a passing run still shows whether a CPU cache held an IB.
            if (native_adreno_coherence[0]) {
                char sample[64];
                // C<samples> m<samples with differing values> and the first such sample (else the newest).
                const unsigned at = native_adreno_coherence[4] ? 5 : 1;
                static const char kFmtHbCoh[] GP_RO_CONST = "C%u m%u c%x u%x v%x";
                snprintf(sample, sizeof sample, kFmtHbCoh, native_adreno_coherence[0], native_adreno_coherence[4],
                         native_adreno_coherence[at], native_adreno_coherence[at + 1], native_adreno_coherence[at + 2]);
                setRow(2, sample);
            }
            const volatile uint32_t *mem = reinterpret_cast<const volatile uint32_t *>(gGpuCpu[2]);
            // s<CB0 FSR> G<global GFSR at +0x48>: does the GPU fault through its context after the secure-mode exit?
            const uint32_t gfsr = gSmmuMap ? *reinterpret_cast<volatile uint32_t *>(gSmmuMap->getVirtualAddress() + 0x48) : 0xdead;
            // q<GPU interrupts handled> u<unhandled SPIs>
            static const char kFmtHbLive[] GP_RO_CONST = "H%u R%x I%x F%x r%x/%x f%x g%x s%x G%x q%u u%llu";
            snprintf(row, sizeof row, kFmtHbLive, t, gpuRd(A740_RBBM_STATUS),
                     gpuRd(A740_RBBM_INT_0_STATUS), gpuRd(A740_CP_HW_FAULT), gpuRd(A740_CP_RB_RPTR), gpuRd(A740_CP_RB_WPTR),
                     mem ? mem[1] : 0, info, gpuFsr(), gfsr, gIrqCount,
                     (unsigned long long)(&armcpu_spi_unhandled ? armcpu_spi_unhandled : 0));
        } else if (native_gpu_fault_irq[0] != 0u) {
            static const char kFmtHbFault[] GP_RO_CONST = "H%u flt#%u st=%x gx=%x ahb=%x r0=%x/%x";
            snprintf(row, sizeof row, kFmtHbFault, t, native_gpu_fault_irq[0], native_gpu_fault_irq[1],
                     native_gpu_fault_irq[3], native_gpu_fault_irq[5], native_gpu_fault_irq[6], native_gpu_fault_irq[7]);
        } else if (ifpcFlag(kIfpcFlagWanted) || userPublished) {
            uint32_t gxSt = 3u;
            gColdDevice.io.read32(gColdDevice.io.cookie, ShengGmuCore, kGxStatus, &gxSt);
            const volatile uint32_t *mem = reinterpret_cast<const volatile uint32_t *>(gGpuCpu[2]);
            static const char kFmtHbIfpc[] GP_RO_CONST = "H%u ifpc gx%x f%x g%x q%u";
            static const char kFmtHbPub[] GP_RO_CONST = "H%u pub gx%x f%x g%x q%u";
            snprintf(row, sizeof row, ifpcFlag(kIfpcFlagWanted) ? kFmtHbIfpc : kFmtHbPub,
                     t, gxSt, mem ? mem[1] : 0u, info, gIrqCount);
        } else {
            static const char kFmtHbOff[] GP_RO_CONST = "H%u gx-off g%x";
            snprintf(row, sizeof row, kFmtHbOff, t, info);
        }
        setRow(4, row);
        metalRows();
        registerExecObserver();
        if (!(gxSafe && gpuRd(A740_CP_RB_RPTR) != gpuRd(A740_CP_RB_WPTR))) gicRow();
        if (t == 4 || t == 40 || t == 120) ipiSelfTest();
        IOSleep(2000);
    }
}

void gpuOn() {
    char row[64];
    ShengGmuIo &io = gColdDevice.io;
    uint32_t *g = native_gpu_gx;
    auto rd = [&](unsigned w, uint32_t at) {uint32_t v = 0xdeadbeef; io.read32(io.cookie, w, at, &v); return v;};
    native_gpu_power_stage = 0x81;
    // a6xx_gmu_resume, after a successful a6xx_hfi_start: clear GMU2HOST and unmask only CM3_FAULT (A6XX_HFI_IRQ_MASK).
    io.write32(io.cookie, ShengGmuCore, kG2hClr, ~0u);
    io.write32(io.cookie, ShengGmuCore, kG2hMask, ~(1u << 23));
    io.barrier(io.cookie);
    g[3] = rd(ShengGmuCore, kGxStatus);
    // a6xx_gmu_set_initial_freq -> a6xx_hfi_set_freq: {ack_type 1 (blocking), freq index, bw index}. `gpu-perf=<n>` picks the
    // GPU OPP (1 = 220 MHz ... 8 = 680 MHz, default 1) and the bandwidth level that OPP's opp-peak-kBps names; the bandwidth vote is
    // also the DDR floor while the GPU is on (no GPU DCVS changes either afterwards).
    unsigned perf = 1, bw = 1;
    PE_parse_boot_argn("gpu-perf", &perf, sizeof(perf));
    perf = ShengGmuPerfVote ? ShengGmuPerfVote(perf, &bw) : 1;
    if (!ShengGmuPerfVote) bw = 1;
    native_gpu_perf_vote[0] = perf; native_gpu_perf_vote[1] = bw;
    const uint32_t vote[3] = {1, perf, bw};
    uint32_t out[16], error = 0;
    size_t count = 0;
    g[0] = AdrenoHfiExchange(&gColdDevice.hfi, 30, vote, 3, 1000, hfiWait, out, 16, &count, &error);
    g[1] = error;
    if (!g[0] && !error) {
        if (!gGpuHfiLock) gGpuHfiLock = IOLockAlloc();
        __atomic_store_n(&gGpuHfiReady, 1u, __ATOMIC_RELEASE);
    }
    native_gpu_power_stage = 0x82;
    g[2] = 101u;
    if (!g[0]) {
        // hw_init: a6xx_gmu_set_oob(GMU_OOB_GPU_SET), non-legacy bits: request 30, ack 31, 10 ms at 100 us.
        io.write32(io.cookie, ShengGmuCore, kH2gSet, 1u << 30);
        io.barrier(io.cookie);
        for (g[2] = 1; g[2] <= 100; ++g[2]) {
            if (rd(ShengGmuCore, kG2hInfo) & (1u << 31)) break;
            IODelay(100);
        }
        io.write32(io.cookie, ShengGmuCore, kG2hClr, 1u << 31);
        io.barrier(io.cookie);
    }
    g[4] = rd(ShengGmuCore, kGxStatus);
    uint32_t gdscr = 0;
    if (gVa[GPB_WIN_GPUCC]) gdscr = *reinterpret_cast<volatile uint32_t *>(gVa[GPB_WIN_GPUCC] + GPB_CC_GX_GDSCR);
    g[5] = gdscr;
    native_gpu_power_stage = 0x83;
    // GX on per a7xx_gmu_gx_is_on: GX_HM_GDSC_POWER_OFF (bit 0) and GX_HM_CLK_OFF (bit 1) both clear.
    const bool gx = !g[0] && g[2] >= 1u && g[2] <= 100u && !(g[4] & 3);
    if (gx) {
        g[6] = rd(ShengGmuGpu, kRbbmStatus);
        g[7] = rd(ShengGmuGpu, kGbifHalt);
    }
    // X v<vote status>/<fw error> o<ack polls, 101 = none> x<gx before>><after> c<GX GDSCR> R<RBBM_STATUS> H<GBIF_HALT>
    static const char kFmtGxOn[] GP_RO_CONST = "X v%u/%x o%u x%x>%x c%08x R%08x H%x P%u/%u";
    static const char kFmtGxOff[] GP_RO_CONST = "X v%u/%x o%u x%x>%x c%08x gx-off P%u/%u";
    if (gx) snprintf(row, sizeof row, kFmtGxOn, g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7],
                      native_gpu_perf_vote[0], native_gpu_perf_vote[1]);
    else snprintf(row, sizeof row, kFmtGxOff, g[0], g[1], g[2], g[3], g[4], g[5],
                   native_gpu_perf_vote[0], native_gpu_perf_vote[1]);
    setRow(5, row);
    native_gpu_power_stage = gx ? 0x87 : 0x8f;
    if (gx && mode() >= 9) gpuStart();
    if (gHeartbeatThread) for (;;) IOSleep(60000);
    heartbeat();
}
void gmuColdStart(const gpb_result &r) {
    char row[64];
    native_gpu_power_stage = 0x71;
    if (!ShengGmuColdStart || !ShengGmuBindMmio || !NativeAdrenoGmuContextPayloads || !native_adreno_firmware_image ||
        !&native_adreno_firmware_image_size || native_adreno_firmware_image_size < 4) {
        setRow(7, "S nolink");
        return;
    }
    for (unsigned w = 0; w < 5; ++w) {
        IODeviceMemory *memory = IODeviceMemory::withRange(kColdPhys[w], kColdLen[w]);
        if (memory) {
            gColdMaps[w] = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
            memory->release();
        }
        if (!gColdMaps[w]) {setRow(7, "S nomap window"); return;}
        gColdMmio.windows[w] = {reinterpret_cast<volatile unsigned char *>(gColdMaps[w]->getVirtualAddress()), kColdPhys[w],
                                kColdLen[w]};
    }
    NativeAdrenoGmuPayload payloads[5];
    const IOReturn got = NativeAdrenoGmuContextPayloads(payloads);
    if (got) {snprintf(row, sizeof row, "S payloads %x", static_cast<unsigned>(got)); setRow(7, row); return;}
    ShengGmuMemory *memory[5] = {&gColdConfig.icache, &gColdConfig.dummy, &gColdConfig.debug, &gColdConfig.log, &gColdConfig.hfi};
    for (unsigned i = 0; i < 5; ++i) {
        IODeviceMemory *m = IODeviceMemory::withRange(payloads[i].physical, payloads[i].bytes);
        if (m) {
            gPayloadMaps[i] = OSSharedPtr<IOMemoryMap>(m->map(kIOMapAnywhere | kIOMapWriteCombineCache), OSNoRetain);
            m->release();
        }
        if (!gPayloadMaps[i]) {setRow(7, "S nomap payload"); return;}
        *memory[i] = {reinterpret_cast<volatile uint32_t *>(gPayloadMaps[i]->getVirtualAddress()), payloads[i].bytes,
                      payloads[i].iova};
    }
    ShengGmuDevice &d = gColdDevice;
    d = {};
    if (ShengGmuBindMmio(&gColdMmio, &d.io)) {setRow(7, "S bind refused"); return;}
    d.services = {nullptr, coldSha256, coldNow, coldWait};
    gColdConfig.chip_id = 0x43050a01;
    gColdConfig.firmware = native_adreno_firmware_image;
    gColdConfig.firmware_bytes = static_cast<size_t>(native_adreno_firmware_image_size);
    gColdConfig.poll_budget = 200;   // ShengGmu also stops each poll at 10 ms, as gmu_poll_timeout(.., 100, 10000)
    // a6xx_gmu_resume, before a6xx_gmu_fw_start: clear every AO interrupt and unmask only the fatal ones.
    d.io.write32(d.io.cookie, ShengGmuCore, kAoIrqClr, ~0u);
    d.io.write32(d.io.cookie, ShengGmuCore, kAoIrqMask, ~kAoFatal);
    d.io.barrier(d.io.cookie);
    uint32_t before[4], after[4];
    readGmuState(before);
    static const ShengGmuStartupLimits limits GP_RO_CONST = {1000, 100, 50000, 2000000};
    setRow(7, "S running");
    native_gpu_power_stage = 0x72;
    const ShengGmuStatus status = ShengGmuColdStart(&d, &gColdConfig, &gStartup, &limits, &gColdResult);
    native_gpu_power_stage = status ? 0x7f : 0x77;
    readGmuState(after);
    const ShengGmuResult &l = gColdResult.load;
    const AdrenoHfiStartupResult &p = gColdResult.protocol;
    // GPU1: state before > after (SYSRESET/TCM_RET/RSC busy/HFI status); running firmware reads 0/1/0/1
    static const char kFmtM7[] GP_RO_CONST = "GPU m7 G%x/%x/%x/%x>G%x/%x/%x/%x";
    static const char kFmtProt[] GP_RO_CONST = "P%u g%u k%x e%x t%u n%u %llums s%u h%x r%x";
    static const char kFmtLoad[] GP_RO_CONST = "S%u ph%u h%u f%x H%x r%u%u a%x c%x v%u";
    snprintf(row, sizeof row, kFmtM7, before[0], before[1], before[2], before[3], after[0],
             after[1], after[2], after[3]);
    setRow(4, row);
    // GPU3: P<protocol status> g<stage> k<acknowledged stage mask> e<firmware error> t<transport> n<published commands>
    //   <elapsed ms> s<skipped response packets> h<first skipped header> r<its return header> (int-013: P8 t6 on the
    //   first reply, which the old exact-header match rejected)
    const AdrenoHfi &q = gColdDevice.hfi;
    snprintf(row, sizeof row, kFmtProt, gColdResult.protocol_status, p.stage,
             p.acknowledged_stages, p.firmware_error, p.transport_status, p.published_commands,
             static_cast<unsigned long long>(p.elapsed_us / 1000), q.skipped, q.skipped_header, q.skipped_ret);
    setRow(6, row);
    // GPU4: S<ShengGmuStatus> ph<load phase> h<hash ok> f<FW_INIT_RESULT> H<HFI status> r<FW ready>/<HFI ready>
    //   a<AO fault status> c<GMU2HOST info> v<reset verified>
    snprintf(row, sizeof row, kFmtLoad, status, l.phase, l.complete_hash_verified,
             l.firmware_init_result, l.hfi_status, l.firmware_ready_observed, l.hfi_ready_observed, l.ao_fault_status,
             l.cm3_fault_status, l.reset_verified);
    setRow(7, row);
    if (mode() >= 8 && status == ShengGmuSuccess) gpuOn();
    (void)r;
}
void gmuPrerequisites(const gpb_result &r) {
    char row[64];
    gpb_io io{nullptr, rd, wr, delayUs};
    gpb_result scratch = r;   // gpb_rd records io_error into this copy, not into the published result
    gpb_gmu_clocks &k = native_gpu_gmu_clocks;
    native_gpu_power_stage = 0x51;
    gpb_read_gmu_clocks(&io, &scratch, &k);
    // K p<PLL1 MODE> o<OPMODE> l<L_VAL> g<gmu root off><cfg> h<hub root off><cfg>
    //   b<cx_gmu><cxo><hub_cx_int><demet><gcc axi><gcc memnoc> v<GPLL0 vote bits 15/16>
    static const char kFmtClk[] GP_RO_CONST = "p%08x o%x l%08x g%x%03x h%x%03x b%x%x%x%x%x%x v%x";
    static const char kFmtClkOn[] GP_RO_CONST = "C s%u f%u l%u u%u/%u p%08x o%x h%03x g%03x";
    if (!k.done) snprintf(row, sizeof row, "K skip");
    else snprintf(row, sizeof row, kFmtClk, k.pll1_mode, k.pll1_opmode,
                  k.pll1_l, k.gmu_cmd >> 31, k.gmu_cfg & 0x7ff, k.hub_cmd >> 31, k.hub_cfg & 0x7ff,
                  gpb_branch_digit(k.cx_gmu), gpb_branch_digit(k.cxo), gpb_branch_digit(k.hub_cx_int),
                  gpb_branch_digit(k.demet), gpb_branch_digit(k.axi), gpb_branch_digit(k.memnoc), (k.gpll0_vote >> 15) & 3);
    setRow(6, row);
    if (mode() >= 6 && k.done) {
        // C s<last step> f<0 ok, 1 timeout/refused, 2 I/O> l<lock polls> u<hub>/<gmu update polls> then PLL1 MODE/OPMODE
        //   and the hub/gmu CFG low bits after the switch (505 = GPLL0/3, 303 = PLL1/2)
        native_gpu_power_stage = 0x61;
        gpb_gmu_clock_on &o = native_gpu_gmu_clock_on;
        gpb_gmu_clocks_on(&io, &scratch, &k, &o);
        snprintf(row, sizeof row, kFmtClkOn, o.step, o.failed, o.lock_polls, o.hub_polls,
                 o.gmu_polls, o.pll1_mode, o.pll1_opmode, o.hub_cfg & 0x7ff, o.gmu_cfg & 0x7ff);
        setRow(5, row);
        gpb_gmu_clocks after;
        gpb_read_gmu_clocks(&io, &scratch, &after);
        snprintf(row, sizeof row, kFmtClk, after.pll1_mode, after.pll1_opmode,
                 after.pll1_l, after.gmu_cmd >> 31, after.gmu_cfg & 0x7ff, after.hub_cmd >> 31, after.hub_cfg & 0x7ff,
                 gpb_branch_digit(after.cx_gmu), gpb_branch_digit(after.cxo), gpb_branch_digit(after.hub_cx_int),
                 gpb_branch_digit(after.demet), gpb_branch_digit(after.axi), gpb_branch_digit(after.memnoc),
                 (after.gpll0_vote >> 15) & 3);
        setRow(6, row);
        k.cx_gmu = after.cx_gmu;
    }
    // Command DB: copy with aligned 32-bit reads (the mapping is Device memory), then parse a stable snapshot.
    native_gpu_power_stage = 0x52;
    unsigned parse = 9, build = 9;
    uint32_t version = 0, magic = 0;
    if (!gCmdDb) gCmdDb = static_cast<uint8_t *>(IOMallocData(kCmdDbBytes));
    volatile uint32_t *db = gCmdDb ? mapWords(kCmdDbBase, kCmdDbBytes, gCmdDbMap) : nullptr;
    if (db) {
        for (uint64_t i = 0; i < kCmdDbBytes / 4; ++i) {
            const uint32_t w = db[i];
            memcpy(gCmdDb + 4 * i, &w, 4);
        }
        memcpy(&version, gCmdDb, 4);
        memcpy(&magic, gCmdDb + 4, 4);
        if (ShengGmuCommandDbInputs && ShengGmuBuildStartup) {
            static const char kArgGpuAcd[] GP_RO_CONST = "gpu-acd";
            static const char kArgGpuIfpc[] GP_RO_CONST = "gpu-ifpc";
            gVoteInputs = {};
            gVoteInputs.chip_id = 0x43050a01;   // a6xx_catalog.c A740 chip_ids, the ID ShengGmuVotes is pinned to
            parse = ShengGmuCommandDbInputs(gCmdDb, kCmdDbBytes, version, &gVoteInputs);
            if (parse == ShengGmuDbSuccess) {
                gVoteInputs.enable_acd = bootArg(kArgGpuAcd, 0) != 0 ? 1u : 0u;
                const bool ifpcWanted = bootArg(kArgGpuIfpc, 0) != 0;
                ifpcSetFlag(kIfpcFlagWanted, ifpcWanted);
                gVoteInputs.enable_ifpc = ifpcWanted ? 1u : 0u;
                native_gpu_ifpc[0] = ifpcWanted ? 1u : 0u;
                build = ShengGmuBuildStartup(&gVoteInputs, &gStartup);
            }
        } else parse = 8;
    }
    // GMU state words, only with the GMU clock and the GPUCC AHB clock already running (nothing here enables them).
    native_gpu_power_stage = 0x53;
    bool gmu = gpb_gmu_regs_readable(&scratch, &k);
    if (gmu) {
        volatile uint32_t *core = mapWords(kGmuPhys[0], kGmuLen[0], gGmuMaps[0]);
        volatile uint32_t *rscc = mapWords(kGmuPhys[1], kGmuLen[1], gGmuMaps[1]);
        volatile uint32_t *misc = mapWords(kGmuPhys[2], kGmuLen[2], gGmuMaps[2]);
        gmu = core && rscc && misc;
        if (gmu) {
            native_gpu_gmu_state[0] = core[kGmuSysReset / 4];
            native_gpu_gmu_state[1] = misc[kCxMiscTcmRet / 4];
            native_gpu_gmu_state[2] = rscc[kRsccSeqBusy / 4];
            native_gpu_gmu_state[3] = core[kGmuHfiStatus / 4];
        }
    }
    // D v<version> m<magic> p<parse ShengGmuDbStatus> s<build AdrenoHfiStartupStatus> x<GMxC present> then
    //   G<sysreset>/<tcm ret>/<rsc busy>/<hfi status>, or G- when the GMU clock is off
    char gmuText[32];
    if (gmu) snprintf(gmuText, sizeof gmuText, "G%x/%x/%x/%x", native_gpu_gmu_state[0], native_gpu_gmu_state[1],
                      native_gpu_gmu_state[2], native_gpu_gmu_state[3]);
    else snprintf(gmuText, sizeof gmuText, "G-");
    // Row 4 keeps the mode and the power summary and carries the GMU state, so a command-DB diagnostic in row 7 never hides it.
    snprintf(row, sizeof row, "GPU m%u io=%d pw%u%u %s", r.mode, r.io_error, r.powered_cx, r.powered_clocks, gmuText);
    setRow(4, row);
    if (parse != ShengGmuDbSuccess && parse != 9) {
        // H<slv_id>:<cnt> of the slave table (cmd_db_header.header[i], 16 bytes from offset 8) up to the first zero id
        int at = snprintf(gmuText, sizeof gmuText, "H");
        for (unsigned i = 0; i < 8 && at < static_cast<int>(sizeof gmuText) - 8; ++i) {
            uint16_t id, cnt;
            memcpy(&id, gCmdDb + 8 + 16 * i, 2);
            memcpy(&cnt, gCmdDb + 8 + 16 * i + 6, 2);
            if (!id) break;
            at += snprintf(gmuText + at, sizeof gmuText - static_cast<size_t>(at), "%x:%x ", id, cnt);
        }
    }
    if (gmuText[0] == 'H') snprintf(row, sizeof row, "D p%u %s", parse, gmuText);   // int-011 read v1 m0c0330db already
    else snprintf(row, sizeof row, "D v%x m%08x p%u s%u x%u %s", version, magic, parse, build, gVoteInputs.gmxc_present,
                  gmuText);
    setRow(7, row);
    native_gpu_power_stage = 0x5f;
    if (mode() >= 7) {
        const gpb_gmu_clock_on &o = native_gpu_gmu_clock_on;
        const bool idle = gmu && native_gpu_gmu_state[0] == 1 && !native_gpu_gmu_state[1] && !native_gpu_gmu_state[2] &&
                          !native_gpu_gmu_state[3];
        if (o.step == 7 && !o.failed && parse == ShengGmuDbSuccess && build == AdrenoHfiStartupSuccess && idle)
            gmuColdStart(r);
        else {
            snprintf(row, sizeof row, "S skip c%u/%u p%u s%u i%u", o.step, o.failed, parse, build, idle);
            setRow(7, row);
        }
    }
}
void probeThread(void *, wait_result_t) {
    registerExecObserver();
    unsigned mode = 0;
    PE_parse_boot_argn("gpu-power", &mode, sizeof mode);
    {unsigned us = 0; if (PE_parse_boot_argn("gpu-pause-us", &us, sizeof us) && us >= 20 && us <= 100000) gPauseUs = us;}
    if (mode > 9) mode = 9;
    IOSleep(10000);
    native_gpu_power_stage = 1;
    unsigned have = 0;
    for (unsigned w = 0; w < 5; ++w) {
        IODeviceMemory *memory = IODeviceMemory::withRange(kPhys[w], kLen[w]);
        if (!memory) continue;
        gMaps[w] = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
        memory->release();
        if (gMaps[w]) {gVa[w] = static_cast<uintptr_t>(gMaps[w]->getVirtualAddress()); have |= 1u << w;}
    }
    // Rows first show "mapped" so a fault in the sequence still leaves the stage on screen.
    char row[64];
    snprintf(row, sizeof row, "GPU m%u mapped=%02x running", mode, have);
    setRow(4, row);
    native_gpu_power_stage = 2;
    gpb_io io{nullptr, rd, wr, delayUs};
    gpb_run(&io, mode, have, &native_gpu_power_result);
    publish(native_gpu_power_result);
    native_gpu_power_stage = 3;
    if (mode >= 4) gmuContext(native_gpu_power_result);
    if (mode >= 5 && native_gpu_gmu_context.step == NativeAdrenoGmuContext::Ready && !native_gpu_gmu_context.status)
        gmuPrerequisites(native_gpu_power_result);
}
}

extern "C" void sheng_gpu_power_probe(void) {
    unsigned mode = 0;
    if (!PE_parse_boot_argn("gpu-power", &mode, sizeof mode) || !mode || native_gpu_power_stage) return;
    native_gpu_power_stage = 1;
    thread_t thread = nullptr;
    if (kernel_thread_start(probeThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else native_gpu_power_stage = 0xdead;
}
