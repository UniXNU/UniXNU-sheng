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

/* PMIC GLINK owner 32778 USB properties (opcodes 0x32 GET / 0x33 SET).
 * Field-safety contract on Xiaomi Pad 6S Pro (sheng, 1S2P dual-cell + dual bq2597x pumps):
 * - NEVER issue opcode 0x33 (USB_PROPERTY_SET) for USB_VOLT_MAX (2), USB_CURR_MAX (4),
 *   USB_TYPE (6), or USB_ADAP_TYPE (7):
 *     * Writing x1e's USB_ADAP_TYPE=14 on sheng corrupts ADSP state to adap=2/real=130/auth=0
 *       until reboot (valid sheng ADSP PD readback types are 6=PD, 7=PD_DRP, 8=PD_PPS).
 *     * Writing USB_ADAP_TYPE=6 + USB_VOLT_MAX=20V + 5A overrides ADSP closed-loop PD_PPS (8)
 *       regulation into fixed-HV (~17.9 V), risking rapid thermal overshoot (47.6 C cutback)
 *       and persistent VPH_PWR-retained PM8550B Type-C (page 0x2b) CC/PD detach latches.
 * - Host 0x33 writes are strictly whitelisted to USB_INPUT_CURR_LIMIT (5) on non-PD computer
 *   host ports: SDP (port 1, <= 3.0 A) and CDP (port 3, <= 1.5 A). */
enum {
    SHENG_USB_PROP_ONLINE = 0u,
    SHENG_USB_PROP_VOLT_NOW = 1u,
    SHENG_USB_PROP_VOLT_MAX = 2u,
    SHENG_USB_PROP_CURR_NOW = 3u,
    SHENG_USB_PROP_CURR_MAX = 4u,
    SHENG_USB_PROP_INPUT_CURR_LIMIT = 5u,
    SHENG_USB_PROP_TYPE = 6u,
    SHENG_USB_PROP_ADAP_TYPE = 7u
};

enum {
    SHENG_USB_SDP_MAX_UA = 3000000u,
    SHENG_USB_CDP_MAX_UA = 1500000u,
    SHENG_CHARGE_HV_ENTRY_MAX_TEMP_C_X100 = 4400,     /* 44.00 C: block new HV MiPPS auth entry */
    SHENG_CHARGE_HV_ACTIVE_CUTOUT_TEMP_C_X100 = 4550, /* 45.50 C: post-HV cutout (below 47.6 C cliff) */
    SHENG_CHARGE_HV_RESUME_TEMP_C_X100 = 4100,        /* 41.00 C: hysteresis cool-down before re-auth */
    SHENG_CHARGE_STALL_WINDOW_MS = 180000u,           /* 180 s sustained gauge/capacity-rise window */
    SHENG_CHARGE_STALL_MIN_DELTA_MAH = 15,            /* >= +15 mAh dual-gauge gain advances progress */
    SHENG_CHARGE_STALL_MIN_DELTA_CAP_X100 = 20,       /* >= +0.20% capacity gain advances progress */
    SHENG_CHARGE_STALL_LOW_CURRENT_MA = 300,          /* < +300 mA (+74 mA flat-gauge false-success) */
    SHENG_CHARGE_STALL_TAPER_PERCENT = 95             /* >= 95% SoC is normal CV taper, not a stall */
};

enum {
    SHENG_CHARGE_GUARD_OK = 0u,
    SHENG_CHARGE_GUARD_THERMAL_PRE_HV = 1u,
    SHENG_CHARGE_GUARD_THERMAL_POST_HV = 2u,
    SHENG_CHARGE_GUARD_STALLED = 3u
};

typedef struct {
    uint64_t anchor_ms;
    int32_t anchor_mah;
    int32_t anchor_cap_x100;
    int32_t latest_delta_mah;
    int32_t last_temp_c_x100;
    uint8_t anchor_valid;
    uint8_t anchor_has_mah;
    uint8_t anchor_has_cap;
    uint8_t thermal_cutout;     /* 0 none, 1 pre-HV gated (>=44.0 C), 2 post-HV cutout (>=45.5 C) */
    uint8_t stalled;            /* 1 when verified fast charge has flat gauge + low current */
    uint8_t guard_state;        /* SHENG_CHARGE_GUARD_* */
    uint16_t reserved;
    uint32_t thermal_trips;
    uint32_t stall_trips;
} ShengChargeSafetyMonitor;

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

/* 64-bit aligned telemetry snapshot (40 x 32-bit words = 160 bytes; zero secret bytes). */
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
    uint32_t guard_state;
    uint32_t thermal_trips;
    uint32_t stall_trips;
    uint32_t usb_set_blocked;
    int32_t batt_temp_c_x100;
    int32_t stall_delta_mah;
    int32_t batt_current_ma;
    uint32_t reserved_pad;
} ShengChargeDiagSnapshot;

#if defined(__cplusplus)
static_assert(sizeof(ShengChargeDiagSnapshot) == 160u, "ShengChargeDiagSnapshot must be 160 bytes");
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(ShengChargeDiagSnapshot) == 160u, "ShengChargeDiagSnapshot must be 160 bytes");
#endif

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

static inline const char *sheng_charge_guard_name(uint32_t guard_state) {
    switch (guard_state) {
    case SHENG_CHARGE_GUARD_OK: return "ok";
    case SHENG_CHARGE_GUARD_THERMAL_PRE_HV: return "therm_pre";
    case SHENG_CHARGE_GUARD_THERMAL_POST_HV: return "therm_post";
    case SHENG_CHARGE_GUARD_STALLED: return "stall";
    default: return "unknown";
    }
}

/* Valid SM8550 sheng ADSP PD readback types are 6 (PD), 7 (PD_DRP), and 8 (PD_PPS).
 * x1e's value 14 is invalid on sheng and corrupts ADSP charger state until reboot. */
static inline int sheng_charge_adsp_pd_type_valid(int32_t adap_type) {
    return adap_type >= 6 && adap_type <= 8;
}

/* Strict firewall for PMIC GLINK owner 32778 opcode 0x33 (USB_PROPERTY_SET).
 * Rejects all USB_VOLT_MAX (2), USB_CURR_MAX (4), USB_TYPE (6), and USB_ADAP_TYPE (7)
 * writes (including x1e's 14 and forced 6/20V), and rejects all 0x33 writes on PD/PPS
 * or dedicated chargers. Permits ONLY USB_INPUT_CURR_LIMIT (5) on SDP (1) or CDP (3). */
static inline int sheng_charge_usb_set_allowed(uint32_t property,
                                               int32_t port_type,
                                               uint32_t value_ua) {
    if (property != SHENG_USB_PROP_INPUT_CURR_LIMIT || value_ua == 0u) return 0;
    if (port_type == 1) return value_ua <= (uint32_t)SHENG_USB_SDP_MAX_UA ? 1 : 0;
    if (port_type == 3) return value_ua <= (uint32_t)SHENG_USB_CDP_MAX_UA ? 1 : 0;
    return 0;
}

static inline void sheng_charge_safety_init(ShengChargeSafetyMonitor *m) {
    if (!m) return;
    uint8_t *p = (uint8_t *)m;
    for (size_t i = 0; i < sizeof(*m); ++i) p[i] = 0;
}

/* Clears progress/stall tracking across unplug or mode switches while retaining
 * any active thermal cutout until a valid temperature reading drops to <= 41.00 C. */
static inline void sheng_charge_safety_reset_progress(ShengChargeSafetyMonitor *m) {
    if (!m) return;
    m->anchor_ms = 0;
    m->anchor_mah = 0;
    m->anchor_cap_x100 = 0;
    m->latest_delta_mah = 0;
    m->anchor_valid = 0;
    m->anchor_has_mah = 0;
    m->anchor_has_cap = 0;
    m->stalled = 0;
    m->guard_state = m->thermal_cutout == 2u ? (uint8_t)SHENG_CHARGE_GUARD_THERMAL_POST_HV
                   : m->thermal_cutout == 1u ? (uint8_t)SHENG_CHARGE_GUARD_THERMAL_PRE_HV
                                             : (uint8_t)SHENG_CHARGE_GUARD_OK;
}

static inline void sheng_charge_safety_check_temp(ShengChargeSafetyMonitor *m,
                                                  int adapter_verified,
                                                  int temp_valid,
                                                  int32_t temp_c_x100) {
    if (!m) return;
    if (temp_valid && temp_c_x100 >= -4000 && temp_c_x100 <= 9000) {
        m->last_temp_c_x100 = temp_c_x100;
        if (m->thermal_cutout != 0u) {
            if (temp_c_x100 <= SHENG_CHARGE_HV_RESUME_TEMP_C_X100) {
                m->thermal_cutout = 0u;
                m->anchor_valid = 0u;
            }
        } else if (adapter_verified) {
            if (temp_c_x100 >= SHENG_CHARGE_HV_ACTIVE_CUTOUT_TEMP_C_X100) {
                m->thermal_cutout = 2u;
                m->thermal_trips++;
                m->anchor_valid = 0u;
                m->stalled = 0u;
            }
        } else {
            if (temp_c_x100 >= SHENG_CHARGE_HV_ENTRY_MAX_TEMP_C_X100) {
                m->thermal_cutout = 1u;
                m->thermal_trips++;
                m->anchor_valid = 0u;
                m->stalled = 0u;
            }
        }
    }
    m->guard_state = m->thermal_cutout == 2u ? (uint8_t)SHENG_CHARGE_GUARD_THERMAL_POST_HV
                   : m->thermal_cutout == 1u ? (uint8_t)SHENG_CHARGE_GUARD_THERMAL_PRE_HV
                   : m->stalled              ? (uint8_t)SHENG_CHARGE_GUARD_STALLED
                                             : (uint8_t)SHENG_CHARGE_GUARD_OK;
}

/* Evaluates pre-/post-HV thermal cutout hysteresis and sustained gauge/capacity-rise
 * verification (guarding against false-success states where adapter_verified=1 and
 * IsCharging=Yes coexist with trickle current like +74 mA and a flat fuel gauge). */
static inline uint32_t sheng_charge_safety_evaluate(ShengChargeSafetyMonitor *m,
                                                    int external,
                                                    int charging,
                                                    int adapter_verified,
                                                    int percent,
                                                    int temp_valid,
                                                    int32_t temp_c_x100,
                                                    int mah_valid,
                                                    int32_t raw_mah,
                                                    int cap_valid,
                                                    int32_t cap_x100,
                                                    int current_valid,
                                                    int32_t current_ma,
                                                    uint64_t now_ms) {
    if (!m) return SHENG_CHARGE_GUARD_OK;
    sheng_charge_safety_check_temp(m, adapter_verified, temp_valid, temp_c_x100);
    if (!external || m->thermal_cutout != 0u || !adapter_verified ||
        percent >= SHENG_CHARGE_STALL_TAPER_PERCENT) {
        m->anchor_valid = 0u;
        m->anchor_has_mah = 0u;
        m->anchor_has_cap = 0u;
        m->latest_delta_mah = 0;
        m->stalled = 0u;
        m->guard_state = m->thermal_cutout == 2u ? (uint8_t)SHENG_CHARGE_GUARD_THERMAL_POST_HV
                       : m->thermal_cutout == 1u ? (uint8_t)SHENG_CHARGE_GUARD_THERMAL_PRE_HV
                                                 : (uint8_t)SHENG_CHARGE_GUARD_OK;
        return m->guard_state;
    }

    if (!m->anchor_valid) {
        m->anchor_valid = 1u;
        m->anchor_ms = now_ms;
        m->anchor_has_mah = (uint8_t)(mah_valid != 0);
        m->anchor_mah = mah_valid ? raw_mah : 0;
        m->anchor_has_cap = (uint8_t)(cap_valid != 0);
        m->anchor_cap_x100 = cap_valid ? cap_x100 : 0;
        m->latest_delta_mah = 0;
    } else {
        if (mah_valid && !m->anchor_has_mah) {
            m->anchor_has_mah = 1u;
            m->anchor_mah = raw_mah;
        }
        if (cap_valid && !m->anchor_has_cap) {
            m->anchor_has_cap = 1u;
            m->anchor_cap_x100 = cap_x100;
        }
        const int32_t d_mah = (mah_valid && m->anchor_has_mah) ? (raw_mah - m->anchor_mah) : 0;
        const int32_t d_cap = (cap_valid && m->anchor_has_cap) ? (cap_x100 - m->anchor_cap_x100) : 0;
        m->latest_delta_mah = d_mah;

        if (d_mah >= SHENG_CHARGE_STALL_MIN_DELTA_MAH ||
            d_cap >= SHENG_CHARGE_STALL_MIN_DELTA_CAP_X100) {
            m->anchor_ms = now_ms;
            if (mah_valid) {
                m->anchor_has_mah = 1u;
                m->anchor_mah = raw_mah;
            }
            if (cap_valid) {
                m->anchor_has_cap = 1u;
                m->anchor_cap_x100 = cap_x100;
            }
            m->stalled = 0u;
        } else {
            const uint64_t elapsed = now_ms >= m->anchor_ms ? (now_ms - m->anchor_ms) : 0u;
            const int low_current = !charging ||
                                    (current_valid && current_ma < SHENG_CHARGE_STALL_LOW_CURRENT_MA);
            const int frozen_gauge = (m->anchor_has_mah || m->anchor_has_cap) &&
                                     elapsed >= (uint64_t)SHENG_CHARGE_STALL_WINDOW_MS * 2u;
            if ((low_current && elapsed >= (uint64_t)SHENG_CHARGE_STALL_WINDOW_MS) || frozen_gauge) {
                if (!m->stalled) {
                    m->stalled = 1u;
                    m->stall_trips++;
                }
            }
        }
    }
    m->guard_state = m->stalled ? (uint8_t)SHENG_CHARGE_GUARD_STALLED
                                : (uint8_t)SHENG_CHARGE_GUARD_OK;
    return m->guard_state;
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
    at = sheng_charge_append_str(buf, at, cap, "mA guard=");
    at = sheng_charge_append_str(buf, at, cap, sheng_charge_guard_name(s->guard_state));
    at = sheng_charge_append_str(buf, at, cap, "(t=");
    at = sheng_charge_append_i32(buf, at, cap, s->batt_temp_c_x100);
    at = sheng_charge_append_str(buf, at, cap, ",dmah=");
    at = sheng_charge_append_i32(buf, at, cap, s->stall_delta_mah);
    at = sheng_charge_append_str(buf, at, cap, ",cur=");
    at = sheng_charge_append_i32(buf, at, cap, s->batt_current_ma);
    at = sheng_charge_append_str(buf, at, cap, ",th=");
    at = sheng_charge_append_u32(buf, at, cap, s->thermal_trips);
    at = sheng_charge_append_str(buf, at, cap, ",st=");
    at = sheng_charge_append_u32(buf, at, cap, s->stall_trips);
    at = sheng_charge_append_str(buf, at, cap, ",u33=");
    at = sheng_charge_append_u32(buf, at, cap, s->usb_set_blocked);
    at = sheng_charge_append_str(buf, at, cap, ") io=");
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
