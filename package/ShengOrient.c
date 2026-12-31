/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SM8550 ADSP SNS device_orient/accel subscriber and 4-way orientation state machine.
 * Boot args:
 *   orient=0|1|2       0 off (default), 1 auto (device_orient preferred, accel fallback), 2 accel only
 *   orient-source=0..2  optional override: 0 auto, 1 device_orient only, 2 accel only
 *   orient-swap-lr=0|1  landscape left/right swap (default 1, matching OPPO mapping)
 *   orient-invert-ud=0|1 invert portrait/upside-down (default 0)
 *   orient-dwell-ms=N   stability dwell before commit (default 350)
 * Published state goes through sheng_orient_registry_update() (ShengOrientRegistry.cpp).
 * The module reuses the existing QRTR SNS_CLIENT_SVC channel and the QcomQsh protobuf helpers.
 */
#include <stddef.h>
#include <stdint.h>
#include "QcomQrtr.h"
#include "QcomQshAls.h"
#include "ShengOrientCore.h"

/* [0] mode, [1] stage, [2] remote node, [3] remote port, [4] rx indications, [5] parse errors,
 * [6] device_orient events, [7] accel events, [8] published orient, [9] publish seq, [10] source,
 * [11] dev enabled | accel enabled << 8, [12] tx requests, [13] tx errors, [14] service events,
 * [15] dev found | accel found << 1 | dev has_suid << 2 | accel has_suid << 3. */
volatile int32_t native_orient_stats[16];

#define SHENG_ORIENT_CLIENT_PORT 0x4002u
#define SHENG_ORIENT_SRC_AUTO    0u
#define SHENG_ORIENT_SRC_DEV     1u
#define SHENG_ORIENT_SRC_ACCEL   2u

typedef struct {
    QshSuid suid;
    uint8_t found;
    uint8_t has_suid;
    uint8_t enabled;
    uint32_t events;
} ShengOrientSlot;

typedef struct {
    uint32_t mode;
    uint32_t source;
    uint32_t stage;
    uint32_t remote_node;
    uint32_t remote_port;
    uint16_t txn;
    uint8_t svc_up;
    uint8_t dev_has_valid;
    uint64_t dev_last_valid_ms;
    uint64_t accel_commit_ms;
    uint32_t rx_ind;
    uint32_t parse_err;
    uint32_t tx_requests;
    uint32_t tx_errors;
    uint32_t service_events;
    ShengOrientSlot dev;
    ShengOrientSlot accel;
    ShengOrientFilter filter;
    volatile int32_t pub_orient;
    volatile uint32_t pub_seq;
} ShengOrientState;

static ShengOrientState gOrient;

extern int PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg) __attribute__((weak_import));
extern int sheng_qrtr_register_port(uint32_t service, uint32_t instance, uint32_t port,
                                    QcomQrtrReceive receive, void *context);
extern int sheng_qrtr_send_data(uint32_t from_port, uint32_t node, uint32_t port,
                                const uint8_t *data, uint32_t length);
extern void sheng_qrtr_set_service_hook(QcomQrtrServiceEvent hook, void *context);
extern void sheng_orient_registry_update(int32_t orient, uint32_t seq) __attribute__((weak_import));
extern uint64_t sheng_orient_now_ms(void) __attribute__((weak_import));

static uint64_t orient_now_ms(void)
{
    return &sheng_orient_now_ms ? sheng_orient_now_ms() : 0u;
}

static void orient_update_stats(void)
{
    native_orient_stats[0] = (int32_t)gOrient.mode;
    native_orient_stats[1] = (int32_t)gOrient.stage;
    native_orient_stats[2] = gOrient.svc_up ? (int32_t)gOrient.remote_node : -1;
    native_orient_stats[3] = gOrient.svc_up ? (int32_t)gOrient.remote_port : -1;
    native_orient_stats[4] = (int32_t)gOrient.rx_ind;
    native_orient_stats[5] = (int32_t)gOrient.parse_err;
    native_orient_stats[6] = (int32_t)gOrient.dev.events;
    native_orient_stats[7] = (int32_t)gOrient.accel.events;
    native_orient_stats[8] = (int32_t)__atomic_load_n(&gOrient.pub_orient, __ATOMIC_ACQUIRE);
    native_orient_stats[9] = (int32_t)__atomic_load_n(&gOrient.pub_seq, __ATOMIC_ACQUIRE);
    native_orient_stats[10] = (int32_t)gOrient.source;
    native_orient_stats[11] = (int32_t)((uint32_t)gOrient.dev.enabled | ((uint32_t)gOrient.accel.enabled << 8));
    native_orient_stats[12] = (int32_t)gOrient.tx_requests;
    native_orient_stats[13] = (int32_t)gOrient.tx_errors;
    native_orient_stats[14] = (int32_t)gOrient.service_events;
    native_orient_stats[15] = (int32_t)((gOrient.dev.found ? 1u : 0u) | (gOrient.accel.found ? 2u : 0u) |
                                       (gOrient.dev.has_suid ? 4u : 0u) | (gOrient.accel.has_suid ? 8u : 0u));
}

static int orient_send_pb(const uint8_t *pb, size_t pb_len)
{
    uint8_t qmi[384];
    if (!gOrient.mode || !gOrient.svc_up || !pb || !pb_len || pb_len > 360u) return -1;
    const size_t qlen = qsh_qmi_encode_sns_req(qmi, sizeof(qmi), ++gOrient.txn, pb, (uint16_t)pb_len);
    if (!qlen || sheng_qrtr_send_data(SHENG_ORIENT_CLIENT_PORT, gOrient.remote_node,
                                      gOrient.remote_port, qmi, (uint32_t)qlen) != 0) {
        gOrient.tx_errors++;
        return -1;
    }
    gOrient.tx_requests++;
    return 0;
}

static int orient_send_lookup(const char *data_type)
{
    uint8_t pb[160];
    const size_t n = qsh_pb_encode_suid_lookup(pb, sizeof(pb), data_type);
    return n ? orient_send_pb(pb, n) : -1;
}

static int orient_enable_slot(ShengOrientSlot *slot, int is_dev)
{
    uint8_t pb[160];
    size_t n;
    if (is_dev) {
        n = qsh_pb_encode_on_change_enable(pb, sizeof(pb), slot->suid);
    } else {
        n = qsh_pb_encode_sensor_cfg_ex(pb, sizeof(pb), slot->suid, SHENG_ORIENT_ACCEL_HZ_BITS,
                                        QSH_CLIENT_PROC_SSC, QSH_DELIVERY_NO_WAKEUP);
    }
    if (!n || orient_send_pb(pb, n) != 0) return -1;
    slot->enabled = 1u;
    return 0;
}

static void orient_publish(int32_t orient)
{
    if (orient < 0 || orient > 3) return;
    const int32_t prev = __atomic_load_n(&gOrient.pub_orient, __ATOMIC_ACQUIRE);
    if (prev == orient) return;
    const uint32_t seq = __atomic_fetch_add(&gOrient.pub_seq, 1u, __ATOMIC_ACQ_REL) + 1u;
    __atomic_store_n(&gOrient.pub_orient, orient, __ATOMIC_RELEASE);
    if (&sheng_orient_registry_update) sheng_orient_registry_update(orient, seq);
    orient_update_stats();
}

static void orient_reset_slots(void)
{
    sheng_orient_zero(&gOrient.dev, sizeof(gOrient.dev));
    sheng_orient_zero(&gOrient.accel, sizeof(gOrient.accel));
    gOrient.dev_has_valid = 0u;
    gOrient.dev_last_valid_ms = 0u;
    gOrient.accel_commit_ms = 0u;
}

static void orient_service_event(void *context, QcomQrtr *q, uint32_t service, uint32_t instance,
                                 uint32_t node, uint32_t port, int added)
{
    (void)context;
    (void)q;
    (void)instance;
    if (!gOrient.mode || service != QSH_SNS_CLIENT_SVC_ID) return;
    gOrient.service_events++;
    if (!added) {
        gOrient.svc_up = 0u;
        gOrient.stage = 1u;
        orient_reset_slots();
        orient_update_stats();
        return;
    }
    if (gOrient.svc_up && gOrient.remote_node == node && gOrient.remote_port == port) return;
    gOrient.remote_node = node;
    gOrient.remote_port = port;
    gOrient.svc_up = 1u;
    gOrient.stage = 2u;
    orient_reset_slots();
    (void)orient_send_lookup("device_orient");
    (void)orient_send_lookup("accel");
    gOrient.stage = 3u;
    orient_update_stats();
}

static void orient_handle_suid(const ShengOrientEvent *ev)
{
    ShengOrientSlot *slot = NULL;
    int is_dev = 0;
    if (sheng_orient_streq(ev->suid_type, "device_orient")) {
        slot = &gOrient.dev;
        is_dev = 1;
    } else if (sheng_orient_streq(ev->suid_type, "accel")) {
        slot = &gOrient.accel;
    } else {
        return;
    }
    slot->found = ev->suid_count > 0u ? 1u : 0u;
    slot->has_suid = (slot->found && (ev->found_suid.low != 0u || ev->found_suid.high != 0u)) ? 1u : 0u;
    if (slot->has_suid) {
        slot->suid = ev->found_suid;
        if (!slot->enabled) {
            if (orient_enable_slot(slot, is_dev) == 0) {
                if (is_dev && gOrient.stage < 4u) gOrient.stage = 4u;
                if (!is_dev && gOrient.stage < 5u) gOrient.stage = 5u;
            }
        }
    }
    orient_update_stats();
}

static void orient_receive(void *context, QcomQrtr *q, uint32_t port, uint32_t node,
                           uint32_t from_port, const uint8_t *data, uint32_t length)
{
    (void)context;
    (void)q;
    (void)port;
    (void)node;
    (void)from_port;
    if (!gOrient.mode || !data || length < 7u) return;
    if (data[0] == QSH_QMI_TYPE_RESP) {
        uint32_t res_err = 0;
        if (qsh_qmi_extract_resp_err(data, length, &res_err) == 0 && ((res_err & 0xFFFFu) != 0u)) {
            gOrient.tx_errors++;
        }
        return;
    }
    if (data[0] != QSH_QMI_TYPE_IND) return;
    uint64_t client_id = 0;
    const uint8_t *pb = NULL;
    size_t pb_len = 0;
    if (qsh_qmi_extract_ind_pb(data, length, &client_id, &pb, &pb_len) != 0 || !pb || !pb_len) {
        gOrient.parse_err++;
        return;
    }
    ShengOrientReport rep;
    if (sheng_orient_parse_report(pb, pb_len, &rep) != 0) {
        gOrient.parse_err++;
        return;
    }
    gOrient.rx_ind++;
    const uint64_t now = orient_now_ms();
    for (uint32_t i = 0; i < rep.count; ++i) {
        const ShengOrientEvent *ev = &rep.events[i];
        if (ev->is_suid) {
            orient_handle_suid(ev);
            continue;
        }
        if (!ev->has_sensor) continue;
        if (gOrient.dev.has_suid && qsh_suid_eq(rep.src_suid, gOrient.dev.suid)) {
            gOrient.dev.events++;
            if (ev->data_count >= 1u) {
                int32_t milli = 0;
                if (sheng_orient_f32_to_milli(ev->data_bits[0], &milli)) {
                    const int32_t mapped = sheng_orient_map_device_milli(milli, 0, gOrient.filter.cfg.swapLr);
                    if (mapped >= 0) {
                        gOrient.dev_has_valid = 1u;
                        gOrient.dev_last_valid_ms = now;
                        if (gOrient.source != SHENG_ORIENT_SRC_ACCEL) orient_publish(mapped);
                    }
                }
            }
        } else if (gOrient.accel.has_suid && qsh_suid_eq(rep.src_suid, gOrient.accel.suid)) {
            gOrient.accel.events++;
            if (ev->data_count >= 3u) {
                int32_t x = 0, y = 0, z = 0;
                if (sheng_orient_f32_to_milli(ev->data_bits[0], &x) &&
                    sheng_orient_f32_to_milli(ev->data_bits[1], &y) &&
                    sheng_orient_f32_to_milli(ev->data_bits[2], &z)) {
                    const int changed = sheng_orient_filter_update_accel(&gOrient.filter, x, y, z, now);
                    if (changed) gOrient.accel_commit_ms = now;
                    const int32_t pub = __atomic_load_n(&gOrient.pub_orient, __ATOMIC_ACQUIRE);
                    if (sheng_orient_should_publish_accel(gOrient.source, gOrient.dev.enabled ? 1 : 0,
                                                          gOrient.dev_has_valid ? 1 : 0, pub,
                                                          gOrient.dev_last_valid_ms,
                                                          gOrient.filter.currentOrient,
                                                          gOrient.accel_commit_ms, now)) {
                        orient_publish(gOrient.filter.currentOrient);
                    }
                }
            }
        }
    }
    orient_update_stats();
}

void sheng_orient_sleep_quiesce(int sleeping)
{
    if (!gOrient.mode) return;
    if (sleeping) {
        if (!gOrient.svc_up) return;
        uint8_t pb[160];
        if (gOrient.dev.enabled) {
            const size_t n = qsh_pb_encode_client_disable(pb, sizeof(pb), gOrient.dev.suid);
            if (n && orient_send_pb(pb, n) == 0) gOrient.dev.enabled = 0;
        }
        if (gOrient.accel.enabled) {
            const size_t n = qsh_pb_encode_client_disable(pb, sizeof(pb), gOrient.accel.suid);
            if (n && orient_send_pb(pb, n) == 0) gOrient.accel.enabled = 0;
        }
        orient_update_stats();
    } else {
        if (gOrient.dev.has_suid && !gOrient.dev.enabled) (void)orient_enable_slot(&gOrient.dev, 1);
        if (gOrient.accel.has_suid && !gOrient.accel.enabled) (void)orient_enable_slot(&gOrient.accel, 0);
        orient_update_stats();
    }
}

int sheng_orient_enabled(void)
{
    return gOrient.mode != 0u;
}

int sheng_orient_get(int32_t *orient_out, uint32_t *seq_out)
{
    if (orient_out) *orient_out = __atomic_load_n(&gOrient.pub_orient, __ATOMIC_ACQUIRE);
    if (seq_out) *seq_out = __atomic_load_n(&gOrient.pub_seq, __ATOMIC_ACQUIRE);
    return gOrient.mode != 0u ? 1 : 0;
}

void sheng_orient_attach(void)
{
    uint32_t mode = 0, source = 0xFFFFFFFFu, swap = 0xFFFFFFFFu, invert = 0xFFFFFFFFu, dwell = 0xFFFFFFFFu;
    if (&PE_parse_boot_argn) {
        PE_parse_boot_argn("orient", &mode, (int)sizeof(mode));
        PE_parse_boot_argn("orient-source", &source, (int)sizeof(source));
        PE_parse_boot_argn("orient-swap-lr", &swap, (int)sizeof(swap));
        PE_parse_boot_argn("orient-invert-ud", &invert, (int)sizeof(invert));
        PE_parse_boot_argn("orient-dwell-ms", &dwell, (int)sizeof(dwell));
    }
    sheng_orient_zero(&gOrient, sizeof(gOrient));
    sheng_orient_filter_init(&gOrient.filter);
    gOrient.pub_orient = -1;
    if (mode > 2u) mode = 0u;
    gOrient.mode = mode;
    gOrient.stage = mode ? 1u : 0u;
    if (source <= 2u) gOrient.source = source;
    else gOrient.source = (mode == 2u) ? SHENG_ORIENT_SRC_ACCEL : SHENG_ORIENT_SRC_AUTO;
    if (swap <= 1u) gOrient.filter.cfg.swapLr = (uint8_t)swap;
    if (invert <= 1u) gOrient.filter.cfg.invertUd = (uint8_t)invert;
    if (dwell != 0xFFFFFFFFu && dwell >= 50u && dwell <= 5000u) gOrient.filter.cfg.dwellMs = dwell;
    orient_update_stats();
    if (!gOrient.mode) return;
    if (sheng_qrtr_register_port(0u, 0u, SHENG_ORIENT_CLIENT_PORT, orient_receive, NULL) != 0) {
        gOrient.mode = 0u;
        gOrient.stage = 0u;
        native_orient_stats[0] = 0;
        native_orient_stats[1] = -1;
        return;
    }
    sheng_qrtr_set_service_hook(orient_service_event, &gOrient);
    orient_update_stats();
}
