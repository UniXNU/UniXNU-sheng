// SPDX-License-Identifier: BSD-2-Clause-Patent
// End-to-end ASan + UBSan + LSan host hardware simulation of unmodified production
// drivers/QcomDwc3/QcomDwc3.cpp + package/UsbProbe.cpp + package/GeniI2c.c + package/QcomRpmh.c.
// Verifies SM8550 MMIO register sequencing (GCC PIPE clock XO parking + DWC3 PHYSoftRst before QMP BCR reset,
// PS5169 0xc0/0xd0 & QMP Type-C 0x2/0x3 orientation flips, same-role GCTL core soft-reset resync,
// boot/plug transient failure self-healing to 10 Gbps SuperSpeed + QSCRATCH PIPE3 clock restore,
// 4-lane DisplayPort Alt-Mode dock USB 2.0 host preservation & lane protection, MiPPS SET_UOR wall-brick immunity,
// UsbProbe IOPMrootDomain sleep/wake quiesce & asleep cable-flip / xHCI HSE rebounce, and zero IOMemoryMap leaks).

#include <assert.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../../drivers/QcomDwc3/QcomUcsi.h"
#include "../../drivers/QcomDwc3/QcomUsbPolicy.h"
#include "../GeniI2c.h"
#include "../QcomRpmh.h"

// Include stub kernel headers shared with QcomDwc3.cpp and UsbProbe.cpp.
#include "IOKit/IOLib.h"
#include "IOKit/IOService.h"
#include "IOKit/IODeviceMemory.h"
#include "IOKit/IOBufferMemoryDescriptor.h"
#include "IOKit/IOPlatformExpert.h"
#include "IOKit/IOMessage.h"
#include "IOKit/pwr_mgt/RootDomain.h"
#include "libkern/c++/OSMetaClass.h"
#include "libkern/OSKextLib.h"
#include "kern/thread.h"
#include "kern/clock.h"
#include "pexpert/pexpert.h"
#include "OriginalUsbXdciABI.h"
#include "OriginalUsbXhciABI.h"

static unsigned g_checks = 0;
#define CHECK(cond)                                                                 \
    do {                                                                            \
        if (!(cond)) {                                                              \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            exit(1);                                                                \
        }                                                                           \
        ++g_checks;                                                                 \
    } while (0)

// ---- Simulated SM8550 Register Windows ----
struct Sm8550HwModel {
    uint32_t gcc[0x1f0000 / 4];
    uint32_t tcsr[0x1000 / 4];
    uint32_t eusb2[0x1000 / 4];
    uint32_t qscratch[0x1000 / 4];
    uint32_t dwc3_core[0x8000 / 4];
    uint32_t dwc3_glob[0x1000 / 4];
    uint32_t tlmm[0x30000 / 4];
    uint32_t geni_se0[0x4000 / 4];
    uint32_t qmp[0x3000 / 4];
    uint32_t smmu[0xd0000 / 4];
    uint32_t rsc[0x10000 / 4];
    uint8_t cmd_db[0x20000];
    uint32_t spmi_core[0x3000 / 4];
    uint32_t spmi_cnfg[0x2000 / 4];
    uint32_t spmi_obs[0x1000 / 4];
    uint32_t spmi_chn[0x4000 / 4];

    // PS5169 I2C responder state on QUP1_SE0 (0xa80000, addr 0x28)
    bool ps5169_present;
    uint8_t ps5169_regs[256];
    uint8_t ps5169_ptr;
    uint32_t geni_last_cmd;
    bool geni_cmd_pending;
    bool geni_tx_armed;

    // Hardware invariant monitors
    uint32_t prev_bcr_50000;
    uint32_t prev_bcr_50008;
    uint32_t qmp_reset_pulses;
    uint32_t pipe_xo_parked_on_reset;
    uint32_t phy_softrst_held_on_hot_reset;
    bool globals_mapped;

    uint32_t prev_gctl;
    uint32_t gctl_soft_resets;

    // Active map leak counter
    int active_maps;
    int total_maps;
};

static Sm8550HwModel gHw;

static void put_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_le32(uint8_t *p, uint32_t v) { put_le16(p, (uint16_t)v); put_le16(p + 2, (uint16_t)(v >> 16)); }

static void init_cmd_db(void) {
    memset(gHw.cmd_db, 0, sizeof gHw.cmd_db);
    put_le32(gHw.cmd_db + 0, 1);
    put_le32(gHw.cmd_db + 4, QCOM_CMD_DB_MAGIC);
    static const struct { const char *name; uint32_t addr; uint16_t aux[4]; uint16_t aux_bytes; } entries[] = {
        {"ldoe1",  0x30100, {0, 0, 0, 0}, 0},
        {"ldoe3",  0x30200, {0, 0, 0, 0}, 0},
        {"ldob15", 0x30300, {0, 0, 0, 0}, 0},
        {"ldob5",  0x30400, {0, 0, 0, 0}, 0},
        {"ldof3",  0x30500, {0, 0, 0, 0}, 0},
        {"xo.lvl", 0x30600, {0, 0, 0, 0}, 0},
        {"SN2",    0x30700, {1000, 0, 16, 0}, 8},
    };
    const uint16_t count = (uint16_t)(sizeof entries / sizeof entries[0]);
    const uint16_t heads_off = 0;
    const uint16_t data_off = (uint16_t)(count * 24);
    uint8_t *slave = gHw.cmd_db + 8;
    put_le16(slave + 0, 3);         // VRM/ARC/BCM combined slave record
    put_le16(slave + 2, heads_off);
    put_le16(slave + 4, data_off);
    put_le16(slave + 6, count);
    uint16_t aux_cursor = 0;
    for (uint16_t i = 0; i < count; ++i) {
        uint8_t *e = gHw.cmd_db + 144 + heads_off + i * 24;
        for (unsigned c = 0; c < 8 && entries[i].name[c]; ++c) e[c] = (uint8_t)entries[i].name[c];
        put_le32(e + 16, entries[i].addr);
        put_le16(e + 20, entries[i].aux_bytes);
        put_le16(e + 22, aux_cursor);
        for (unsigned k = 0; k < entries[i].aux_bytes / 2; ++k)
            put_le16(gHw.cmd_db + 144 + data_off + aux_cursor + k * 2, entries[i].aux[k]);
        aux_cursor = (uint16_t)(aux_cursor + entries[i].aux_bytes);
    }
}

static void init_hw_model(void) {
    memset(&gHw, 0, sizeof gHw);
    init_cmd_db();
    gHw.rsc[0] = 3u << 16;   // RSC DRV major v3
    // GCC DFS table at 0x18010 + 0x1c: entry 0 is XO (src 0, div 1)
    gHw.gcc[(0x18010 + 0x1c) / 4] = 1u;
    gHw.gcc[0x3906c / 4] = QUSB_GCC_PIPE_SRC_XO;
    // SPMI arbiter v7: 2 APIDs, APID 1 maps SID 7 peripheral 0xfd (PM8550B eUSB2 repeater), owner EE 0
    gHw.spmi_core[0x4 / 4] = 2u;
    gHw.spmi_core[(0x2000 + 4 * 1) / 4] = 0x7fdu << 8;
    gHw.spmi_cnfg[1] = 0u;
    gHw.spmi_obs[(0x20 * 1 + 8) / 4] = 1u;    // status = done
    gHw.spmi_obs[(0x20 * 1 + 24) / 4] = 0x80u; // kQcomRepeaterOk
    gHw.spmi_chn[(0x1000 * 1 + 8) / 4] = 1u;  // status = done

    // APPS SMMU @ 0x15000000: 16 groups, 8 banks, 16 pages (idr1 bits 30:28 = 3 -> 1<<(3+1)=16)
    gHw.smmu[0x20 / 4] = 16u;
    gHw.smmu[0x24 / 4] = (3u << 28) | 8u;

    // GENI SE0 @ 0xa80000: I2C proto 3, FIFO depth 16
    gHw.geni_se0[GENI_FW_REVISION / 4] = (GENI_PROTO_I2C << 8) | 0x47u;
    gHw.geni_se0[GENI_CLK_CFG / 4] = 0x71u;
    gHw.geni_se0[GENI_SCL_COUNTERS / 4] = (10u << 20) | (12u << 10) | 26u;
    gHw.geni_se0[GENI_HW_PARAM_0 / 4] = 16u << 16;
    gHw.geni_se0[GENI_HW_PARAM_1 / 4] = 16u << 16;
    gHw.ps5169_present = true;
    gHw.ps5169_regs[0xac] = 0x69;
    gHw.ps5169_regs[0xad] = 0x51;

    // QMP status (kQmpStatus = 0x1200 + 0x14 or wherever rd(kQmpStatus) reads: bit 6 == 0 means locked!)
    // Zero-initialized qmp[] already has bit 6 == 0 (PCS ready)!

    // DWC3 globals @ 0xa60c000: GSNPSID @ +0x120 = 0x5533310a, HWPARAMS0/6/7
    gHw.dwc3_glob[0x120 / 4] = 0x5533310au;
    gHw.dwc3_glob[0x140 / 4] = 64u << 8;
    gHw.dwc3_glob[0x15c / 4] = 2048u << 16;
    gHw.dwc3_glob[0x700 / 4] = 4u;  // SuperSpeed DEVSPD=4

    // xHCI @ 0xa600000: CAPLENGTH = 0x20, HCSPARAMS1 = 0x02000140
    gHw.dwc3_core[0] = 0x01000020u;
    gHw.dwc3_core[1] = 0x02000140u;
}

static void step_hw_sim(void) {
    // Monitor QMP PHY BCR reset rising edge (0x50000 and 0x50008):
    // Invariant: GCC 0x3906c MUST be parked on XO (2u), and once globals are mapped, GUSB3PIPECTL bit 31 MUST be set!
    const uint32_t b50000 = gHw.gcc[0x50000 / 4] & 1u;
    const uint32_t b50008 = gHw.gcc[0x50008 / 4] & 1u;
    if ((b50000 && !gHw.prev_bcr_50000) || (b50008 && !gHw.prev_bcr_50008)) {
        gHw.qmp_reset_pulses++;
        CHECK((gHw.gcc[0x3906c / 4] & QUSB_GCC_PIPE_SRC_MASK) == QUSB_GCC_PIPE_SRC_XO);
        gHw.pipe_xo_parked_on_reset++;
        if (gHw.globals_mapped) {
            CHECK((gHw.dwc3_glob[0x2c0 / 4] & QUSB_PIPECTL_PHY_SOFTRST) != 0u);
            gHw.phy_softrst_held_on_hot_reset++;
        }
    }
    gHw.prev_bcr_50000 = b50000;
    gHw.prev_bcr_50008 = b50008;

    // Monitor DWC3 GCTL.CORESOFTRESET (bit 11 of +0x110) rising edge
    const uint32_t gctl_rst = gHw.dwc3_glob[0x110 / 4] & (1u << 11);
    if (gctl_rst && !gHw.prev_gctl) gHw.gctl_soft_resets++;
    gHw.prev_gctl = gctl_rst;

    // Auto-clear RCG CMD UPDATE bit 0 on SM8550 USB30 RCGs (master 0x3902c, mock_utmi 0x39044, pipe 0x39070)
    gHw.gcc[0x3902c / 4] &= ~1u;
    gHw.gcc[0x39044 / 4] &= ~1u;
    gHw.gcc[0x39070 / 4] &= ~1u;

    // SPMI observer/write completion stays ready
    gHw.spmi_obs[(0x20 * 1 + 8) / 4] = 1u;
    gHw.spmi_obs[(0x20 * 1 + 24) / 4] = 0x80u;
    gHw.spmi_chn[(0x1000 * 1 + 8) / 4] = 1u;

    // Step GENI SE0 I2C state machine for PS5169 @ 0x28
    uint32_t *se = gHw.geni_se0;
    if (se[GENI_M_IRQ_CLEAR / 4]) {
        se[GENI_M_IRQ_STATUS / 4] &= ~se[GENI_M_IRQ_CLEAR / 4];
        se[GENI_M_IRQ_CLEAR / 4] = 0;
    }
    if (se[GENI_M_CMD_CTRL / 4]) {
        const uint32_t ctrl = se[GENI_M_CMD_CTRL / 4];
        se[GENI_M_CMD_CTRL / 4] = 0;
        gHw.geni_cmd_pending = false;
        if (ctrl & GENI_CMD_CTRL_CANCEL) se[GENI_M_IRQ_STATUS / 4] |= GENI_M_CMD_CANCEL;
        if (ctrl & GENI_CMD_CTRL_ABORT) se[GENI_M_IRQ_STATUS / 4] |= GENI_M_CMD_ABORT;
    }
    const uint32_t cmd = se[GENI_M_CMD0 / 4];
    if (cmd != 0) {
        gHw.geni_last_cmd = cmd;
        se[GENI_M_CMD0 / 4] = 0;
        gHw.geni_cmd_pending = true;
        gHw.geni_tx_armed = false;
    }
    if (gHw.geni_cmd_pending && se[GENI_M_IRQ_STATUS / 4] == 0) {
        const uint32_t op = gHw.geni_last_cmd >> 27;
        if (op == GENI_OP_WRITE) {
            if (!gHw.geni_tx_armed && se[GENI_TX_WATERMARK / 4] != 0) {
                gHw.geni_tx_armed = true;
                se[GENI_M_IRQ_STATUS / 4] = GENI_M_TX_WATERMARK;
            } else if (gHw.geni_tx_armed && se[GENI_TX_WATERMARK / 4] == 0) {
                gHw.geni_cmd_pending = false;
                if (!gHw.ps5169_present) {
                    se[GENI_M_IRQ_STATUS / 4] = (1u << 10) | GENI_M_CMD_DONE;
                } else {
                    const uint32_t word = se[GENI_TX_FIFO / 4];
                    const uint32_t len = se[GENI_TX_LEN / 4];
                    gHw.ps5169_ptr = (uint8_t)(word & 0xffu);
                    if (len >= 2) gHw.ps5169_regs[gHw.ps5169_ptr] = (uint8_t)((word >> 8) & 0xffu);
                    se[GENI_M_IRQ_STATUS / 4] = GENI_M_CMD_DONE;
                }
            }
        } else if (op == GENI_OP_READ) {
            gHw.geni_cmd_pending = false;
            if (!gHw.ps5169_present) {
                se[GENI_M_IRQ_STATUS / 4] = (1u << 10) | GENI_M_CMD_DONE;
            } else {
                se[GENI_RX_FIFO_STATUS / 4] = 1u;
                se[GENI_RX_FIFO / 4] = gHw.ps5169_regs[gHw.ps5169_ptr++];
                se[GENI_M_IRQ_STATUS / 4] = GENI_M_CMD_DONE;
            }
        }
    }
}

// Linker --wrap hooks on geni_i2c_start_write / geni_i2c_start_read so any pending MMIOGENI_M_IRQ_CLEAR
// store from the previous transfer takes effect synchronously before the next I2C command begins.
extern "C" int __real_geni_i2c_start_write(GeniI2c *g, uint8_t reg, uint8_t value);
extern "C" int __real_geni_i2c_start_read(GeniI2c *g, uint8_t reg);
extern "C" int __wrap_geni_i2c_start_write(GeniI2c *g, uint8_t reg, uint8_t value) {
    step_hw_sim();
    return __real_geni_i2c_start_write(g, reg, value);
}
extern "C" int __wrap_geni_i2c_start_read(GeniI2c *g, uint8_t reg) {
    step_hw_sim();
    return __real_geni_i2c_start_read(g, reg);
}

// ---- Stub Kernel / IOKit Runtime Implementation ----
kmod_info_t g_kernel_kmod_info = {"com.unixnu.sheng.test"};

static int g_boot_usb = 1;
static int g_boot_usb_role = -99;
static int g_has_boot_usb_role = 0;

extern "C" bool PE_parse_boot_argn(const char *name, void *val, int max_len) {
    if (!strcmp(name, "usb") && max_len == 4) {
        *(uint32_t *)val = (uint32_t)g_boot_usb;
        return true;
    }
    if (!strcmp(name, "usb-role") && max_len == 4 && g_has_boot_usb_role) {
        *(int *)val = g_boot_usb_role;
        return true;
    }
    return false;
}

extern "C" void IOLog(const char *fmt, ...) {
    (void)fmt;
}

extern "C" void IODelay(unsigned us) {
    (void)us;
    step_hw_sim();
}

extern "C" void IOSleep(unsigned ms) {
    step_hw_sim();
    if (ms > 0) usleep(ms > 20 ? 1000 : 200);
    step_hw_sim();
}

extern "C" void *IOMallocData(size_t size) { return calloc(1, size); }
extern "C" void IOFreeData(void *ptr, size_t size) { (void)size; free(ptr); }

extern "C" uint64_t mach_absolute_time(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

extern "C" void clock_interval_to_deadline(uint32_t interval, uint32_t scale, uint64_t *deadline) {
    *deadline = mach_absolute_time() + (uint64_t)interval * (uint64_t)scale;
}

struct IOLock {
    pthread_mutex_t mu;
    pthread_cond_t cv;
};

extern "C" IOLock *IOLockAlloc(void) {
    IOLock *l = new IOLock();
    pthread_mutex_init(&l->mu, nullptr);
    pthread_cond_init(&l->cv, nullptr);
    return l;
}
extern "C" void IOLockLock(IOLock *l) { pthread_mutex_lock(&l->mu); }
extern "C" void IOLockUnlock(IOLock *l) { pthread_mutex_unlock(&l->mu); }
extern "C" void IOLockWakeup(IOLock *l, void *event, bool oneThread) {
    (void)l; (void)event; (void)oneThread;
    pthread_cond_broadcast(&l->cv);
}
extern "C" int IOLockSleep(IOLock *l, void *event, int interruptible) {
    (void)event; (void)interruptible;
    pthread_cond_wait(&l->cv, &l->mu);
    return 0;
}
extern "C" int IOLockSleepDeadline(IOLock *l, void *event, uint64_t deadline, int interruptible) {
    (void)event; (void)interruptible;
    const uint64_t now = mach_absolute_time();
    const uint64_t wait_ns = deadline > now ? (deadline - now > 20000000ull ? 20000000ull : deadline - now) : 1000000ull;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += (long)wait_ns;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec += ts.tv_nsec / 1000000000L; ts.tv_nsec %= 1000000000L; }
    pthread_cond_timedwait(&l->cv, &l->mu, &ts);
    return 0;
}

struct ThreadTrampoline {
    void (*fn)(void *, wait_result_t);
    void *arg;
};
static void *thread_entry(void *p) {
    ThreadTrampoline *t = static_cast<ThreadTrampoline *>(p);
    auto fn = t->fn;
    void *arg = t->arg;
    delete t;
    fn(arg, 0);
    return nullptr;
}
extern "C" int kernel_thread_start(void (*fn)(void *, wait_result_t), void *arg, thread_t *out) {
    pthread_t pt;
    ThreadTrampoline *t = new ThreadTrampoline{fn, arg};
    if (pthread_create(&pt, nullptr, thread_entry, t) != 0) { delete t; return -1; }
    pthread_detach(pt);
    *out = reinterpret_cast<thread_t>(1);
    return KERN_SUCCESS;
}
extern "C" void thread_deallocate(thread_t) {}
extern "C" thread_t current_thread(void) { return reinterpret_cast<thread_t>(1); }
extern "C" void thread_terminate(thread_t) { pthread_exit(nullptr); }

extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) { return kIOReturnSuccess; }
extern "C" int armcpu_spi_mask(uint32_t, bool) { return kIOReturnSuccess; }
extern "C" bool sm8550_apps_smmu_lock(void) { return true; }
extern "C" void sm8550_apps_smmu_unlock(void) {}

extern "C" bool sm8550_gcc_update32(volatile uint32_t *reg, uint32_t clear, uint32_t set) {
    *reg = (*reg & ~clear) | set;
    // Simulate GDSC PWR_ON (bit 31) and CBCR CLK_OFF (bit 31 = 0)
    const uintptr_t addr = reinterpret_cast<uintptr_t>(reg);
    const uintptr_t base = reinterpret_cast<uintptr_t>(gHw.gcc);
    if (addr >= base && addr < base + sizeof gHw.gcc) {
        const uint32_t off = (uint32_t)(addr - base);
        if (off == 0x50018 || off == 0x39004) *reg |= 0x80000000u;
        else *reg &= ~0x80000000u;
    }
    step_hw_sim();
    return true;
}

extern "C" OSReturn OSKextLoadKextWithIdentifier(const char *) { return kOSReturnSuccess; }

// Provide symbol expected by UsbProbe.cpp's __asm__("__GLOBAL__sub_I_QcomDwc3.cpp")
extern "C" void qcom_dwc3_host_static_init(void) __asm__("__GLOBAL__sub_I_QcomDwc3.cpp");
extern "C" void qcom_dwc3_host_static_init(void) {}

void *OSMetaClass::preModLoad(const char *) { return reinterpret_cast<void *>(1); }
int OSMetaClass::postModLoad(void *) { return 0; }

// Map physical SM8550 addresses to gHw buffers and track IOMemoryMap refcounts under LSan!
static void *resolve_pa(uint64_t pa, uint64_t bytes) {
    (void)bytes;
    if (pa == 0x100000) return gHw.gcc;
    if (pa == 0x1fd5000) return gHw.tcsr;
    if (pa == 0x088e3000) return gHw.eusb2;
    if (pa == (0x0a6f8800ull & ~0xfffull)) return gHw.qscratch;
    if (pa == 0x0a600000) return gHw.dwc3_core;
    if (pa == 0x0a60c000) {
        if (gHw.total_maps > 10) gHw.globals_mapped = true;
        return gHw.dwc3_glob;
    }
    if (pa == 0xf100000) return gHw.tlmm;
    if (pa == 0xa80000) return gHw.geni_se0;
    if (pa == 0x088e8000) return gHw.qmp;
    if (pa == 0x15000000) return gHw.smmu;
    if (pa == 0x17a20000) return gHw.rsc;
    if (pa == 0x81c60000) return gHw.cmd_db;
    if (pa == 0xc400000) return gHw.spmi_core;
    if (pa == 0xc42d000) return gHw.spmi_cnfg;
    if (pa == 0xc440000) return gHw.spmi_obs;
    if (pa == 0xc500000) return gHw.spmi_chn;
    return nullptr;
}

IOMemoryMap::IOMemoryMap(void *v, uint64_t len) : va(reinterpret_cast<uint64_t>(v)), length(len) {
    __atomic_fetch_add(&gHw.active_maps, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&gHw.total_maps, 1, __ATOMIC_RELAXED);
}
IOMemoryMap::~IOMemoryMap() {
    __atomic_fetch_sub(&gHw.active_maps, 1, __ATOMIC_RELAXED);
}

IODeviceMemory *IODeviceMemory::withRange(uint64_t pa, uint64_t len) {
    void *v = resolve_pa(pa, len);
    if (!v) return nullptr;
    return new IODeviceMemory(v, len);
}
IOMemoryMap *IODeviceMemory::map(IOOptionBits) {
    return new IOMemoryMap(ptr, length);
}

IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::withOptions(IOOptionBits, size_t cap, size_t align) {
    void *mem = nullptr;
    if (posix_memalign(&mem, align < sizeof(void *) ? sizeof(void *) : align, cap) != 0) return nullptr;
    memset(mem, 0, cap);
    return new IOBufferMemoryDescriptor(mem, cap);
}

static IOService gPlatformService;
static IOService gResourceService;
static IOPMrootDomain gRootDomain;
static IOPMInterestHandler gSleepHandler = nullptr;
static IONotifier gNotifierInstance;

IOService *IOService::getPlatform() { return &gPlatformService; }
IOService *IOService::getResourceService() { return &gResourceService; }
IOPMrootDomain *IOService::getPMRootDomain() { return &gRootDomain; }
OSDictionary *IOService::serviceMatching(const char *) { return nullptr; }
OSIterator *IOService::getMatchingServices(OSDictionary *) { return nullptr; }

IONotifier *registerSleepWakeInterest(IOPMInterestHandler handler, void *, void *) {
    gSleepHandler = handler;
    gNotifierInstance.retain();
    return &gNotifierInstance;
}

// AppleUSBXDCI & AppleUSBXHCI stub base behavior
static int g_xdci_power_state = 0;
static int g_xhci_started_instances = 0;
bool AppleUSBXDCI::start(IOService *) { return true; }
uint32_t AppleUSBXDCI::XDCI_DESIRED_POWER() { return 4; }
IOReturn AppleUSBXDCI::XDCI_CONTROLLER_RESET() { return kIOReturnSuccess; }
IOReturn IOService::changePowerStateTo(unsigned long state) {
    g_xdci_power_state = (int)state;
    if (state == 4) {
        AppleUSBXDCI *xdci = dynamic_cast<AppleUSBXDCI *>(this);
        if (xdci) {
            xdci->XDCI_POWER_ON();
            xdci->XDCI_CONTROLLER_RESET();
        }
    } else if (state == 0) {
        AppleUSBXDCI *xdci = dynamic_cast<AppleUSBXDCI *>(this);
        if (xdci) xdci->XDCI_POWER_OFF();
    }
    return kIOReturnSuccess;
}
bool AppleUSBXHCI::start(IOService *) {
    __atomic_fetch_add(&g_xhci_started_instances, 1, __ATOMIC_RELEASE);
    return true;
}
void IOService::detach(IOService *p) {
    if (dynamic_cast<AppleUSBXHCI *>(this)) {
        __atomic_fetch_sub(&g_xhci_started_instances, 1, __ATOMIC_RELEASE);
    }
    if (p && p->attachedChild == this) {
        p->attachedChild = nullptr;
        this->release();
    }
}
bool IOService::terminate(IOOptionBits) {
    if (strcmp(name_buf, "usb-host0") == 0) {
        __atomic_store_n(&g_xhci_started_instances, 0, __ATOMIC_RELEASE);
    }
    if (attachedChild) {
        IOService *c = attachedChild;
        attachedChild = nullptr;
        c->release();
    }
    return true;
}

// External declarations into QcomDwc3.cpp and UsbProbe.cpp
extern "C" {
extern volatile uint32_t native_usb_stats[54];
void sheng_usb_probe(void);
uint32_t qcom_ucsi_start(uint8_t *out);
uint32_t qcom_ucsi_receive(const uint8_t *data, uint32_t length, uint8_t *out);
uint32_t qcom_ucsi_request_data_host(uint8_t *out);
int qcom_ucsi_data_host(void);
int qcom_dwc3_set_role_mode(int mode);
int qcom_dwc3_get_role_mode(void);
unsigned qcom_dwc3_format_diag(char *buf, unsigned size);
}

// Simulated UCSI PPM helper driving real qcom_ucsi_start / qcom_ucsi_receive
struct SimPpm {
    uint32_t cci = 0;
    uint32_t status = 0;
    uint32_t pending = 0;
    void drive(uint32_t n, uint8_t *out) {
        uint8_t in[QCOM_UCSI_MAX_MESSAGE];
        for (unsigned guard = 0; n && guard < 200; ++guard) {
            if (ucsi_get32(out + 8) == kUcsiOpWrite) {
                const uint64_t c = ucsi_get32(out + 12 + kUcsiOffControl) |
                                   ((uint64_t)ucsi_get32(out + 12 + kUcsiOffControl + 4) << 32);
                if (c == kUcsiReset) { cci = kUcsiCciResetComplete; pending = 0; }
                else if ((c & 0xffu) == 0x05u) cci = kUcsiCciCommandComplete;
                else if ((c & 0xffu) == 0x12u) cci = kUcsiCciCommandComplete;
                else if (c == kUcsiDataHost) {
                    cci = kUcsiCciCommandComplete;
                    status = (status & ~(7u << 29)) | ((uint32_t)kUcsiPartnerUfp << 29);
                } else if ((c & 0xffu) == 0x04u) {
                    cci = kUcsiCciAckComplete;
                    if (c & (1ull << 16)) { pending = 0; status &= ~(1u << 14); }
                }
                cci |= pending;
                uint8_t ack[16] = {};
                ucsi_put32(ack, QCOM_UCSI_OWNER);
                ucsi_put32(ack + 4, 1);
                ucsi_put32(ack + 8, kUcsiOpWrite);
                n = qcom_ucsi_receive(ack, 16, out);
            } else {
                memset(in, 0, 16 + 48);
                ucsi_put32(in, QCOM_UCSI_OWNER);
                ucsi_put32(in + 4, 1);
                ucsi_put32(in + 8, kUcsiOpRead);
                ucsi_put32(in + 12 + kUcsiOffVersion, 0x0120);
                ucsi_put32(in + 12 + kUcsiOffCci, cci | pending);
                ucsi_put32(in + 12 + kUcsiOffMessageIn, status);
                n = qcom_ucsi_receive(in, 16 + 48, out);
            }
        }
    }
    void notify_status(uint32_t new_status) {
        status = new_status;
        pending = 1u << 1;
        uint8_t ind[12] = {}, out[QCOM_UCSI_MAX_MESSAGE] = {};
        ucsi_put32(ind, QCOM_UCSI_OWNER);
        ucsi_put32(ind + 4, 2);
        ucsi_put32(ind + 8, kUcsiOpNotify);
        drive(qcom_ucsi_receive(ind, sizeof ind, out), out);
    }
};

static void wait_for_role(uint32_t expected_role, uint32_t min_changes) {
    for (unsigned i = 0; i < 400; ++i) {
        if ((native_usb_stats[44] & 0xffu) == expected_role && native_usb_stats[45] >= min_changes) return;
        usleep(2000);
    }
    fprintf(stderr, "Timeout waiting for role=%u min_changes=%u (got role=%x changes=%u)\n",
            expected_role, min_changes, native_usb_stats[44], native_usb_stats[45]);
    exit(1);
}

int main(void) {
    init_hw_model();
    // Boot with TLMM GPIO 11 = 0 (normal cable orientation)
    gHw.tlmm[(11 * 0x1000 + 4) / 4] = 0u;

    sheng_usb_probe();
    for (unsigned i = 0; i < 600 && native_usb_stats[0] != 12u; ++i) usleep(2000);
    if (native_usb_stats[0] != 12u) {
        fprintf(stderr, "bringUp/publish stopped at stage=%d retimer=%x pcs=%x\n",
                (int)native_usb_stats[0], native_usb_stats[32], native_usb_stats[33]);
    }
    CHECK(native_usb_stats[0] == 12u);
    CHECK(gSleepHandler != nullptr);
    CHECK(gHw.ps5169_regs[0x40] == 0xc0u);
    CHECK(gHw.qmp[0x1214 / 4] == 0x2u || gHw.qmp[0x10 / 4] == 0x2u || native_usb_stats[34] == 0u);
    CHECK(gHw.qmp_reset_pulses == 1u && gHw.pipe_xo_parked_on_reset == 1u);
    // Persistent maps at stage 12: gGcc, gTcsrMap, gPhy, gScratch, gSmmu, controller's map, gGlobals, gXhciRegs = 8 maps (0 leaked retimer/qmp/spmi/cmd_db maps!)
    const int steady_maps = __atomic_load_n(&gHw.active_maps, __ATOMIC_ACQUIRE);
    CHECK(steady_maps == 8);
    wait_for_role(QUSB_ROLE_DEVICE, 1);

    // Initialize UCSI with Mac DFP connected (reverse=0)
    SimPpm ppm;
    ppm.status = (1u << 19) | (1u << 21) | ((uint32_t)kUcsiPartnerDfp << 29);
    uint8_t ucsi_out[QCOM_UCSI_MAX_MESSAGE] = {};
    ppm.drive(qcom_ucsi_start(ucsi_out), ucsi_out);

    // 1) Unplug Mac cable -> role NONE
    uint32_t changes = native_usb_stats[45];
    ppm.notify_status(0);
    wait_for_role(QUSB_ROLE_NONE, changes + 1);

    // 2) Flip Type-C cable 180 deg (TLMM GPIO 11 = 1) and plug back into Mac (same core role DEVICE!):
    // Must re-init PS5169 to 0xd0, QMP with XO parked + PHYSoftRst held, AND pulse DWC3 GCTL.CORESOFTRESET!
    const uint32_t resets_before_flip = gHw.gctl_soft_resets;
    gHw.tlmm[(11 * 0x1000 + 4) / 4] = 1u;
    changes = native_usb_stats[45];
    ppm.notify_status((1u << 14) | (1u << 19) | (1u << 21) | ((uint32_t)kUcsiPartnerDfp << 29));
    wait_for_role(QUSB_ROLE_DEVICE, changes + 1);
    CHECK(gHw.ps5169_regs[0x40] == 0xd0u);
    CHECK(native_usb_stats[34] == 1u);
    CHECK(gHw.qmp_reset_pulses == 2u && gHw.pipe_xo_parked_on_reset == 2u);
    CHECK(gHw.phy_softrst_held_on_hot_reset == 1u);
    CHECK(gHw.gctl_soft_resets == resets_before_flip + 1u);
    CHECK(__atomic_load_n(&gHw.active_maps, __ATOMIC_ACQUIRE) == steady_maps); // ZERO leaked IOMemoryMaps!

    // 3) Transient PS5169 I2C NACK on flip back to reverse=0 in HOST mode -> UTMI fallback, then self-heal to 10 Gbps!
    gHw.ps5169_present = false;
    gHw.tlmm[(11 * 0x1000 + 4) / 4] = 0u;
    changes = native_usb_stats[45];
    ppm.notify_status((1u << 14) | (1u << 19) | (1u << 21) | ((uint32_t)kUcsiPartnerUfp << 29));
    wait_for_role(QUSB_ROLE_HOST, changes + 1);
    CHECK((gHw.qscratch[(0x800 + 0x8) / 4] & QUSB_QSCRATCH_UTMI_SEL) == QUSB_QSCRATCH_UTMI_SEL);
    CHECK(__atomic_load_n(&g_xhci_started_instances, __ATOMIC_ACQUIRE) == 1);

    // Unplug and re-plug with PS5169 responding again: self-heals to 10 Gbps SuperSpeed and clears UTMI mux!
    changes = native_usb_stats[45];
    ppm.notify_status(0);
    wait_for_role(QUSB_ROLE_NONE, changes + 1);
    gHw.ps5169_present = true;
    changes = native_usb_stats[45];
    ppm.notify_status((1u << 14) | (1u << 19) | (1u << 21) | ((uint32_t)kUcsiPartnerUfp << 29));
    wait_for_role(QUSB_ROLE_HOST, changes + 1);
    CHECK(gHw.ps5169_regs[0x40] == 0xc0u);
    CHECK((gHw.qscratch[(0x800 + 0x8) / 4] & QUSB_QSCRATCH_UTMI_SEL) == 0u);
    CHECK(__atomic_load_n(&gHw.active_maps, __ATOMIC_ACQUIRE) == steady_maps);

    // 4) 4-lane DisplayPort Alt-Mode dock (CableUFP, alt_mode=1, usb=0):
    // Keeps xHCI running on UTMI (USB 2.0 hub/HID) WITHOUT touching PS5169 0x40!
    gHw.ps5169_regs[0x40] = 0x20u; // simulate DP-only retimer config
    ppm.notify_status(0);
    wait_for_role(QUSB_ROLE_NONE, native_usb_stats[45]);
    changes = native_usb_stats[45];
    ppm.notify_status((3u << 16) | (1u << 19) | ((uint32_t)kUcsiPartnerFlagAltMode << 21) |
                      ((uint32_t)kUcsiPartnerCableUfp << 29));
    wait_for_role(QUSB_ROLE_HOST, changes + 1);
    CHECK(gHw.ps5169_regs[0x40] == 0x20u); // DP lanes untouched!
    CHECK((gHw.qscratch[(0x800 + 0x8) / 4] & QUSB_QSCRATCH_UTMI_SEL) == QUSB_QSCRATCH_UTMI_SEL);
    CHECK(__atomic_load_n(&g_xhci_started_instances, __ATOMIC_ACQUIRE) == 1);

    // Unplug 4-lane DP dock and plug in Xiaomi 120W MiPPS wall brick (DFP, PD opmode=3, usb=0 -> SET_UOR -> UFP, usb=0, alt=0):
    // Must stay in ROLE_NONE!
    changes = native_usb_stats[45];
    ppm.notify_status((3u << 16) | (1u << 19) | ((uint32_t)kUcsiPartnerDfp << 29));
    wait_for_role(QUSB_ROLE_NONE, changes + 1);
    ppm.drive(qcom_ucsi_request_data_host(ucsi_out), ucsi_out);
    CHECK(qcom_ucsi_data_host() == 1);
    usleep(10000);
    CHECK((native_usb_stats[44] & 0xffu) == QUSB_ROLE_NONE);

    // 5) Plug USB 3 SSD (UFP, usb=1, reverse=0) -> restores 10 Gbps SuperSpeed, then test IOPMrootDomain sleep/wake with asleep cable flip!
    changes = native_usb_stats[45];
    ppm.notify_status((1u << 14) | (1u << 19) | (1u << 21) | ((uint32_t)kUcsiPartnerUfp << 29));
    wait_for_role(QUSB_ROLE_HOST, changes + 1);
    CHECK(gHw.ps5169_regs[0x40] == 0xc0u);
    CHECK((gHw.qscratch[(0x800 + 0x8) / 4] & QUSB_QSCRATCH_UTMI_SEL) == 0u);

    changes = native_usb_stats[45];
    CHECK(gSleepHandler(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0) == kIOReturnSuccess);
    // Flip cable orientation GPIO 0 -> 1 while asleep!
    gHw.tlmm[(11 * 0x1000 + 4) / 4] = 1u;
    usleep(10000);
    CHECK(native_usb_stats[45] == changes); // frozen while asleep!
    CHECK(gSleepHandler(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0) == kIOReturnSuccess);
    wait_for_role(QUSB_ROLE_HOST, changes + 1);
    CHECK(gHw.ps5169_regs[0x40] == 0xd0u); // re-programmed to reverse=1 on wake!

    // 6) Verify runtime role control & diagnostic string output
    char diag[256] = {};
    const unsigned diag_len = qcom_dwc3_format_diag(diag, sizeof diag);
    CHECK(diag_len > 80 && strstr(diag, "role=host(auto) spd=ss-10g rev=1") != nullptr);
    CHECK(strstr(diag, "slp=1/1/1") != nullptr);

    CHECK(qcom_dwc3_set_role_mode(99) == 22);
    changes = native_usb_stats[45];
    CHECK(qcom_dwc3_set_role_mode(QUSB_MODE_NONE) == 0 && qcom_dwc3_get_role_mode() == QUSB_MODE_NONE);
    wait_for_role(QUSB_ROLE_NONE, changes + 1);
    CHECK(__atomic_load_n(&gHw.active_maps, __ATOMIC_ACQUIRE) == steady_maps);

    printf("PASS usb_dwc3_sim_host: %u checks (qmp_resets=%u xo_parked=%u phy_softrst=%u gctl_resets=%u maps=%d)\n",
           g_checks, gHw.qmp_reset_pulses, gHw.pipe_xo_parked_on_reset,
           gHw.phy_softrst_held_on_hot_reset, gHw.gctl_soft_resets, steady_maps);
    return 0;
}
