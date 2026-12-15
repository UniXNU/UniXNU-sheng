#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Multi-layer offline verification suite for QcomIris VideoToolbox H.264/HEVC hardware encoder.

Respects CC and CXX environment variables (e.g. gcc/g++ or clang/clang++). Runs 6 phases:
  1. All QcomIris C/C++ unit tests (buffers, hfi, session, core, smmu, media_host) under ASan+UBSan.
  2. package/tests/vt_encoder_policy_host.c under C11 no-FPU, freestanding C++17 no-FPU, and C++17 ASan+UBSan.
  3. Separate-TU extracted production BootDiagExport.c (kern.unixnu_vt_encode + kern.unixnu_video_diag)
     and BootLog.c ([video enc]), both linked and weak-unlinked (ENOTSUP / silent skip).
  4. Multi-threaded end-to-end production simulation (VtHost.cpp + IrisMedia.cpp + IrisSession.c +
     IrisHfi.c + IrisBuffers.c + iris_vpu_buffer.c + simulated SM8550 VPU3 HFI Gen2 firmware) under ASan+UBSan+LSan.
  5. scripts/check-vt-parameters-host.py against a generated valid hvcC MP4 fixture.
  6. When CC/CXX is clang/clang++, freestanding arm64-apple-macos27.0 and arm64-apple-ios27.0
     -mgeneral-regs-only Mach-O 64-bit (0xfeedfacf) cross-compilation of VtHost.cpp, IrisMedia.cpp,
     VtParavirt.cpp, and IrisSession.c.
"""

from __future__ import annotations

import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
IRIS = ROOT / 'drivers/QcomIris'
PACKAGE = ROOT / 'package'


def resolve_kit() -> Path:
    env = os.environ.get('ARM_SMMU_4K_DIR')
    if env and (Path(env) / 'ArmSmmu4KLive.h').is_file():
        return Path(env)
    candidates = [
        ROOT.parent / 'UniXNU/kits/ArmSmmu4K',
        ROOT.parent.parent / 'UniXNU/kits/ArmSmmu4K',
    ]
    for c in candidates:
        if (c / 'ArmSmmu4KLive.h').is_file():
            return c
    raise SystemExit('ArmSmmu4K kit not found; set ARM_SMMU_4K_DIR')


def run(cmd: list[str | Path], cwd: Path | None = None) -> None:
    str_cmd = [str(x) for x in cmd]
    subprocess.run(str_cmd, cwd=str(cwd) if cwd else None, check=True)


def write_host_xnu_stubs(stub_dir: Path, freestanding: bool) -> None:
    """Create minimal BSD-2-Clause-Patent XNU/IOKit headers for host simulation or arm64 freestanding Mach-O checks."""
    for sub in ('IOKit', 'libkern/c++', 'kern', 'pexpert', 'sys', 'mach'):
        (stub_dir / sub).mkdir(parents=True, exist_ok=True)

    if freestanding:
        (stub_dir / 'stdint.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_STDINT_H
#define STUB_STDINT_H
typedef signed char int8_t;
typedef unsigned char uint8_t;
typedef short int16_t;
typedef unsigned short uint16_t;
typedef int int32_t;
typedef unsigned int uint32_t;
typedef long long int64_t;
typedef unsigned long long uint64_t;
typedef unsigned long uintptr_t;
typedef long intptr_t;
#define INT32_MAX 0x7fffffff
#define INT64_MAX 0x7fffffffffffffffLL
#define INT64_MIN (-INT64_MAX - 1LL)
#define UINT32_C(x) (x##U)
#define UINT64_C(x) (x##ULL)
#endif
''')
        (stub_dir / 'stddef.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_STDDEF_H
#define STUB_STDDEF_H
typedef __SIZE_TYPE__ size_t;
typedef __PTRDIFF_TYPE__ ptrdiff_t;
#ifndef __cplusplus
#define NULL ((void *)0)
#else
#define NULL nullptr
#endif
#endif
''')
        (stub_dir / 'stdbool.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_STDBOOL_H
#define STUB_STDBOOL_H
#ifndef __cplusplus
#define bool _Bool
#define true 1
#define false 0
#endif
#endif
''')
        (stub_dir / 'stdarg.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_STDARG_H
#define STUB_STDARG_H
typedef __builtin_va_list va_list;
#define va_start(v, l) __builtin_va_start(v, l)
#define va_end(v) __builtin_va_end(v)
#define va_arg(v, l) __builtin_va_arg(v, l)
#endif
''')
        (stub_dir / 'string.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_STRING_H
#define STUB_STRING_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
void *memcpy(void *, const void *, size_t);
void *memmove(void *, const void *, size_t);
void *memset(void *, int, size_t);
void bzero(void *, size_t);
int memcmp(const void *, const void *, size_t);
size_t strlen(const char *);
int strcmp(const char *, const char *);
int strncmp(const char *, const char *, size_t);
char *strnstr(const char *, const char *, size_t);
#ifdef __cplusplus
}
#endif
#endif
''')
        (stub_dir / 'errno.h').write_text('#include <sys/errno.h>\n')

    (stub_dir / 'sys/errno.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_SYS_ERRNO_H
#define STUB_SYS_ERRNO_H
#define ENOENT 2
#define EIO 5
#define ENOMEM 12
#define EBUSY 16
#define ENODEV 19
#define EINVAL 22
#define ENOSPC 28
#define ENOTSUP 45
#define ETIMEDOUT 60
#endif
''')

    (stub_dir / 'kern/thread.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_KERN_THREAD_H
#define STUB_KERN_THREAD_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef int wait_result_t;
typedef int kern_return_t;
typedef void *thread_t;
typedef void *task_t;
typedef void *ipc_space_t;
typedef uint32_t mach_port_name_t;
typedef uint32_t mach_port_t;
typedef uint64_t io_user_reference_t;
#define KERN_SUCCESS 0
#define THREAD_UNINT 0
#define THREAD_TIMED_OUT 1
extern task_t kernel_task;
task_t current_task(void);
thread_t current_thread(void);
int kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *);
static inline void thread_deallocate(thread_t) {}
void thread_terminate(thread_t);
#ifdef __cplusplus
}
#endif
#endif
''')

    (stub_dir / 'IOKit/IOLocks.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_IOKIT_IOLOCKS_H
#define STUB_IOKIT_IOLOCKS_H
#include <stdbool.h>
#include <stdint.h>
#include <kern/thread.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef uint64_t AbsoluteTime;
struct IOLock;
typedef struct IOLock IOLock;
IOLock *IOLockAlloc(void);
void IOLockFree(IOLock *);
void IOLockLock(IOLock *);
void IOLockUnlock(IOLock *);
void IOLockWakeup(IOLock *, void *, bool);
int IOLockSleep(IOLock *, void *, int);
int IOLockSleepDeadline(IOLock *, void *, AbsoluteTime, int);
#ifdef __cplusplus
}
#endif
#endif
''')

    (stub_dir / 'IOKit/IOLib.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_IOKIT_IOLIB_H
#define STUB_IOKIT_IOLIB_H
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <IOKit/IOLocks.h>
#if !defined(__APPLE__) && defined(__STDC_HOSTED__) && __STDC_HOSTED__
#include <stdio.h>
#endif
#ifdef __cplusplus
extern "C" {
#endif
typedef int IOReturn;
typedef uint32_t IOOptionBits;
typedef uint32_t UInt32;
#define kIOReturnSuccess 0
#define kIOReturnNoMemory 0x2bd
#define kIOReturnBadArgument 0x2c2
#define kIOReturnUnsupported 0x2c7
#define kIOReturnNotPermitted 0x2ce
#define kIOReturnNotReady 0x2d8
#define kMillisecondScale 1000000ULL
#ifndef page_size
#define page_size 4096ULL
#endif
void *IOMalloc(size_t);
void *IOMallocZero(size_t);
void IOFree(void *, size_t);
void IOSleep(unsigned);
void IOLog(const char *, ...) __attribute__((format(printf, 1, 2)));
#if defined(__APPLE__) || !defined(__STDC_HOSTED__) || !__STDC_HOSTED__
int snprintf(char *, size_t, const char *, ...) __attribute__((format(printf, 3, 4)));
int vsnprintf(char *, size_t, const char *, va_list);
#endif
uint64_t mach_absolute_time(void);
void nanoseconds_to_absolutetime(uint64_t, uint64_t *);
void clock_interval_to_deadline(uint32_t, uint32_t, AbsoluteTime *);
#if !defined(__APPLE__)
static inline char *strnstr(const char *s, const char *find, size_t slen) {
    char c, sc;
    size_t len;
    if ((c = *find++) != '\\0') {
        len = strlen(find);
        do {
            do {
                if (slen-- < 1 || (sc = *s++) == '\\0') return (char *)0;
            } while (sc != c);
            if (len > slen) return (char *)0;
        } while (strncmp(s, find, len) != 0);
        s--;
    }
    return (char *)s;
}
#endif
#ifdef __cplusplus
}
static inline bool OSCompareAndSwapPtr(void *oldVal, void *newVal, void *volatile *dest) {
    return __atomic_compare_exchange_n(dest, &oldVal, newVal, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
template <typename P>
static inline bool OSCompareAndSwapPtr(decltype(nullptr), P *newVal, P *volatile *dest) {
    P *expected = nullptr;
    return __atomic_compare_exchange_n(dest, &expected, newVal, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
template <typename P>
static inline bool OSCompareAndSwapPtr(decltype(nullptr), P *newVal, P **dest) {
    P *expected = nullptr;
    return __atomic_compare_exchange_n(dest, &expected, newVal, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
#endif
#endif
''')

    (stub_dir / 'pexpert/pexpert.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_PEXPERT_H
#define STUB_PEXPERT_H
#ifdef __cplusplus
extern "C" {
#endif
typedef int boolean_t;
boolean_t PE_parse_boot_argn(const char *, void *, int);
#ifdef __cplusplus
}
#endif
#endif
''')

    (stub_dir / 'IOKit/IOKitKeys.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_IOKIT_KEYS_H
#define STUB_IOKIT_KEYS_H
#define kIOUserClientCreatorKey "IOUserClientCreator"
#endif
''')

    (stub_dir / 'libkern/c++/OSMetaClass.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_OSMETACLASS_H
#define STUB_OSMETACLASS_H
#include <stddef.h>
#include <stdint.h>
#include <IOKit/IOLib.h>

class OSMetaClass {
public:
    const char *name_;
    explicit OSMetaClass(const char *n = "OSObject") : name_(n) {}
    const char *getClassName() const { return name_; }
    static void *preModLoad(const char *) { return (void *)1; }
    static int postModLoad(void *) { return 0; }
};

class OSObject {
public:
    enum : uint32_t {
        kBitObject = 1u << 0,
        kBitString = 1u << 1,
        kBitDict = 1u << 2,
        kBitIter = 1u << 3,
        kBitService = 1u << 4,
        kBitUserClient = 1u << 5,
        kBitUserClient2022 = 1u << 6,
    };
    uint32_t kind_mask_;
    volatile int32_t ref_count_;
    explicit OSObject(uint32_t mask = kBitObject) : kind_mask_(mask | kBitObject), ref_count_(1) {}
    virtual ~OSObject() {}
    void *operator new(size_t n) { return IOMallocZero(n); }
    void operator delete(void *p) { if (p) IOFree(p, 0); }
    virtual void retain() const { __atomic_add_fetch(const_cast<volatile int32_t *>(&ref_count_), 1, __ATOMIC_RELAXED); }
    virtual void release() const {
        if (__atomic_sub_fetch(const_cast<volatile int32_t *>(&ref_count_), 1, __ATOMIC_ACQ_REL) == 0)
            const_cast<OSObject *>(this)->free();
    }
    virtual void free() { delete this; }
    virtual const OSMetaClass *getMetaClass() const {
        static const OSMetaClass mc("OSObject");
        return &mc;
    }
};

#define OSSafeReleaseNULL(p) do { if ((p) != nullptr) { (p)->release(); (p) = nullptr; } } while (0)
#define OSDynamicCast(Type, obj) (Type::metaCast(obj))
#define OSTypeAlloc(Type) (new Type())
#define OSDeclareDefaultStructors(ClassName) \\
public: \\
    ClassName(); \\
    ~ClassName() override; \\
    const OSMetaClass *getMetaClass() const override; \\
private:
#define OSDefineMetaClassAndStructors(ClassName, SuperName) \\
    ClassName::ClassName() = default; \\
    ClassName::~ClassName() = default; \\
    const OSMetaClass *ClassName::getMetaClass() const { \\
        static const OSMetaClass mc(#ClassName); \\
        return &mc; \\
    }
#endif
''')

    (stub_dir / 'libkern/c++/OSString.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_OSSTRING_H
#define STUB_OSSTRING_H
#include <string.h>
#include <libkern/c++/OSMetaClass.h>

class OSString : public OSObject {
public:
    char buf_[128];
    explicit OSString(const char *s = "") : OSObject(kBitString) {
        size_t n = s ? strlen(s) : 0;
        if (n >= sizeof buf_) n = sizeof buf_ - 1;
        if (n) memcpy(buf_, s, n);
        buf_[n] = '\\0';
    }
    const char *getCStringNoCopy() const { return buf_; }
    static OSString *metaCast(OSObject *o) {
        return (o && (o->kind_mask_ & kBitString)) ? static_cast<OSString *>(o) : nullptr;
    }
};

class OSDictionary : public OSObject {
public:
    OSDictionary() : OSObject(kBitDict) {}
    static OSDictionary *metaCast(OSObject *o) {
        return (o && (o->kind_mask_ & kBitDict)) ? static_cast<OSDictionary *>(o) : nullptr;
    }
};

class OSIterator : public OSObject {
public:
    OSIterator() : OSObject(kBitIter) {}
    virtual OSObject *getNextObject() { return nullptr; }
    static OSIterator *metaCast(OSObject *o) {
        return (o && (o->kind_mask_ & kBitIter)) ? static_cast<OSIterator *>(o) : nullptr;
    }
};
#endif
''')

    (stub_dir / 'IOKit/IOMemoryDescriptor.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_IOMEMORYDESCRIPTOR_H
#define STUB_IOMEMORYDESCRIPTOR_H
#include <libkern/c++/OSMetaClass.h>
#include <kern/thread.h>

enum {
    kIODirectionOut = 1u,
    kIODirectionInOut = 3u,
    kIOMemoryIncoherentIOFlush = 1u,
    kIOMemoryPageable = 1u << 4,
    kIOMemoryPhysicallyContiguous = 1u << 5,
    kIOMemoryKernelUserShared = 1u << 6,
    kIOMemoryMapperNone = 1u << 7,
    kIOMapAnywhere = 1u << 0,
};

class IOMemoryMap : public OSObject {
public:
    uint8_t *ptr_;
    uint64_t len_;
    IOMemoryMap(uint8_t *p, uint64_t l) : OSObject(), ptr_(p), len_(l) {}
    uint64_t getVirtualAddress() const { return uint64_t(uintptr_t(ptr_)); }
    uint64_t getAddress() const { return uint64_t(uintptr_t(ptr_)); }
};

class IOMemoryDescriptor : public OSObject {
public:
    uint8_t *base_ptr_;
    uint64_t length_;
    bool owned_;
    volatile uint32_t flushes;
    IOMemoryDescriptor(uint8_t *p = nullptr, uint64_t l = 0, bool own = false)
        : OSObject(), base_ptr_(p), length_(l), owned_(own), flushes(0) {}
    ~IOMemoryDescriptor() override {
        if (owned_ && base_ptr_) IOFree(base_ptr_, 0);
    }
    uint64_t getLength() const { return length_; }
    void *rawBytes() const { return base_ptr_; }
    virtual IOReturn prepare(IOOptionBits = 0) { return kIOReturnSuccess; }
    virtual IOReturn complete(IOOptionBits = 0) { return kIOReturnSuccess; }
    int performOperation(IOOptionBits, uint64_t, uint64_t);
    IOMemoryMap *createMappingInTask(task_t, IOOptionBits, IOOptionBits);
    static IOMemoryDescriptor *withAddressRange(uint64_t, uint64_t, IOOptionBits, task_t);
};
#endif
''')

    (stub_dir / 'IOKit/IOBufferMemoryDescriptor.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_IOBUFFERMEMORYDESCRIPTOR_H
#define STUB_IOBUFFERMEMORYDESCRIPTOR_H
#include <IOKit/IOMemoryDescriptor.h>

class IOBufferMemoryDescriptor : public IOMemoryDescriptor {
public:
    IOBufferMemoryDescriptor(uint8_t *p, uint64_t l, bool own) : IOMemoryDescriptor(p, l, own) {}
    void *getBytesNoCopy() const { return base_ptr_; }
    uint64_t getPhysicalSegment(uint64_t offset, uint64_t *lengthOut, IOOptionBits = 0) const {
        if (lengthOut) *lengthOut = offset < length_ ? (length_ - offset) : 0;
        return uint64_t(uintptr_t(base_ptr_)) + offset;
    }
    static IOBufferMemoryDescriptor *inTaskWithOptions(task_t, IOOptionBits, uint64_t, uint64_t);
    static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(task_t, IOOptionBits, uint64_t, uint64_t);
};
#endif
''')

    (stub_dir / 'IOKit/IOService.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_IOSERVICE_H
#define STUB_IOSERVICE_H
#include <libkern/c++/OSString.h>
#include <kern/thread.h>

enum { kIOServiceSynchronous = 1u };
class IOUserClient;

class IOService : public OSObject {
public:
    explicit IOService(uint32_t extra = 0) : OSObject(kBitService | extra) {}
    virtual bool init(OSDictionary * = nullptr) { return true; }
    virtual bool start(IOService *) { return true; }
    virtual bool attach(IOService *) { return true; }
    virtual void detach(IOService *) {}
    virtual bool terminate(IOOptionBits = 0) { return true; }
    virtual bool isInactive() const { return false; }
    virtual void registerService(IOOptionBits = 0) {}
    virtual bool setProperty(const char *, const char *) { return true; }
    virtual OSObject *getProperty(const char *) const { return nullptr; }
    virtual IOReturn newUserClient(task_t, void *, uint32_t, OSDictionary *, IOUserClient **) { return kIOReturnUnsupported; }
    virtual OSIterator *getClientIterator() { return nullptr; }
    static IOService *getResourceService() { return nullptr; }
    static OSDictionary *serviceMatching(const char *);
    static IOService *waitForMatchingService(OSDictionary *, uint64_t);
    static IOService *metaCast(OSObject *o) {
        return (o && (o->kind_mask_ & kBitService)) ? static_cast<IOService *>(o) : nullptr;
    }
};
#endif
''')

    (stub_dir / 'IOKit/IOUserClient.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_IOUSERCLIENT_H
#define STUB_IOUSERCLIENT_H
#include <IOKit/IOService.h>

enum { kIOExternalMethodArgumentsCurrentVersion = 2u };
struct IOExternalMethodArgumentsOpaque;
struct IOExternalMethodDispatch;

struct IOExternalMethodArguments {
    uint32_t version;
    uint32_t selector;
    mach_port_t asyncWakePort;
    const uint64_t *scalarInput;
    uint32_t scalarInputCount;
    const void *structureInput;
    uint32_t structureInputSize;
    uint64_t *scalarOutput;
    uint32_t scalarOutputCount;
    void *structureOutput;
    uint32_t structureOutputSize;
};

class IOUserClient : public IOService {
public:
    explicit IOUserClient(uint32_t extra = 0) : IOService(kBitUserClient | extra) {}
    virtual bool initWithTask(task_t, void *, UInt32, OSDictionary *) { return true; }
    virtual IOReturn clientClose() { return kIOReturnSuccess; }
    virtual IOReturn externalMethod(uint32_t, IOExternalMethodArguments *, IOExternalMethodDispatch *, OSObject *, void *) {
        return kIOReturnUnsupported;
    }
    virtual IOReturn callExternalMethod(uint32_t sel, IOExternalMethodArguments *args) {
        return externalMethod(sel, args, nullptr, nullptr, nullptr);
    }
    virtual IOReturn registerNotificationPort(mach_port_t, UInt32, io_user_reference_t) { return kIOReturnSuccess; }
    static IOUserClient *metaCast(OSObject *o) {
        return (o && (o->kind_mask_ & kBitUserClient)) ? static_cast<IOUserClient *>(o) : nullptr;
    }
};

class IOUserClient2022 : public IOUserClient {
public:
    using IOUserClient::externalMethod;
    IOUserClient2022() : IOUserClient(kBitUserClient2022) {}
    virtual IOReturn externalMethod(uint32_t, IOExternalMethodArgumentsOpaque *) { return kIOReturnUnsupported; }
    static IOUserClient2022 *metaCast(OSObject *o) {
        return (o && (o->kind_mask_ & kBitUserClient2022)) ? static_cast<IOUserClient2022 *>(o) : nullptr;
    }
};
#endif
''')

    (stub_dir / 'IOKit/IOSharedDataQueue.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_IOSHAREDDATAQUEUE_H
#define STUB_IOSHAREDDATAQUEUE_H
#include <IOKit/IOMemoryDescriptor.h>

class IOSharedDataQueue : public OSObject {
public:
    static IOSharedDataQueue *withCapacity(uint32_t) { return new IOSharedDataQueue(); }
    IOMemoryDescriptor *getMemoryDescriptor() { return new IOMemoryDescriptor(nullptr, 4096, false); }
    void setNotificationPort(mach_port_t) {}
    bool enqueue(void *, uint32_t) { return true; }
    void sendDataAvailableNotification() {}
};
#endif
''')

    (stub_dir / 'mach/kmod.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_MACH_KMOD_H
#define STUB_MACH_KMOD_H
typedef struct { char name[64]; } kmod_info_t;
#endif
''')

    (stub_dir / 'sys/sysctl.h').write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef STUB_SYS_SYSCTL_H
#define STUB_SYS_SYSCTL_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct sysctl_oid_list { struct sysctl_oid *slh_first; };
struct sysctl_req {
    void *oldptr;
    size_t oldlen;
    size_t oldidx;
    const void *newptr;
    size_t newlen;
    size_t newidx;
};
struct sysctl_oid {
    struct sysctl_oid_list *oid_parent;
    void *oid_link;
    int oid_number;
    int oid_kind;
    void *oid_arg1;
    int oid_arg2;
    const char *oid_name;
    int (*oid_handler)(struct sysctl_oid *, void *, int, struct sysctl_req *);
    const char *oid_fmt;
    const char *oid_descr;
    int oid_version;
    int oid_refcnt;
};
#define SYSCTL_OID_VERSION 1
#define OID_AUTO (-1)
#define CTLTYPE_INT 2
#define CTLTYPE_STRING 3
#define CTLFLAG_RD 0x80000000
#define CTLFLAG_WR 0x40000000
#define CTLFLAG_RW (CTLFLAG_RD | CTLFLAG_WR)
#define CTLFLAG_ANYBODY 0x10000000
#define CTLFLAG_LOCKED 0x00800000
#define CTLFLAG_OID2 0x00400000
#define SYSCTL_HANDLER_ARGS (struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
extern struct sysctl_oid_list sysctl__kern_children;
int sysctl_handle_int(struct sysctl_oid *, void *, int, struct sysctl_req *);
void sysctl_register_oid(struct sysctl_oid *);
#ifdef __cplusplus
}
#endif
#endif
''')


def phase1_qcom_iris_suites(cc: str, cxx: str, kit: Path, tmp: Path) -> None:
    print(f'[1/6] QcomIris C/C++ unit suites ({cc} / {cxx}, ASan+UBSan)...')
    run([sys.executable, IRIS / 'tools/fetch-sources.py', '--offline'])
    if shutil.which('clang') and shutil.which('clang++') and Path(cc).name.startswith('clang'):
        env = os.environ.copy()
        env['ARM_SMMU_4K_DIR'] = str(kit)
        try:
            subprocess.run(['sh', str(IRIS / 'tools/check.sh')], cwd=str(IRIS), env=env, check=True)
        finally:
            shutil.rmtree(IRIS / 'out', ignore_errors=True)
        return

    iris_linux = IRIS / 'deps/linux/drivers/media/platform/qcom/iris'
    out = tmp / 'iris-cc'
    out.mkdir(parents=True, exist_ok=True)
    cflags = [
        '-std=gnu11', '-O1', '-g', '-Wall', '-Werror',
        '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
        f'-I{IRIS / "shim"}', f'-I{IRIS / "include"}', f'-I{iris_linux}', f'-I{kit}',
    ]
    run([cc, *cflags, iris_linux / 'iris_vpu_buffer.c', IRIS / 'src/IrisBuffers.c',
         IRIS / 'tests/buffers_host.c', '-o', out / 'buffers_host'])
    run([out / 'buffers_host'])

    for test_c in sorted((IRIS / 'tests').glob('*_host.c')):
        if test_c.name == 'buffers_host.c':
            continue
        m = re.search(r'^/\* sources: (.*) \*/$', test_c.read_text(), re.M)
        extras: list[Path] = []
        if m:
            for item in m.group(1).split():
                extras.append((kit / item[4:]) if item.startswith('kit:') else (IRIS / item))
        bin_p = out / test_c.stem
        run([cc, *cflags, f'-I{IRIS / "src"}', *extras, test_c, '-o', bin_p])
        run([bin_p])

    run([
        cxx, '-std=gnu++20', '-O1', '-g', '-Wall', '-Werror', '-Wno-unused-function',
        '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
        f'-I{IRIS / "tests/kernel-stub"}', f'-I{IRIS / "include"}',
        f'-I{IRIS / "kernel"}', f'-I{IRIS / "shim"}', f'-I{iris_linux}',
        IRIS / 'kernel/IrisMedia.cpp', IRIS / 'tests/media_host.cpp',
        '-o', out / 'media_host',
    ])
    run([out / 'media_host'])


def phase2_policy_tests(cc: str, cxx: str, tmp: Path) -> None:
    print(f'[2/6] VtEncoderPolicy.h C11/C++17 freestanding no-FPU + ASan/UBSan ({cc} / {cxx})...')
    src = PACKAGE / 'tests/vt_encoder_policy_host.c'
    inc = f'-I{IRIS / "kernel"}'
    nofpu = ['-mno-sse', '-mno-sse2', '-mno-80387'] if os.uname().machine in ('x86_64', 'amd64') else ['-mgeneral-regs-only']

    b_c11 = tmp / 'policy_c11'
    run([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *nofpu, inc, src, '-o', b_c11])
    run([b_c11])

    b_fs = tmp / 'policy_cxx_freestanding'
    run([cxx, '-x', 'c++', '-std=c++17', '-ffreestanding', '-fno-rtti', '-fno-exceptions',
         '-DVTE_FREESTANDING_TEST=1', '-O2', '-Wall', '-Wextra', '-Werror', *nofpu, inc, src, '-o', b_fs])
    run([b_fs])

    b_asan = tmp / 'policy_cxx_asan'
    run([cxx, '-x', 'c++', '-std=c++17', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
         '-fsanitize=address,undefined', '-fno-sanitize-recover=all', inc, src, '-o', b_asan])
    run([b_asan])


def phase3_boot_diag_and_boot_log(cc: str, tmp: Path) -> None:
    print(f'[3/6] Separate-TU extracted BootDiagExport.c & BootLog.c linked + weak-unlinked checks ({cc})...')
    diag_src = (PACKAGE / 'BootDiagExport.c').read_text()
    diag_slice = diag_src[diag_src.index('#if defined(__APPLE__)\n#define SHENG_VIDEO_DIAG_WEAK'):]

    log_src = (PACKAGE / 'BootLog.c').read_text()
    fmt_m = re.search(r'^static const char boot_log_video_enc_format\[\].*;$', log_src, re.M)
    assert fmt_m, 'boot_log_video_enc_format missing in BootLog.c'
    fmt_decl = re.sub(r'__attribute__\(\(section\([^)]+\)\)\)', '', fmt_m.group(0))
    block_start = log_src.index('// [video enc]:')
    block_end = log_src.index('\n  }\n  // [gpu recovery]:', block_start)
    log_slice = log_src[block_start:block_end]

    tu_c = tmp / 'boot_diag_log_tu.c'
    tu_c.write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct sysctl_oid;
struct sysctl_req {
    void *oldptr;
    size_t oldlen;
    size_t oldidx;
    const void *newptr;
    size_t newlen;
};
#define SYSCTL_HANDLER_ARGS (struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
#define SYSCTL_PROC(parent, nbr, name, kind, a1, a2, handler, fmt, descr) \\
    int test_call_##name(struct sysctl_req *r) { (void)(fmt); (void)(descr); return handler(NULL, a1, a2, r); }

static int sysctl_out_impl(struct sysctl_req *req, const void *p, size_t l) {
    if (req->oldptr) {
        if (l > req->oldlen) return ENOMEM;
        memcpy(req->oldptr, p, l);
    }
    req->oldidx += l;
    return 0;
}
#define SYSCTL_OUT(r, p, l) sysctl_out_impl(r, p, l)

static int sysctl_handle_int(struct sysctl_oid *oidp, int *valp, int arg2, struct sysctl_req *req) {
    (void)oidp; (void)arg2;
    int err = SYSCTL_OUT(req, valp, sizeof(int));
    if (err || !req->newptr) return err;
    if (req->newlen != sizeof(int)) return EINVAL;
    memcpy(valp, req->newptr, sizeof(int));
    return 0;
}
''' + diag_slice + '\n' + fmt_decl + '''
extern unsigned vt_host_format_diag(char *, unsigned) __attribute__((weak));
static size_t put(char *out, size_t at, size_t cap, const char *row, size_t row_cap) {
    (void)row_cap;
    const size_t n = strlen(row);
    if (at + n + 1 >= cap) return at;
    memcpy(out + at, row, n);
    at += n;
    out[at++] = '\\n';
    out[at] = '\\0';
    return at;
}
size_t test_boot_log_video_enc(char *out, size_t cap) {
    size_t at = 0;
    char row[384];
    out[0] = '\\0';
''' + log_slice + '''
    return at;
}
''')

    main_linked = tmp / 'boot_diag_linked_main.c'
    main_linked.write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <string.h>
#include "VtEncoderPolicy.h"

struct sysctl_req {
    void *oldptr;
    size_t oldlen;
    size_t oldidx;
    const void *newptr;
    size_t newlen;
};
int test_call_unixnu_vt_encode(struct sysctl_req *);
int test_call_unixnu_video_diag(struct sysctl_req *);
size_t test_boot_log_video_enc(char *, size_t);

static int g_mode = VT_ENC_MODE_ALL;
int vt_host_get_encode_mode(void) { return g_mode; }
int vt_host_set_encode_mode(int m) {
    if (!vt_enc_mode_valid(m)) return EINVAL;
    g_mode = m;
    return 0;
}
unsigned vt_host_format_diag(char *buf, unsigned cap) {
    VtVideoDiagSnapshot s = {0};
    s.enc_mode = g_mode;
    s.vpu_stage = 5;
    s.enc_sessions = 1;
    s.enc_frames_in = 12;
    s.enc_frames_out = 12;
    s.enc_keyframes = 2;
    s.enc_bytes_out = 98304;
    s.last_enc_codec = VT_FOURCC_AVC1;
    s.last_enc_width = 1920;
    s.last_enc_height = 1080;
    s.last_enc_fps = 30;
    s.last_enc_bitrate = 6000000;
    s.last_enc_gop = 59;
    return vt_enc_format_diag(&s, buf, cap);
}

int main(void) {
    int cur = -1, next = VT_ENC_MODE_H264_ONLY;
    struct sysctl_req r = {&cur, sizeof(cur), 0, &next, sizeof(next)};
    assert(test_call_unixnu_vt_encode(&r) == 0 && cur == VT_ENC_MODE_ALL && g_mode == VT_ENC_MODE_H264_ONLY);

    int bad = 7;
    struct sysctl_req r_bad = {&cur, sizeof(cur), 0, &bad, sizeof(bad)};
    assert(test_call_unixnu_vt_encode(&r_bad) == EINVAL && g_mode == VT_ENC_MODE_H264_ONLY);

    char diag[384];
    memset(diag, 0x55, sizeof diag);
    struct sysctl_req rd = {diag, sizeof diag, 0, NULL, 0};
    assert(test_call_unixnu_video_diag(&rd) == 0);
    assert(rd.oldidx == strlen(diag) + 1u);
    assert(strstr(diag, "enc_mode=2(h264)") != NULL);
    assert(strstr(diag, "last=avc1 1920x1080@30fps") != NULL);

    char log_buf[512];
    const size_t n = test_boot_log_video_enc(log_buf, sizeof log_buf);
    assert(n > 40 && strstr(log_buf, "[video enc] enc_mode=2(h264)") == log_buf);
    return 0;
}
''')

    main_unlinked = tmp / 'boot_diag_unlinked_main.c'
    main_unlinked.write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <errno.h>
#include <stddef.h>

struct sysctl_req {
    void *oldptr;
    size_t oldlen;
    size_t oldidx;
    const void *newptr;
    size_t newlen;
};
int test_call_unixnu_vt_encode(struct sysctl_req *);
int test_call_unixnu_video_diag(struct sysctl_req *);
size_t test_boot_log_video_enc(char *, size_t);

int main(void) {
    int cur = 0;
    struct sysctl_req r = {&cur, sizeof(cur), 0, NULL, 0};
    assert(test_call_unixnu_vt_encode(&r) == ENOTSUP);

    char buf[256];
    struct sysctl_req rd = {buf, sizeof(buf), 0, NULL, 0};
    assert(test_call_unixnu_video_diag(&rd) == ENOTSUP);

    assert(test_boot_log_video_enc(buf, sizeof(buf)) == 0);
    return 0;
}
''')

    tu_o = tmp / 'boot_diag_log_tu.o'
    cflags = ['-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
              '-Wno-unknown-pragmas', '-Wno-unused-parameter',
              '-fsanitize=address,undefined', '-fno-sanitize-recover=all', f'-I{IRIS / "kernel"}']
    run([cc, *cflags, '-c', tu_c, '-o', tu_o])
    b_linked = tmp / 'boot_diag_linked'
    run([cc, *cflags, tu_o, main_linked, '-o', b_linked])
    run([b_linked])
    b_unlinked = tmp / 'boot_diag_unlinked'
    run([cc, *cflags, tu_o, main_unlinked, '-o', b_unlinked])
    run([b_unlinked])


def phase4_full_simulation(cc: str, cxx: str, tmp: Path) -> None:
    print(f'[4/6] Multi-threaded VtHost + IrisMedia + IrisSession + SM8550 HFI Gen2 simulation ({cc} / {cxx})...')
    stubs = tmp / 'host-xnu-stubs'
    write_host_xnu_stubs(stubs, freestanding=False)
    iris_linux = IRIS / 'deps/linux/drivers/media/platform/qcom/iris'

    c_objs: list[Path] = []
    cflags = [
        '-std=gnu11', '-O1', '-g', '-Wall', '-Werror',
        '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
        f'-I{IRIS / "shim"}', f'-I{IRIS / "include"}', f'-I{IRIS / "src"}', f'-I{iris_linux}',
    ]
    for c_src in (
        iris_linux / 'iris_vpu_buffer.c',
        IRIS / 'src/IrisBuffers.c',
        IRIS / 'src/IrisHfi.c',
        IRIS / 'src/IrisSession.c',
    ):
        obj = tmp / (c_src.stem + '.sim.o')
        run([cc, *cflags, '-c', c_src, '-o', obj])
        c_objs.append(obj)

    cxxflags = [
        '-std=gnu++17', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-pthread', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
        f'-I{stubs}', f'-I{IRIS / "kernel"}', f'-I{IRIS / "include"}', f'-I{IRIS / "shim"}', f'-I{iris_linux}',
    ]
    cpp_objs: list[Path] = []
    for cpp_src in (
        IRIS / 'kernel/IrisMedia.cpp',
        IRIS / 'kernel/VtHost.cpp',
        PACKAGE / 'tests/vt_encoder_sim_host.cpp',
    ):
        obj = tmp / (cpp_src.stem + '.sim.o')
        extra = ['-Wno-format'] if (cpp_src.name == 'VtHost.cpp' and sys.platform.startswith('linux')) else []
        run([cxx, *cxxflags, *extra, '-c', cpp_src, '-o', obj])
        cpp_objs.append(obj)

    sim_bin = tmp / 'vt_encoder_sim_host'
    run([cxx, '-pthread', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', *c_objs, *cpp_objs, '-o', sim_bin])
    run([sim_bin])


def phase5_vt_parameters_regression(tmp: Path) -> None:
    if not shutil.which('clang++'):
        print('[5/6] scripts/check-vt-parameters-host.py skipped (clang++ not on PATH)...')
        return
    print('[5/6] Regression check scripts/check-vt-parameters-host.py on synthetic hvcC MP4...')
    vps = bytes([0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x78])
    sps = bytes([0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x78, 0xa0, 0x03, 0xc0, 0x80, 0x10, 0xe5])
    pps = bytes([0x44, 0x01, 0xc1, 0x72, 0xb4, 0x62, 0x40])
    hvcc_body = bytearray([
        1, 0x01, 0x60, 0x00, 0x00, 0x00, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78,
        0xf0, 0x00, 0xfc, 0xfd, 0xf8, 0xf8, 0x00, 0x00, 0x0f, 3,
    ])
    for ntype, nal in ((32, vps), (33, sps), (34, pps)):
        hvcc_body += bytes([0x80 | ntype, 0, 1]) + struct.pack('>H', len(nal)) + nal
    hvcc_atom = struct.pack('>I4s', 8 + len(hvcc_body), b'hvcC') + bytes(hvcc_body)
    mp4 = tmp / 'fixture_hevc.mp4'
    mp4.write_bytes(struct.pack('>I4s', 16, b'ftyp') + b'isom\x00\x00\x02\x00' + hvcc_atom)
    run([sys.executable, ROOT / 'scripts/check-vt-parameters-host.py', mp4])


def phase6_arm64_macho_cross_compile(cc: str, cxx: str, kit: Path, tmp: Path) -> None:
    if not (Path(cc).name.startswith('clang') and Path(cxx).name.startswith('clang')):
        print(f'[6/6] arm64 Mach-O freestanding cross-compile skipped for non-Clang ({cc})...')
        return
    print('[6/6] Freestanding arm64-apple-macos27.0 & arm64-apple-ios27.0 -mgeneral-regs-only Mach-O compiles...')
    stubs = tmp / 'macho-xnu-stubs'
    write_host_xnu_stubs(stubs, freestanding=True)
    iris_linux = IRIS / 'deps/linux/drivers/media/platform/qcom/iris'

    for triple in ('arm64-apple-macos27.0', 'arm64-apple-ios27.0'):
        out_dir = tmp / f'macho-{triple}'
        out_dir.mkdir(parents=True, exist_ok=True)
        common = [
            f'--target={triple}', '-ffreestanding', '-nostdinc', '-mgeneral-regs-only',
            '-DKERNEL=1', '-Os', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
            f'-I{stubs}', f'-I{IRIS / "kernel"}', f'-I{IRIS / "include"}',
            f'-I{IRIS / "src"}', f'-I{IRIS / "shim"}', f'-I{iris_linux}', f'-I{kit}',
        ]
        c_obj = out_dir / 'IrisSession.o'
        run([cc, '-std=gnu11', *common, '-c', IRIS / 'src/IrisSession.c', '-o', c_obj])

        objs = [c_obj]
        for cpp_src in (IRIS / 'kernel/IrisMedia.cpp', IRIS / 'kernel/VtHost.cpp', IRIS / 'kernel/VtParavirt.cpp'):
            obj = out_dir / (cpp_src.stem + '.o')
            run([cxx, '-std=gnu++17', '-fno-rtti', '-fno-exceptions', *common, '-c', cpp_src, '-o', obj])
            objs.append(obj)

        for obj in objs:
            magic, cputype = struct.unpack('<II', obj.read_bytes()[:8])
            if magic != 0xFEEDFACF or cputype != 0x0100000C:
                raise SystemExit(f'{obj}: expected 64-bit arm64 Mach-O (0xfeedfacf/0x0100000c), got {magic:#x}/{cputype:#x}')


def main() -> None:
    cc = os.environ.get('CC', 'clang')
    cxx = os.environ.get('CXX', 'clang++')
    kit = resolve_kit()
    with tempfile.TemporaryDirectory(prefix='sheng-vt-enc-') as tmp_s:
        tmp = Path(tmp_s)
        phase1_qcom_iris_suites(cc, cxx, kit, tmp)
        phase2_policy_tests(cc, cxx, tmp)
        phase3_boot_diag_and_boot_log(cc, tmp)
        phase4_full_simulation(cc, cxx, tmp)
        phase5_vt_parameters_regression(tmp)
        phase6_arm64_macho_cross_compile(cc, cxx, kit, tmp)
    print(f'PASS: QcomIris VideoToolbox H.264/HEVC encoder verified across all 6 phases ({cc} / {cxx})')


if __name__ == '__main__':
    main()
