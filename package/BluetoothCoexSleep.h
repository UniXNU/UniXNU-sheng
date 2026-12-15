/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Clean-room 2.4 GHz Wi-Fi / AWDL channel-6 coexistence policy and platform sleep/wake recovery state machine for sheng's WCN7850
 * UART14 Bluetooth integration (BluetoothProbe.cpp). Freestanding C11/C++17 header: zero floating-point, zero dynamic allocation and zero
 * standard-library header dependencies beyond <stddef.h> and <stdint.h> (-ffreestanding -mgeneral-regs-only safe). */
#ifndef SHENG_BLUETOOTH_COEX_SLEEP_H
#define SHENG_BLUETOOTH_COEX_SLEEP_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SHENG_BT_COEX_AUTO (-1)
#define SHENG_BT_COEX_OFF 0
#define SHENG_BT_COEX_ON 1

#define SHENG_BT_COEX_HOLD_NS 3000000000ULL         /* 3.0 s release hysteresis prevents AWDL ch-6 hop thrashing */
#define SHENG_BT_WAKE_CLOSE_GRACE_NS 2000000000ULL  /* 2.0 s post-wake teardown grace while bluetoothd thaws */
#define SHENG_BT_WIFI_STA_AUTH_MIN 4u               /* NW_STA_AUTH (4) .. NW_STA_UP (6) in nw_abi.h */
#define SHENG_BT_DIAG_TEXT 256u

typedef struct {
    int32_t mode;                   /* SHENG_BT_COEX_AUTO (-1), OFF (0), ON (1) */
    uint32_t active;                /* effective coexistence state pushed to qbt_set_wifi_coex */
    uint32_t awdl_active;           /* last observed AWDL 2.4 GHz social channel-6 state */
    uint32_t wifi_2g_active;        /* last observed associated 2.4 GHz infrastructure Wi-Fi state */
    uint32_t wifi_freq_mhz;         /* last sampled station frequency (MHz, 0 when unassociated) */
    uint64_t hold_ns;
    uint64_t hold_until_ns;         /* release deadline while holding active after burst clears */
    uint64_t activations;
    uint64_t deactivations;
    uint64_t awdl_triggers;
    uint64_t wifi_2g_triggers;
} ShengBtCoexPolicy;

typedef struct {
    uint32_t asleep;
    uint64_t sleeps;
    uint64_t wakes;
    uint64_t quiesced;
    uint64_t quiesce_busy;
    uint64_t wake_resumes;
    uint64_t close_grace_extensions;
} ShengBtSleepPolicy;

typedef struct {
    int32_t mode;
    uint32_t active;
    uint32_t awdl_active;
    uint32_t wifi_2g_active;
    uint32_t wifi_freq_mhz;
    uint64_t activations;
    uint64_t deactivations;
    uint64_t coex_clamps;
    uint64_t coex_restores;
    uint32_t asleep;
    uint64_t sleeps;
    uint64_t wakes;
    uint64_t quiesced;
    uint64_t quiesce_busy;
    uint64_t wake_resumes;
    uint64_t close_grace_extensions;
} ShengBtCoexSleepSnapshot;

static inline int sheng_bt_valid_coex_mode(int mode)
{
    return mode >= SHENG_BT_COEX_AUTO && mode <= SHENG_BT_COEX_ON;
}

static inline int sheng_bt_is_wifi_2g_mhz(uint32_t freq_mhz)
{
    return freq_mhz >= 2412u && freq_mhz <= 2484u;
}

static inline void sheng_bt_coex_init(ShengBtCoexPolicy *p, int mode, uint64_t hold_ns)
{
    if (!p) return;
    *p = (ShengBtCoexPolicy){0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    p->mode = sheng_bt_valid_coex_mode(mode) ? mode : SHENG_BT_COEX_AUTO;
    p->hold_ns = hold_ns;
}

static inline int sheng_bt_coex_set_mode(ShengBtCoexPolicy *p, int mode)
{
    if (!p || !sheng_bt_valid_coex_mode(mode)) return -1;
    p->mode = mode;
    if (mode != SHENG_BT_COEX_AUTO) p->hold_until_ns = 0;
    return 0;
}

static inline int sheng_bt_coex_evaluate(ShengBtCoexPolicy *p, int awdl_ch6, uint32_t wifi_sta_state,
                                         uint32_t wifi_freq_mhz, uint64_t now_ns, int *out_changed)
{
    if (out_changed) *out_changed = 0;
    if (!p) return 0;

    const uint32_t awdl = awdl_ch6 ? 1u : 0u;
    const uint32_t associated = wifi_sta_state >= SHENG_BT_WIFI_STA_AUTH_MIN;
    const uint32_t freq = associated ? wifi_freq_mhz : 0u;
    const uint32_t wifi2g = (associated && sheng_bt_is_wifi_2g_mhz(freq)) ? 1u : 0u;

    p->awdl_active = awdl;
    p->wifi_2g_active = wifi2g;
    p->wifi_freq_mhz = freq;

    uint32_t want = 0u;
    if (p->mode == SHENG_BT_COEX_OFF) {
        want = 0u;
        p->hold_until_ns = 0u;
    } else if (p->mode == SHENG_BT_COEX_ON) {
        want = 1u;
        p->hold_until_ns = 0u;
    } else {
        if (awdl || wifi2g) {
            want = 1u;
            p->hold_until_ns = (UINT64_MAX - now_ns > p->hold_ns) ? (now_ns + p->hold_ns) : UINT64_MAX;
        } else if (p->active && p->hold_until_ns > now_ns) {
            want = 1u;
        } else {
            want = 0u;
            p->hold_until_ns = 0u;
        }
    }

    if (want != p->active) {
        p->active = want;
        if (want) {
            ++p->activations;
            if (awdl) ++p->awdl_triggers;
            if (wifi2g) ++p->wifi_2g_triggers;
        } else {
            ++p->deactivations;
        }
        if (out_changed) *out_changed = 1;
    }
    return (int)p->active;
}

static inline uint64_t sheng_bt_coex_next_deadline(const ShengBtCoexPolicy *p)
{
    if (!p) return UINT64_MAX;
    if (p->mode == SHENG_BT_COEX_AUTO && p->active && !p->awdl_active && !p->wifi_2g_active && p->hold_until_ns != 0u) {
        return p->hold_until_ns;
    }
    return UINT64_MAX;
}

static inline void sheng_bt_sleep_init(ShengBtSleepPolicy *s)
{
    if (!s) return;
    *s = (ShengBtSleepPolicy){0, 0, 0, 0, 0, 0, 0};
}

/* Returns 1 if the worker should actively call clockVote(false) to quiesce UART14 DMA before platform sleep. */
static inline int sheng_bt_sleep_enter_worker(ShengBtSleepPolicy *s, int powered, int initializing, int already_gated)
{
    if (!s) return 0;
    if (!s->asleep) {
        s->asleep = 1u;
        ++s->sleeps;
    }
    if (!powered || initializing) return 0;
    if (already_gated) {
        ++s->quiesced;
        return 0;
    }
    return 1;
}

static inline void sheng_bt_sleep_record_quiesce(ShengBtSleepPolicy *s, int rc)
{
    if (!s) return;
    if (rc == 0) ++s->quiesced;
    else ++s->quiesce_busy;
}

/* Returns 1 if the worker should proactively resume the UART14 clock and synthesize a missed GPIO 79 RX-wake check on wake. */
static inline int sheng_bt_sleep_exit_worker(ShengBtSleepPolicy *s, int powered, int gated, uint64_t now_ns,
                                             uint64_t *io_close_at, uint64_t *out_health_ns)
{
    if (!s) return 0;
    if (s->asleep) {
        s->asleep = 0u;
        ++s->wakes;
    }
    if (out_health_ns) {
        *out_health_ns = (UINT64_MAX - now_ns > 1000000000ULL) ? (now_ns + 1000000000ULL) : UINT64_MAX;
    }
    if (io_close_at && *io_close_at != 0u) {
        const uint64_t grace = (UINT64_MAX - now_ns > SHENG_BT_WAKE_CLOSE_GRACE_NS)
                             ? (now_ns + SHENG_BT_WAKE_CLOSE_GRACE_NS) : UINT64_MAX;
        if (*io_close_at < grace) {
            *io_close_at = grace;
            ++s->close_grace_extensions;
        }
    }
    if (powered && gated) {
        ++s->wake_resumes;
        return 1;
    }
    return 0;
}

static inline void sheng_bt_diag_puts(char *out, size_t limit, size_t *at, const char *s)
{
    while (*s && *at < limit) out[(*at)++] = *s++;
}

static inline void sheng_bt_diag_putu64(char *out, size_t limit, size_t *at, uint64_t v)
{
    char digits[24];
    unsigned n = 0;
    do {
        digits[n++] = (char)('0' + (unsigned)(v % 10ULL));
        v /= 10ULL;
    } while (v != 0ULL);
    while (n > 0u && *at < limit) out[(*at)++] = digits[--n];
}

static inline size_t sheng_bt_coex_sleep_diag_text(const ShengBtCoexSleepSnapshot *snap, char *out, size_t capacity)
{
    if (!out || capacity == 0u || !snap) return 0u;
    const size_t limit = capacity - 1u;
    size_t at = 0u;
    const char *mode_str = snap->mode == SHENG_BT_COEX_OFF ? "off" : snap->mode == SHENG_BT_COEX_ON ? "on" : "auto";
    sheng_bt_diag_puts(out, limit, &at, "coex=");
    sheng_bt_diag_putu64(out, limit, &at, snap->active);
    sheng_bt_diag_puts(out, limit, &at, " mode=");
    sheng_bt_diag_puts(out, limit, &at, mode_str);
    sheng_bt_diag_puts(out, limit, &at, " awdl=");
    sheng_bt_diag_putu64(out, limit, &at, snap->awdl_active);
    sheng_bt_diag_puts(out, limit, &at, " wifi2g=");
    sheng_bt_diag_putu64(out, limit, &at, snap->wifi_2g_active);
    sheng_bt_diag_puts(out, limit, &at, " freq=");
    sheng_bt_diag_putu64(out, limit, &at, snap->wifi_freq_mhz);
    sheng_bt_diag_puts(out, limit, &at, " on=");
    sheng_bt_diag_putu64(out, limit, &at, snap->activations);
    sheng_bt_diag_puts(out, limit, &at, " off=");
    sheng_bt_diag_putu64(out, limit, &at, snap->deactivations);
    sheng_bt_diag_puts(out, limit, &at, " clamps=");
    sheng_bt_diag_putu64(out, limit, &at, snap->coex_clamps);
    sheng_bt_diag_puts(out, limit, &at, " restores=");
    sheng_bt_diag_putu64(out, limit, &at, snap->coex_restores);
    sheng_bt_diag_puts(out, limit, &at, " asleep=");
    sheng_bt_diag_putu64(out, limit, &at, snap->asleep);
    sheng_bt_diag_puts(out, limit, &at, " sleeps=");
    sheng_bt_diag_putu64(out, limit, &at, snap->sleeps);
    sheng_bt_diag_puts(out, limit, &at, " wakes=");
    sheng_bt_diag_putu64(out, limit, &at, snap->wakes);
    sheng_bt_diag_puts(out, limit, &at, " quiesced=");
    sheng_bt_diag_putu64(out, limit, &at, snap->quiesced);
    sheng_bt_diag_puts(out, limit, &at, " busy=");
    sheng_bt_diag_putu64(out, limit, &at, snap->quiesce_busy);
    sheng_bt_diag_puts(out, limit, &at, " resumes=");
    sheng_bt_diag_putu64(out, limit, &at, snap->wake_resumes);
    sheng_bt_diag_puts(out, limit, &at, " grace=");
    sheng_bt_diag_putu64(out, limit, &at, snap->close_grace_extensions);
    out[at] = '\0';
    return at;
}

#ifdef __cplusplus
}
#endif
#endif
