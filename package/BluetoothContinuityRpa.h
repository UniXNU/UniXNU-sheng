/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Freestanding board-level policy, seqlock telemetry snapshot, and bounded ASCII
 * diagnostic formatter for BLE Continuity multi-slot extended advertising and
 * software RPA ah(IRK, prand) synthesis on Xiaomi Pad 6S Pro (sheng).
 *
 * Pure integer C11/C++17 (-ffreestanding -mgeneral-regs-only safe):
 * zero floating-point, zero libc snprintf dependency, zero key/MAC exposure. */
#ifndef SHENG_BLUETOOTH_CONTINUITY_RPA_H
#define SHENG_BLUETOOTH_CONTINUITY_RPA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "qbt_rpa.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SHENG_BT_ADV_DIAG_MAX 256u

static inline bool sheng_bt_valid_rpa_mode(int mode) {
    return mode >= (int)QBT_RPA_OFF && mode <= (int)QBT_RPA_SEEDED;
}

static inline unsigned sheng_bt_clamp_boot_rpa_mode(unsigned raw_arg, bool present) {
    if (!present) return (unsigned)QBT_RPA_AUTO;
    if (raw_arg > (unsigned)QBT_RPA_SEEDED) return (unsigned)QBT_RPA_AUTO;
    return raw_arg;
}

static inline const char *sheng_bt_rpa_mode_name(uint32_t mode) {
    switch (mode) {
    case QBT_RPA_OFF:    return "off";
    case QBT_RPA_AUTO:   return "auto";
    case QBT_RPA_SEEDED: return "seeded";
    default:             return "unknown";
    }
}

static inline const char *sheng_bt_irk_source_name(uint32_t src) {
    switch (src) {
    case QBT_IRK_NONE:        return "none";
    case QBT_IRK_LEARNED_HCI: return "learned";
    case QBT_IRK_EXPLICIT:    return "explicit";
    case QBT_IRK_SEEDED:      return "seeded";
    default:                  return "unknown";
    }
}

/* Single-writer (qbt worker executor), multi-reader (sysctl / BootLog) seqlock. */
struct sheng_bt_adv_seqlock {
    uint32_t seq;
    uint32_t pad;
    struct qbt_adv_stats snap;
};

static inline void sheng_bt_adv_seqlock_init(struct sheng_bt_adv_seqlock *s) {
    if (!s) return;
    uint8_t *p = (uint8_t *)s;
    for (size_t i = 0; i < sizeof(*s); ++i) p[i] = 0u;
    s->snap.rpa_mode = QBT_RPA_AUTO;
}

static inline void sheng_bt_cpu_relax(void) {
#if defined(__aarch64__) || defined(__arm64__)
    __asm__ volatile("yield" ::: "memory");
#elif defined(__x86_64__) || defined(__i386__)
    __asm__ volatile("pause" ::: "memory");
#else
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
#endif
}

static inline void sheng_bt_adv_seqlock_write(struct sheng_bt_adv_seqlock *s,
                                              const struct qbt_adv_stats *in) {
    if (!s || !in) return;
    uint32_t seq = __atomic_load_n(&s->seq, __ATOMIC_RELAXED);
    __atomic_store_n(&s->seq, seq + 1u, __ATOMIC_RELAXED);
    /* Prevent any snap store below from being hoisted before seq becomes odd. */
    __atomic_thread_fence(__ATOMIC_ACQ_REL);
    const uint64_t *src64 = (const uint64_t *)(const void *)in;
    volatile uint64_t *dst64 = (volatile uint64_t *)(volatile void *)&s->snap;
    for (size_t i = 0; i < sizeof(s->snap) / sizeof(uint64_t); ++i) {
        dst64[i] = src64[i];
    }
    const uint8_t *src = (const uint8_t *)in;
    volatile uint8_t *dst = (volatile uint8_t *)&s->snap;
    for (size_t i = (sizeof(s->snap) / sizeof(uint64_t)) * sizeof(uint64_t);
         i < sizeof(s->snap); ++i) {
        dst[i] = src[i];
    }
    /* Release-store publishes all snap words before seq becomes even again. */
    __atomic_store_n(&s->seq, seq + 2u, __ATOMIC_RELEASE);
}

static inline void sheng_bt_adv_seqlock_read(const struct sheng_bt_adv_seqlock *s,
                                             struct qbt_adv_stats *out) {
    if (!out) return;
    uint8_t *dst = (uint8_t *)out;
    if (!s) {
        for (size_t i = 0; i < sizeof(*out); ++i) dst[i] = 0u;
        return;
    }

    uint64_t *dst64 = (uint64_t *)(void *)out;
    const volatile uint64_t *src64 = (const volatile uint64_t *)(const volatile void *)&s->snap;
    const volatile uint8_t *src = (const volatile uint8_t *)&s->snap;

    for (unsigned tries = 0u; tries < 1000000u; ++tries) {
        uint32_t s1 = __atomic_load_n(&s->seq, __ATOMIC_ACQUIRE);
        if ((s1 & 1u) != 0u) {
            sheng_bt_cpu_relax();
            continue;
        }
        for (size_t i = 0; i < sizeof(s->snap) / sizeof(uint64_t); ++i) {
            dst64[i] = src64[i];
        }
        for (size_t i = (sizeof(s->snap) / sizeof(uint64_t)) * sizeof(uint64_t);
             i < sizeof(s->snap); ++i) {
            dst[i] = src[i];
        }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s2 = __atomic_load_n(&s->seq, __ATOMIC_RELAXED);
        if (s1 == s2) return;
        sheng_bt_cpu_relax();
    }
    for (size_t i = 0; i < sizeof(s->snap); ++i) {
        dst[i] = src[i];
    }
}

static inline size_t sheng_bt_append_str(char *buf, size_t pos, size_t cap, const char *s) {
    if (!buf || cap == 0u || !s) return pos;
    while (*s && pos + 1u < cap) {
        buf[pos++] = *s++;
    }
    buf[pos] = '\0';
    return pos;
}

static inline size_t sheng_bt_append_u64(char *buf, size_t pos, size_t cap, uint64_t v) {
    if (!buf || cap == 0u) return pos;
    char tmp[21];
    unsigned n = 0u;
    do {
        tmp[n++] = (char)('0' + (unsigned)(v % 10ULL));
        v /= 10ULL;
    } while (v != 0ULL && n < sizeof(tmp));
    while (n > 0u && pos + 1u < cap) {
        buf[pos++] = tmp[--n];
    }
    buf[pos] = '\0';
    return pos;
}

static inline size_t sheng_bt_append_hex32(char *buf, size_t pos, size_t cap, uint32_t v) {
    static const char kHex[16] = {
        '0','1','2','3','4','5','6','7','8','9','a','b','c','d','e','f'
    };
    pos = sheng_bt_append_str(buf, pos, cap, "0x");
    char tmp[8];
    unsigned n = 0u;
    do {
        tmp[n++] = kHex[v & 0xfu];
        v >>= 4;
    } while (v != 0u && n < sizeof(tmp));
    while (n > 0u && pos + 1u < cap) {
        buf[pos++] = tmp[--n];
    }
    if (buf && cap > 0u) buf[pos] = '\0';
    return pos;
}

/* Format bounded, privacy-safe summary string (never outputs IRK or MAC bytes).
 * Returns strlen(out) (excluding NUL terminator). */
static inline size_t sheng_bt_adv_format_diag(char *out,
                                              size_t cap,
                                              const struct qbt_adv_stats *a) {
    if (!out || cap == 0u) return 0u;
    out[0] = '\0';
    if (!a) return 0u;

    size_t p = 0u;
    p = sheng_bt_append_str(out, p, cap, "mode=");
    p = sheng_bt_append_str(out, p, cap, sheng_bt_rpa_mode_name(a->rpa_mode));
    p = sheng_bt_append_str(out, p, cap, " irk=");
    p = sheng_bt_append_str(out, p, cap, sheng_bt_irk_source_name(a->irk_source));
    p = sheng_bt_append_str(out, p, cap, "(");
    p = sheng_bt_append_u64(out, p, cap, a->irk_learned);
    p = sheng_bt_append_str(out, p, cap, ") res=");
    p = sheng_bt_append_u64(out, p, cap, a->addr_resolution_enabled);

    p = sheng_bt_append_str(out, p, cap, " sets=");
    p = sheng_bt_append_u64(out, p, cap, a->active_sets);
    p = sheng_bt_append_str(out, p, cap, "/");
    p = sheng_bt_append_u64(out, p, cap, a->configured_sets);
    p = sheng_bt_append_str(out, p, cap, "(nc=");
    p = sheng_bt_append_u64(out, p, cap, a->nonconn_active_sets);
    p = sheng_bt_append_str(out, p, cap, ",rpa=");
    p = sheng_bt_append_u64(out, p, cap, a->rpa_active_sets);
    p = sheng_bt_append_str(out, p, cap, ") mask=");
    p = sheng_bt_append_hex32(out, p, cap, a->configured_mask);
    p = sheng_bt_append_str(out, p, cap, "/");
    p = sheng_bt_append_hex32(out, p, cap, a->active_mask);
    p = sheng_bt_append_str(out, p, cap, "/");
    p = sheng_bt_append_hex32(out, p, cap, a->rpa_mask);
    p = sheng_bt_append_str(out, p, cap, "/");
    p = sheng_bt_append_hex32(out, p, cap, a->continuity_mask);

    p = sheng_bt_append_str(out, p, cap, " addr=");
    p = sheng_bt_append_u64(out, p, cap, a->rpa_upgraded);
    p = sheng_bt_append_str(out, p, cap, "/");
    p = sheng_bt_append_u64(out, p, cap, a->rpa_native);
    p = sheng_bt_append_str(out, p, cap, "/");
    p = sheng_bt_append_u64(out, p, cap, a->nrpa_passthrough);
    p = sheng_bt_append_str(out, p, cap, "/");
    p = sheng_bt_append_u64(out, p, cap, a->static_random);

    p = sheng_bt_append_str(out, p, cap, " rl=");
    p = sheng_bt_append_u64(out, p, cap, a->resolving_adds);
    p = sheng_bt_append_str(out, p, cap, "/");
    p = sheng_bt_append_u64(out, p, cap, a->resolving_removes);
    p = sheng_bt_append_str(out, p, cap, "/");
    p = sheng_bt_append_u64(out, p, cap, a->resolving_clears);

    p = sheng_bt_append_str(out, p, cap, " cont=");
    p = sheng_bt_append_u64(out, p, cap, a->continuity_payloads);
    p = sheng_bt_append_str(out, p, cap, "/");
    p = sheng_bt_append_u64(out, p, cap, a->ext_data_sent);

    p = sheng_bt_append_str(out, p, cap, " reply=");
    p = sheng_bt_append_u64(out, p, cap, a->adv_cmd_replies);
    p = sheng_bt_append_str(out, p, cap, " err=");
    p = sheng_bt_append_u64(out, p, cap, a->adv_cmd_errors);
    p = sheng_bt_append_str(out, p, cap, "(");
    p = sheng_bt_append_hex32(out, p, cap, a->last_error_opcode);
    p = sheng_bt_append_str(out, p, cap, ":");
    p = sheng_bt_append_hex32(out, p, cap, a->last_error_status);
    p = sheng_bt_append_str(out, p, cap, ")");
    return p;
}

#ifdef __cplusplus
}
#endif

#endif /* SHENG_BLUETOOTH_CONTINUITY_RPA_H */
