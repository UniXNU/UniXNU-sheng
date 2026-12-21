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
#include "ShengChargePolicy.h"
#ifdef __cplusplus
extern "C" {
#endif

#define SHENG_BATTMGR_OWNER 32778u  /* the battery manager; 32779 is the USB-C port manager on the same channel */
#define SHENG_BATTMGR_TYPE_REQUEST 1u
#define SHENG_BATTMGR_TYPE_NOTIFY 2u
#define SHENG_BATTMGR_OP_REQUEST_NOTIFICATION 0x04u
#define SHENG_BATTMGR_OP_NOTIFICATION 0x07u
#define SHENG_BATTMGR_OP_BATTERY_GET 0x30u
#define SHENG_BATTMGR_OP_USB_GET 0x32u
#define SHENG_BATTMGR_OP_USB_SET 0x33u
#define SHENG_BATTMGR_OP_BOARD_GET 0x50u  /* the board's own properties, same request and answer shape: fuel gauges, charger state */
#define SHENG_BATTMGR_OP_BOARD_SET 0x51u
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
    BmAuthentic, BmSlaveAuthentic, BmInputSuspend, BmSmartChg, BmHealth, BmSoh,
#if SHENG_IPADOS_CHARGE
    BmOS1Remaining1, BmOS1Full1, BmOS1Remaining2, BmOS1Full2,
#endif
    BmFields
};

typedef struct {
    int32_t value[BmFields];
    uint64_t valid;               /* bit per field in the latest refresh */
    uint64_t charge_known;        /* last successful status/USB-online readings survive transient errors */
    uint8_t cursor, in_flight, enabled, slow_due;
    uint32_t cycles_done, responses, notifications, errors, timeouts, ignored;
    uint32_t refresh_wanted;      /* a notification asked for a new cycle while one ran */
    int last_timeout;             /* the field the last timeout skipped, -1 none */
#if SHENG_IPADOS_CHARGE
    uint8_t abi, candidate, mixed_cycle, no_gain;
    uint8_t sourcing, detached, ucsi_pd, awaiting_ucsi;
    uint8_t thermal_hold;
    uint32_t blocked_limits;
#endif
    /* SDP input limit (0 leaves the firmware default) and bounded writes per port type. */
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
#if SHENG_IPADOS_CHARGE
    int gauges_valid;
#endif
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
#if SHENG_IPADOS_CHARGE
/* Serialize cable changes with GLINK replies. A retired request still owns its slot. */
void sheng_battmgr_cable_changed(ShengBattmgr *b);
/* Return true if the old authentication and progress window must be retired. */
int sheng_battmgr_connector(ShengBattmgr *b, uint32_t status, int first, int generation_changed, int handoff);
/* Explicit detach and sourcing both override a late USB_ONLINE reply. */
static inline int sheng_battmgr_input_absent(const ShengBattmgr *b) {return b->sourcing || b->detached;}
int sheng_battmgr_port(const ShengBattmgr *b);
/* Update once per completed cycle. Return a PD type only when a host exchange is allowed. */
int sheng_battmgr_charge_cycle(ShengBattmgr *b, ShengBatterySnapshot *s,
                               ShengChargeMonitor *m, int verified, uint64_t now_ms);
#endif
/* Queue the latest cover state. Calls are serialized by the battery work loop. */
void sheng_battmgr_keyboard(ShengBattmgr *b, int attached);
/* Configure opt-in hardware bypass charge limit: 0 disables (two-stage clear on 0x70); 60..95 enables. */
void sheng_battmgr_set_charge_limit(ShengBattmgr *b, uint32_t limit_pct);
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
