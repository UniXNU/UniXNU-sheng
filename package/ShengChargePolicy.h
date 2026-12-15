/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Freestanding PD/PPS/MiPPS fast-charging policy, boot-contract UCSI settle gate,
 * UCSI + battery-manager source fusion, and lock-free 64-bit seqlock telemetry.
 * Pure integer C11/C++17 (-ffreestanding -nostdinc -mgeneral-regs-only safe). */
#ifndef SHENG_CHARGE_POLICY_H
#define SHENG_CHARGE_POLICY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHENG_CHARGE_DIAG_CAP 320u

/* Runtime charge-auth modes (boot-arg charge-auth=<0|1|2>, sysctl kern.unixnu_charge_auth). */
enum {
    SHENG_CHARGE_AUTH_OFF = 0,        /* fuel-gauge & adapter authentication disabled (2 A baseline) */
    SHENG_CHARGE_AUTH_AUTO = 1,       /* default: discovery backoff + non-DRP direct-VDM fallback + 1 VDM retry */
    SHENG_CHARGE_AUTH_STRICT_DRP = 2  /* require UCSI SET_UOR data-host role before VDM exchange */
};

/* Boot-time UCSI PPM_RESET settle bounds so GLINK owner 32779 does not collide
 * with ADSP battmgr (owner 32778) cold-start latching of the bootloader PD contract. */
enum {
    SHENG_CHARGE_UCSI_DEFAULT_SETTLE_MS = 1500u,
    SHENG_CHARGE_UCSI_MIN_CYCLE_SETTLE_MS = 250u,
    SHENG_CHARGE_UCSI_MAX_DELAY_SEC = 600u
};

typedef struct {
    uint32_t timer_ms;
    uint8_t release_on_cycle;
    uint8_t explicit_arg;
    uint16_t reserved;
} ShengChargeUcsiPlan;

typedef struct {
    int online;
    int usb_type;
    uint8_t ucsi_connected;
    uint8_t ucsi_pd_sink;
    uint8_t ucsi_otg_source;
    uint8_t bm_pd_type;
} ShengChargeSourceDecision;

/* 64-bit aligned telemetry snapshot (no secrets: zero challenge/digest/key bytes). */
typedef struct __attribute__((aligned(8))) {
    uint32_t mode;
    uint32_t auth_state;
    uint32_t generation;
    uint32_t gauge_verified;
    uint32_t adapter_verified;
    int32_t result;
    int32_t last_result;
    int32_t host_ready;
    uint32_t host_fallbacks;
    uint32_t discovery_waits;
    uint32_t vdm_retries;
    uint32_t total_retries;
    uint32_t reads;
    uint32_t writes;
    uint32_t errors;
    uint32_t timeouts;
    uint32_t ucsi_settle_ms;
    uint32_t ucsi_started;
    uint32_t ucsi_deferrals;
    int32_t effective_online;
    int32_t effective_type;
    uint32_t svid;
    uint32_t pdo2;
    uint32_t adapter_id;
    int32_t apdo_max_w;
    int32_t power_max_w;
    int32_t fast_mode;
    int32_t quick_type;
    int32_t pump1_ok;
    int32_t pump2_ok;
    int32_t bus_mv;
    int32_t bus_ma_total;
} ShengChargeDiagSnapshot;

typedef struct __attribute__((aligned(8))) {
    volatile uint32_t seq;
    uint32_t pad;
    ShengChargeDiagSnapshot snap;
} ShengChargeDiagSeqlock;

static inline int sheng_charge_mode_valid(int raw) {
    return raw >= SHENG_CHARGE_AUTH_OFF && raw <= SHENG_CHARGE_AUTH_STRICT_DRP;
}

static inline uint32_t sheng_charge_clamp_mode(int raw) {
    if (raw <= 0) return SHENG_CHARGE_AUTH_OFF;
    if (raw == SHENG_CHARGE_AUTH_STRICT_DRP) return SHENG_CHARGE_AUTH_STRICT_DRP;
    return SHENG_CHARGE_AUTH_AUTO;
}

static inline const char *sheng_charge_mode_name(uint32_t mode) {
    switch (mode) {
    case SHENG_CHARGE_AUTH_OFF: return "off";
    case SHENG_CHARGE_AUTH_AUTO: return "auto";
    case SHENG_CHARGE_AUTH_STRICT_DRP: return "strict";
    default: return "unknown";
    }
}

static inline const char *sheng_charge_state_name(uint32_t state) {
    static const char *const names[18] = {
        "idle", "gauge_chk", "gauge_chal", "gauge_dig", "gauge_mark",
        "adp_chk", "host_role", "vdm_wr", "vdm_st", "vdm_dig",
        "adp_id", "verified", "reverse", "comp", "pd_mark",
        "diag", "done", "failed"
    };
    return state < 18u ? names[state] : "unknown";
}

static inline void sheng_charge_ucsi_plan_init(ShengChargeUcsiPlan *plan,
                                               int has_explicit_delay,
                                               uint32_t delay_sec) {
    if (!plan) return;
    plan->reserved = 0;
    if (has_explicit_delay) {
        const uint32_t clamped = delay_sec > (uint32_t)SHENG_CHARGE_UCSI_MAX_DELAY_SEC
                                     ? (uint32_t)SHENG_CHARGE_UCSI_MAX_DELAY_SEC
                                     : delay_sec;
        plan->timer_ms = clamped * 1000u;
        plan->release_on_cycle = 0;
        plan->explicit_arg = 1;
    } else {
        plan->timer_ms = (uint32_t)SHENG_CHARGE_UCSI_DEFAULT_SETTLE_MS;
        plan->release_on_cycle = 1;
        plan->explicit_arg = 0;
    }
}

/* Returns 0 when UCSI may start immediately after the first battery-manager cycle,
 * or the remaining milliseconds to keep deferring UCSI PPM_RESET. */
static inline uint32_t sheng_charge_ucsi_remaining_ms(const ShengChargeUcsiPlan *plan,
                                                      int first_cycle_done,
                                                      uint64_t up_since_ms,
                                                      uint64_t now_ms) {
    if (!plan || plan->timer_ms == 0) return 0;
    const uint64_t elapsed = now_ms >= up_since_ms ? (now_ms - up_since_ms) : 0;
    if (elapsed >= (uint64_t)plan->timer_ms) return 0;
    if (plan->release_on_cycle && first_cycle_done) {
        if (elapsed >= (uint64_t)SHENG_CHARGE_UCSI_MIN_CYCLE_SETTLE_MS) return 0;
        return (uint32_t)((uint64_t)SHENG_CHARGE_UCSI_MIN_CYCLE_SETTLE_MS - elapsed);
    }
    return (uint32_t)((uint64_t)plan->timer_ms - elapsed);
}

/* When UCSI publishes its first GET_CONNECTOR_STATUS (!cable_known -> true) after
 * ucsi-settle / ucsi-delay, keep an already-running or completed boot-cable authentication
 * alive if UCSI confirms the connector is attached as a sink. Subsequent generation changes
 * always reconnect so PD-to-PD swaps re-authenticate. */
static inline int sheng_charge_ucsi_should_reconnect(int cable_known,
                                                     uint32_t prev_gen,
                                                     uint32_t new_gen,
                                                     uint32_t ucsi_status,
                                                     int auth_online) {
    const int connected = (int)((ucsi_status >> 19) & 1u);
    const int otg_source = (int)((ucsi_status >> 20) & 1u);
    if (!cable_known) {
        if (auth_online && connected && !otg_source) return 0;
        return 1;
    }
    return new_gen != prev_gen ? 1 : 0;
}

static inline int sheng_charge_pick_pd_type(int valid_a, int32_t a,
                                            int valid_b, int32_t b,
                                            int valid_c, int32_t c) {
    int best = 0;
    const int vals[3] = {
        (valid_a && a >= 6 && a <= 8) ? (int)a : 0,
        (valid_b && b >= 6 && b <= 8) ? (int)b : 0,
        (valid_c && c >= 6 && c <= 8) ? (int)c : 0
    };
    for (unsigned i = 0; i < 3u; ++i) {
        if (vals[i] > best) best = vals[i];
    }
    return best;
}

static inline int sheng_charge_pick_non_pd_type(int valid_a, int32_t a,
                                                int valid_b, int32_t b,
                                                int valid_c, int32_t c) {
    if (valid_a && a >= 1 && a <= 5) return (int)a;
    if (valid_b && b >= 1 && b <= 5) return (int)b;
    if (valid_c && c >= 1 && c <= 5) return (int)c;
    return 0;
}

/* Fuse UCSI connector status with ADSP battery-manager charger type so Xiaomi 6A
 * USB-A-to-C MiPPS cables (UCSI non-PD opmode + ADSP BmRealType=8 PD_PPS) and
 * transient UCSI PWR_OPMODE transitions during PPS negotiation do not suppress
 * or wipe active authentication. */
static inline void sheng_charge_resolve_source(int ucsi_valid,
                                               uint32_t ucsi_status,
                                               int usb_disconnected,
                                               int bm_online_valid,
                                               int32_t bm_online,
                                               int bm_adapter_valid,
                                               int32_t bm_adapter,
                                               int bm_usb_type_valid,
                                               int32_t bm_usb_type,
                                               int bm_real_type_valid,
                                               int32_t bm_real_type,
                                               int auth_online,
                                               ShengChargeSourceDecision *out) {
    if (!out) return;
    out->online = 0;
    out->usb_type = 0;
    out->ucsi_connected = 0;
    out->ucsi_pd_sink = 0;
    out->ucsi_otg_source = 0;

    const int bm_pd = sheng_charge_pick_pd_type(
        bm_real_type_valid, bm_real_type,
        bm_adapter_valid, bm_adapter,
        bm_usb_type_valid, bm_usb_type);
    const int bm_non_pd = sheng_charge_pick_non_pd_type(
        bm_adapter_valid, bm_adapter,
        bm_usb_type_valid, bm_usb_type,
        bm_real_type_valid, bm_real_type);
    out->bm_pd_type = (uint8_t)bm_pd;

    if (ucsi_valid) {
        const int conn = (int)((ucsi_status >> 19) & 1u);
        const int otg_src = (int)((ucsi_status >> 20) & 1u);
        const int pd_sink = (((ucsi_status >> 16) & 7u) == 3u) && !otg_src;
        out->ucsi_connected = (uint8_t)conn;
        out->ucsi_otg_source = (uint8_t)otg_src;
        out->ucsi_pd_sink = (uint8_t)pd_sink;
        if (!conn || usb_disconnected || otg_src) return;
        out->online = 1;
        if (bm_online_valid && bm_online > 0 && bm_pd >= 6) {
            out->usb_type = bm_pd;
        } else if (pd_sink) {
            out->usb_type = bm_pd >= 6 ? bm_pd : 6;
        } else if (auth_online &&
                   (!bm_online_valid ||
                    (!bm_adapter_valid && !bm_usb_type_valid && !bm_real_type_valid))) {
            out->usb_type = 6;
        } else {
            out->usb_type = bm_non_pd ? bm_non_pd : 5;
        }
        return;
    }

    if (!bm_online_valid || bm_online <= 0 || usb_disconnected) return;
    out->online = 1;
    out->usb_type = bm_pd >= 6 ? bm_pd : bm_non_pd;
}

static inline void sheng_charge_cpu_relax(void) {
#if defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
#elif defined(__x86_64__) || defined(__i386__)
    __asm__ volatile("pause" ::: "memory");
#else
    __asm__ volatile("" ::: "memory");
#endif
}

static inline void sheng_charge_seqlock_write(ShengChargeDiagSeqlock *lock,
                                              const ShengChargeDiagSnapshot *src) {
    if (!lock || !src) return;
    const uint32_t s = __atomic_load_n(&lock->seq, __ATOMIC_RELAXED);
    __atomic_store_n(&lock->seq, s + 1u, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_ACQ_REL);
    const uint64_t *in = (const uint64_t *)(const void *)src;
    volatile uint64_t * dst = (volatile uint64_t *)(volatile void *)&lock->snap;
    for (size_t i = 0; i < sizeof(ShengChargeDiagSnapshot) / sizeof(uint64_t); ++i) {
        __atomic_store_n(&dst[i], in[i], __ATOMIC_RELAXED);
    }
    __atomic_store_n(&lock->seq, s + 2u, __ATOMIC_RELEASE);
}

static inline int sheng_charge_seqlock_read(const ShengChargeDiagSeqlock *lock,
                                            ShengChargeDiagSnapshot *out) {
    if (!lock || !out) return -1;
    const volatile uint64_t *src = (const volatile uint64_t *)(const volatile void *)&lock->snap;
    uint64_t *dst = (uint64_t *)(void *)out;
    for (uint32_t spin = 0; spin < 1000000u; ++spin) {
        const uint32_t s1 = __atomic_load_n(&lock->seq, __ATOMIC_ACQUIRE);
        if (s1 & 1u) {
            sheng_charge_cpu_relax();
            continue;
        }
        for (size_t i = 0; i < sizeof(ShengChargeDiagSnapshot) / sizeof(uint64_t); ++i) {
            dst[i] = __atomic_load_n(&src[i], __ATOMIC_RELAXED);
        }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        const uint32_t s2 = __atomic_load_n(&lock->seq, __ATOMIC_RELAXED);
        if (s1 == s2) return s1 == 0u ? 0 : 1;
        sheng_charge_cpu_relax();
    }
    for (size_t i = 0; i < sizeof(ShengChargeDiagSnapshot) / sizeof(uint64_t); ++i) dst[i] = 0;
    return -1;
}

static inline size_t sheng_charge_append_str(char *buf, size_t at, size_t cap, const char *s) {
    if (!buf || cap == 0 || !s) return at;
    while (*s && at + 1u < cap) buf[at++] = *s++;
    return at;
}

static inline size_t sheng_charge_append_u32(char *buf, size_t at, size_t cap, uint32_t v) {
    char tmp[12];
    unsigned n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u);
    while (n > 0u && at + 1u < cap) buf[at++] = tmp[--n];
    return at;
}

static inline size_t sheng_charge_append_i32(char *buf, size_t at, size_t cap, int32_t v) {
    uint32_t mag;
    if (v < 0) {
        if (at + 1u < cap) buf[at++] = '-';
        mag = (uint32_t)(-(int64_t)v);
    } else {
        mag = (uint32_t)v;
    }
    return sheng_charge_append_u32(buf, at, cap, mag);
}

static inline size_t sheng_charge_append_hex(char *buf, size_t at, size_t cap, uint32_t v) {
    static const char hex[16] = {
        '0', '1', '2', '3', '4', '5', '6', '7',
        '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'
    };
    char tmp[8];
    unsigned n = 0;
    at = sheng_charge_append_str(buf, at, cap, "0x");
    do {
        tmp[n++] = hex[v & 0xfu];
        v >>= 4;
    } while (v != 0u);
    while (n > 0u && at + 1u < cap) buf[at++] = tmp[--n];
    return at;
}

/* Format bounded NUL-terminated diagnostic summary (0 secret bytes exposed).
 * Returns strlen(buf). */
static inline size_t sheng_charge_format_diag(const ShengChargeDiagSnapshot *s,
                                              char *buf,
                                              size_t cap) {
    if (!buf || cap == 0) return 0;
    if (!s) {
        buf[0] = '\0';
        return 0;
    }
    size_t at = 0;
    at = sheng_charge_append_str(buf, at, cap, "mode=");
    at = sheng_charge_append_str(buf, at, cap, sheng_charge_mode_name(s->mode));
    at = sheng_charge_append_str(buf, at, cap, "(");
    at = sheng_charge_append_u32(buf, at, cap, s->mode);
    at = sheng_charge_append_str(buf, at, cap, ") state=");
    at = sheng_charge_append_str(buf, at, cap, sheng_charge_state_name(s->auth_state));
    at = sheng_charge_append_str(buf, at, cap, " gen=");
    at = sheng_charge_append_u32(buf, at, cap, s->generation);
    at = sheng_charge_append_str(buf, at, cap, " src=");
    at = sheng_charge_append_i32(buf, at, cap, s->effective_online);
    at = sheng_charge_append_str(buf, at, cap, "/");
    at = sheng_charge_append_i32(buf, at, cap, s->effective_type);
    at = sheng_charge_append_str(buf, at, cap, " auth=");
    at = sheng_charge_append_u32(buf, at, cap, s->gauge_verified);
    at = sheng_charge_append_str(buf, at, cap, "/");
    at = sheng_charge_append_u32(buf, at, cap, s->adapter_verified);
    at = sheng_charge_append_str(buf, at, cap, " host=");
    at = sheng_charge_append_i32(buf, at, cap, s->host_ready);
    at = sheng_charge_append_str(buf, at, cap, "(fb=");
    at = sheng_charge_append_u32(buf, at, cap, s->host_fallbacks);
    at = sheng_charge_append_str(buf, at, cap, ") wait=");
    at = sheng_charge_append_u32(buf, at, cap, s->discovery_waits);
    at = sheng_charge_append_str(buf, at, cap, " vdm_retry=");
    at = sheng_charge_append_u32(buf, at, cap, s->vdm_retries);
    at = sheng_charge_append_str(buf, at, cap, " ucsi=");
    at = sheng_charge_append_u32(buf, at, cap, s->ucsi_started);
    at = sheng_charge_append_str(buf, at, cap, "/");
    at = sheng_charge_append_u32(buf, at, cap, s->ucsi_settle_ms);
    at = sheng_charge_append_str(buf, at, cap, "ms(def=");
    at = sheng_charge_append_u32(buf, at, cap, s->ucsi_deferrals);
    at = sheng_charge_append_str(buf, at, cap, ") pd=");
    at = sheng_charge_append_hex(buf, at, cap, s->svid);
    at = sheng_charge_append_str(buf, at, cap, "/");
    at = sheng_charge_append_hex(buf, at, cap, s->adapter_id);
    at = sheng_charge_append_str(buf, at, cap, "(pdo2=");
    at = sheng_charge_append_hex(buf, at, cap, s->pdo2);
    at = sheng_charge_append_str(buf, at, cap, ") w=");
    at = sheng_charge_append_i32(buf, at, cap, s->apdo_max_w);
    at = sheng_charge_append_str(buf, at, cap, "/");
    at = sheng_charge_append_i32(buf, at, cap, s->power_max_w);
    at = sheng_charge_append_str(buf, at, cap, " pump=");
    at = sheng_charge_append_i32(buf, at, cap, s->pump1_ok);
    at = sheng_charge_append_str(buf, at, cap, "/");
    at = sheng_charge_append_i32(buf, at, cap, s->pump2_ok);
    at = sheng_charge_append_str(buf, at, cap, "@");
    at = sheng_charge_append_i32(buf, at, cap, s->bus_mv);
    at = sheng_charge_append_str(buf, at, cap, "mV/");
    at = sheng_charge_append_i32(buf, at, cap, s->bus_ma_total);
    at = sheng_charge_append_str(buf, at, cap, "mA io=");
    at = sheng_charge_append_u32(buf, at, cap, s->reads);
    at = sheng_charge_append_str(buf, at, cap, "/");
    at = sheng_charge_append_u32(buf, at, cap, s->writes);
    at = sheng_charge_append_str(buf, at, cap, " err=");
    at = sheng_charge_append_u32(buf, at, cap, s->errors);
    at = sheng_charge_append_str(buf, at, cap, "/");
    at = sheng_charge_append_u32(buf, at, cap, s->timeouts);
    at = sheng_charge_append_str(buf, at, cap, "(");
    at = sheng_charge_append_i32(buf, at, cap, s->result);
    at = sheng_charge_append_str(buf, at, cap, ":");
    at = sheng_charge_append_i32(buf, at, cap, s->last_result);
    at = sheng_charge_append_str(buf, at, cap, ")");
    buf[at] = '\0';
    return at;
}

#ifdef __cplusplus
}
#endif

#endif
