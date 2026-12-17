// SPDX-License-Identifier: BSD-2-Clause-Patent
// Minimal synchronous IOHID interface for exercising the real KeyboardCover.cpp on the host.
#pragma once
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>
#include <functional>
#include <map>
#include <string>
using IOReturn = int;
using IOByteCount = size_t;
using IOOptionBits = unsigned;
enum IOHIDReportType {kIOHIDReportTypeInput, kIOHIDReportTypeOutput, kIOHIDReportTypeFeature};
constexpr int kIOReturnSuccess = 0, kIOReturnBadArgument = 1, kIOReturnNoMemory = 2, kIOReturnNoSpace = 3,
              kIOReturnUnsupported = 4, kIOReturnNotReady = 5, kIODirectionNone = 0;
inline unsigned liveObjects = 0, allocations = 0, terminatedServices = 0;
inline bool failCapacity = false, failGateAdd = false, failSuperStart = false;
inline int failCapacityAt = -1, failGateAddAt = -1, failSuperStartAt = -1;
inline int capacityCallIndex = 0, gateAddCallIndex = 0, superStartCallIndex = 0;
inline void resetFailureCounters() {
    failCapacity = failGateAdd = failSuperStart = false;
    failCapacityAt = failGateAddAt = failSuperStartAt = -1;
    capacityCallIndex = gateAddCallIndex = superStartCallIndex = 0;
}
class IOHIDDevice;
inline std::function<void()> reportCallback;
inline std::vector<std::vector<uint8_t>> reports;
inline std::vector<const void *> descriptors;
inline std::vector<IOHIDDevice *> reportSenders;
inline std::vector<std::string> logLines;
inline void IOLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
inline void IOLog(const char *format, ...) {
    char line[256]; va_list args; va_start(args, format); std::vsnprintf(line, sizeof line, format, args); va_end(args);
    logLines.push_back(line);
}
class OSObject {
public:
    OSObject() {++liveObjects;}
    virtual ~OSObject() {--liveObjects;}
    virtual void free() {}
    void release() {free(); delete this;}
};
#define OSDeclareDefaultStructors(x)
#define OSDefineMetaClassAndStructors(x, y)
#define OSDynamicCast(x, p) dynamic_cast<x *>(p)
#define OSSafeReleaseNULL(p) do {if (p) {(p)->release(); (p) = nullptr;}} while (0)
class OSString : public OSObject {
public:
    std::string text;
    static OSString *withCString(const char *s) {auto p = new OSString; if (s) p->text = s; return p;}
};
class OSNumber : public OSObject {
public:
    uint64_t value = 0;
    static OSNumber *withNumber(uint64_t v, unsigned) {auto p = new OSNumber; p->value = v; return p;}
    static OSNumber *withNumber(const char *, unsigned) = delete;
};
class IOMemoryDescriptor : public OSObject {
public:
    std::vector<uint8_t> data;
    size_t length = 0;
    size_t getLength() const {return length;}
    size_t readBytes(size_t offset, void *out, size_t count) {
        count = offset <= length ? std::min(count, length - offset) : 0;
        if (count) std::memcpy(out, data.data() + offset, count);
        return count;
    }
    size_t writeBytes(size_t offset, const void *in, size_t count) {
        count = offset <= length ? std::min(count, length - offset) : 0;
        if (count) std::memcpy(data.data() + offset, in, count);
        return count;
    }
};
class IOBufferMemoryDescriptor : public IOMemoryDescriptor {
public:
    size_t getCapacity() const {return data.size();}
    void setLength(size_t n) {length = std::min(n, data.size());}
    static IOBufferMemoryDescriptor *withCapacity(size_t n, int) {
        const int idx = capacityCallIndex++;
        if (failCapacity || idx == failCapacityAt) return nullptr;
        auto p = new IOBufferMemoryDescriptor; p->data.resize(n); p->length = n; ++allocations; return p;
    }
    static IOBufferMemoryDescriptor *withBytes(const void *bytes, size_t n, int direction) {
        auto p = withCapacity(n, direction); if (p) p->writeBytes(0, bytes, n); return p;
    }
};
class IOWorkLoop : public OSObject {
public:
    static IOWorkLoop *workLoop() {return new IOWorkLoop;}
    int addEventSource(OSObject *) {
        const int idx = gateAddCallIndex++;
        return (failGateAdd || idx == failGateAddAt) ? kIOReturnNoMemory : kIOReturnSuccess;
    }
    void removeEventSource(OSObject *) {}
};
class IOCommandGate : public OSObject {
    OSObject *owner;
    std::recursive_mutex lock;
public:
    using Action = IOReturn (*)(OSObject *, void *, void *, void *, void *);
    explicit IOCommandGate(OSObject *p) : owner(p) {}
    static IOCommandGate *commandGate(OSObject *p) {return new IOCommandGate(p);}
    IOReturn runAction(Action action, void *a = nullptr, void *b = nullptr) {
        std::lock_guard<std::recursive_mutex> guard(lock); return action(owner, a, b, nullptr, nullptr);
    }
};
class IOService : public OSObject {
public:
    bool terminated = false;
    IOService *attachedProvider = nullptr;
    virtual bool init() {return true;}
    virtual bool attach(IOService *p) {attachedProvider = p; return true;}
    virtual void detach(IOService *) {attachedProvider = nullptr;}
    virtual bool start(IOService *) {return true;}
    virtual void stop(IOService *) {}
    bool terminate(IOOptionBits = 0) {
        terminated = true;
        ++terminatedServices;
        stop(attachedProvider);
        detach(attachedProvider);
        return true;
    }
};
class IOHIDDevice : public IOService {
public:
    virtual IOWorkLoop *getWorkLoop() const {return nullptr;}
    virtual OSString *newTransportString() const {return nullptr;}
    virtual OSString *newProductString() const {return nullptr;}
    virtual OSNumber *newVendorIDNumber() const {return nullptr;}
    virtual OSNumber *newProductIDNumber() const {return nullptr;}
    virtual IOReturn newReportDescriptor(IOMemoryDescriptor **) const {return kIOReturnUnsupported;}
    virtual IOReturn getReport(IOMemoryDescriptor *, IOHIDReportType, IOOptionBits) {return kIOReturnUnsupported;}
    virtual IOReturn setReport(IOMemoryDescriptor *, IOHIDReportType, IOOptionBits) {return kIOReturnUnsupported;}
    bool start(IOService *) override {
        const int idx = superStartCallIndex++;
        return !(failSuperStart || idx == failSuperStartAt);
    }
    void stop(IOService *) override {}
    std::map<std::string, bool> boolProperties;
    bool setProperty(const char *key, bool value) {boolProperties[key] = value; return true;}
    std::map<std::string, std::vector<uint8_t>> dataProperties;
    bool setProperty(const char *key, const void *bytes, unsigned length) {
        dataProperties[key].assign(static_cast<const uint8_t *>(bytes), static_cast<const uint8_t *>(bytes) + length); return true;
    }
    int handleReport(IOMemoryDescriptor *report, IOHIDReportType, IOOptionBits) {
        const std::vector<uint8_t> before(report->data.begin(), report->data.begin() + report->length);
        if (reportCallback) reportCallback();
        if (before != std::vector<uint8_t>(report->data.begin(), report->data.begin() + report->length)) return kIOReturnBadArgument;
        reports.push_back(before); descriptors.push_back(report); reportSenders.push_back(this); return kIOReturnSuccess;
    }
};
