/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* macOS PAM module for Xiaomi Pad 6S Pro (sheng, SM8550) side fingerprint sensor.
 * Enables one-touch fingerprint authentication for `sudo` via /etc/pam.d/sudo_local:
 *   auth       sufficient     /usr/local/lib/pam/pam_sheng_fp.so
 *
 * Build on macOS arm64:
 *   clang -Wall -Wextra -Werror -O2 -arch arm64 -bundle -Ipackage \
 *     scripts/fp/pam_sheng_fp.c -lpam -o /tmp/pam_sheng_fp.so
 */
#include <errno.h>
#include <fcntl.h>
#include <security/pam_appl.h>
#include <security/pam_modules.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/kern_control.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sys_domain.h>
#include <unistd.h>
#include "ShengFingerprint.h"

#define FP_DB_DIR          "/var/db/sheng-fp"
#define FP_DB_PATH         "/var/db/sheng-fp/db.bin"
#define FP_SUDO_DISABLED   "/var/db/sheng-fp/sudo_disabled"
#define FP_DEFAULT_GID     1u
#define FP_TIMEOUT_MS      10000u
#define FP_MAX_ATTEMPTS    3u

#define BIO_CMD_SET_ACTIVE_GID  20u
#define DB_CMD_TRANSFER_START   14u
#define DB_CMD_TRANSFER_CANCEL  15u
#define DB_CMD_READ_CHUNK       16u
#define DB_CMD_WRITE_CHUNK      17u

static int fp_open_ctl(void)
{
    int fd = socket(PF_SYSTEM, SOCK_DGRAM, SYSPROTO_CONTROL);
    if (fd < 0) return -1;
    struct ctl_info info;
    memset(&info, 0, sizeof(info));
    strlcpy(info.ctl_name, SHENG_FP_CTL_NAME, sizeof(info.ctl_name));
    if (ioctl(fd, CTLIOCGINFO, &info) < 0) {
        close(fd);
        return -1;
    }
    struct sockaddr_ctl addr;
    memset(&addr, 0, sizeof(addr));
    addr.sc_len = sizeof(addr);
    addr.sc_family = AF_SYSTEM;
    addr.ss_sysaddr = AF_SYS_CONTROL;
    addr.sc_id = info.ctl_id;
    addr.sc_unit = 0;
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int fp_get_status(int fd, ShengFpCtlStatus *st)
{
    socklen_t len = sizeof(*st);
    memset(st, 0, sizeof(*st));
    return getsockopt(fd, SYSPROTO_CONTROL, SHENG_FP_CTL_GET_STATUS, st, &len) == 0 ? 0 : -1;
}

static int fp_send_ta(int fd, uint8_t *payload, uint32_t payload_len, int32_t *ta_status_out)
{
    if (payload_len < SHENG_FP_CTL_MIN_CMD_BYTES || payload_len > SHENG_FP_CTL_MAX_CMD_BYTES)
        return -1;
    const size_t req_len = SHENG_FP_CTL_REQ_HDR_BYTES + (size_t)payload_len;
    const size_t rsp_cap = SHENG_FP_CTL_RSP_HDR_BYTES + (size_t)payload_len;
    uint8_t *req = (uint8_t *)malloc(req_len);
    uint8_t *rsp = (uint8_t *)malloc(rsp_cap);
    if (!req || !rsp) {
        free(req);
        free(rsp);
        return -1;
    }
    sheng_fp_put_le32(req, payload_len);
    memcpy(req + SHENG_FP_CTL_REQ_HDR_BYTES, payload, payload_len);
    ssize_t s = send(fd, req, req_len, 0);
    ssize_t r = (s == (ssize_t)req_len) ? recv(fd, rsp, rsp_cap, 0) : -1;
    int32_t ta_status = -1;
    uint32_t rlen = 0;
    int ok = 0;
    if (r >= (ssize_t)SHENG_FP_CTL_RSP_HDR_BYTES &&
        sheng_fp_ctl_parse_rsp_hdr(rsp, (size_t)r, &ta_status, &rlen) == 0 &&
        rlen <= payload_len) {
        memcpy(payload, rsp + SHENG_FP_CTL_RSP_HDR_BYTES, rlen);
        if (ta_status_out) *ta_status_out = ta_status;
        ok = 1;
    }
    free(req);
    free(rsp);
    return ok ? 0 : -1;
}

static int ta_cmd(int fd, uint32_t target, uint32_t cmd, uint8_t *buf, uint32_t size, int32_t *st)
{
    sheng_fp_pack_ta_cmd(buf, size, target, cmd, size);
    return fp_send_ta(fd, buf, size, st);
}

static int ta_cmd_param(int fd, uint32_t target, uint32_t cmd, uint32_t p10, uint8_t *buf, uint32_t size, int32_t *st)
{
    sheng_fp_pack_ta_cmd(buf, size, target, cmd, size);
    sheng_fp_put_le32(buf + 0x10, p10);
    return fp_send_ta(fd, buf, size, st);
}

static int fp_load_db(int fd, const char *db_path)
{
    uint8_t buf[SHENG_FP_TA_BIO_MIN_SIZE];
    int32_t st = -1;
    if (ta_cmd(fd, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_INIT, buf, sizeof(buf), &st) != 0)
        return -1;
    struct stat sb;
    if (stat(db_path, &sb) != 0 || sb.st_size <= 0 || sb.st_size > (off_t)(SHENG_FP_CTL_MAX_CMD_BYTES - 0x100u))
        return -1;
    FILE *fp = fopen(db_path, "rb");
    if (!fp) return -1;
    uint32_t total = (uint32_t)sb.st_size;
    uint8_t *blob = (uint8_t *)malloc(total);
    if (!blob || fread(blob, 1, total, fp) != total) {
        free(blob);
        fclose(fp);
        return -1;
    }
    fclose(fp);

    (void)ta_cmd(fd, SHENG_FP_TA_TARGET_DB, DB_CMD_TRANSFER_CANCEL, buf, sizeof(buf), &st);
    sheng_fp_pack_ta_cmd(buf, sizeof(buf), SHENG_FP_TA_TARGET_DB, DB_CMD_TRANSFER_START, sizeof(buf));
    sheng_fp_put_le32(buf + 0x18, 1u);
    sheng_fp_put_le32(buf + 0x1c, total);
    int ok = 0;
    if (fp_send_ta(fd, buf, sizeof(buf), &st) == 0 && st == 0) {
        uint32_t cmd_sz = (total + 0x20u < SHENG_FP_TA_DB_MIN_SIZE) ? SHENG_FP_TA_DB_MIN_SIZE : (total + 0x20u);
        uint8_t *wbuf = (uint8_t *)calloc(1, cmd_sz);
        if (wbuf) {
            sheng_fp_pack_ta_cmd(wbuf, cmd_sz, SHENG_FP_TA_TARGET_DB, DB_CMD_WRITE_CHUNK, cmd_sz);
            sheng_fp_put_le32(wbuf + 0x14, total);
            memcpy(wbuf + 0x18, blob, total);
            if (fp_send_ta(fd, wbuf, cmd_sz, &st) == 0 && st == 0) ok = 1;
            free(wbuf);
        }
    }
    free(blob);
    if (!ok) return -1;
    if (ta_cmd_param(fd, SHENG_FP_TA_TARGET_BIO, BIO_CMD_SET_ACTIVE_GID, FP_DEFAULT_GID, buf, sizeof(buf), &st) != 0 || st != 0)
        return -1;
    return 0;
}

static void fp_save_db(int fd, const char *db_path)
{
    uint8_t buf[SHENG_FP_TA_DB_MIN_SIZE];
    int32_t st = -1;
    if (ta_cmd(fd, SHENG_FP_TA_TARGET_DB, SHENG_FP_TA_DB_GET_WRAPPED_SIZE, buf, sizeof(buf), &st) != 0 || st != 0)
        return;
    uint32_t total = sheng_fp_get_le32(buf + 0x14);
    if (total == 0 || total > SHENG_FP_CTL_MAX_CMD_BYTES - 0x100u) return;
    (void)ta_cmd(fd, SHENG_FP_TA_TARGET_DB, DB_CMD_TRANSFER_CANCEL, buf, sizeof(buf), &st);
    sheng_fp_pack_ta_cmd(buf, sizeof(buf), SHENG_FP_TA_TARGET_DB, DB_CMD_TRANSFER_START, sizeof(buf));
    sheng_fp_put_le32(buf + 0x18, 0u);
    sheng_fp_put_le32(buf + 0x1c, total);
    if (fp_send_ta(fd, buf, sizeof(buf), &st) != 0 || st != 0) return;
    uint32_t cmd_sz = (total + 0x20u < SHENG_FP_TA_DB_MIN_SIZE) ? SHENG_FP_TA_DB_MIN_SIZE : (total + 0x20u);
    uint8_t *rbuf = (uint8_t *)calloc(1, cmd_sz);
    if (!rbuf) return;
    sheng_fp_pack_ta_cmd(rbuf, cmd_sz, SHENG_FP_TA_TARGET_DB, DB_CMD_READ_CHUNK, cmd_sz);
    sheng_fp_put_le32(rbuf + 0x14, total);
    if (fp_send_ta(fd, rbuf, cmd_sz, &st) == 0 && st == 0) {
        mkdir(FP_DB_DIR, 0700);
        int outfd = open(db_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (outfd >= 0) {
            (void)write(outfd, rbuf + 0x18, total);
            close(outfd);
        }
    }
    free(rbuf);
}

static void pam_say(pam_handle_t *pamh, const char *text)
{
    const struct pam_conv *conv = NULL;
    if (pam_get_item(pamh, PAM_CONV, (const void **)&conv) != PAM_SUCCESS || !conv || !conv->conv)
        return;
    struct pam_message msg;
    msg.msg_style = PAM_TEXT_INFO;
    msg.msg = (char *)text;
    const struct pam_message *msgs[1] = { &msg };
    struct pam_response *resp = NULL;
    (void)conv->conv(1, msgs, &resp, conv->appdata_ptr);
    if (resp) {
        free(resp->resp);
        free(resp);
    }
}

PAM_EXTERN int pam_sm_authenticate(pam_handle_t *pamh, int flags, int argc, const char **argv)
{
    (void)flags;
    (void)argc;
    (void)argv;

    struct stat sb;
    if (stat(FP_SUDO_DISABLED, &sb) == 0) return PAM_IGNORE;
    if (stat(FP_DB_PATH, &sb) != 0 || sb.st_size <= 0) return PAM_IGNORE;

    int fd = fp_open_ctl();
    if (fd < 0) return PAM_IGNORE;

    if (fp_load_db(fd, FP_DB_PATH) != 0) {
        close(fd);
        return PAM_IGNORE;
    }

    uint8_t sbuf[SHENG_FP_TA_SENSOR_MIN_SIZE];
    uint8_t bbuf[SHENG_FP_TA_BIO_MIN_SIZE];
    int32_t st = -1;

    pam_say(pamh, "Touch the side fingerprint sensor to authenticate...");

    for (unsigned attempt = 0; attempt < FP_MAX_ATTEMPTS; ++attempt) {
        if (ta_cmd(fd, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_BEGIN_IDENTIFY, bbuf, sizeof(bbuf), &st) != 0 || st != 0)
            break;
        ShengFpCtlStatus st0;
        if (fp_get_status(fd, &st0) != 0) break;
        if (ta_cmd(fd, SHENG_FP_TA_TARGET_SENSOR, SHENG_FP_TA_SENSOR_WAKEUP_SETUP, sbuf, sizeof(sbuf), &st) != 0 || st != 0)
            break;

        int detected = 0;
        for (unsigned elapsed = 0; elapsed < FP_TIMEOUT_MS; elapsed += 25u) {
            ShengFpCtlStatus cur;
            if (fp_get_status(fd, &cur) == 0 && (cur.irq_level != 0 || cur.irq_edges != st0.irq_edges)) {
                detected = 1;
                break;
            }
            usleep(25000);
        }
        if (!detected) break;

        if (ta_cmd(fd, SHENG_FP_TA_TARGET_SENSOR, SHENG_FP_TA_SENSOR_CAPTURE_IMAGE, sbuf, sizeof(sbuf), &st) != 0)
            break;
        if (st != 0) {
            usleep(150000);
            continue;
        }
        if (ta_cmd(fd, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_IDENTIFY, bbuf, sizeof(bbuf), &st) != 0)
            break;

        uint32_t matched = sheng_fp_get_le32(bbuf + 0x30);
        if (st == 0 && matched == 1u) {
            int32_t ust = -1;
            if (ta_cmd(fd, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_IDENTIFY_UPDATE, bbuf, sizeof(bbuf), &ust) == 0 &&
                ust == 0 && sheng_fp_get_le32(bbuf + 0x10) == 1u) {
                fp_save_db(fd, FP_DB_PATH);
            }
            close(fd);
            return PAM_SUCCESS;
        }
        if (attempt + 1u < FP_MAX_ATTEMPTS) {
            pam_say(pamh, "Fingerprint not recognized, try again...");
            for (unsigned w = 0; w < 2000u; w += 50u) {
                if (ta_cmd(fd, SHENG_FP_TA_TARGET_SENSOR, SHENG_FP_TA_SENSOR_CHECK_LOST, sbuf, sizeof(sbuf), &st) == 0 && st == 1)
                    break;
                usleep(50000);
            }
            usleep(150000);
        }
    }

    close(fd);
    return PAM_IGNORE;
}

PAM_EXTERN int pam_sm_setcred(pam_handle_t *pamh, int flags, int argc, const char **argv)
{
    (void)pamh;
    (void)flags;
    (void)argc;
    (void)argv;
    return PAM_SUCCESS;
}
