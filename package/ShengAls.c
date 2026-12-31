/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Opt-in SM8550 ADSP QSH Ambient Light Sensor (ALS) auto-brightness and front CCT color-temperature client over QRTR.
 * Controlled by boot-arg als=0|1|2 (default 0, completely disabled):
 *   als=0  disabled (zero QRTR port registration, zero ADSP traffic, servloc unchanged)
 *   als=1  observe-only (subscribes to ambient_light and cct_front, logs lux/CCT, never writes backlight)
 *   als=2  closed-loop (drives AppleARMBacklight via sheng_backlight_set_als with EMA/hysteresis/override)
 *
 * NOTE: On sheng, ADSP SNS_CLIENT_SVC (400) may also require TFTP-over-QRTR (svc 4096) or
 * FastRPC sensorspd registry access (Phase 2) if ADSP does not advertise svc 400 after servloc. */
#include <stddef.h>
#include <stdint.h>
#include "QcomQrtr.h"
#include "QcomQshAls.h"

/* [0] mode (0 off, 1 observe, 2 active), [1] stage (0 idle, 1 hooked, 2 svc400 seen, 3 suid req sent,
 *     4 suid found, 5 enabled, 6 streaming, <0 error), [2] remote node, [3] remote port,
 * [4] rx indications, [5] parse errors, [6] samples accepted, [7] tx requests,
 * [8] last millilux, [9] smoothed millinits, [10] last target nits, [11] backlight updates applied,
 * [12] suppressed samples (display off), [13] manual overrides, [14] display active, [15] tx errors. */
volatile int32_t native_als_stats[16];
/* [0] qmi resp count, [1] last qmi resp (result<<16|error), [2] als_suid.low lo32,
 * [3] als_suid.high lo32, [4] last ind src_suid.low lo32, [5] suid mismatch count,
 * [6] total sub-events seen, [7] last error event code, [8..15] ring of last 8 msg_ids. */
volatile uint32_t native_als_ev_stats[16];
char native_als_pkt_log[640];
/* Front CCT color-temperature sensor on the same STK3BCX (SNS data type "cct_front").
 * [0] stage (0 idle, 1 hooked, 2 suid req sent, 3 suid found, 4 enabled, 5 streaming, <0 error),
 * [1] suid.low, [2] suid.high, [3] data events received, [4] parse errors,
 * [5] samples accepted, [6] last data_count, [7] last src_suid.low, [8] last error code,
 * [9] accuracy, [10] last data[0] milliKelvin, [11] last data[0] Kelvin. */
volatile int32_t native_als_cct_stats[16];
volatile uint32_t native_als_cct_bits[QSH_MAX_SENSOR_VALUES];
volatile int32_t native_als_cct_milli[QSH_MAX_SENSOR_VALUES];
volatile uint8_t native_als_cct_raw[32];
volatile int32_t native_als_cct_raw_len;
static uint32_t gAlsPktPos;
static uint32_t gAlsPktCount;

extern int PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg) __attribute__((weak_import));
extern int sheng_qrtr_register_port(uint32_t service, uint32_t instance, uint32_t port, QcomQrtrReceive receive, void *context);
extern int sheng_qrtr_send_data(uint32_t from_port, uint32_t node, uint32_t port, const uint8_t *data, uint32_t length);
extern void sheng_qrtr_set_service_hook(QcomQrtrServiceEvent hook, void *context);
extern void sheng_backlight_set_als(int32_t nits_16_16) __attribute__((weak_import));
extern uint64_t sheng_als_now_ms(void) __attribute__((weak_import));
extern int sheng_als_hid_active(void) __attribute__((weak_import));
extern void sheng_als_hid_report_lux(uint32_t mlux) __attribute__((weak_import));
extern void sheng_als_hid_report_cct(uint32_t kelvin) __attribute__((weak_import));

#define SHENG_ALS_CLIENT_PORT 0x4001u
#define SHENG_ALS_DATA_TYPE   "ambient_light"
#define SHENG_ALS_CCT_DATA_TYPE "cct_front"

typedef struct {
    uint32_t mode;
    uint32_t remote_node;
    uint32_t remote_port;
    uint16_t txn;
    uint8_t svc_up;
    uint8_t suid_req_sent;
    uint8_t has_suid;
    uint8_t sensor_enabled;
    uint8_t cct_suid_req_sent;
    uint8_t has_cct_suid;
    uint8_t cct_sensor_enabled;
    QshSuid als_suid;
    QshSuid cct_suid;
    ShengAlsController ctrl;
    volatile uint32_t display_active;
    volatile uint32_t manual_seq;
    volatile int32_t manual_nits;
    uint32_t seen_manual_seq;
} ShengAlsState;

static ShengAlsState gAls;

static void pkt_put_ch(char c)
{
    if (gAlsPktPos + 1u < sizeof(native_als_pkt_log)) {
        native_als_pkt_log[gAlsPktPos++] = c;
        native_als_pkt_log[gAlsPktPos] = '\0';
    }
}

static void pkt_put_dec(uint32_t v)
{
    char tmp[12];
    unsigned n = 0;
    if (v == 0u) { pkt_put_ch('0'); return; }
    while (v > 0u && n < sizeof tmp) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (n > 0u) pkt_put_ch(tmp[--n]);
}

static void pkt_put_hex32(uint32_t v)
{
    static const char hex[] = "0123456789abcdef";
    for (int i = 28; i >= 0; i -= 4) pkt_put_ch(hex[(v >> i) & 0xfu]);
}

static void pkt_put_hex_bytes(const uint8_t *p, uint32_t n)
{
    static const char hex[] = "0123456789abcdef";
    for (uint32_t i = 0; i < n; i++) {
        pkt_put_ch(hex[p[i] >> 4]);
        pkt_put_ch(hex[p[i] & 0xfu]);
    }
}

static void pkt_log_event(uint32_t msg_id, uint32_t src_lo, uint32_t plen, const uint8_t *pay)
{
    if (gAlsPktCount >= 16u || gAlsPktPos + 48u >= sizeof(native_als_pkt_log)) return;
    if (gAlsPktCount > 0u) pkt_put_ch(' ');
    pkt_put_dec(msg_id);
    pkt_put_ch(':');
    pkt_put_hex32(src_lo);
    pkt_put_ch(':');
    pkt_put_dec(plen);
    pkt_put_ch(':');
    const uint32_t cpy = plen < 12u ? plen : 12u;
    pkt_put_hex_bytes(pay, cpy);
    gAlsPktCount++;
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *b) {
        if (*a != *b) return 0;
        ++a;
        ++b;
    }
    return *a == *b;
}

static uint64_t now_ms(void)
{
    return &sheng_als_now_ms ? sheng_als_now_ms() : 0u;
}

static int send_pb(const uint8_t *pb, size_t pb_len)
{
    uint8_t qmi[384];
    if (!gAls.svc_up || !pb || !pb_len || pb_len > 360u) return -1;
    const size_t qlen = qsh_qmi_encode_sns_req(qmi, sizeof qmi, ++gAls.txn, pb, (uint16_t)pb_len);
    if (!qlen) {
        native_als_stats[15]++;
        return -1;
    }
    if (sheng_qrtr_send_data(SHENG_ALS_CLIENT_PORT, gAls.remote_node, gAls.remote_port, qmi, (uint32_t)qlen) != 0) {
        native_als_stats[15]++;
        return -1;
    }
    native_als_stats[7]++;
    return 0;
}

static int send_suid_lookup_type(const char *data_type)
{
    uint8_t pb[160];
    const size_t n = qsh_pb_encode_suid_lookup(pb, sizeof pb, data_type);
    if (!n || send_pb(pb, n) != 0) return -1;
    return 0;
}

static void send_suid_lookup(void)
{
    if (send_suid_lookup_type(SHENG_ALS_DATA_TYPE) != 0) {
        native_als_stats[1] = -3;
    } else {
        gAls.suid_req_sent = 1;
        native_als_stats[1] = 3;
    }
    if (send_suid_lookup_type(SHENG_ALS_CCT_DATA_TYPE) != 0) {
        native_als_cct_stats[0] = -3;
    } else {
        gAls.cct_suid_req_sent = 1;
        native_als_cct_stats[0] = 2;
    }
}

static void send_enable(void)
{
    uint8_t pb[128];
    if (!gAls.svc_up || !gAls.has_suid || gAls.sensor_enabled) return;
    const size_t n = qsh_pb_encode_on_change_enable(pb, sizeof pb, gAls.als_suid);
    if (!n || send_pb(pb, n) != 0) {
        native_als_stats[1] = -5;
        return;
    }
    gAls.sensor_enabled = 1;
    native_als_stats[1] = 5;
}

static void send_cct_enable(void)
{
    uint8_t pb[128];
    if (!gAls.svc_up || !gAls.has_cct_suid || gAls.cct_sensor_enabled) return;
    const size_t n = qsh_pb_encode_on_change_enable(pb, sizeof pb, gAls.cct_suid);
    if (!n || send_pb(pb, n) != 0) {
        native_als_cct_stats[0] = -5;
        return;
    }
    gAls.cct_sensor_enabled = 1;
    native_als_cct_stats[0] = 4;
}

void sheng_als_sleep_quiesce(int sleeping)
{
    if (!gAls.mode || !gAls.svc_up) return;
    if (sleeping) {
        uint8_t pb[128];
        if (gAls.sensor_enabled) {
            const size_t n = qsh_pb_encode_client_disable(pb, sizeof pb, gAls.als_suid);
            if (n && send_pb(pb, n) == 0) gAls.sensor_enabled = 0;
        }
        if (gAls.cct_sensor_enabled) {
            const size_t n = qsh_pb_encode_client_disable(pb, sizeof pb, gAls.cct_suid);
            if (n && send_pb(pb, n) == 0) gAls.cct_sensor_enabled = 0;
        }
    } else {
        if (gAls.has_suid) send_enable();
        if (gAls.has_cct_suid) send_cct_enable();
    }
}

/* Keep the sensor stream alive under APSS NO_WAKEUP delivery when the panel turns off so
 * ALS resumes immediately on wake without a separate ADSP-thread timer or polling loop. */

static void als_receive(void *ctx, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from_port,
                        const uint8_t *data, uint32_t length)
{
    (void)ctx;
    (void)q;
    (void)port;
    (void)node;
    (void)from_port;
    if (!gAls.mode || !data || !length) return;
    if (data[0] == QSH_QMI_TYPE_RESP) {
        uint32_t res_err = 0;
        native_als_ev_stats[0] = native_als_ev_stats[0] + 1u;
        if (qsh_qmi_extract_resp_err(data, length, &res_err) == 0) {
            native_als_ev_stats[1] = res_err;
        }
        return;
    }
    if (data[0] != QSH_QMI_TYPE_IND) return;

    const uint8_t *pb = NULL;
    size_t pb_len = 0;
    uint64_t client_id = 0;
    if (qsh_qmi_extract_ind_pb(data, length, &client_id, &pb, &pb_len) != 0) {
        native_als_stats[5]++;
        return;
    }
    native_als_stats[4]++;

    QshEventParsed ev;
    if (qsh_pb_parse_client_event(pb, pb_len, &ev) != 0) {
        native_als_stats[5]++;
        return;
    }
    native_als_ev_stats[4] = (uint32_t)ev.src_suid.low;
    if (ev.error_code) {
        native_als_ev_stats[7] = ev.error_code;
        native_als_cct_stats[8] = (int32_t)ev.error_code;
    }
    const uint32_t rec = ev.ev_count < 8u ? ev.ev_count : 8u;
    for (uint32_t i = 0; i < rec; i++) {
        const uint32_t seq = native_als_ev_stats[6];
        native_als_ev_stats[8u + (seq & 7u)] = ev.ev_msg_ids[i];
        native_als_ev_stats[6] = seq + 1u;
        pkt_log_event(ev.ev_msg_ids[i], (uint32_t)ev.src_suid.low, ev.ev_plens[i], ev.ev_pay[i]);
    }

    const uint32_t mseq = __atomic_load_n(&gAls.manual_seq, __ATOMIC_ACQUIRE);
    if (mseq != gAls.seen_manual_seq) {
        gAls.seen_manual_seq = mseq;
        const int32_t mn = __atomic_load_n(&gAls.manual_nits, __ATOMIC_RELAXED);
        sheng_als_ctrl_manual(&gAls.ctrl, mn, now_ms());
    }

    const int active = __atomic_load_n(&gAls.display_active, __ATOMIC_ACQUIRE) != 0u;
    gAls.ctrl.display_active = (uint8_t)active;

    if (ev.has_suid_resp && str_eq(ev.suid_data_type, SHENG_ALS_DATA_TYPE)) {
        native_als_ev_stats[2] = (uint32_t)ev.found_suid.low;
        native_als_ev_stats[3] = (uint32_t)ev.found_suid.high;
        if (ev.found_suid.low == 0u && ev.found_suid.high == 0u) return;
        gAls.als_suid = ev.found_suid;
        gAls.has_suid = 1;
        native_als_stats[1] = 4;
        send_enable();
        return;
    }
    if (ev.has_suid_resp && str_eq(ev.suid_data_type, SHENG_ALS_CCT_DATA_TYPE)) {
        native_als_cct_stats[1] = (int32_t)(uint32_t)ev.found_suid.low;
        native_als_cct_stats[2] = (int32_t)(uint32_t)ev.found_suid.high;
        if (ev.found_suid.low == 0u && ev.found_suid.high == 0u) return;
        gAls.cct_suid = ev.found_suid;
        gAls.has_cct_suid = 1;
        native_als_cct_stats[0] = 3;
        send_cct_enable();
        return;
    }

    const int has_data = ev.has_sensor_data && ev.data_count >= 1u;
    const int is_als = has_data && gAls.has_suid && qsh_suid_eq(ev.src_suid, gAls.als_suid);
    const int is_cct = has_data && gAls.has_cct_suid && qsh_suid_eq(ev.src_suid, gAls.cct_suid);
    if (is_als) {
        if (!active) {
            native_als_stats[12]++;
            return;
        }
        uint32_t mlux = 0;
        if (!qsh_f32_bits_to_millilux(ev.data_bits[0], &mlux)) {
            native_als_stats[5]++;
            return;
        }
        native_als_stats[1] = 6;
        native_als_stats[6]++;
        native_als_stats[8] = (int32_t)mlux;

        if (&sheng_als_hid_report_lux) sheng_als_hid_report_lux(mlux);

        int32_t target_16_16 = 0;
        const int update = sheng_als_ctrl_sample(&gAls.ctrl, mlux, now_ms(), &target_16_16);
        native_als_stats[9] = (int32_t)gAls.ctrl.smoothed_mnits;
        const int hid_owned = (&sheng_als_hid_active && sheng_als_hid_active());
        if (update) {
            native_als_stats[10] = (int32_t)((uint32_t)target_16_16 >> 16);
            if (gAls.mode == 2u && !hid_owned && &sheng_backlight_set_als && gAls.ctrl.display_active) {
                sheng_backlight_set_als(target_16_16);
                native_als_stats[11]++;
            }
        }
        return;
    }
    if (is_cct) {
        const uint32_t count = ev.data_count < QSH_MAX_SENSOR_VALUES ? ev.data_count : QSH_MAX_SENSOR_VALUES;
        native_als_cct_stats[3]++;
        native_als_cct_stats[6] = (int32_t)ev.data_count;
        native_als_cct_stats[7] = (int32_t)(uint32_t)ev.src_suid.low;
        native_als_cct_stats[9] = (int32_t)ev.accuracy;
        const uint32_t raw_count = ev.standard_payload_len < sizeof(native_als_cct_raw)
                                 ? ev.standard_payload_len : (uint32_t)sizeof(native_als_cct_raw);
        for (uint32_t i = 0u; i < raw_count; i++) native_als_cct_raw[i] = ev.standard_payload[i];
        native_als_cct_raw_len = (int32_t)ev.standard_payload_len;
        for (uint32_t i = 0u; i < count; i++) {
            native_als_cct_bits[i] = ev.data_bits[i];
            uint32_t milli = 0u;
            native_als_cct_milli[i] = qsh_f32_bits_to_millilux(ev.data_bits[i], &milli) ? (int32_t)milli : -1;
        }
        for (uint32_t i = count; i < QSH_MAX_SENSOR_VALUES; i++) {
            native_als_cct_bits[i] = 0u;
            native_als_cct_milli[i] = 0;
        }
        const int32_t milli0 = native_als_cct_milli[0];
        const int32_t kelvin0 = milli0 >= 0 ? (milli0 + 500) / 1000 : -1;
        native_als_cct_stats[10] = milli0;
        native_als_cct_stats[11] = kelvin0;
        if (kelvin0 > 0 && &sheng_als_hid_report_cct)
            sheng_als_hid_report_cct((uint32_t)kelvin0);
        native_als_cct_stats[5]++;
        native_als_cct_stats[0] = 5;
        return;
    }
    if (has_data && (gAls.has_suid || gAls.has_cct_suid)) {
        native_als_ev_stats[5] = native_als_ev_stats[5] + 1u;
        return;
    }
}

static void als_service_event(void *ctx, QcomQrtr *q, uint32_t service, uint32_t instance,
                              uint32_t node, uint32_t port, int added)
{
    (void)ctx;
    (void)q;
    (void)instance;
    if (!gAls.mode || service != QSH_SNS_CLIENT_SVC_ID) return;
    if (!added) {
        gAls.svc_up = 0;
        gAls.suid_req_sent = 0;
        gAls.has_suid = 0;
        gAls.sensor_enabled = 0;
        gAls.cct_suid_req_sent = 0;
        gAls.has_cct_suid = 0;
        gAls.cct_sensor_enabled = 0;
        native_als_stats[1] = 1;
        native_als_stats[2] = -1;
        native_als_stats[3] = -1;
        native_als_cct_stats[0] = 1;
        native_als_cct_stats[1] = 0;
        native_als_cct_stats[2] = 0;
        return;
    }
    if (gAls.svc_up && gAls.remote_node == node && gAls.remote_port == port) return;
    gAls.remote_node = node;
    gAls.remote_port = port;
    gAls.svc_up = 1;
    gAls.suid_req_sent = 0;
    gAls.has_suid = 0;
    gAls.sensor_enabled = 0;
    gAls.cct_suid_req_sent = 0;
    gAls.has_cct_suid = 0;
    gAls.cct_sensor_enabled = 0;
    native_als_stats[1] = 2;
    native_als_stats[2] = (int32_t)node;
    native_als_stats[3] = (int32_t)port;
    native_als_cct_stats[0] = 1;
    native_als_cct_stats[1] = 0;
    native_als_cct_stats[2] = 0;
    send_suid_lookup();
}

int sheng_als_enabled(void)
{
    return gAls.mode != 0u;
}

void sheng_als_notify_manual(int32_t nits_16_16)
{
    if (!__atomic_load_n(&gAls.mode, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&gAls.manual_nits, nits_16_16, __ATOMIC_RELAXED);
    __atomic_add_fetch(&gAls.manual_seq, 1u, __ATOMIC_RELEASE);
    native_als_stats[13]++;
}

void sheng_als_notify_display(int active)
{
    if (!__atomic_load_n(&gAls.mode, __ATOMIC_ACQUIRE)) return;
    const uint32_t next = active ? 1u : 0u;
    __atomic_store_n(&gAls.display_active, next, __ATOMIC_RELEASE);
    native_als_stats[14] = (int32_t)next;
}

void sheng_als_attach(void)
{
    uint32_t mode = 0u;
    if (&PE_parse_boot_argn) PE_parse_boot_argn("als", &mode, (int)sizeof mode);
    if (mode > 2u) mode = 0u;
    gAls = (ShengAlsState){0};
    gAls.mode = mode;
    gAls.display_active = 1u;
    sheng_als_ctrl_init(&gAls.ctrl);
    native_als_stats[0] = (int32_t)mode;
    native_als_stats[2] = -1;
    native_als_stats[3] = -1;
    native_als_stats[14] = 1;
    for (unsigned i = 0; i < 16u; ++i) native_als_ev_stats[i] = 0u;
    for (unsigned i = 0; i < 16u; ++i) native_als_cct_stats[i] = 0;
    for (unsigned i = 0; i < QSH_MAX_SENSOR_VALUES; ++i) {
        native_als_cct_bits[i] = 0u;
        native_als_cct_milli[i] = 0;
    }
    for (unsigned i = 0; i < sizeof(native_als_cct_raw); ++i) native_als_cct_raw[i] = 0u;
    native_als_cct_raw_len = 0;
    gAlsPktPos = 0u;
    gAlsPktCount = 0u;
    native_als_pkt_log[0] = '\0';
    if (!mode) return;

    if (sheng_qrtr_register_port(0u, 0u, SHENG_ALS_CLIENT_PORT, als_receive, NULL) != 0) {
        native_als_stats[1] = -1;
        gAls.mode = 0u;
        return;
    }
    sheng_qrtr_set_service_hook(als_service_event, NULL);
    native_als_stats[1] = 1;
}
