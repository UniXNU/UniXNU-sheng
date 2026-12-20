/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* TFTP-over-QRTR (svc 4096) binding for SM8550 ADSP sensor_pd remote filesystem.
 * Wired by ShengQrtr.c only when boot-arg als!=0. */
#include <stddef.h>
#include "QcomTftpQrtr.h"

extern int  sheng_qrtr_register_port(uint32_t service, uint32_t instance, uint32_t port,
                                     QcomQrtrReceive receive, void *context) __attribute__((weak_import));
extern void sheng_qrtr_set_data_hook(QcomQrtrReceive hook, void *context) __attribute__((weak_import));
extern QcomQrtr *sheng_qrtr_handle(void) __attribute__((weak_import));

extern int  sheng_sns_host_read(const char *path, uint8_t **out_buf, uint32_t *out_len) __attribute__((weak_import));
extern int  sheng_sns_host_write(const char *path, const uint8_t *buf, uint32_t len) __attribute__((weak_import));
extern void sheng_sns_host_free(uint8_t *buf) __attribute__((weak_import));

volatile int32_t native_tftp_stats[8]; /* [0]attached, [1]rrq, [2]wrq, [3]served, [4]enoent, [5]rx_pkts */

static QcomTftpServer gTftp;

static int tftp_read_cb(void *ctx, const char *req_path, uint8_t **out_buf, uint32_t *out_len)
{
    (void)ctx;
    if (!&sheng_sns_host_read) return -1;
    return sheng_sns_host_read(req_path, out_buf, out_len);
}

static int tftp_write_cb(void *ctx, const char *req_path, const uint8_t *buf, uint32_t len)
{
    (void)ctx;
    if (!&sheng_sns_host_write) return -1;
    return sheng_sns_host_write(req_path, buf, len);
}

static void tftp_free_cb(void *ctx, uint8_t *buf)
{
    (void)ctx;
    if (&sheng_sns_host_free) sheng_sns_host_free(buf);
}

static void tftp_sync_stats(void)
{
    native_tftp_stats[1] = (int32_t)gTftp.rrq_count;
    native_tftp_stats[2] = (int32_t)gTftp.wrq_count;
    native_tftp_stats[3] = (int32_t)gTftp.served_count;
    native_tftp_stats[4] = (int32_t)gTftp.enoent_count;
}

static void tftp_rx(void *ctx, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from_port,
                    const uint8_t *data, uint32_t length)
{
    (void)ctx;
    (void)q;
    if ((port >= QCOM_TFTP_LISTEN_PORT0 && port < QCOM_TFTP_PORT_MIN) ||
        (port >= QCOM_TFTP_PORT_MIN && port <= QCOM_TFTP_PORT_MAX)) {
        native_tftp_stats[5]++;
        qcom_tftp_on_packet(&gTftp, port, node, from_port, data, length);
        tftp_sync_stats();
    }
}

void sheng_tftp_attach(void)
{
    if (!&sheng_qrtr_handle || !&sheng_qrtr_register_port) return;
    QcomQrtr *q = sheng_qrtr_handle();
    if (!q) return;

    qcom_tftp_init(&gTftp, q, tftp_read_cb, tftp_free_cb, NULL, NULL);
    qcom_tftp_set_write_cb(&gTftp, tftp_write_cb);

    /* Match libqrtr (instance << 8) | version=1 encoding plus raw instances 0 and 2. */
    (void)sheng_qrtr_register_port(QCOM_TFTP_SVC_ID, 0x0001u, QCOM_TFTP_LISTEN_PORT0, tftp_rx, NULL);
    (void)sheng_qrtr_register_port(QCOM_TFTP_SVC_ID, 0x0101u, QCOM_TFTP_LISTEN_PORT1, tftp_rx, NULL);
    (void)sheng_qrtr_register_port(QCOM_TFTP_SVC_ID, 0x0201u, QCOM_TFTP_LISTEN_PORT2, tftp_rx, NULL);
    (void)sheng_qrtr_register_port(QCOM_TFTP_SVC_ID, 0x0301u, QCOM_TFTP_LISTEN_PORT3, tftp_rx, NULL);
    (void)sheng_qrtr_register_port(QCOM_TFTP_SVC_ID, 0x0000u, QCOM_TFTP_LISTEN_PORT0 + 1u, tftp_rx, NULL);
    (void)sheng_qrtr_register_port(QCOM_TFTP_SVC_ID, 0x0002u, QCOM_TFTP_LISTEN_PORT2 + 1u, tftp_rx, NULL);

    if (&sheng_qrtr_set_data_hook) sheng_qrtr_set_data_hook(tftp_rx, NULL);
    native_tftp_stats[0] = 1;
}
