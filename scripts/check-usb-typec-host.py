#!/usr/bin/env python3
"""Hermetic host ASan/UBSan + freestanding arm64 verification suite for USB Type-C role,
reverse cable orientation, SuperSpeed self-recovery, DisplayPort Alt-Mode lane protection,
platform sleep/wake safety, and BootDiagExport.c / BootLog.c diagnostics."""

from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
USB_DIR = ROOT / "drivers/QcomDwc3"
CC = os.environ.get("CC", "clang")
CXX = os.environ.get("CXX", "clang++")


def run(cmd, **kw):
    subprocess.run([str(x) for x in cmd], check=True, **kw)


def is_clang(compiler: str) -> bool:
    out = subprocess.check_output([compiler, "--version"], text=True)
    return "clang" in out.lower()


def write_stub_headers(inc: Path) -> None:
    """Create minimal clean-room Darwin/IOKit stub headers for host simulation and freestanding arm64 compile."""
    for sub in ("IOKit/pwr_mgt", "libkern/c++", "kern", "pexpert"):
        (inc / sub).mkdir(parents=True, exist_ok=True)

    (inc / "IOKit/IOLib.h").write_text(
        """#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef int IOReturn;
typedef int kern_return_t;
typedef uint32_t IOOptionBits;
typedef uint64_t IOByteCount;
typedef uint32_t UInt32;
typedef int32_t SInt32;
typedef unsigned int natural_t;
typedef size_t vm_size_t;
typedef unsigned long IOPMPowerFlags;
enum {
    KERN_SUCCESS = 0,
    kIOReturnSuccess = 0,
    kIOReturnNoResources = -1,
    kIOReturnNoInterrupt = -2,
    kIOInterruptTypeLevel = 1,
    kIOMapAnywhere = 1,
    kIOMapInhibitCache = 2,
    kIODirectionInOut = 3,
    kIOMemoryPhysicallyContiguous = 4,
    kIOServiceSynchronous = 1
};
struct IOLock;
#ifdef __cplusplus
extern "C" {
#endif
void IOLog(const char *fmt, ...);
void IODelay(unsigned us);
void IOSleep(unsigned ms);
void *IOMallocData(size_t size);
void IOFreeData(void *ptr, size_t size);
IOLock *IOLockAlloc(void);
void IOLockLock(IOLock *);
void IOLockUnlock(IOLock *);
void IOLockWakeup(IOLock *, void *, bool);
int IOLockSleep(IOLock *, void *, int);
int IOLockSleepDeadline(IOLock *, void *, uint64_t, int);
static inline void bzero_shim(void *p, size_t n) { memset(p, 0, n); }
#ifdef __cplusplus
}
#endif
#ifndef bzero
#define bzero(p, n) bzero_shim((p), (n))
#endif
"""
    )

    (inc / "libkern/c++/OSMetaClass.h").write_text(
        """#pragma once
#include <stddef.h>
#include <stdint.h>
class OSMetaClass {
public:
    static void *preModLoad(const char *);
    static int postModLoad(void *);
};
class OSObject {
    int refs = 1;
public:
    virtual ~OSObject() = default;
    virtual bool init() { return true; }
    void retain() { __atomic_fetch_add(&refs, 1, __ATOMIC_RELAXED); }
    virtual void release() {
        if (__atomic_sub_fetch(&refs, 1, __ATOMIC_ACQ_REL) == 0) delete this;
    }
};
class OSData : public OSObject {
public:
    static OSData *withBytes(const void *, unsigned) { return new OSData(); }
};
class OSArray : public OSObject {
public:
    static OSArray *withObjects(const OSObject **, unsigned) { return new OSArray(); }
};
class OSNumber : public OSObject {
    uint32_t val;
public:
    explicit OSNumber(uint32_t v) : val(v) {}
    uint32_t unsigned32BitValue() const { return val; }
};
class OSDictionary : public OSObject {};
class OSIterator : public OSObject {
public:
    OSObject *getNextObject() { return nullptr; }
};
#ifndef __has_feature
#define __has_feature(x) 0
#endif
#define OSDeclareDefaultStructors(cls) public: cls() = default; ~cls() override = default;
#define OSDeclareAbstractStructors(cls) public: cls() = default; ~cls() override = default;
#define OSDefineMetaClassAndStructors(cls, super)
#define OSTypeAlloc(cls) (new cls())
#if defined(__GXX_RTTI) || __has_feature(cxx_rtti)
#define OSDynamicCast(cls, obj) (dynamic_cast<cls *>(obj))
#else
#define OSDynamicCast(cls, obj) (static_cast<cls *>(obj))
#endif
#define OSSafeReleaseNULL(p) do { if (p) { (p)->release(); (p) = nullptr; } } while (0)
"""
    )

    (inc / "libkern/OSKextLib.h").write_text(
        """#pragma once
typedef int OSReturn;
enum { kOSReturnSuccess = 0, kOSKextReturnStartStopError = 1 };
typedef struct { const char *name; } kmod_info_t;
#ifdef __cplusplus
extern "C" OSReturn OSKextLoadKextWithIdentifier(const char *);
#endif
"""
    )

    (inc / "IOKit/IODeviceMemory.h").write_text(
        """#pragma once
#include "IOKit/IOLib.h"
#include "libkern/c++/OSMetaClass.h"
class IOMemoryMap : public OSObject {
    uint64_t va;
    uint64_t length;
public:
    IOMemoryMap(void *v, uint64_t len);
    ~IOMemoryMap() override;
    uint64_t getVirtualAddress() const { return va; }
    uint64_t getLength() const { return length; }
};
class IODeviceMemory : public OSObject {
    void *ptr;
    uint64_t length;
public:
    IODeviceMemory(void *p, uint64_t l) : ptr(p), length(l) {}
    static IODeviceMemory *withRange(uint64_t pa, uint64_t len);
    IOMemoryMap *map(IOOptionBits options = 0);
};
"""
    )

    (inc / "IOKit/IOBufferMemoryDescriptor.h").write_text(
        """#pragma once
#include <stdlib.h>
#include "IOKit/IOLib.h"
#include "libkern/c++/OSMetaClass.h"
class IOBufferMemoryDescriptor : public OSObject {
    void *buf;
    size_t len;
public:
    IOBufferMemoryDescriptor(void *b, size_t l) : buf(b), len(l) {}
    ~IOBufferMemoryDescriptor() override { free(buf); }
    static IOBufferMemoryDescriptor *withOptions(IOOptionBits, size_t cap, size_t align);
    IOReturn prepare() { return kIOReturnSuccess; }
    void *getBytesNoCopy() { return buf; }
    size_t getLength() const { return len; }
    uint64_t getPhysicalSegment(uint64_t, uint64_t *, uint32_t) { return 0x80000000ull; }
};
"""
    )

    (inc / "IOKit/IOService.h").write_text(
        """#pragma once
#include "IOKit/IOLib.h"
#include "IOKit/IODeviceMemory.h"
typedef void (*IOInterruptAction)(OSObject *, void *, void *, int);
class IOPMrootDomain;
class IONotifier : public OSObject {};
class IORegistryEntry : public OSObject {
public:
    OSObject *getProperty(const char *) { return nullptr; }
};
class IOService : public IORegistryEntry {
public:
    IOService *attachedChild = nullptr;
    char name_buf[32] = {};
    bool init() override { return init(nullptr); }
    virtual bool init(OSDictionary *) { return true; }
    virtual bool attach(IOService *p) {
        if (p && p != getPlatform()) {
            this->retain();
            p->attachedChild = this;
        }
        return true;
    }
    virtual void detach(IOService *);
    virtual bool start(IOService *) { return true; }
    virtual void stop(IOService *) {}
    virtual bool terminate(IOOptionBits = 0);
    virtual void registerService(IOOptionBits = 0) {}
    void setName(const char *n) { strncpy(name_buf, n, sizeof(name_buf) - 1); }
    void setDeviceMemory(OSArray *) {}
    void setProperty(const char *, const void *, unsigned) {}
    void setProperty(const char *, const char *) {}
    void setProperty(const char *, OSObject *) {}
    void setProperty(const char *, bool) {}
    void removeProperty(const char *) {}
    IOMemoryMap *mapDeviceMemoryWithIndex(unsigned, IOOptionBits) {
        IODeviceMemory *d = IODeviceMemory::withRange(0x0a60c000, 0x1000);
        if (!d) return nullptr;
        IOMemoryMap *m = d->map(0);
        d->release();
        return m;
    }
    virtual IOReturn getInterruptType(int, int *) { return kIOReturnNoInterrupt; }
    virtual IOReturn registerInterrupt(int, OSObject *, IOInterruptAction, void *) { return kIOReturnNoInterrupt; }
    virtual IOReturn unregisterInterrupt(int) { return kIOReturnNoInterrupt; }
    virtual IOReturn enableInterrupt(int) { return kIOReturnNoInterrupt; }
    virtual IOReturn disableInterrupt(int) { return kIOReturnNoInterrupt; }
    IOReturn changePowerStateTo(unsigned long state);
    unsigned long getPowerState() const { return 3; }
    static IOService *getPlatform();
    static IOService *getResourceService();
    static IOPMrootDomain *getPMRootDomain();
    static OSDictionary *serviceMatching(const char *);
    static OSIterator *getMatchingServices(OSDictionary *);
};
typedef IOReturn (*IOPMInterestHandler)(void *, void *, natural_t, IOService *, void *, vm_size_t);
IONotifier *registerSleepWakeInterest(IOPMInterestHandler, void *, void *);
"""
    )

    (inc / "IOKit/IOPlatformExpert.h").write_text("#pragma once\n#include \"IOKit/IOService.h\"\n")
    (inc / "IOKit/IOMessage.h").write_text(
        """#pragma once
enum {
    kIOMessageSystemWillSleep = 0xe0000280u,
    kIOMessageSystemWillNotSleep = 0xe0000290u,
    kIOMessageSystemHasPoweredOn = 0xe0000300u
};
"""
    )
    (inc / "IOKit/pwr_mgt/RootDomain.h").write_text(
        """#pragma once
#include "IOKit/IOService.h"
class IOPMrootDomain : public IOService {};
"""
    )
    (inc / "kern/thread.h").write_text(
        """#pragma once
typedef struct thread *thread_t;
typedef int wait_result_t;
enum { THREAD_UNINT = 0 };
#ifdef __cplusplus
extern "C" {
#endif
int kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *);
void thread_deallocate(thread_t);
thread_t current_thread(void);
void thread_terminate(thread_t);
#ifdef __cplusplus
}
#endif
"""
    )
    (inc / "kern/clock.h").write_text(
        """#pragma once
#include <stdint.h>
enum { kMillisecondScale = 1000000u, kSecondScale = 1000000000u };
#ifdef __cplusplus
extern "C" {
#endif
uint64_t mach_absolute_time(void);
void clock_interval_to_deadline(uint32_t, uint32_t, uint64_t *);
#ifdef __cplusplus
}
#endif
"""
    )
    (inc / "pexpert/pexpert.h").write_text(
        """#pragma once
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
bool PE_parse_boot_argn(const char *name, void *val, int max_len);
#ifdef __cplusplus
}
#endif
"""
    )
    (inc / "OriginalUsbXdciABI.h").write_text(
        """#pragma once
#include "IOKit/IOService.h"
class AppleUSBXDCI : public IOService {
    OSDeclareAbstractStructors(AppleUSBXDCI)
    unsigned char originalPrivate[0x2640 - sizeof(IOService)] = {};
public:
    bool start(IOService *) override;
    virtual bool XDCI_KEEP_CONFIGURATIONS() { return true; }
    virtual bool XDCI_TRANSPORT_ACTIVE() { return false; }
    virtual uint32_t XDCI_DESIRED_POWER();
    virtual IOReturn XDCI_POWER_ON() = 0;
    virtual IOReturn XDCI_POWER_OFF() = 0;
    virtual void XDCI_PARAMETERS() = 0;
    virtual IOReturn XDCI_CONTROLLER_RESET();
    virtual uint32_t XDCI_PERIODIC_USAGE() { return 0; }
    virtual void XDCI_PERIODIC_SET(uint32_t) {}
};
"""
    )
    (inc / "OriginalUsbXhciABI.h").write_text(
        """#pragma once
#include "IOKit/IOService.h"
class AppleUSBXHCI : public IOService {
    OSDeclareAbstractStructors(AppleUSBXHCI)
    unsigned char originalPrivate[0x1200 - sizeof(IOService)] = {};
public:
    bool start(IOService *) override;
    virtual uint32_t XHCI_DESIRED_POWER() { return 0; }
    virtual uint64_t XHCI_READ64(void *, uint32_t) { return 0; }
    virtual void XHCI_WRITE64(void *, uint32_t, uint64_t) {}
};
"""
    )


def extract_production_boot_integration(tmp: Path) -> None:
    """Extract the exact unixnu_usb_role / unixnu_usb_diag block from BootDiagExport.c
    into its own sysctl_tu.c translation unit, and [usb policy] from BootLog.c."""
    bde_text = (ROOT / "package/BootDiagExport.c").read_text(encoding="utf-8")
    marker = "// Runtime USB Type-C role policy"
    idx = bde_text.find(marker)
    if idx < 0:
        raise SystemExit("Missing USB Type-C sysctl block in package/BootDiagExport.c")
    bde_snippet = bde_text[idx:]

    bl_text = (ROOT / "package/BootLog.c").read_text(encoding="utf-8")
    m = re.search(r"      if \(qcom_dwc3_format_diag\) \{.*?\n      \}", bl_text, re.S)
    if not m:
        raise SystemExit("Missing [usb policy] snippet in package/BootLog.c")
    bl_snippet = m.group(0)

    (tmp / "sysctl_shim.h").write_text(
        """#pragma once
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct sysctl_oid { int dummy; };
struct sysctl_req {
    void *oldptr;
    size_t oldlen;
    size_t oldidx;
    const void *newptr;
    size_t newlen;
};
#define SYSCTL_HANDLER_ARGS (struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
#define CTLTYPE_INT 1
#define CTLTYPE_STRING 2
#define CTLFLAG_RD 0x80000000u
#define CTLFLAG_RW 0xc0000000u
#define CTLFLAG_LOCKED 0x00800000u
#define OID_AUTO (-1)
#define SYSCTL_PROC(parent, nbr, name, access, ptr, arg, handler, fmt, descr) \\
    int test_call_##name(struct sysctl_oid *o, void *a1, int a2, struct sysctl_req *r) { \\
        (void)descr; return handler(o, a1, a2, r); \\
    }

static inline int SYSCTL_OUT(struct sysctl_req *req, const void *p, size_t l) {
    if (req->oldptr) {
        if (l > req->oldlen) return ENOMEM;
        memcpy(req->oldptr, p, l);
    }
    req->oldidx += l;
    return 0;
}

static inline int sysctl_handle_int(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req) {
    (void)oidp; (void)arg2;
    int rc = SYSCTL_OUT(req, arg1, sizeof(int));
    if (rc || !req->newptr) return rc;
    if (req->newlen != sizeof(int)) return EINVAL;
    memcpy(arg1, req->newptr, sizeof(int));
    return 0;
}
"""
    )

    (tmp / "sysctl_tu.c").write_text('#include "sysctl_shim.h"\n' + bde_snippet + "\n")

    (tmp / "provider_tu.c").write_text(
        f"""#include <stdio.h>
#include <string.h>
#include "{(USB_DIR / 'QcomUsbPolicy.h').as_posix()}"

static int g_stage = 0;
static struct QusbPolicyState g_pol;

void provider_set_stage(int st) {{
    if (st != 0 && g_stage == 0) qusb_policy_init(&g_pol);
    g_stage = st;
}}

int qcom_dwc3_set_role_mode(int mode) {{
    if (!qusb_mode_valid(mode)) return 22;
    g_pol.role_mode = mode;
    return 0;
}}

int qcom_dwc3_get_role_mode(void) {{
    if (g_stage == 0) return -2;
    return g_pol.role_mode;
}}

unsigned qcom_dwc3_format_diag(char *buf, unsigned size) {{
    if (!buf || size < 2 || g_stage == 0) return 0;
    struct QusbDiagSnapshot s;
    memset(&s, 0, sizeof s);
    s.stage = g_stage;
    s.applied_role = g_pol.role_mode == QUSB_MODE_AUTO ? QUSB_ROLE_HOST : g_pol.role_mode;
    s.role_mode = g_pol.role_mode;
    s.ss_active = 1;
    s.applied_reverse = 1;
    s.ucsi_state = 9;
    s.ucsi_connected = 1;
    s.ucsi_partner = 2;
    s.ucsi_usb = 1;
    return qusb_format_diag(&s, buf, size);
}}
"""
    )

    (tmp / "bootlog_tu.c").write_text(
        f"""#include <stddef.h>
#include <stdio.h>
#include <string.h>

extern unsigned qcom_dwc3_format_diag(char *, unsigned) __attribute__((weak));

static size_t put(char *out, size_t at, size_t cap, const char *row, size_t row_cap) {{
    (void)row_cap;
    const size_t n = strlen(row);
    if (at + n + 2 <= cap) {{
        memcpy(out + at, row, n);
        at += n;
        out[at++] = '\\n';
        out[at] = '\\0';
    }}
    return at;
}}

size_t format_boot_log_usb_policy(char *out, size_t cap) {{
    char row[200];
    size_t at = 0;
    out[0] = '\\0';
{bl_snippet}
    return at;
}}
"""
    )

    (tmp / "main_linked.c").write_text(
        """#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sysctl_shim.h"

extern int test_call_unixnu_usb_role(struct sysctl_oid *, void *, int, struct sysctl_req *);
extern int test_call_unixnu_usb_diag(struct sysctl_oid *, void *, int, struct sysctl_req *);
extern void provider_set_stage(int);
extern size_t format_boot_log_usb_policy(char *, size_t);

static unsigned checks = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\\n", __FILE__, __LINE__, #c); exit(1); } ++checks; } while (0)

int main(void) {
    struct sysctl_oid oid = {0};
    int out_val = 99, new_val = 0;
    char text[256], logbuf[256];

    // Before USB bring-up (stage == 0): ENOENT and empty boot log row.
    provider_set_stage(0);
    struct sysctl_req r0 = {&out_val, sizeof out_val, 0, NULL, 0};
    CHECK(test_call_unixnu_usb_role(&oid, NULL, 0, &r0) == ENOENT);
    struct sysctl_req d0 = {text, sizeof text, 0, NULL, 0};
    CHECK(test_call_unixnu_usb_diag(&oid, NULL, 0, &d0) == ENOENT);
    CHECK(format_boot_log_usb_policy(logbuf, sizeof logbuf) == 0);

    // After bring-up (stage == 12): default -1 (auto), RW transitions -1 -> 2 -> 1 -> 0 -> -1, EINVAL on -2 and 3.
    provider_set_stage(12);
    struct sysctl_req r1 = {&out_val, sizeof out_val, 0, NULL, 0};
    CHECK(test_call_unixnu_usb_role(&oid, NULL, 0, &r1) == 0 && out_val == -1);

    for (int mode = 2; mode >= -1; --mode) {
        new_val = mode;
        struct sysctl_req rw = {&out_val, sizeof out_val, 0, &new_val, sizeof new_val};
        CHECK(test_call_unixnu_usb_role(&oid, NULL, 0, &rw) == 0);
        struct sysctl_req rd = {&out_val, sizeof out_val, 0, NULL, 0};
        CHECK(test_call_unixnu_usb_role(&oid, NULL, 0, &rd) == 0 && out_val == mode);
    }

    const int bads[3] = {-2, 3, 99};
    for (unsigned i = 0; i < 3; ++i) {
        new_val = bads[i];
        struct sysctl_req bad_req = {&out_val, sizeof out_val, 0, &new_val, sizeof new_val};
        CHECK(test_call_unixnu_usb_role(&oid, NULL, 0, &bad_req) == EINVAL);
    }

    memset(text, 0x7f, sizeof text);
    struct sysctl_req dr = {text, sizeof text, 0, NULL, 0};
    CHECK(test_call_unixnu_usb_diag(&oid, NULL, 0, &dr) == 0);
    CHECK(dr.oldidx == strlen(text) + 1);
    CHECK(strstr(text, "st=12 role=host(auto) spd=ss-10g rev=1") != NULL);

    const size_t log_len = format_boot_log_usb_policy(logbuf, sizeof logbuf);
    CHECK(log_len > 40 && strncmp(logbuf, "[usb policy] st=12 role=host(auto)", 34) == 0);

    printf("PASS usb_boot_integration_linked: %u checks\\n", checks);
    return 0;
}
"""
    )

    (tmp / "main_unlinked.c").write_text(
        """#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include "sysctl_shim.h"

        extern int test_call_unixnu_usb_role(struct sysctl_oid *, void *, int, struct sysctl_req *);
extern int test_call_unixnu_usb_diag(struct sysctl_oid *, void *, int, struct sysctl_req *);
extern size_t format_boot_log_usb_policy(char *, size_t);

int main(void) {
    struct sysctl_oid oid = {0};
    int out_val = 0;
    char text[64], logbuf[64];
    struct sysctl_req r1 = {&out_val, sizeof out_val, 0, NULL, 0};
    struct sysctl_req r2 = {text, sizeof text, 0, NULL, 0};
    if (test_call_unixnu_usb_role(&oid, NULL, 0, &r1) != ENOTSUP) return 1;
    if (test_call_unixnu_usb_diag(&oid, NULL, 0, &r2) != ENOTSUP) return 1;
    if (format_boot_log_usb_policy(logbuf, sizeof logbuf) != 0) return 1;
    printf("PASS usb_boot_integration_weak_unlinked: 3 checks\\n");
    return 0;
}
"""
    )


def main() -> int:
    common_warn = ["-Wall", "-Wextra", "-Werror"]
    san = ["-O1", "-g", "-fsanitize=address,undefined"]
    no_fpu = ["-mno-sse", "-mno-sse2", "-mno-mmx", "-mno-80387"] if os.uname().machine == "x86_64" else ["-mgeneral-regs-only"]

    with tempfile.TemporaryDirectory(prefix="unixnu-usb-typec-") as td:
        tmp = Path(td)
        inc = tmp / "stub-inc"
        write_stub_headers(inc)

        # Phase 1: QcomDwc3 UCSI protocol test (C++17 ASan+UBSan)
        ucsi_bin = tmp / "ucsi_host"
        run([CXX, "-std=c++17", *common_warn, *san, "-I", str(USB_DIR),
             str(USB_DIR / "tests/ucsi_host.cpp"), "-o", str(ucsi_bin)])
        run([ucsi_bin])

        # Phase 2: Pure policy + register-step test compiled as C11 (strict no-FPU) + freestanding no-FPU C++17 TU + C++17 ASan/UBSan
        pol_c_bin = tmp / "usb_typec_c11"
        run([CC, "-std=c11", "-O2", "-g", *common_warn, *no_fpu, "-fsanitize=address,undefined",
             str(ROOT / "package/tests/usb_typec_host.c"), "-o", str(pol_c_bin)])
        run([pol_c_bin])

        freestanding_cxx = tmp / "freestanding_policy.cpp"
        freestanding_cxx.write_text(
            f'#include "{(USB_DIR / "QcomUcsi.h").as_posix()}"\n'
            f'#include "{(USB_DIR / "QcomUsbPolicy.h").as_posix()}"\n'
            "int qusb_freestanding_probe(struct QusbPolicyState *p) {\n"
            "    qusb_policy_init(p);\n"
            "    return qusb_resolve_role(p, 0, 1, 1, 1, 2, 0, 1);\n"
            "}\n"
        )
        run([CXX, "-std=c++17", "-ffreestanding", *common_warn, *no_fpu,
             "-c", str(freestanding_cxx), "-o", str(tmp / "freestanding_policy.o")])

        pol_cxx_bin = tmp / "usb_typec_cxx17"
        run([CXX, "-std=c++17", "-O2", "-g", *common_warn, "-fsanitize=address,undefined",
             "-x", "c++", str(ROOT / "package/tests/usb_typec_host.c"), "-o", str(pol_cxx_bin)])
        run([pol_cxx_bin])

        # Phase 3: Separate-TU extracted BootDiagExport.c & BootLog.c integration (linked + weak-unlinked ENOTSUP)
        extract_production_boot_integration(tmp)
        sysctl_o = tmp / "sysctl_tu.o"
        bootlog_o = tmp / "bootlog_tu.o"
        run([CC, "-std=c11", *common_warn, *san, "-c", str(tmp / "sysctl_tu.c"), "-o", str(sysctl_o)])
        run([CC, "-std=c11", *common_warn, *san, "-c", str(tmp / "bootlog_tu.c"), "-o", str(bootlog_o)])
        linked_bin = tmp / "boot_linked"
        run([CC, "-std=c11", *common_warn, *san, str(sysctl_o), str(bootlog_o), str(tmp / "provider_tu.c"),
             str(tmp / "main_linked.c"), "-o", str(linked_bin)])
        run([linked_bin])

        unlinked_bin = tmp / "boot_unlinked"
        run([CC, "-std=c11", *common_warn, *san, str(sysctl_o), str(bootlog_o),
             str(tmp / "main_unlinked.c"), "-o", str(unlinked_bin)])
        run([unlinked_bin])

        # Phase 4: End-to-end production QcomDwc3.cpp + UsbProbe.cpp + GeniI2c.c + QcomRpmh.c multi-threaded SM8550 simulation
        gcc_extra = [] if is_clang(CXX) else ["-Wno-attributes", "-Dweak_import=weak"]
        genii2c_o = tmp / "GeniI2c.o"
        rpmh_o = tmp / "QcomRpmh.o"
        run([CC, "-std=c11", *common_warn, *san, "-c", str(ROOT / "package/GeniI2c.c"), "-o", str(genii2c_o)])
        run([CC, "-std=c11", *common_warn, *san, "-c", str(ROOT / "package/QcomRpmh.c"), "-o", str(rpmh_o)])

        dwc3_o = tmp / "QcomDwc3.o"
        probe_o = tmp / "UsbProbe.o"
        sim_flags = ["-std=c++17", *common_warn, *gcc_extra, *san, "-DXNU_TARGET_OS_OSX=1",
                     "-I", str(inc), "-I", str(USB_DIR), "-I", str(ROOT / "package")]
        run([CXX, *sim_flags, "-c", str(USB_DIR / "QcomDwc3.cpp"), "-o", str(dwc3_o)])
        run([CXX, *sim_flags, "-c", str(ROOT / "package/UsbProbe.cpp"), "-o", str(probe_o)])

        sim_bin = tmp / "usb_dwc3_sim"
        run([CXX, *sim_flags, str(dwc3_o), str(probe_o), str(genii2c_o), str(rpmh_o),
             str(ROOT / "package/tests/usb_dwc3_sim_host.cpp"),
             "-Wl,--wrap=geni_i2c_start_write,--wrap=geni_i2c_start_read",
             "-lpthread", "-o", str(sim_bin)])
        run([sim_bin])

        # Phase 5: Backward-compatibility link check of UsbProbe.cpp against a legacy QcomDwc3 without new hooks
        legacy_stub = tmp / "legacy_dwc3.cpp"
        legacy_stub.write_text(
            """#include <stdint.h>
#include "libkern/OSKextLib.h"
#include "IOKit/IOService.h"
#include "IOKit/pwr_mgt/RootDomain.h"
#include "kern/thread.h"
#include "pexpert/pexpert.h"
kmod_info_t g_kernel_kmod_info = {"legacy"};
extern "C" {
volatile uint32_t native_usb_stats[54];
bool qcom_dwc3_bring_up(void) { return false; }
void qcom_dwc3_publish(void) {}
void qcom_dwc3_diag(bool) {}
void qcom_dwc3_host_load(int) {}
void qcom_dwc3_legacy_init(void) __asm__("__GLOBAL__sub_I_QcomDwc3.cpp");
void qcom_dwc3_legacy_init(void) {}
void IOSleep(unsigned) {}
bool PE_parse_boot_argn(const char *n, void *v, int) {
    if (n[0] == 'u' && n[3] == 0) { *(unsigned *)v = 1; return true; }
    return false;
}
OSReturn OSKextLoadKextWithIdentifier(const char *) { return 0; }
int kernel_thread_start(void (*fn)(void *, wait_result_t), void *a, thread_t *t) { fn(a, 0); *t = (thread_t)1; return 0; }
void thread_deallocate(thread_t) {}
thread_t current_thread(void) { return (thread_t)1; }
void thread_terminate(thread_t) {}
void sheng_usb_probe(void);
}
void *OSMetaClass::preModLoad(const char *) { return (void *)1; }
int OSMetaClass::postModLoad(void *) { return 0; }
void IOService::detach(IOService *) {}
bool IOService::terminate(IOOptionBits) { return true; }
IOService *IOService::getPlatform() { return nullptr; }
IOPMrootDomain *IOService::getPMRootDomain() { return nullptr; }
IONotifier *registerSleepWakeInterest(IOPMInterestHandler, void *, void *) { return nullptr; }
int main() {
    sheng_usb_probe();
    return 0;
}
"""
        )
        legacy_bin = tmp / "usb_legacy_compat"
        run([CXX, *sim_flags, str(probe_o), str(legacy_stub), "-o", str(legacy_bin)])
        run([legacy_bin])
        print("PASS usb_legacy_weak_import_compat: 1 check")

        # Phase 6: Apple arm64 kernel freestanding -mgeneral-regs-only Mach-O cross-compile check (macOS 27 & iPadOS 27)
        if is_clang(CXX):
            res_dir = Path(subprocess.check_output([CXX, "-print-resource-dir"], text=True).strip()) / "include"
            fs_inc = tmp / "freestanding-inc"
            fs_inc.mkdir(parents=True, exist_ok=True)
            (fs_inc / "string.h").write_text(
                """#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
void *memcpy(void *, const void *, size_t);
void *memset(void *, int, size_t);
char *strncpy(char *, const char *, size_t);
int strcmp(const char *, const char *);
#ifdef __cplusplus
}
#endif
"""
            )
            (fs_inc / "stdlib.h").write_text(
                """#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" void free(void *);
#else
void free(void *);
#endif
"""
            )
            for triple, osx in (("arm64-apple-macos27.0", "1"), ("arm64-apple-ios27.0", "0")):
                arm_flags = [
                    f"--target={triple}", "-std=c++17", "-ffreestanding", "-nostdinc",
                    "-mgeneral-regs-only", "-fno-builtin", "-fno-exceptions", "-fno-rtti", *common_warn,
                    f"-DXNU_TARGET_OS_OSX={osx}", "-isystem", str(res_dir), "-isystem", str(fs_inc),
                    "-I", str(inc), "-I", str(USB_DIR), "-I", str(ROOT / "package")
                ]
                out_dwc3 = tmp / f"QcomDwc3_{triple}.o"
                out_probe = tmp / f"UsbProbe_{triple}.o"
                run([CXX, *arm_flags, "-c", str(USB_DIR / "QcomDwc3.cpp"), "-o", str(out_dwc3)])
                run([CXX, *arm_flags, "-c", str(ROOT / "package/UsbProbe.cpp"), "-o", str(out_probe)])
                magic_d = out_dwc3.read_bytes()[:4]
                magic_p = out_probe.read_bytes()[:4]
                if magic_d != b"\xcf\xfa\xed\xfe" or magic_p != b"\xcf\xfa\xed\xfe":
                    raise SystemExit(f"Expected 64-bit Mach-O magic for {triple}")
            print("PASS usb_arm64_freestanding_macho: macos27 + ios27 QcomDwc3.o & UsbProbe.o (0 warnings)")

    return 0


if __name__ == "__main__":
    sys.exit(main())
