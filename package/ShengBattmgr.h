/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The battery manager the audio DSP runs (PMIC GLINK, channel "PMIC_RTR_ADSP_APPS"): messages start with a 12-byte header (owner, type,
 * opcode); a property read is a request {battery 0, property, 0} answered by {property, value, result}; the DSP also sends notifications
 * when something changed. This is the message codec, the refresh cycle (one request in flight, the next one only when it is answered
 * or the owner's timer gives up on it) and the mapping to what iOS reads from a power source. No I/O, no waits: the owner sends the
 * bytes and feeds back what arrives. Charging itself stays with the DSP firmware; settings written here are keyboard attachment and the USB input current
 * limit on a computer's port, which the firmware keeps low until the host side asks for more (as a USB device stack does once the
 * port configured it). */
#ifndef SHENG_BATTMGR_H
#define SHENG_BATTMGR_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SHENG_BATTMGR_OWNER 32778u  /* the battery manager; 32779 is the USB-C port manager on the same channel */
#define SHENG_BATTMGR_TYPE_REQUEST 1u
#define SHENG_BATTMGR_TYPE_NOTIFY 2u
#define SHENG_BATTMGR_OP_REQUEST_NOTIFICATION 0x04u
#define SHENG_BATTMGR_OP_NOTIFICATION 0x07u
#define SHENG_BATTMGR_OP_BATTERY_GET 0x30u
#define SHENG_BATTMGR_OP_BATTERY_SET 0x31u
#define SHENG_BATTMGR_OP_USB_GET 0x32u
#define SHENG_BATTMGR_OP_USB_SET 0x33u
#define SHENG_BATTMGR_OP_BOARD_GET 0x50u  /* the board's own properties, same request and answer shape: fuel gauges, charger state */
#define SHENG_BATTMGR_OP_BOARD_SET 0x51u
#define SHENG_BATTMGR_PROP_THERMAL_LEVEL 10u
#define SHENG_BATTMGR_PROP_THERMAL_LEVEL_MAX 11u
#define SHENG_BATTMGR_PROP_CHARGE_CURRENT 12u
#define SHENG_BATTMGR_FCC_MIN_UA 300000u
#define SHENG_BATTMGR_FCC_DEFAULT_UA 22000000u
#define SHENG_BATTMGR_THERMAL_MAX_DEFAULT 15u
#define SHENG_BATTMGR_INPUT_SUSPEND 0x2au
#define SHENG_BATTMGR_SMART_CHG 0x70u
#define SHENG_SMART_CHG_NAV_ENABLE 0x03u
#define SHENG_SMART_CHG_NAV_DISABLE 0x02u
#define SHENG_SMART_CHG_GLOBAL_ENABLE 0x11u
#define SHENG_SMART_CHG_GLOBAL_DISABLE 0x10u
#define SHENG_BATTMGR_KEYBOARD_PLUGIN 0xe4u
#define SHENG_BATTMGR_REQUEST_BYTES 24u
#define SHENG_BATTMGR_ENABLE_BYTES 28u
#define SHENG_BATTMGR_CHARGE_LIMIT_MIN 60u
#define SHENG_BATTMGR_CHARGE_LIMIT_MAX 95u
#define SHENG_BATTMGR_CHARGE_LIMIT_HYST 2u
#define SHENG_BATTMGR_SUSPEND_MAX_TRIES 3u
#define SHENG_BATTMGR_CLEAR_BACKOFF_CYCLES 3u
#define SHENG_BATTMGR_CLEAR_BACKOFF_MAX_CYCLES 24u
#define SHENG_AC_DEBOUNCE_STEP_MS 500u
#define SHENG_AC_DEBOUNCE_MIN_STEP_MS 450u
#define SHENG_AC_DEBOUNCE_CONFIRMS 2u

/* The fields one refresh reads, in order (at most 64: valid has a bit per field). */
enum {
    BmStatus, BmPresent, BmCapacity, BmVoltage, BmCurrent, BmTemperature, BmCharge, BmUsbOnline, BmUsbType, BmUsbVoltage,
    BmUsbCurrent, BmTimeToEmpty, BmTimeToFull, BmGauge1Remaining, BmGauge1Full, BmGauge2Remaining, BmGauge2Full, BmFull, BmDesign,
    BmCycles,
    /* the charger's state: port type as charger detection saw it, input current limit and the most the port offers (uA), charge type,
     * thermal level, the charge current the charger runs, the board's view of the adapter (type, watts, PD authenticated), battery
     * authentication of both cells, input suspended, battery health and state of health */
    BmUsbAdapter, BmUsbLimit, BmUsbMax, BmChargeType, BmThermalLevel, BmChargeCurrent, BmRealType, BmPowerMax, BmPdVerified,
    BmAuthentic, BmSlaveAuthentic, BmInputSuspend, BmSmartChg, BmHealth, BmSoh, BmThermalLevelMax, BmFields
};

typedef struct {
    int32_t value[BmFields];
    uint64_t valid;               /* bit per field in the latest refresh */
    uint64_t charge_known;        /* last successful status/USB-online readings survive transient errors */
    uint8_t cursor, in_flight, enabled, slow_due;
    uint32_t cycles_done, responses, notifications, errors, timeouts, ignored;
    uint32_t refresh_wanted;      /* a notification asked for a new cycle while one ran */
    int last_timeout;             /* the field the last timeout skipped, -1 none */
    /* the input current limit on a computer's port: what a standard port (SDP) gets, 0 to leave the firmware's; the port type the
     * tries count for; the value due to be sent, the one in flight, tries for this port type, sets the firmware took, the last result
     * (the firmware's, or -60 timed out) */
    uint32_t sdp_limit_ua;
    int32_t limit_port;
    uint32_t limit_due, limit_in_flight, limit_tries, limit_sets;
    int32_t limit_result;
    int8_t keyboard_wanted, keyboard_acked, keyboard_in_flight; /* -1 unknown/none, 0 detached, 1 attached */
    uint8_t keyboard_tries;
    uint32_t keyboard_sets;
    int32_t keyboard_result;
    /* Opt-in hardware bypass charge limit (0 disabled/default, 60..95 %) via OP_BOARD_SET 0x70 (XM_PROP_SMART_CHG). */
    uint8_t charge_limit_pct;
    uint8_t charge_suspended_by_us;   /* 1 when smart_chg is active and read-back != 0 */
    uint8_t charge_limit_faulted;
    uint8_t smart_chg_mode;           /* 0 none, 1 nav (0x03/0x02), 2 global (0x11/0x10) */
    uint8_t smart_chg_applied_pct;
    uint8_t smart_chg_clear_stage;    /* 0 none, 1 sent mode-disable (0x02/0x10), 2 sent 0x00 */
    uint8_t smart_chg_clear_unconfirmed; /* 1 when clear failed/timed out and hardware 0x70 is not yet confirmed 0 */
    uint8_t smart_chg_may_be_active;     /* 1 once any 0x70 enable ACKed/timed-out until fresh read-back confirms 0 */
    uint8_t smart_chg_hw_unknown;        /* 1 after GLINK channel reset until BmSmartChg read-back reconciles */
    uint8_t smart_chg_clear_backoff;     /* refresh cycles remaining before next bounded clear retry */
    uint8_t smart_chg_clear_rounds;      /* number of failed clear rounds attempted (capped at 255) */
    uint8_t smart_chg_clear_alt;         /* independent 0/1 toggle for alternating stage 2 (0x00) / stage 1 */
    uint32_t smart_chg_write_gen;        /* bumped on each 0x70 write; read-back confirms clear only when read_gen == write_gen */
    uint32_t smart_chg_read_gen;         /* write_gen observed when BmSmartChg was last freshly read */
    int8_t suspend_wanted, suspend_acked, suspend_in_flight; /* -1 none/unknown, 0 disable, 1 enable */
    uint8_t suspend_tries, suspend_verify_pending;
    uint32_t suspend_in_flight_val;
    uint32_t suspend_sets;
    int32_t suspend_result;
    /* Charging thermal throttling writes via OP_BATTERY_SET (0x31):
     *   prop 10 (BATT_CHG_CTRL_LIM): 0..max_level (-1 unmanaged)
     *   prop 12 (BATT_CONSTANT_CURRENT): 300000..22000000 uA (0 unmanaged). */
    int8_t thermal_wanted, thermal_acked, thermal_in_flight;
    uint8_t thermal_tries;
    uint32_t thermal_sets;
    int32_t thermal_result;
    uint32_t fcc_wanted, fcc_acked, fcc_in_flight;
    uint8_t fcc_tries;
    uint32_t fcc_sets;
    int32_t fcc_result;
} ShengBattmgr;

/* What a power source shows. Temperatures are hundredths of a degree Celsius, as the firmware reports them. The charge comes from the
 * board's two fuel gauges (remaining over full, both summed) when they answer, else from the battery's capacity property; the board
 * reports the current with discharge positive, the power source with charge positive. */
typedef struct {
    int present, external, charging, charge_inhibited, fully_charged, warn, critical;
    int percent;                  /* 0..100 */
    int charge_known;             /* percent comes from a reading, not a default */
    int soc_policy_valid;         /* 1 when all 4 dual fuel-gauge fields passed pre-clamp bounds checks */
    int external_known, status_known; /* unknown charger state must not publish a disconnect */
    int voltage_mv, current_ma;   /* current: positive while the battery takes charge */
    int temperature, temperature_valid;  /* valid: a reading in the range a battery can have */
    int raw_mah, full_mah, design_mah, cycles;
    int time_to_empty_min, time_to_full_min;  /* -1 unknown */
    uint32_t adapter_family;      /* kIOPSFamilyCode value, 0 when no adapter */
    int adapter_mv, adapter_ma, adapter_watts;
    int health, health_valid;     /* POWER_SUPPLY_HEALTH_* (1 Good), 0 unknown */
    int soh;                      /* state of health 1..100 from BmSoh, 0 unknown */
    int max_capacity_percent;     /* 1..100 (BmSoh, else full_mah*100/design_mah), 0 unknown */
    int health_good;              /* 1 => "Good", 0 => "Check Battery" */
} ShengBatterySnapshot;

/* Debounces transient 1 -> 0 AC drops (e.g. MiPPS / USB-C PD contract renegotiation). 0 -> 1 and explicit UCSI disconnects take
 * effect immediately; unconfirmed 1 -> 0 holds effective=1 until SHENG_AC_DEBOUNCE_CONFIRMS spaced confirmations arrive. */
typedef struct {
    int8_t effective;        /* -1 unknown, 0 battery, 1 AC */
    uint8_t confirms;        /* spaced 1->0 confirmations collected */
    uint8_t drop_pending;    /* 1 while holding effective=1 awaiting confirmation */
    uint64_t drop_start_ms;
    uint64_t last_confirm_ms;
} ShengAcDebounce;

enum {BmAcDebounceStable = 0, BmAcDebouncePending = 1};
enum {BmIgnored = 0, BmAnswer = 1, BmCycleDone = 2, BmNotified = 3, BmEnabled = 4};

void sheng_battmgr_init(ShengBattmgr *b);
/* Reset transport/session state across a GLINK channel disconnect/reopen while marking ADSP
 * XM_PROP_SMART_CHG (0x70) state unknown (and preserving unconfirmed-clear tracking if active)
 * so the first post-reconnect read-back reconciles or clears any persisted hardware bypass. */
void sheng_battmgr_channel_reset(ShengBattmgr *b);
/* Queue the latest cover state. Calls are serialized by the battery work loop. */
void sheng_battmgr_keyboard(ShengBattmgr *b, int attached);
/* Configure opt-in hardware bypass charge limit: 0 disables (two-stage clear on 0x70); 60..95 enables.
 * Strictly idempotent when limit_pct matches the current configured limit. */
void sheng_battmgr_set_charge_limit(ShengBattmgr *b, uint32_t limit_pct);
/* Explicitly trigger an immediate retry of an unconfirmed 0x70 clear (e.g. on wake) without
 * regressing smart_chg_clear_stage or interfering with periodic refresh backoff. */
void sheng_battmgr_retry_clear(ShengBattmgr *b);
/* Maximum thermal level reported by ADSP (prop 11), or SHENG_BATTMGR_THERMAL_MAX_DEFAULT (15) when unknown. */
uint32_t sheng_battmgr_thermal_level_max(const ShengBattmgr *b);
/* Queue ADSP BATT_CHG_CTRL_LIM (prop 10): < 0 unmanaged, 0..max_level active. */
void sheng_battmgr_set_thermal_level(ShengBattmgr *b, int level);
/* Queue ADSP BATT_CONSTANT_CURRENT (prop 12): 0 unmanaged, else clamped to 300000..22000000 uA. */
void sheng_battmgr_set_fcc_ua(ShengBattmgr *b, uint32_t fcc_ua);
/* Non-zero while any request (read or write) is awaiting an ADSP reply. */
int sheng_battmgr_busy(const ShengBattmgr *b);
/* The notification enable request (sent once the channel is up). */
uint32_t sheng_battmgr_enable_request(uint8_t out[SHENG_BATTMGR_ENABLE_BYTES]);
/* Starts a refresh cycle (no effect while one runs: it is remembered and runs after). slow: also the fields that hardly change. */
void sheng_battmgr_refresh(ShengBattmgr *b, int slow);
/* The next request: the latest keyboard state, charge-limit suspend write, a due input current limit, or the running cycle's next
 * field; 0 when nothing is to be sent now (one in flight, or nothing due). */
uint32_t sheng_battmgr_next(ShengBattmgr *b, uint8_t out[SHENG_BATTMGR_REQUEST_BYTES]);
/* The owner's request timer ran out: the field is skipped (a limit set counts as tried). */
void sheng_battmgr_timeout(ShengBattmgr *b);
/* A message from the channel; returns one of the Bm* results. */
int sheng_battmgr_receive(ShengBattmgr *b, const uint8_t *data, uint32_t length);
/* The power source values from the fields read so far. */
void sheng_battmgr_snapshot(const ShengBattmgr *b, ShengBatterySnapshot *s);

void sheng_battmgr_ac_debounce_init(ShengAcDebounce *d);
int sheng_battmgr_ac_debounce(ShengAcDebounce *d, int external_known, int raw_external,
                              int ucsi_disconnected, uint64_t now_ms, int *effective_out);

/* Plugging or unplugging external power counts as a user action, as an iPad lights its screen: the owner then asks the power
 * manager for user activity (requestUserActive, as the power key does), meant to wake the display and restart the idle count.
 * last_external is -1 until a first reading; an unknown reading is not compared. */
enum {BmPowerSame = 0, BmPowerConnected = 1, BmPowerDisconnected = 2};
int sheng_battmgr_power_change(int *last_external, int external_known, int external);
/* Returns 1 when IOPMrootDomain must be notified of the confirmed AC state (including first boot reading on battery). */
int sheng_battmgr_root_ac_sync(int *root_ac_sent, int external_known, int external, int has_root);
/* Returns 1 when a power-change edge should request user activity (honors WakeOnACChange while panel is off). */
int sheng_battmgr_should_request_user_active(int power_change, int wake_on_ac, int panel_off);

#ifdef __cplusplus
}
#endif
#endif
