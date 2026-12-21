/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SHENG_CHARGE_POLICY_H
#define SHENG_CHARGE_POLICY_H
#include <stdint.h>

/* These sources also build for macOS, earlier iPadOS releases and Linux. */
#if defined(XNU_TARGET_OS_IOS) && XNU_TARGET_OS_IOS && \
    defined(__ENVIRONMENT_IPHONE_OS_VERSION_MIN_REQUIRED__) && \
    __ENVIRONMENT_IPHONE_OS_VERSION_MIN_REQUIRED__ / 10000 == 27
#define SHENG_IPADOS_CHARGE 1
#else
#define SHENG_IPADOS_CHARGE 0
#endif

#if SHENG_IPADOS_CHARGE
enum { ShengAbiUnknown, ShengAbiOS1, ShengAbi734 };

/* Logical property IDs are the 7.3.4 ones. Translate only board messages,
 * never battery/USB opcodes or the indices into a diagnostic snapshot.
 * OS1.0.1.0 mapping: UniXNU-sheng #195, #198. There is no known OS1 smart_chg. */
static inline uint32_t sheng_xm_property(unsigned abi, uint32_t id)
{
    if (abi != ShengAbiOS1) return id;
    if (id >= 0x0d && id <= 0x1e) return id - 4;
    switch (id) {
    case 0x20: return 0x1c;
    case 0x23: return 0x1f;
    case 0x2a: return 0x26;
    case 0x2b: return 0x27;
    case 0x31: return 0x2b;
    case 0x32: return 0x2c;
    case 0x33: return 0x2d;
    case 0x8a: return 0x86;
    case 0x8b: return 0x87;
    case 0x8f: return 0x8b;
    case 0xa5: return 0x9d;
    case 0xa6: return 0x9e;
    case 0xa7: return 0x9f;
    case 0xe4: return 0xdc;
    default: return id;
    }
}

/* Give the boot cable's first battery refresh a short head start over
 * PPM_RESET (#193). An explicit ucsi-delay always wins, including zero. */
static inline uint32_t sheng_ucsi_remaining_ms(uint32_t delay, int explicit_delay,
                                                int cycle_done, uint64_t elapsed)
{
    uint32_t target = !explicit_delay && cycle_done ? 250u : delay;
    return elapsed >= target ? 0 : target - (uint32_t)elapsed;
}

enum { ShengGuardOK, ShengGuardHotEntry, ShengGuardHotActive, ShengGuardStalled };

typedef struct {
    uint64_t start_ms, last_ms, low_since_ms;
    int32_t mah, capacity;
    uint32_t stalls, thermal_trips;
    uint8_t anchored, verified, hot, stalled, low, port;
} ShengChargeMonitor;

static inline void sheng_charge_reset_progress(ShengChargeMonitor *m)
{
    /* Unplugging must not release a thermal hold. */
    m->anchored = m->stalled = m->low = 0;
}

/* Only gates host-side negotiation. Power contracts and the physical
 * temperature cutback remain with the DSP. Units are hundredths of a degree. */
static inline int sheng_charge_temperature_ok(ShengChargeMonitor *m, int verified,
                                              int valid, int32_t temperature)
{
    if (!valid || temperature <= 0 || temperature > 9000) return 0;
    if (m->hot) {
        if (temperature <= 4100) m->hot = 0;
    } else if (temperature >= (verified ? 4550 : 4400)) {
        m->hot = verified ? ShengGuardHotActive : ShengGuardHotEntry;
        ++m->thermal_trips;
    }
    return !m->hot;
}

/* Compare like-for-like measurements within one attachment. A missing
 * signal is -1. A gauge and an independent percentage can each show progress.
 * Never initiate a power change in response to this indication. */
static inline void sheng_charge_progress(ShengChargeMonitor *m, uint64_t now,
                                         int tracking, int verified, int32_t mah,
                                         int32_t capacity, int low_current)
{
    if (!tracking || m->hot || (mah < 0 && capacity < 0)) {
        sheng_charge_reset_progress(m);
        return;
    }
    if (!m->anchored || now < m->last_ms || now - m->last_ms > 90000 ||
        m->verified != !!verified || (m->mah < 0) != (mah < 0) ||
        (m->capacity < 0) != (capacity < 0) ||
        (mah >= 0 && (int64_t)mah - m->mah >= 15) ||
        (capacity >= 0 && (int64_t)capacity - m->capacity >= 20)) {
        m->anchored = 1;
        m->start_ms = now;
        m->mah = mah;
        m->capacity = capacity;
        m->verified = !!verified;
        m->stalled = m->low = 0;
    }
    /* A long discharge must not hide a subsequent recovery. Track the
     * lowest observed charge without restarting the no-progress timer. */
    if (mah < m->mah) m->mah = mah;
    if (capacity < m->capacity) m->capacity = capacity;
    if (low_current && !m->low) m->low_since_ms = now;
    m->low = !!low_current;
    if (!m->stalled && (now - m->start_ms >= 360000 ||
                        (m->low && now - m->low_since_ms >= 180000))) {
        m->stalled = 1;
        ++m->stalls;
    }
    m->last_ms = now;
}

static inline unsigned sheng_charge_guard(const ShengChargeMonitor *m)
{
    return m->hot ? m->hot : m->stalled ? (unsigned)ShengGuardStalled : (unsigned)ShengGuardOK;
}

/* Bounded history survives switching to a wall adapter and back. Values
 * are signed 32-bit words. INT32_MIN denotes a missing measurement. */
typedef struct {
    int32_t sequence, seconds, attachment, online, port, abi, percent, mah, net_ma;
    int32_t input_mv, input_ma, temp, suspended, pd, auth_state, verified, guard, gauges;
} ShengChargeRow;

typedef struct {
    ShengChargeRow rows[64];
    uint32_t sequence;
    uint64_t last_ms;
} ShengChargeHistory;

static inline int sheng_charge_record(ShengChargeHistory *h, ShengChargeRow *row, uint64_t now)
{
    const ShengChargeRow *prev = &h->rows[(h->sequence - 1u) % 64];
    if (h->sequence && now - h->last_ms < 15000 && prev->online == row->online &&
        prev->attachment == row->attachment && prev->port == row->port && prev->abi == row->abi &&
        prev->guard == row->guard && prev->suspended == row->suspended && prev->pd == row->pd &&
        prev->verified == row->verified && prev->gauges == row->gauges) return 0;
    h->last_ms = now;
    row->seconds = (int32_t)(now / 1000);
    row->sequence = (int32_t)(h->sequence + 1);
    h->rows[h->sequence++ % 64] = *row;
    return 1;
}
#endif
#endif
