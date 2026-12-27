/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The IPC router link to the audio DSP (GLINK channel "IPCRTR", which the DSP opens) and the service locator on it. The DSP's protection
 * domains (audio, charger, sensors) ask the application processor's locator which domains provide a service before they start; the
 * battery manager runs in the charger domain. Started with adsp=2. Everything runs in the DSP thread's callbacks: each packet is
 * handled at once and any answer is queued with sheng_adsp_send, so nothing here waits. */
#include <stddef.h>
#include <stdint.h>
#include "QcomQrtr.h"
#include "ShengAdsp.h"

/* [0] stage (1 channel registered, 2 link up, 3 the DSP's hello, negative: registration failed), [1] packets in, [2] data packets in,
 * [3] bad packets, [4] packets out, [5] sends refused, [6] locator requests, [7] locator answers, [8] the DSP's node, [9] services the
 * DSP announced, [10] link ups, [11] link downs, [12] data for ports we do not have, [13] the last locator request's service name
 * length | its first byte << 8, [14] RESUME_TX flow-control acks sent */
volatile int32_t native_qrtr_stats[16];
/* the services the DSP announced, as service:instance in hex */
char native_qrtr_text[96];

enum {kLocalNode = 1, kLocatorPort = 1};

static const char *const kAudio[] = {"avs/audio", NULL};
static const char *const kRoot[] = {"kernel/elf_loader", "diag/diag", NULL};
static const char *const kCharger[] = {"charger/charger", NULL};
static const char *const kGps[] = {"gps/gps_service", NULL};
static const char *const kSensors[] = {"sns/sensors", "qsh/sensors", "sensors/registry", NULL};
static const QcomPdDomain kDomains[] = {
    {"msm/adsp/audio_pd", 74, kAudio},   {"msm/adsp/root_pd", 74, NULL}, {"msm/adsp/charger_pd", 74, NULL},
    {"msm/adsp/sensor_pd", 74, NULL},    {"msm/cdsp/root_pd", 76, NULL}, {"msm/modem/root_pd", 180, kGps},
};
static const QcomPdDomain kDomainsAls[] = {
    {"msm/adsp/audio_pd", 74, kAudio},      {"msm/adsp/root_pd", 74, kRoot}, {"msm/adsp/charger_pd", 74, kCharger},
    {"msm/adsp/sensor_pd", 74, kSensors},   {"msm/cdsp/root_pd", 76, NULL},  {"msm/modem/root_pd", 180, kGps},
};

extern void sheng_als_attach(void) __attribute__((weak_import));
extern int sheng_als_enabled(void) __attribute__((weak_import));
extern void sheng_orient_attach(void) __attribute__((weak_import));
extern int sheng_orient_enabled(void) __attribute__((weak_import));
extern void sheng_tftp_attach(void) __attribute__((weak_import));
extern void sheng_fastrpc_start(void) __attribute__((weak_import));

static QcomQrtr gQrtr;
static ShengAdspChannel *gChannel;
static volatile uint32_t gServlocAns;

#define SHENG_QRTR_SERVICE_HOOKS 4u
static struct {
    QcomQrtrServiceEvent hook;
    void *context;
} gServiceHooks[SHENG_QRTR_SERVICE_HOOKS];

static void serviceHookDispatch(void *context, QcomQrtr *q, uint32_t service, uint32_t instance,
                                uint32_t node, uint32_t port, int added)
{
    (void)context;
    for (unsigned i = 0; i < SHENG_QRTR_SERVICE_HOOKS; ++i) {
        const QcomQrtrServiceEvent hook = gServiceHooks[i].hook;
        if (hook) hook(gServiceHooks[i].context, q, service, instance, node, port, added);
    }
}

static int send(void *context, const uint8_t *packet, uint32_t length)
{
    (void)context;
    return sheng_adsp_send(gChannel, packet, length) ? -1 : 0;
}

static void hex(char *out, unsigned *at, unsigned cap, uint32_t value)
{
    char digits[8];
    unsigned n = 0;
    do {digits[n++] = "0123456789abcdef"[value & 15]; value >>= 4;} while (value && n < 8);
    while (n && *at + 1 < cap) out[(*at)++] = digits[--n];
}

static void counters(void)
{
    native_qrtr_stats[1] = (int32_t)gQrtr.rx_packets;
    native_qrtr_stats[2] = (int32_t)gQrtr.rx_data;
    native_qrtr_stats[3] = (int32_t)gQrtr.rx_bad;
    native_qrtr_stats[4] = (int32_t)gQrtr.tx_packets;
    native_qrtr_stats[5] = (int32_t)gQrtr.tx_refused;
    native_qrtr_stats[8] = gQrtr.hello_received ? (int32_t)gQrtr.remote_node : -1;
    native_qrtr_stats[9] = (int32_t)gQrtr.remote_count;
    native_qrtr_stats[12] = (int32_t)gQrtr.rx_unrouted;
    native_qrtr_stats[14] = (int32_t)gQrtr.resumes_sent;
    if (gQrtr.hello_received && native_qrtr_stats[0] == 2) native_qrtr_stats[0] = 3;
    unsigned at = 0;
    const unsigned cap = sizeof native_qrtr_text;
    for (uint32_t i = 0; i < gQrtr.remote_count && at + 4 < cap; ++i) {
        if (at) native_qrtr_text[at++] = ' ';
        hex(native_qrtr_text, &at, cap, gQrtr.remote[i].service);
        if (at + 1 < cap) native_qrtr_text[at++] = ':';
        hex(native_qrtr_text, &at, cap, gQrtr.remote[i].instance);
    }
    native_qrtr_text[at] = 0;
}

static void locator(void *context, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from, const uint8_t *data, uint32_t length)
{
    (void)context;
    uint8_t answer[480];
    QcomQmiMessage m;
    uint32_t size = 0;
    native_qrtr_stats[6]++;
    if (!qcom_qmi_parse(data, length, &m)) {
        const uint8_t *name = qcom_qmi_tlv(&m, 0x01, &size);
        if (name) native_qrtr_stats[13] = (int32_t)(size | (size ? (uint32_t)name[0] << 8 : 0));
    }
    const int useAls = &sheng_als_enabled && sheng_als_enabled();
    const QcomPdDomain *domains = useAls ? kDomainsAls : kDomains;
    const unsigned count = useAls ? (unsigned)(sizeof kDomainsAls / sizeof kDomainsAls[0])
                                  : (unsigned)(sizeof kDomains / sizeof kDomains[0]);
    const uint32_t n = qcom_servloc_answer(domains, count, data, length, answer, sizeof answer);
    if (n && !qcom_qrtr_send_data(q, port, node, from, answer, n)) {
        native_qrtr_stats[7]++;
        __atomic_add_fetch(&gServlocAns, 1u, __ATOMIC_RELEASE);
    }
}

static void linkState(void *context, int up)
{
    (void)context;
    if (up) {
        native_qrtr_stats[10]++;
        /* a fresh link: forget the old one's hello and services, keep ours */
        gQrtr.hello_sent = gQrtr.hello_received = 0;
        gQrtr.remote_count = 0;
        gQrtr.remote_node = QCOM_QRTR_NODE_BROADCAST;
        native_qrtr_stats[0] = 2;
        qcom_qrtr_start(&gQrtr);
    } else {
        native_qrtr_stats[11]++;
        native_qrtr_stats[0] = 1;
    }
    counters();
}

static void linkReceive(void *context, const uint8_t *data, uint32_t length)
{
    (void)context;
    qcom_qrtr_receive(&gQrtr, data, length);
    counters();
}

int sheng_qrtr_register_port(uint32_t service, uint32_t instance, uint32_t port, QcomQrtrReceive receive, void *context)
{
    return qcom_qrtr_add_service(&gQrtr, service, instance, port, receive, context);
}

int sheng_qrtr_send_data(uint32_t from_port, uint32_t node, uint32_t port, const uint8_t *data, uint32_t length)
{
    return qcom_qrtr_send_data(&gQrtr, from_port, node, port, data, length);
}

int sheng_qrtr_find_remote(uint32_t service, uint32_t *node_out, uint32_t *port_out)
{
    const int idx = qcom_qrtr_find_remote(&gQrtr, service);
    if (idx < 0) return -1;
    if (node_out) *node_out = gQrtr.remote[idx].node;
    if (port_out) *port_out = gQrtr.remote[idx].port;
    return 0;
}

void sheng_qrtr_set_service_hook(QcomQrtrServiceEvent hook, void *context)
{
    if (!hook) {
        for (unsigned i = 0; i < SHENG_QRTR_SERVICE_HOOKS; ++i) {
            gServiceHooks[i].hook = NULL;
            gServiceHooks[i].context = NULL;
        }
        qcom_qrtr_set_service_hook(&gQrtr, NULL, NULL);
        return;
    }
    unsigned slot = SHENG_QRTR_SERVICE_HOOKS;
    for (unsigned i = 0; i < SHENG_QRTR_SERVICE_HOOKS; ++i) {
        if (gServiceHooks[i].hook == hook && gServiceHooks[i].context == context) return;
        if (!gServiceHooks[i].hook && slot == SHENG_QRTR_SERVICE_HOOKS) slot = i;
    }
    if (slot == SHENG_QRTR_SERVICE_HOOKS) slot = SHENG_QRTR_SERVICE_HOOKS - 1u;
    gServiceHooks[slot].hook = hook;
    gServiceHooks[slot].context = context;
    qcom_qrtr_set_service_hook(&gQrtr, serviceHookDispatch, NULL);
}

void sheng_qrtr_set_data_hook(QcomQrtrReceive hook, void *context)
{
    qcom_qrtr_set_data_hook(&gQrtr, hook, context);
}

uint32_t sheng_qrtr_servloc_answered(void)
{
    return __atomic_load_n(&gServlocAns, __ATOMIC_ACQUIRE);
}

QcomQrtr *sheng_qrtr_handle(void)
{
    return &gQrtr;
}

void sheng_qrtr_start(void)
{
    static const ShengAdspClient client = {linkState, linkReceive};
    __atomic_store_n(&gServlocAns, 0u, __ATOMIC_RELEASE);
    qcom_qrtr_init(&gQrtr, kLocalNode, send, NULL);
    qcom_qrtr_add_service(&gQrtr, QCOM_SERVLOC_SERVICE, QCOM_SERVLOC_INSTANCE, kLocatorPort, locator, NULL);
    if (&sheng_als_attach) sheng_als_attach();
    if (&sheng_orient_attach) sheng_orient_attach();
    if ((&sheng_als_enabled && sheng_als_enabled()) ||
        (&sheng_orient_enabled && sheng_orient_enabled())) {
        if (&sheng_tftp_attach) sheng_tftp_attach();
        if (&sheng_fastrpc_start) sheng_fastrpc_start();
    }
    gChannel = sheng_adsp_channel("IPCRTR", 1200, 8, 0, &client, NULL);
    native_qrtr_stats[0] = gChannel ? 1 : -1;
}
