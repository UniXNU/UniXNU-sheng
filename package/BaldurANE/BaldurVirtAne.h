// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Lenovo Legion Tab Y700 Gen 5 (TB323FU / baldur, SM8850P / Kaanapali)
 * Shared Kernel <-> Userspace ABI for AppleVirtIONeuralEngineDevice (BaldurANE).
 *
 * Exposes stock macOS 27.3 _ANEVirtualClient selectors:
 *   - 0x00 (open / connect scalar handshake)
 *   - 0x0e (sendGuestBuildVersion)
 *   - 0x0f (exchangeBuildVersionInfo -> 0xc0 struct)
 *   - 0x12 (getDeviceInfo -> 0x58 struct, hasANE=1)
 *   - 0x10, 0x11, 0x13..0x1e (full scalar + struct relay to baldur-aned)
 * on type=0 app connections, and an 8-slot VM16K shared-memory relay on the
 * exclusive root type=1 baldur-aned daemon connection.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#define BALDUR_ANE_SERVICE "AppleVirtIONeuralEngineDevice"

enum : uint32_t {
    BAN_CLIENT_APP       = 0U,
    BAN_CLIENT_DAEMON    = 1U,

    BAN_OPEN             = 0x00U,
    BAN_SEND_BUILD_VER   = 0x0eU,
    BAN_EXCHANGE_VERSION = 0x0fU,
    BAN_DICTIONARY       = 0x10U,
    BAN_DEVICE_INFO      = 0x12U,
    BAN_RELAY_MAX        = 0x1eU,

    BAN_WAIT_REQ         = 0x100U,
    BAN_COMPLETE_REQ     = 0x101U,
    BAN_DAEMON_READY     = 0x102U,
    BAN_DAEMON_SURFACE_IO = 0x103U,

    BAN_SURF_QUERY       = 0U,
    BAN_SURF_READ        = 1U,
    BAN_SURF_WRITE       = 2U,
    BAN_SURF_CHUNK_MAX   = (1024U * 1024U),

    BAN_MEMORY_QUEUE     = 0U,

    BAN_SLOT_COUNT       = 8U,
    BAN_MAX_SCALARS      = 16U,
    BAN_META_BYTES       = 0x1000U,
    BAN_INPUT_MAX        = 0x10000U,
    BAN_OUTPUT_MAX       = 0x1000U,
    BAN_SLOT_BYTES       = 0x12000U, /* 4 KiB meta + 64 KiB in + 4 KiB out */
    BAN_QUEUE_BYTES      = BAN_SLOT_COUNT * BAN_SLOT_BYTES, /* 576 KiB, VM16K aligned */
    BAN_PAYLOAD_FLAG     = 0x42504631U,
    BAN_PAYLOAD_CAP      = 32768U,
    BAN_PAYLOAD_OUTPUTS  = 8U,

    BAN_REQUEST_MS       = 10000U, /* Default 10s (tunable via hw.baldur_ane_timeout_ms) */
    BAN_WAIT_MS          = 1000U,
};

struct BanVersionInfo {
    uint32_t negotiatedDataInterfaceVersion; /* 0x00 */
    uint32_t reserved04;
    uint64_t negotiatedCapabilityMask;       /* 0x08 */
    char     hostBuildVersionStr[40];        /* 0x10 */
    uint64_t outputDictIOSurfaceSize;        /* 0x38 */
    uint8_t  reserved40[0x80];
};

struct BanDeviceInfo {
    uint8_t  reserved00[0x10];
    uint64_t aneBoardtype;                   /* 0x10 */
    uint8_t  hasANE;                         /* 0x18 */
    uint8_t  reserved19[7];
    uint8_t  isInternalBuild;                /* 0x20 */
    uint8_t  reserved21[3];
    uint32_t numANEs;                        /* 0x24 */
    uint32_t numANECores;                    /* 0x28 */
    char     aneArchitectureTypeStr[32];     /* 0x2c */
    char     aneSubTypeAndVariant[12];       /* 0x4c */
};

struct BanSlotMeta {
    uint32_t selector;
    uint32_t inScalarCount;
    uint32_t outScalarCap;
    uint32_t outScalarCount;
    uint32_t inStructSize;
    uint32_t outStructCap;
    uint32_t outStructSize;
    uint32_t reserved;
    uint64_t inScalars[BAN_MAX_SCALARS];
    uint64_t outScalars[BAN_MAX_SCALARS];
    uint8_t  pad[BAN_META_BYTES - 32U - 2U * BAN_MAX_SCALARS * sizeof(uint64_t)];
};

struct BanSharedSlot {
    BanSlotMeta meta;
    uint8_t     input[BAN_INPUT_MAX];
    uint8_t     output[BAN_OUTPUT_MAX];
};

/* Optional extension after the unchanged v2 queue, one packet per slot.
 * Use only for bounded, one-input evaluations. The owner thread copies
 * the actual content on every call. No cached inference results. */
struct BanPayload {
    uint32_t inputSid, inputSize, outputCount, columns;
    uint32_t outputSid[BAN_PAYLOAD_OUTPUTS], outputSize[BAN_PAYLOAD_OUTPUTS];
    uint8_t  pad[128U-16U-8U*BAN_PAYLOAD_OUTPUTS];
    uint8_t  input[BAN_PAYLOAD_CAP];
    uint8_t  output[BAN_PAYLOAD_OUTPUTS][BAN_PAYLOAD_CAP];
};
enum {
    BAN_MAPPING_BYTES = (BAN_QUEUE_BYTES + sizeof(BanPayload)*BAN_SLOT_COUNT + 16383U) & ~16383U,
};

/* Optional short rendezvous in the page-alignment padding of v3.
 * The daemon offers a single receive. The kernel either fills it or
 * queues normally. Per-slot completion arbitrates a reply versus sleep. */
enum : uint32_t {
    BAN_POLL_ABI=0x42504c31U,
    BAN_PORT_CLOSED=0, BAN_PORT_LISTEN=1, BAN_PORT_POSTED=2,
    BAN_REPLY_WAIT=0, BAN_REPLY_READY=1, BAN_REPLY_SLEEP=2,
};
struct BanMailbox {
    uint32_t abi, port;
    uint64_t args[4];
    uint8_t pad[88];
    struct Reply {
        uint32_t state, status, size;
        uint8_t pad[116];
    } replies[BAN_SLOT_COUNT];
};
static_assert(BAN_QUEUE_BYTES+sizeof(BanPayload)*BAN_SLOT_COUNT+sizeof(BanMailbox)<=BAN_MAPPING_BYTES);

/*
 * Supplied by baldur-aned via BAN_DAEMON_READY (selector 0x102) before
 * apps can negotiate hasANE=1. Allows tuning identity & capability mask
 * without re-flashing the kernel.
 */
struct BanDaemonConfig {
    uint32_t interfaceVersion;
    uint32_t reserved;
    uint64_t boardType;
    uint64_t outputSurfaceSize;
    uint64_t capabilityMask; /* 0 = default 0x4 (dictionary mode) */
    char     architecture[32];
    char     variant[12];
    uint32_t reserved2;
};

#ifdef __cplusplus
static_assert(sizeof(BanVersionInfo) == 0xc0, "version ABI size");
static_assert(offsetof(BanVersionInfo, negotiatedCapabilityMask) == 0x08, "capMask offset");
static_assert(offsetof(BanVersionInfo, outputDictIOSurfaceSize) == 0x38, "outSurface offset");

static_assert(sizeof(BanDeviceInfo) == 0x58, "device ABI size");
static_assert(offsetof(BanDeviceInfo, hasANE) == 0x18, "hasANE offset");
static_assert(offsetof(BanDeviceInfo, numANECores) == 0x28, "numANECores offset");
static_assert(offsetof(BanDeviceInfo, aneArchitectureTypeStr) == 0x2c, "arch offset");
static_assert(offsetof(BanDeviceInfo, aneSubTypeAndVariant) == 0x4c, "variant offset");

static_assert(sizeof(BanSlotMeta) == BAN_META_BYTES, "slot meta size");
static_assert(sizeof(BanSharedSlot) == BAN_SLOT_BYTES, "slot size");
static_assert(sizeof(BanDaemonConfig) == 80, "daemon config size");
static_assert((BAN_QUEUE_BYTES & 0x3fffU) == 0U, "VM16K alignment");
#endif

#ifdef KERNEL
extern "C" void baldur_ane_start(void);
#endif
