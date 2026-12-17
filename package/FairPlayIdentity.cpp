// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS: answers FairPlayIOKit's by-name lookups of device-tree properties that iBoot fills on a Mac and this board has no
// value for, /chosen unique-device-id (16 bytes) and the root serial-number (10 characters, zero padded to 32 bytes), and of
// /product product-id (K114cAP's, a model constant kept out of the device tree for Photos' sake). Without them FairPlayIOKit's
// _getDeviceProperty reports -42651 (FairPlayUtilities.cpp:44) on the first FairPlay Streaming key request
// (kern.unixnu_dt_miss: cd42 unique-device-id and serial-number, cd43 product-id). The XNU patch iokit-dt-property-miss-report.patch asks unixnu_dt_property_fallback when
// IORegistryEntry::getProperty(const char *) misses. With platform-serial=1 (default on macOS), root IOPlatformExpertDevice
// lookups of serial-number (including IOPlatformExpertDevice::configureDefaults()) receive the deterministic 10-char serial
// so XNU publishes IOPlatformSerialNumber for apsd/IDS, while unique-device-id and product-id stay strictly FairPlayIOKit-only.
// The values are SHA-256(label || /chosen unique-chip-id), as SoftwareAES derives its keys (FairPlayIdentity.h).
// fp-identity=0 turns all answers off; platform-serial=0 restricts serial-number back to FairPlayIOKit only.
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <libkern/OSAtomic.h>
#include <libkern/OSKextLibPrivate.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/crypto/sha2.h>
#include <pexpert/device_tree.h>
#include <pexpert/pexpert.h>
#include "FairPlayIdentity.h"

extern "C" boolean_t preemption_enabled(void);

namespace {

OSData *volatile gAnswer[5];

bool enabled()
{
    static int cached = -1;
    if (cached < 0) {
        unsigned value = 1;
        if (!PE_parse_boot_argn("fp-identity", &value, sizeof value)) {
            value = 1;
        }
        cached = value ? 1 : 0;
    }
    return cached > 0;
}

bool platformSerialEnabled()
{
    static int cached = -1;
    if (cached < 0) {
        unsigned value = 1;
        if (!PE_parse_boot_argn("platform-serial", &value, sizeof value)) {
            value = 1;
        }
        cached = value ? 1 : 0;
    }
    return cached > 0;
}

// The chip ID from the flattened device tree (no registry lock).
bool chipId(uint64_t *chip)
{
    DTEntry chosen = nullptr;
    void const *value = nullptr;
    unsigned int size = 0;
    if (SecureDTLookupEntry(nullptr, "/chosen", &chosen) != kSuccess ||
        SecureDTGetProperty(chosen, "unique-chip-id", &value, &size) != kSuccess || !value || size < sizeof *chip) {
        return false;
    }
    memcpy(chip, value, sizeof *chip);
    return *chip != 0;
}

// Made once, kept for the life of the system: getProperty() hands out a borrowed object.
OSData *answer(enum sheng_fp_answer kind)
{
    if (OSData *ready = gAnswer[kind]) {
        return ready;
    }
    if (kind == SHENG_FP_PRODUCT_ID) {
        OSData *made = OSData::withBytes(sheng_fp_product_id, sizeof sheng_fp_product_id);
        if (made && !OSCompareAndSwapPtr(nullptr, made, (void *volatile *)&gAnswer[kind])) {
            made->release();
        }
        return gAnswer[kind];
    }
    uint64_t chip = 0;
    if (!chipId(&chip)) {
        return nullptr;
    }
    const char *label = sheng_fp_device_id_label;
    size_t labelBytes = sizeof(sheng_fp_device_id_label) - 1;
    if (kind == SHENG_FP_SERIAL) {
        label = sheng_fp_serial_label;
        labelBytes = sizeof(sheng_fp_serial_label) - 1;
    } else if (kind == SHENG_FP_MLB) {
        label = sheng_fp_mlb_label;
        labelBytes = sizeof(sheng_fp_mlb_label) - 1;
    }
    uint8_t digest[SHA256_DIGEST_LENGTH];
    SHA256_CTX context;
    SHA256_Init(&context);
    SHA256_Update(&context, label, labelBytes);
    SHA256_Update(&context, &chip, sizeof chip);
    SHA256_Final(digest, &context);
    uint8_t value[SHENG_FP_SERIAL_BYTES];
    unsigned length = SHENG_FP_DEVICE_ID_BYTES;
    if (kind == SHENG_FP_SERIAL) {
        sheng_fp_serial_from_digest(digest, value);
        length = SHENG_FP_SERIAL_BYTES;
    } else if (kind == SHENG_FP_MLB) {
        sheng_fp_mlb_from_digest(digest, value);
        length = SHENG_FP_MLB_BYTES;
    } else {
        sheng_fp_device_id_from_digest(digest, value);
    }
    memset(digest, 0, sizeof digest);
    OSData *made = OSData::withBytes(value, length);
    memset(value, 0, sizeof value);
    if (!made) {
        return nullptr;
    }
    if (!OSCompareAndSwapPtr(nullptr, made, (void *volatile *)&gAnswer[kind])) {
        made->release();
    }
    return gAnswer[kind];
}

}  // namespace

// Published once during macOS late board boot (SoftwareAesProbe.cpp) so userspace
// IORegistryEntryCreateCFProperty(IODeviceTree:/, CFSTR("mlb-serial-number")) and
// CFSTR("serial-number") observe the same deterministic 32-byte properties as an
// Apple Silicon Mac. Uses OSSymbol lookup so unixnu_dt_property_fallback (which
// intercepts getProperty(const char *)) cannot mask an absent registry property.
// unique-device-id and product-id remain strictly FairPlayIOKit-only.
extern "C" void sheng_fp_publish_platform_properties(void)
{
    if (!enabled() || !platformSerialEnabled()) {
        return;
    }
    IOPlatformExpert *root = IOService::getPlatform();
    if (!root) {
        return;
    }
    if (const OSSymbol *serialSym = OSSymbol::withCString("serial-number")) {
        if (!root->getProperty(serialSym)) {
            if (OSData *serial = answer(SHENG_FP_SERIAL)) {
                root->setProperty(serialSym, serial);
            }
        }
        serialSym->release();
    }
    if (const OSSymbol *mlbSym = OSSymbol::withCString("mlb-serial-number")) {
        if (!root->getProperty(mlbSym)) {
            if (OSData *mlb = answer(SHENG_FP_MLB)) {
                root->setProperty(mlbSym, mlb);
            }
        }
        mlbSym->release();
    }
}

extern "C" OSObject *unixnu_dt_property_fallback(const IORegistryEntry *entry, const char *key, const void *caller)
{
    // Cheapest first: almost every miss is another key.
    if (!entry || !caller || !sheng_fp_key_wanted(key) || !enabled()) {
        return nullptr;
    }
    const int isRoot = OSDynamicCast(IOPlatformExpertDevice, entry) != nullptr;
    // IOPlatformExpertDevice::configureDefaults() runs during PE_init_iokit() before interrupts/preemption are enabled.
    // answer(SHENG_FP_SERIAL/SHENG_FP_MLB) only reads the flattened device tree, hashes with bootstrapped SHA-256 and allocates an OSData
    // (same allocator configureDefaults() uses for OSString::withCString); it never takes sKextSummariesLock.
    if (sheng_fp_public_serial(key, isRoot, platformSerialEnabled() ? 1 : 0)) {
        return answer(SHENG_FP_SERIAL);
    }
    if (sheng_fp_public_mlb(key, isRoot, platformSerialEnabled() ? 1 : 0)) {
        return answer(SHENG_FP_MLB);
    }
    // The kext summary lookup takes a mutex, so not where that may not sleep.
    if (!preemption_enabled()) {
        return nullptr;
    }
    OSKextLoadedKextSummary summary;
    if (OSKextGetLoadedKextSummaryForAddress(caller, &summary) != KERN_SUCCESS) {
        return nullptr;
    }
    const enum sheng_fp_answer kind = sheng_fp_answer_for(key, isRoot, summary.name, sizeof summary.name);
    return kind == SHENG_FP_NONE ? nullptr : answer(kind);
}
