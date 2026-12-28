/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure C policy helpers for the sheng Touch ID daemon. */
#ifndef SHENG_AUTH_POLICY_H
#define SHENG_AUTH_POLICY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
    SHENG_SKS_UNAVAILABLE       = 0x000u,
    SHENG_SKS_PASSCODE_LOCKOUT  = 0x002u,
    SHENG_SKS_BIO_LOCKOUT       = 0x004u,
    SHENG_SKS_UNLOCK_AVAILABLE  = 0x008u,
    SHENG_SKS_BEFORE_FIRST      = 0x010u,
    SHENG_SKS_APPLE_PAY         = 0x200u,
};

enum {
    SHENG_AKS_FLAG_LOCKED       = 0x0001u,
    SHENG_AKS_FLAG_NO_PIN       = 0x0002u,
    SHENG_AKS_FLAG_BEEN_UNLOCKED = 0x0004u,
    SHENG_AKS_FLAG_THRESHOLD    = 0x0008u,
};

enum {
    SHENG_CATALOG_PRESENT = 1u,
    SHENG_CATALOG_LOADED  = 2u,
    SHENG_CATALOG_DIRTY   = 4u,
};

enum {
    SHENG_MAX_IDENTITIES = 5u,
};

static inline uint32_t sheng_sks_lockout_state(bool queried, uint32_t aks_flags, uint64_t backoff,
                                               bool bio_locked_out, bool unlock_enabled,
                                               bool apple_pay_enabled)
{
    if (!queried || (aks_flags & SHENG_AKS_FLAG_NO_PIN) != 0u) {
        return SHENG_SKS_UNAVAILABLE;
    }
    if ((aks_flags & SHENG_AKS_FLAG_BEEN_UNLOCKED) == 0u) {
        return SHENG_SKS_BEFORE_FIRST;
    }
    bool passcode_locked = (backoff != 0u) || ((aks_flags & SHENG_AKS_FLAG_THRESHOLD) != 0u);
    if (passcode_locked || bio_locked_out) {
        uint32_t mask = 0u;
        if (passcode_locked) mask |= SHENG_SKS_PASSCODE_LOCKOUT;
        if (bio_locked_out) mask |= SHENG_SKS_BIO_LOCKOUT;
        return mask;
    }
    uint32_t state = SHENG_SKS_UNAVAILABLE;
    if (unlock_enabled) state |= SHENG_SKS_UNLOCK_AVAILABLE;
    if (apple_pay_enabled) state |= SHENG_SKS_APPLE_PAY;
    return state;
}

static inline bool sheng_sks_is_locked_out(uint32_t state)
{
    return (state & (SHENG_SKS_PASSCODE_LOCKOUT | SHENG_SKS_BIO_LOCKOUT)) != 0u;
}

static inline uint32_t sheng_catalog_flags_on_clear(uint32_t flags)
{
    return flags & ~SHENG_CATALOG_LOADED;
}

static inline bool sheng_uuid_is_zero(const uint8_t uuid[16])
{
    if (!uuid) return true;
    uint8_t acc = 0;
    for (size_t i = 0; i < 16; i++) acc |= uuid[i];
    return acc == 0;
}

static inline bool sheng_catacomb_uuid_needs_persist(bool has_persisted,
                                                     const uint8_t persisted[16],
                                                     const uint8_t current[16])
{
    if (!current || sheng_uuid_is_zero(current)) return false;
    if (!has_persisted || !persisted) return true;
    return memcmp(persisted, current, 16) != 0;
}

#endif /* SHENG_AUTH_POLICY_H */
