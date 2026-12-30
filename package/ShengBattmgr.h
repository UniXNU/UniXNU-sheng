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
#define SHENG_BATTMGR_KEYBOARD_PLUGIN_OS4040 0xe5u
#define SHENG_BATTMGR_KEYBOARD_PLUGIN_OS1 0xdcu
#define SHENG_BATTMGR_INPUT_SUSPEND_OS1 0x26u

/* HyperOS firmware variants verified across physical sheng units (Issue #259 / PR #198):
 *   Os4024 (default): HyperOS 2/3 & OS4.0.24 (v1.1.2 baseline)
 *   Os4040:           HyperOS OS4.0.4.0.XNXCNXM (qti_battery_charger.ko objdump + 3 units in #259:
 *                     0x03..0x8b unshifted; 0xa5..0xe4 shifted +1: slave_auth=0xa6, fg2=0xa7/0xa8, kb=0xe5)
 *   Os1:              HyperOS OS1.0.1.0 (PR #198 device-verified: fg1=0x86/0x87, fg2=0x9e/0x9f,
 *                     slave_auth=0x9d, pd_verified=0x14, input_suspend=0x26, power_max=0x2d, kb=0xdc) */
enum {
    ShengBattFwOs4024 = 0,
    ShengBattFwOs4040 = 1,
    ShengBattFwOs1 = 2,
    ShengBattFwCount = 3
};
enum {
    ShengBattFwStatePinned = 0,
    ShengBattFwStateProbing = 1,
    ShengBattFwStateDetected = 2,
    ShengBattFwStateUnknownFallback = 3
};
#define SHENG_BATTMGR_FW_PROBE_COUNT 10u
#define SHENG_BATTMGR_FW_PROBE_MAX_RETRIES 3u
#define SHENG_BATTMGR_REQUEST_BYTES 24u
#define SHENG_BATTMGR_ENABLE_BYTES 28u
#define SHENG_BATTMGR_CHARGE_LIMIT_MIN 60u
#define SHENG_BATTMGR_CHARGE_LIMIT_MAX 95u
#define SHENG_BATTMGR_CHARGE_LIMIT_HYST 2u
#define SHENG_BATTMGR_SUSPEND_MAX_TRIES 3u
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
    uint8_t fw_variant;           /* ShengBattFwOs4024 (default), ShengBattFwOs4040, or ShengBattFwOs1 */
    uint8_t fw_state;             /* ShengBattFwStatePinned/Probing/Detected/UnknownFallback */
    uint8_t fw_probe_cursor;      /* 0..10 read-only BOARD_GET probe index */
    uint8_t fw_probe_in_flight;   /* 1 while awaiting a read-only firmware-probe reply */
    uint16_t fw_probe_valid_mask; /* bit i set iff probe i answered with result == 0 */
    uint8_t fw_probe_had_error;   /* 1 if any probe in the current pass timed out or returned non-zero result */
    uint8_t fw_probe_retries;     /* bounded retry counter for transient boot probe errors */
    int32_t fw_probe_vals[SHENG_BATTMGR_FW_PROBE_COUNT];
} ShengBattmgr;

/* What a power source shows. Temperatures are hundredths of a degree Celsius, as the firmware reports them. The charge comes from the
 * board's two fuel gauges (remaining over full, both summed) when they answer, else from the battery's capacity property; the board
 * reports the current with discharge positive, the power source with charge positive. */
typedef struct {
    int present, external, charging, charge_inhibited, fully_charged, warn, critical;
    int percent;                  /* 0..100 */
    int charge_known;             /* percent comes from a reading, not a default */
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
/* Queue the latest cover state. Calls are serialized by the battery work loop. */
void sheng_battmgr_keyboard(ShengBattmgr *b, int attached);
/* Configure opt-in hardware bypass charge limit: 0 disables (two-stage clear on 0x70); 60..95 enables. */
void sheng_battmgr_set_charge_limit(ShengBattmgr *b, uint32_t limit_pct);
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
/* Select explicit HyperOS firmware property table (defaults to ShengBattFwOs4024; out-of-range clamps to default). */
void sheng_battmgr_set_fw_variant(ShengBattmgr *b, uint8_t variant);
/* Start read-only 10-property BOARD_GET firmware auto-detection (runs before any BOARD_SET writes). */
void sheng_battmgr_enable_fw_probe(ShengBattmgr *b);
/* Non-zero while read-only firmware auto-detection is still in progress. */
int sheng_battmgr_fw_probing(const ShengBattmgr *b);
/* Non-zero iff firmware variant is explicitly pinned or cleanly detected (gates all OP_BOARD_SET writes). */
int sheng_battmgr_fw_writes_allowed(const ShengBattmgr *b);
/* Non-zero iff OP_BOARD_SET 0x70 (XM_PROP_SMART_CHG) is verified for the active variant
 * (verified on OS4.0.24 & OS4.0.4.0 via qti_battery_charger.ko; disabled on OS1.0.1.0 & UnknownFallback). */
int sheng_battmgr_smart_chg_allowed(const ShengBattmgr *b);
/* Resolve board/battery/USB property ID for a field under the given firmware variant (no blind global +1). */
uint8_t sheng_battmgr_field_prop(uint8_t variant, unsigned field);
uint8_t sheng_battmgr_keyboard_prop(uint8_t variant);
/* Pure read-only firmware variant classifier from 10 BOARD_GET probes
 * ({0x86, 0x87, 0x8a, 0x8b, 0x9d, 0x9e, 0x9f, 0xa6, 0xa7, 0xa8}) and explicit result==0 valid_mask;
 * returns ShengBattFwOs1 / ShengBattFwOs4040 / ShengBattFwOs4024 when exactly one variant matches, else -1. */
int sheng_battmgr_detect_fw_variant(const int32_t vals[SHENG_BATTMGR_FW_PROBE_COUNT], uint16_t valid_mask);

#ifdef __cplusplus
}
#endif
#endif
