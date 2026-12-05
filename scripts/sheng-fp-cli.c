/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Userspace root CLI for Xiaomi Pad 6S Pro (sheng, SM8550) FPC1020 QSEE fpcsheng TA via org.unixnu.fingerprint.
 * Build on macOS (host or target):
 *   clang -Wall -Wextra -Werror -O2 -Ipackage scripts/sheng-fp-cli.c -o /tmp/sheng-fp-cli
 * Run as root on the tablet:
 *   sudo ./sheng-fp-cli status
 *   sudo ./sheng-fp-cli version
 *   sudo ./sheng-fp-cli otp
 *   sudo ./sheng-fp-cli bio-init
 *   sudo ./sheng-fp-cli wait-finger [timeout_ms]
 *   sudo ./sheng-fp-cli enroll [db_path]
 *   sudo ./sheng-fp-cli identify [timeout_ms] [db_path]
 *   sudo ./sheng-fp-cli list [db_path]
 *   sudo ./sheng-fp-cli delete <fid> [db_path]
 *   sudo ./sheng-fp-cli raw <target_hex> <cmd_dec> <size_dec> [off_hex:val_hex ...]
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/kern_control.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sys_domain.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#include "ShengFingerprint.h"
#include "fp/FingerprintDb.h"
#include "fp/FingerprintPolicy.h"
#include "fp/FingerprintBio.h"
#include "fp/FingerprintEnroll.h"

#define DEFAULT_DB_DIR       "/var/db/sheng-fp"
#define DEFAULT_DB_PATH      "/var/db/sheng-fp/db.bin"
#define DEFAULT_GK_SECRET    "/var/db/sheng-fp/gk_secret.bin"
#define DEFAULT_GK_HANDLE    "/var/db/sheng-fp/gk_handle.bin"
#define DEFAULT_GID          1u
static volatile sig_atomic_t fp_cancel_requested;
static pid_t fp_parent_pid;
static void fp_cancel_signal(int number) {(void)number;fp_cancel_requested=1;}
static void fp_install_cancel_signals(void) {fp_parent_pid=getppid();signal(SIGTERM,fp_cancel_signal);signal(SIGINT,fp_cancel_signal);}
static int fp_cancelled(void) {return fp_cancel_requested||(fp_parent_pid>1&&getppid()!=fp_parent_pid);}

/* Verified fpcsheng.mbn bio/db_blob/hw_auth command IDs from PT_LOAD#1 disassembly */
#define BIO_CMD_GET_INDICES     8u
#define BIO_CMD_SET_ACTIVE_GID  20u
#define DB_CMD_TRANSFER_START   14u
#define DB_CMD_TRANSFER_CANCEL  15u
#define DB_CMD_READ_CHUNK       16u
#define DB_CMD_WRITE_CHUNK      17u
#define HW_AUTH_TARGET          3u
#define HW_AUTH_CMD_GET_CHAL    2u
#define HW_AUTH_CMD_SET_HAT     3u
#define HW_AUTH_CMD_SET_KEY     5u

/* Verified keymint.mbn (keymaster64) command IDs from PT_LOAD#1 disassembly */
#define KM_CMD_GET_AUTH_KEY     0x00000205u
#define KM_CMD_GK_ENROLL        0x00021001u
#define KM_CMD_GK_VERIFY        0x00021002u
#define KM_AUTH_TYPE_FP         2u
#define SHENG_GK_MACOS_UID      10001u /* dedicated macOS slot in KMBT; never touches Android uid=0 */

static int fp_open(void)
{
    int fd = socket(PF_SYSTEM, SOCK_DGRAM, SYSPROTO_CONTROL);
    if (fd < 0) {
        perror("socket(PF_SYSTEM, SYSPROTO_CONTROL)");
        return -1;
    }
    struct ctl_info info;
    memset(&info, 0, sizeof(info));
    strlcpy(info.ctl_name, SHENG_FP_CTL_NAME, sizeof(info.ctl_name));
    if (ioctl(fd, CTLIOCGINFO, &info) < 0) {
        fprintf(stderr, "CTLIOCGINFO(%s) failed: %s (is fingerprint=1 kernel running as root?)\n",
                SHENG_FP_CTL_NAME, strerror(errno));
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
        fprintf(stderr, "connect(%s) failed: %s\n", SHENG_FP_CTL_NAME, strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static int fp_get_status(int fd, ShengFpCtlStatus *st)
{
    socklen_t len = sizeof(*st);
    memset(st, 0, sizeof(*st));
    if (getsockopt(fd, SYSPROTO_CONTROL, SHENG_FP_CTL_GET_STATUS, st, &len) < 0) {
        perror("getsockopt(SHENG_FP_CTL_GET_STATUS)");
        return -1;
    }
    return 0;
}

static int fp_send_ta(int fd, uint8_t *payload, uint32_t payload_len, int32_t *ta_status_out)
{
    if (payload_len < SHENG_FP_CTL_MIN_CMD_BYTES || payload_len > SHENG_FP_CTL_MAX_CMD_BYTES) {
        fprintf(stderr, "invalid payload_len=%u\n", payload_len);
        return -1;
    }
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

    ssize_t sent = send(fd, req, req_len, 0);
    if (sent != (ssize_t)req_len) {
        fprintf(stderr, "send(%zu) failed: sent=%zd errno=%s\n", req_len, sent, strerror(errno));
        free(req);
        free(rsp);
        return -1;
    }
    ssize_t recvd = recv(fd, rsp, rsp_cap, 0);
    if (recvd < (ssize_t)SHENG_FP_CTL_RSP_HDR_BYTES) {
        fprintf(stderr, "recv failed: recvd=%zd errno=%s\n", recvd, strerror(errno));
        free(req);
        free(rsp);
        return -1;
    }
    int32_t ta_status = -1;
    uint32_t rsp_payload_len = 0;
    if (sheng_fp_ctl_parse_rsp_hdr(rsp, (size_t)recvd, &ta_status, &rsp_payload_len) != 0 ||
        rsp_payload_len > payload_len) {
        fprintf(stderr, "malformed response frame: recvd=%zd rsp_payload_len=%u\n", recvd, rsp_payload_len);
        free(req);
        free(rsp);
        return -1;
    }
    memcpy(payload, rsp + SHENG_FP_CTL_RSP_HDR_BYTES, rsp_payload_len);
    if (ta_status_out) *ta_status_out = ta_status;
    free(req);
    free(rsp);
    return 0;
}

static void dump_words(const uint8_t *buf, uint32_t len, uint32_t max_bytes)
{
    uint32_t n = len < max_bytes ? len : max_bytes;
    for (uint32_t off = 0; off + 4 <= n; off += 16) {
        printf("  +%03x:", off);
        for (uint32_t j = 0; j < 16 && off + j + 4 <= n; j += 4) {
            printf(" %08x", sheng_fp_get_le32(buf + off + j));
        }
        printf("\n");
    }
}

static void print_status(const ShengFpCtlStatus *st)
{
    printf("version=%u stage=%d qsee_stage=%d powered=%u resets=%u irq_lvl=%u irq_edges=%u err=%u\n",
           st->version, st->stage, st->qsee_stage, st->powered, st->reset_count,
           st->irq_level, st->irq_edges, st->last_error);
    printf("qsee_err=%d qsee_res=0x%x ta_obj=0x%x fw_bytes=%u cmd_buf_bytes=%u vrc=0x%x src=0x%x\n",
           st->qsee_err, st->qsee_res, st->qsee_ta_obj, st->qsee_fw_bytes,
           st->cmd_buf_bytes, (uint32_t)st->ta_ver_rc, (uint32_t)st->ta_sensor_rc);
    printf("ta_ver=%s\n", st->ta_ver[0] ? st->ta_ver : "-");
}

static int ta_cmd(int fd, uint32_t target, uint32_t cmd, uint8_t *buf, uint32_t size, int32_t *status_out)
{
    sheng_fp_pack_ta_cmd(buf, size, target, cmd, size);
    return fp_send_ta(fd, buf, size, status_out);
}

static int ta_cmd_param(int fd, uint32_t target, uint32_t cmd, uint32_t p10, uint8_t *buf, uint32_t size, int32_t *status_out)
{
    sheng_fp_pack_ta_cmd(buf, size, target, cmd, size);
    sheng_fp_put_le32(buf + 0x10, p10);
    return fp_send_ta(fd, buf, size, status_out);
}

static int run_simple_cmd(int fd, const char *label, uint32_t target, uint32_t cmd, uint32_t size)
{
    uint8_t *buf = (uint8_t *)calloc(1, size);
    if (!buf) return 1;
    int32_t ta_status = -1;
    int rc = ta_cmd(fd, target, cmd, buf, size, &ta_status);
    if (rc == 0) {
        printf("%s: ta_status=%d (0x%x) inner_rc=%d (0x%x)\n",
               label, ta_status, (uint32_t)ta_status,
               (int32_t)sheng_fp_get_le32(buf + 0x08), sheng_fp_get_le32(buf + 0x08));
        dump_words(buf, size, 0x40);
    }
    free(buf);
    return rc != 0;
}

static uint64_t monotonic_ms(void) {
    struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u;
}

static int wait_finger_down_and_capture(int fd, unsigned timeout_ms, int quiet)
{
    uint8_t buf[SHENG_FP_TA_SENSOR_MIN_SIZE];
    int32_t st_rc = -1;
    ShengFpCtlStatus st0;
    if (fp_get_status(fd, &st0) != 0) return -1;
    if (ta_cmd(fd, SHENG_FP_TA_TARGET_SENSOR, SHENG_FP_TA_SENSOR_WAKEUP_SETUP, buf, sizeof(buf), &st_rc) != 0 || st_rc != 0) {
        fprintf(stderr, "wakeup_setup failed: ta_status=%d (0x%x)\n", st_rc, (uint32_t)st_rc);
        return -1;
    }
    /* UI telemetry only. Never used as an authentication receipt. */
    fprintf(stderr, "SHENG_FP_UI waiting\n");
    fflush(stderr);
    int detected = 0;
    uint64_t started = monotonic_ms();
    while (monotonic_ms() - started < timeout_ms) {
        if(fp_cancelled())return -2;
        ShengFpCtlStatus cur;
        if (fp_get_status(fd, &cur) == 0 && (cur.irq_level != 0 || cur.irq_edges != st0.irq_edges)) {
            if (!quiet) printf("  [IRQ %llu ms] ", (unsigned long long)(monotonic_ms() - started));
            detected = 1;
            break;
        }
        usleep(25000);
    }
    if (!detected) return 1; /* timeout */
    if (ta_cmd(fd, SHENG_FP_TA_TARGET_SENSOR, SHENG_FP_TA_SENSOR_CAPTURE_IMAGE, buf, sizeof(buf), &st_rc) != 0) {
        return -1;
    }
    if (st_rc != 0) {
        if (!quiet) printf("capture_image rc=%d (0x%x)\n", st_rc, (uint32_t)st_rc);
        return 2; /* retryable capture error */
    }
    fprintf(stderr, "SHENG_FP_UI processing\n");
    fflush(stderr);
    return 0;
}

static int wait_finger_up(int fd, unsigned max_ms)
{
    uint8_t buf[SHENG_FP_TA_SENSOR_MIN_SIZE];
    int32_t st_rc = -1;
    uint64_t started = monotonic_ms();
    while (monotonic_ms() - started < max_ms) {
        if(fp_cancelled())return -1;
        if (ta_cmd(fd, SHENG_FP_TA_TARGET_SENSOR, SHENG_FP_TA_SENSOR_CHECK_LOST, buf, sizeof(buf), &st_rc) == 0) {
            /* Verified on live wmf12: check_finger_lost returns 1 when finger is lifted/lost, 0 while present */
            if (st_rc == 1) return 0;
        }
        usleep(50000);
    }
    return 1;
}

static int ensure_bio_ready(int fd, const char *db_path)
{
    uint8_t buf[SHENG_FP_TA_BIO_MIN_SIZE];
    int32_t st = -1;
    if (sheng_fp_bio_ready(fd, fp_send_ta) != 0) return -1;
    if (db_path) {
        struct stat sb;
        if (stat(db_path, &sb) == 0) {
            if (sb.st_size <= 0 || sb.st_size > SHENG_FP_DB_MAX_BYTES) {
                fprintf(stderr, "invalid encrypted DB size\n"); return -1;
            }
            uint32_t total = (uint32_t)sb.st_size;
            uint8_t *blob = (uint8_t *)malloc(total);
            FILE *fp = fopen(db_path, "rb");
            if (!blob || !fp) { free(blob); if (fp) fclose(fp); return -1; }
            int ok = fread(blob, 1, total, fp) == total;
            fclose(fp);
            if (ok) ok = sheng_fp_db_transfer(fd, blob, total, 1, fp_send_ta) == 0;
            free(blob);
            if (!ok) { fprintf(stderr, "encrypted DB load failed\n"); return -1; }
        } else if (errno != ENOENT) { perror("stat(db_path)"); return -1; }
    }
    /* Always set active GID = 1 */
    if (ta_cmd_param(fd, SHENG_FP_TA_TARGET_BIO, BIO_CMD_SET_ACTIVE_GID, DEFAULT_GID, buf, sizeof(buf), &st) != 0 || st != 0) {
        fprintf(stderr, "set_active_gid(%u) failed: ta_status=%d (0x%x)\n", DEFAULT_GID, st, (uint32_t)st);
        return -1;
    }
    return 0;
}

static int save_encrypted_db(int fd, const char *db_path)
{
    uint8_t buf[SHENG_FP_TA_DB_MIN_SIZE];
    int32_t st = -1;
    if (ta_cmd(fd, SHENG_FP_TA_TARGET_DB, SHENG_FP_TA_DB_GET_WRAPPED_SIZE, buf, sizeof(buf), &st) != 0 || st != 0) {
        fprintf(stderr, "get_wrapped_size failed: ta_status=%d (0x%x)\n", st, (uint32_t)st);
        return -1;
    }
    uint32_t total = sheng_fp_get_le32(buf + 0x14);
    if (total == 0 || total > SHENG_FP_DB_MAX_BYTES) {
        fprintf(stderr, "unexpected wrapped DB size=%u\n", total);
        return -1;
    }
    uint8_t *blob = (uint8_t *)malloc(total);
    if (!blob) return -1;
    if (sheng_fp_db_transfer(fd, blob, total, 0, fp_send_ta) != 0) {
        fprintf(stderr, "chunked DB export failed; existing DB retained\n"); free(blob); return -1;
    }
    mkdir(DEFAULT_DB_DIR, 0700);
    int stored = sheng_fp_db_store(db_path, blob, total);
    free(blob);
    if (stored) { perror("save encrypted DB"); return -1; }
    printf("Saved TrustZone-encrypted fingerprint DB (%u bytes) to %s\n", total, db_path);
    return 0;
}

static int cmd_list(int fd, const char *db_path)
{
    if (ensure_bio_ready(fd, db_path) != 0) return 1;
    uint8_t buf[SHENG_FP_TA_BIO_MIN_SIZE];
    int32_t st = -1;
    if (ta_cmd_param(fd, SHENG_FP_TA_TARGET_BIO, BIO_CMD_GET_INDICES, 16u, buf, sizeof(buf), &st) != 0 || st != 0) {
        fprintf(stderr, "get_indices failed: ta_status=%d (0x%x)\n", st, (uint32_t)st);
        return 1;
    }
    uint32_t count = sheng_fp_get_le32(buf + 0x10);
    printf("Enrolled fingerprints (gid=%u): %u\n", DEFAULT_GID, count);
    for (uint32_t i = 0; i < count && 0x18u + i * 4u + 4u <= sizeof(buf); ++i) {
        printf("  [%u] fid=%u (0x%08x)\n", i, sheng_fp_get_le32(buf + 0x18 + i * 4),
               sheng_fp_get_le32(buf + 0x18 + i * 4));
    }
    return 0;
}

static int cmd_delete(int fd, uint32_t fid, const char *db_path)
{
    if (ensure_bio_ready(fd, db_path) != 0) return 1;
    uint8_t buf[SHENG_FP_TA_BIO_MIN_SIZE];
    int32_t st = -1;
    if (ta_cmd_param(fd, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_DELETE_FP, fid, buf, sizeof(buf), &st) != 0 || st != 0) {
        fprintf(stderr, "delete_fingerprint(%u) failed: ta_status=%d (0x%x)\n", fid, st, (uint32_t)st);
        return 1;
    }
    printf("Deleted fid=%u\n", fid);
    return save_encrypted_db(fd, db_path) == 0 ? 0 : 1;
}

static int select_ta(int fd, uint32_t ta_sel)
{
    if (ta_sel == SHENG_FP_TA_SEL_KM) {
        if (setsockopt(fd, SYSPROTO_CONTROL, SHENG_FP_CTL_LOAD_KM, NULL, 0) < 0) {
            perror("setsockopt(SHENG_FP_CTL_LOAD_KM)");
            return -1;
        }
    }
    if (setsockopt(fd, SYSPROTO_CONTROL, SHENG_FP_CTL_SELECT_TA, &ta_sel, sizeof(ta_sel)) < 0) {
        perror("setsockopt(SHENG_FP_CTL_SELECT_TA)");
        return -1;
    }
    return 0;
}

static int km_transact(int fd, const uint8_t *req_payload, uint32_t req_len,
                       uint8_t *rsp_buf, uint32_t rsp_cap, uint32_t *rsp_len_out, int32_t *rc_out)
{
    if (select_ta(fd, SHENG_FP_TA_SEL_KM) != 0) return -1;
    const size_t frame_req_len = SHENG_FP_CTL_REQ_HDR_BYTES + (size_t)req_len;
    const size_t frame_rsp_cap = SHENG_FP_CTL_RSP_HDR_BYTES + (size_t)rsp_cap;
    uint8_t *req = (uint8_t *)malloc(frame_req_len);
    uint8_t *rsp = (uint8_t *)malloc(frame_rsp_cap);
    if (!req || !rsp) {
        free(req);
        free(rsp);
        return -1;
    }
    sheng_fp_put_le32(req, req_len);
    memcpy(req + SHENG_FP_CTL_REQ_HDR_BYTES, req_payload, req_len);
    ssize_t s = send(fd, req, frame_req_len, 0);
    ssize_t r = (s == (ssize_t)frame_req_len) ? recv(fd, rsp, frame_rsp_cap, 0) : -1;
    int32_t st_rc = -1;
    uint32_t rlen = 0;
    int ok = 0;
    if (r >= (ssize_t)SHENG_FP_CTL_RSP_HDR_BYTES &&
        sheng_fp_ctl_parse_rsp_hdr(rsp, (size_t)r, &st_rc, &rlen) == 0 &&
        rlen <= rsp_cap) {
        memcpy(rsp_buf, rsp + SHENG_FP_CTL_RSP_HDR_BYTES, rlen);
        if (rsp_len_out) *rsp_len_out = rlen;
        if (rc_out) *rc_out = st_rc;
        ok = 1;
    }
    free(req);
    free(rsp);
    (void)select_ta(fd, SHENG_FP_TA_SEL_FPC);
    return ok ? 0 : -1;
}

/* Minimal CBOR encoder/decoder for Qualcomm KeyMint Gatekeeper IPC (0x21001 / 0x21002) */
typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t pos;
    int err;
} CborEnc;

static void cbor_put_u8(CborEnc *e, uint8_t b)
{
    if (e->pos < e->cap) e->buf[e->pos++] = b;
    else e->err = 1;
}

static void cbor_put_head(CborEnc *e, uint8_t major, uint64_t val)
{
    uint8_t m = (uint8_t)(major << 5);
    if (val < 24u) {
        cbor_put_u8(e, (uint8_t)(m | val));
    } else if (val <= 0xffu) {
        cbor_put_u8(e, (uint8_t)(m | 24u));
        cbor_put_u8(e, (uint8_t)val);
    } else if (val <= 0xffffu) {
        cbor_put_u8(e, (uint8_t)(m | 25u));
        cbor_put_u8(e, (uint8_t)(val >> 8));
        cbor_put_u8(e, (uint8_t)val);
    } else if (val <= 0xffffffffu) {
        cbor_put_u8(e, (uint8_t)(m | 26u));
        for (int s = 24; s >= 0; s -= 8) cbor_put_u8(e, (uint8_t)(val >> s));
    } else {
        cbor_put_u8(e, (uint8_t)(m | 27u));
        for (int s = 56; s >= 0; s -= 8) cbor_put_u8(e, (uint8_t)(val >> s));
    }
}

static void cbor_put_bstr(CborEnc *e, const uint8_t *data, size_t len)
{
    cbor_put_head(e, 2u, len);
    if (e->pos + len <= e->cap) {
        memcpy(e->buf + e->pos, data, len);
        e->pos += len;
    } else {
        e->err = 1;
    }
}

typedef struct {
    const uint8_t *buf;
    size_t len;
    size_t pos;
} CborDec;

static int cbor_read_head(CborDec *d, uint8_t *major_out, uint64_t *val_out)
{
    if (d->pos >= d->len) return -1;
    uint8_t ib = d->buf[d->pos++];
    uint8_t major = ib >> 5;
    uint8_t ai = ib & 0x1fu;
    uint64_t v = 0;
    if (ai < 24u) {
        v = ai;
    } else if (ai == 24u) {
        if (d->pos + 1 > d->len) return -1;
        v = d->buf[d->pos++];
    } else if (ai == 25u) {
        if (d->pos + 2 > d->len) return -1;
        v = ((uint64_t)d->buf[d->pos] << 8) | d->buf[d->pos + 1];
        d->pos += 2;
    } else if (ai == 26u) {
        if (d->pos + 4 > d->len) return -1;
        for (int i = 0; i < 4; ++i) v = (v << 8) | d->buf[d->pos++];
    } else if (ai == 27u) {
        if (d->pos + 8 > d->len) return -1;
        for (int i = 0; i < 8; ++i) v = (v << 8) | d->buf[d->pos++];
    } else {
        return -1;
    }
    *major_out = major;
    *val_out = v;
    return 0;
}

static void put_le64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (i * 8));
}

static uint64_t get_le64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= ((uint64_t)p[i]) << (i * 8);
    return v;
}

static int read_file_exact(const char *path, uint8_t *buf, size_t max_len, size_t *out_len)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    size_t n = fread(buf, 1, max_len, fp);
    fclose(fp);
    if (n == 0) return -1;
    *out_len = n;
    return 0;
}

static int write_file_secure(const char *path, const uint8_t *buf, size_t len)
{
    mkdir(DEFAULT_DB_DIR, 0700);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    ssize_t w = write(fd, buf, len);
    close(fd);
    return (w == (ssize_t)len) ? 0 : -1;
}

static int ensure_gk_enrolled(int fd, uint8_t secret[32], uint8_t handle[128], size_t *handle_len_out)
{
    size_t slen = 0, hlen = 0;
    if (read_file_exact(DEFAULT_GK_SECRET, secret, 32, &slen) == 0 && slen == 32 &&
        read_file_exact(DEFAULT_GK_HANDLE, handle, 128, &hlen) == 0 && hlen >= 32) {
        *handle_len_out = hlen;
        return 0;
    }
    arc4random_buf(secret, 32);
    uint8_t req[256];
    sheng_fp_put_le32(req, KM_CMD_GK_ENROLL);
    CborEnc enc = { req + 4, sizeof(req) - 4, 0, 0 };
    cbor_put_head(&enc, 5u, 2u);
    cbor_put_head(&enc, 0u, 3u); cbor_put_head(&enc, 0u, SHENG_GK_MACOS_UID);
    cbor_put_head(&enc, 0u, 8u); cbor_put_bstr(&enc, secret, 32);
    if (enc.err) return -1;

    uint8_t rsp[4096];
    uint32_t rlen = 0;
    int32_t km_rc = -1;
    if (km_transact(fd, req, (uint32_t)(4 + enc.pos), rsp, sizeof(rsp), &rlen, &km_rc) != 0) {
        fprintf(stderr, "GK_ENROLL transport error\n");
        return -1;
    }
    int32_t gk_st = (rlen >= 8) ? (int32_t)sheng_fp_get_le32(rsp) : -1;
    uint32_t cbor_len = (rlen >= 8) ? sheng_fp_get_le32(rsp + 4) : 0;
    if (km_rc != 0 || gk_st != 0 || cbor_len == 0 || 8u + cbor_len > rlen) {
        fprintf(stderr, "GK_ENROLL failed: km_rc=%d gk_st=%d cbor_len=%u rlen=%u\n", km_rc, gk_st, cbor_len, rlen);
        return -1;
    }
    CborDec dec = { rsp + 8, cbor_len, 0 };
    uint8_t maj = 0; uint64_t n = 0;
    if (cbor_read_head(&dec, &maj, &n) != 0 || maj != 5u) return -1;
    hlen = 0;
    for (uint64_t i = 0; i < n; ++i) {
        uint8_t kmaj = 0, vmaj = 0; uint64_t k = 0, v = 0;
        if (cbor_read_head(&dec, &kmaj, &k) != 0 || cbor_read_head(&dec, &vmaj, &v) != 0) return -1;
        if (kmaj == 0u && k == 6u && vmaj == 2u && v <= 128 && dec.pos + v <= dec.len) {
            memcpy(handle, dec.buf + dec.pos, (size_t)v);
            hlen = (size_t)v;
        }
        if (vmaj == 2u || vmaj == 3u) dec.pos += (size_t)v;
    }
    if (hlen < 32) {
        fprintf(stderr, "GK_ENROLL response missing handle (hlen=%zu)\n", hlen);
        return -1;
    }
    if (write_file_secure(DEFAULT_GK_SECRET, secret, 32) != 0 ||
        write_file_secure(DEFAULT_GK_HANDLE, handle, hlen) != 0) {
        fprintf(stderr, "failed to persist GK secret/handle in %s\n", DEFAULT_DB_DIR);
        return -1;
    }
    *handle_len_out = hlen;
    printf("Gatekeeper enrolled local secret (handle=%zu bytes)\n", hlen);
    return 0;
}

static int provision_hat(int fd, int verbose)
{
    uint8_t km_req[512];
    uint8_t km_rsp[4096];
    uint32_t rlen = 0;
    int32_t km_rc = -1;
    memset(km_req, 0, 16);
    sheng_fp_put_le32(km_req + 0, KM_CMD_GET_AUTH_KEY);
    sheng_fp_put_le32(km_req + 4, KM_AUTH_TYPE_FP);
    if (km_transact(fd, km_req, 16, km_rsp, sizeof(km_rsp), &rlen, &km_rc) != 0 || km_rc != 0 || rlen < 12) {
        fprintf(stderr, "keymaster64 GET_AUTH_TOKEN_KEY failed: km_rc=%d rlen=%u\n", km_rc, rlen);
        return -1;
    }
    int32_t st0 = (int32_t)sheng_fp_get_le32(km_rsp + 0);
    uint32_t key_off = sheng_fp_get_le32(km_rsp + 4);
    uint32_t key_len = sheng_fp_get_le32(km_rsp + 8);
    if (st0 != 0 || key_len == 0 || key_off + key_len > rlen || key_len > 224) {
        fprintf(stderr, "invalid auth token key rsp: st=%d off=%u len=%u rlen=%u\n", st0, key_off, key_len, rlen);
        return -1;
    }
    if (verbose) printf("[1/4] keymaster64 GET_AUTH_TOKEN_KEY ok (encap_len=%u)\n", key_len);

    uint8_t fp_buf[0x140];
    int32_t ta_st = -1;
    memset(fp_buf, 0, sizeof(fp_buf));
    sheng_fp_pack_ta_cmd(fp_buf, sizeof(fp_buf), HW_AUTH_TARGET, HW_AUTH_CMD_SET_KEY, sizeof(fp_buf));
    sheng_fp_put_le32(fp_buf + 0x14, key_len);
    memcpy(fp_buf + 0x18, km_rsp + key_off, key_len);
    if (fp_send_ta(fd, fp_buf, sizeof(fp_buf), &ta_st) != 0 || ta_st != 0) {
        fprintf(stderr, "fpcsheng hw_auth set_hmac_key failed: ta_status=%d (0x%x)\n", ta_st, (uint32_t)ta_st);
        return -1;
    }
    if (verbose) printf("[2/4] fpcsheng hw_auth set_hmac_key ok!\n");

    uint8_t secret[32], handle[128];
    size_t handle_len = 0;
    if (ensure_gk_enrolled(fd, secret, handle, &handle_len) != 0) return -1;

    uint8_t chal_buf[0x80];
    memset(chal_buf, 0, sizeof(chal_buf));
    if (ta_cmd(fd, HW_AUTH_TARGET, HW_AUTH_CMD_GET_CHAL, chal_buf, sizeof(chal_buf), &ta_st) != 0 || ta_st != 0) {
        fprintf(stderr, "fpcsheng hw_auth get_challenge failed: ta_status=%d (0x%x)\n", ta_st, (uint32_t)ta_st);
        return -1;
    }
    uint64_t challenge = get_le64(chal_buf + 0x10);
    if (verbose) printf("[3/4] fpcsheng challenge=0x%016llx\n", (unsigned long long)challenge);

    sheng_fp_put_le32(km_req, KM_CMD_GK_VERIFY);
    CborEnc enc = { km_req + 4, sizeof(km_req) - 4, 0, 0 };
    cbor_put_head(&enc, 5u, 4u);
    cbor_put_head(&enc, 0u, 3u); cbor_put_head(&enc, 0u, SHENG_GK_MACOS_UID);
    cbor_put_head(&enc, 0u, 4u); cbor_put_head(&enc, 0u, challenge);
    cbor_put_head(&enc, 0u, 6u); cbor_put_bstr(&enc, handle, handle_len);
    cbor_put_head(&enc, 0u, 9u); cbor_put_bstr(&enc, secret, 32);
    if (enc.err) return -1;

    if (km_transact(fd, km_req, (uint32_t)(4 + enc.pos), km_rsp, sizeof(km_rsp), &rlen, &km_rc) != 0) {
        fprintf(stderr, "GK_VERIFY transport error\n");
        return -1;
    }
    int32_t gv_st = (rlen >= 8) ? (int32_t)sheng_fp_get_le32(km_rsp) : -1;
    uint32_t cbor_len = (rlen >= 8) ? sheng_fp_get_le32(km_rsp + 4) : 0;
    if (km_rc != 0 || gv_st != 0 || cbor_len == 0 || 8u + cbor_len > rlen) {
        fprintf(stderr, "GK_VERIFY failed: km_rc=%d gv_st=%d cbor_len=%u rlen=%u\n", km_rc, gv_st, cbor_len, rlen);
        return -1;
    }

    uint8_t hat[69];
    memset(hat, 0, sizeof(hat));
    unsigned got_mask = 0;
    CborDec dec = { km_rsp + 8, cbor_len, 0 };
    uint8_t maj = 0; uint64_t n = 0;
    if (cbor_read_head(&dec, &maj, &n) != 0 || maj != 5u) return -1;
    for (uint64_t i = 0; i < n; ++i) {
        uint8_t kmaj = 0, vmaj = 0; uint64_t k = 0, v = 0;
        if (cbor_read_head(&dec, &kmaj, &k) != 0 || cbor_read_head(&dec, &vmaj, &v) != 0) return -1;
        if (kmaj == 0u && vmaj == 0u) {
            if (k == 11u) { hat[0] = (uint8_t)v; got_mask |= 1u; }
            else if (k == 4u) { put_le64(hat + 1, v); got_mask |= 2u; }
            else if (k == 12u) { put_le64(hat + 9, v); got_mask |= 4u; }
            else if (k == 13u) { put_le64(hat + 17, v); got_mask |= 8u; }
            else if (k == 14u) { sheng_fp_put_le32(hat + 25, (uint32_t)v); got_mask |= 16u; }
            else if (k == 15u) { put_le64(hat + 29, v); got_mask |= 32u; }
        } else if (kmaj == 0u && k == 16u && vmaj == 2u && v == 32u && dec.pos + 32u <= dec.len) {
            memcpy(hat + 37, dec.buf + dec.pos, 32u);
            got_mask |= 64u;
        }
        if (vmaj == 2u || vmaj == 3u) dec.pos += (size_t)v;
    }
    if (got_mask != 0x7fu) {
        fprintf(stderr, "GK_VERIFY CBOR response incomplete (mask=0x%x)\n", got_mask);
        return -1;
    }

    uint8_t hat_buf[0x80];
    memset(hat_buf, 0, sizeof(hat_buf));
    sheng_fp_pack_ta_cmd(hat_buf, sizeof(hat_buf), HW_AUTH_TARGET, HW_AUTH_CMD_SET_HAT, sizeof(hat_buf));
    sheng_fp_put_le32(hat_buf + 0x14, sizeof(hat));
    memcpy(hat_buf + 0x18, hat, sizeof(hat));
    if (fp_send_ta(fd, hat_buf, sizeof(hat_buf), &ta_st) != 0 || ta_st != 0) {
        fprintf(stderr, "fpcsheng hw_auth set_hat failed: ta_status=%d (0x%x)\n", ta_st, (uint32_t)ta_st);
        return -1;
    }
    if (verbose) printf("[4/4] fpcsheng hw_auth set_hat VERIFIED by TrustZone (ta_status=0)!\n");
    return 0;
}

static int cmd_enroll(int fd, const char *db_path)
{
    if (ensure_bio_ready(fd, db_path) != 0) return 1;
    if (provision_hat(fd, 1) != 0) return 1;
    uint8_t buf[SHENG_FP_TA_BIO_MIN_SIZE];
    int32_t st = -1;
    if (ta_cmd(fd, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_BEGIN_ENROLL, buf, sizeof(buf), &st) != 0 || st != 0) {
        fprintf(stderr, "begin_enroll failed: ta_status=%d (0x%x)\n", st, (uint32_t)st);
        return 1;
    }
    printf("Enrollment started. Repeatedly touch and lift your finger on the side sensor...\n");
    fflush(stdout);

    int done = 0;
    unsigned long long step = 0;
    ShengFpEnrollIdle idle;
    sheng_fp_enroll_activity(&idle, monotonic_ms());
    while (!done) {
        if(fp_cancelled()){fprintf(stderr,"Enrollment cancelled; encrypted templates retained\n");return 1;}
        if (sheng_fp_enroll_idle(&idle, monotonic_ms())) {
            fprintf(stderr, "Enrollment idle timeout: no finger activity for 30 seconds.\n");
            return 1;
        }
        printf("Touch #%llu: place finger... ", ++step);
        fflush(stdout);
        unsigned remaining_idle = sheng_fp_enroll_remaining(&idle, monotonic_ms());
        int cap = wait_finger_down_and_capture(fd, remaining_idle, 0);
        if (cap == 1) {
            fprintf(stderr, "Enrollment idle timeout: no finger activity for 30 seconds.\n");
            return 1;
        }
        if (cap < 0) {
            fprintf(stderr, "Fingerprint sensor transport error during enrollment.\n");
            return 1;
        }
        // A detected touch renews the idle period even if its image is rejected.
        sheng_fp_enroll_activity(&idle, monotonic_ms());
        printf("activity=touch\n");
        if (cap == 0) {
            if (ta_cmd(fd, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_ENROLL, buf, sizeof(buf), &st) != 0) {
                fprintf(stderr, "enroll io error\n"); return 1;
            }
            if (st < 0) { fprintf(stderr,"enroll failed: ta_status=%d (0x%x)\n",st,(uint32_t)st); return 1; }
            uint32_t remaining = sheng_fp_get_le32(buf + 0x10);
            printf("enroll rc=%d, remaining=%u", st, remaining);
            if (st == 0 && remaining == 0) { printf(" -> COMPLETE!\n"); done=1; }
            else { printf(" (lift finger)\n"); }
        } else { printf("Capture rejected; lift finger and retry.\n"); }
        if (!done) {
            fflush(stdout);
            if (wait_finger_up(fd, SHENG_FP_ENROLL_IDLE_MS) != 0) {
                fprintf(stderr, "Enrollment idle timeout: finger was not lifted for 30 seconds.\n"); return 1;
            }
            sheng_fp_enroll_activity(&idle, monotonic_ms());
            printf("activity=lift\n");
            usleep(150000);
        }
    }
    if (ta_cmd(fd, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_END_ENROLL, buf, sizeof(buf), &st) != 0 || st != 0) {
        fprintf(stderr, "end_enroll failed: ta_status=%d (0x%x)\n", st, (uint32_t)st);
        return 1;
    }
    uint32_t new_fid = sheng_fp_get_le32(buf + 0x10);
    printf("Enrolled new fingerprint! fid=%u (0x%08x)\n", new_fid, new_fid);
    return save_encrypted_db(fd, db_path) == 0 ? 0 : 1;
}

static int cmd_identify(int fd, unsigned timeout_ms, const char *db_path)
{
    if (ensure_bio_ready(fd, db_path) != 0) return 1;
    uint8_t buf[SHENG_FP_TA_BIO_MIN_SIZE];
    int32_t st = -1;
    if (ta_cmd(fd, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_BEGIN_IDENTIFY, buf, sizeof(buf), &st) != 0 || st != 0) {
        fprintf(stderr, "begin_identify failed: ta_status=%d (0x%x)\n", st, (uint32_t)st);
        return 1;
    }
    printf("Preparing fingerprint verification (timeout %u ms)...\n", timeout_ms);
    fflush(stdout);
    uint64_t capture_deadline = monotonic_ms() + timeout_ms;
    int cap;
    do {
        uint64_t now = monotonic_ms();
        if (now >= capture_deadline) { cap = 1; break; }
        cap = wait_finger_down_and_capture(fd, (unsigned)(capture_deadline - now), 0);
        if (cap != 2) break;
        /* Wakeup IRQs and rejected images are not fingerprint mismatches.
         * Re-arm within the original deadline; never extend authentication. */
        now = monotonic_ms();
        if (now < capture_deadline)
            (void)wait_finger_up(fd, (unsigned)((capture_deadline - now) < 250 ? capture_deadline - now : 250));
        usleep(50000);
    } while (monotonic_ms() < capture_deadline);
    if (cap != 0) {
        fprintf(stderr, "SHENG_FP_UI %s\n", cap == 1 ? "timeout" : "error");
        printf("No finger captured (rc=%d).\n", cap);
        return 1;
    }
    if (ta_cmd(fd, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_IDENTIFY, buf, sizeof(buf), &st) != 0) {
        fprintf(stderr, "identify io error\n");
        return 1;
    }
    uint32_t matched = sheng_fp_get_le32(buf + 0x30);
    uint32_t fid = sheng_fp_get_le32(buf + 0x38);
    if (st == 0 && matched == 1) {
        printf("MATCH! fid=%u (0x%08x)\n", fid, fid);
        /* Trigger adaptive template update if TA requests it */
        int32_t ust = -1;
        if (ta_cmd(fd, SHENG_FP_TA_TARGET_BIO, SHENG_FP_TA_BIO_IDENTIFY_UPDATE, buf, sizeof(buf), &ust) == 0 &&
            ust == 0 && sheng_fp_get_le32(buf + 0x10) == 1) {
            (void)save_encrypted_db(fd, db_path);
        }
        return 0;
    }
    fprintf(stderr, "SHENG_FP_UI %s\n", st == 0 ? "no-match" : "error");
    printf("%s (ta_status=%d, matched=%u, fid=%u)\n", st == 0 ? "NO MATCH" : "IDENTIFY ERROR", st, matched, fid);
    dump_words(buf, sizeof(buf), 0x40);
    return 1;
}

static void usage(const char *argv0)
{
    fprintf(stderr,
            "Usage: %s <command> [args]\n"
            "  status\n"
            "  reset\n"
            "  version\n"
            "  sensor-init\n"
            "  otp\n"
            "  wakeup\n"
            "  capture\n"
            "  deep-sleep\n"
            "  bio-init\n"
            "  wait-finger [timeout_ms]\n"
            "  enroll [db_path]\n"
            "  db-save [db_path] (export existing TA state without bio_init)\n"
            "  identify [timeout_ms] [db_path]\n"
            "  list [db_path]\n"
            "  delete <fid> [db_path]\n"
            "  raw <target_hex> <cmd_dec> <size_dec> [off_hex:val_hex ...]\n",
            argv0);
}

int main(int argc, char **argv)
{
    fp_install_cancel_signals();
    if (argc < 2) {
        usage(argv[0]);
        return 2;
    }
    int operation = fp_operation_lock();
    if (operation < 0) { fprintf(stderr, "Fingerprint is busy or operation lock unavailable\n"); return 1; }
    int fd = fp_open();
    if (fd < 0) return 1;

    int exit_code = 0;
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *cmd = argv[1];

    if (strcmp(cmd, "status") == 0) {
        ShengFpCtlStatus st;
        if (fp_get_status(fd, &st) == 0) print_status(&st);
        else exit_code = 1;
    } else if (strcmp(cmd, "reset") == 0) {
        if (setsockopt(fd, SYSPROTO_CONTROL, SHENG_FP_CTL_RESET, NULL, 0) < 0) {
            perror("setsockopt(SHENG_FP_CTL_RESET)");
            exit_code = 1;
        } else {
            printf("reset pulse ok\n");
        }
    } else if (strcmp(cmd, "version") == 0) {
        uint8_t buf[SHENG_FP_TA_COMMON_VER_SIZE];
        sheng_fp_pack_ta_common_ver(buf, sizeof(buf));
        int32_t ta_status = -1;
        if (fp_send_ta(fd, buf, sizeof(buf), &ta_status) == 0) {
            char ver[SHENG_FP_TA_COMMON_VER_MAX + 1];
            sheng_fp_parse_ta_common_ver(buf, sizeof(buf), ver, sizeof(ver));
            printf("version: ta_status=%d (0x%x) len=%u\n%s\n",
                   ta_status, (uint32_t)ta_status, sheng_fp_get_le32(buf + 0x1c), ver);
        } else {
            exit_code = 1;
        }
    } else if (strcmp(cmd, "sensor-init") == 0) {
        exit_code = run_simple_cmd(fd, "sensor-init", SHENG_FP_TA_TARGET_SENSOR,
                                   SHENG_FP_TA_SENSOR_INIT, SHENG_FP_TA_SENSOR_MIN_SIZE);
    } else if (strcmp(cmd, "otp") == 0) {
        exit_code = run_simple_cmd(fd, "otp", SHENG_FP_TA_TARGET_SENSOR,
                                   SHENG_FP_TA_SENSOR_GET_OTP_INFO, SHENG_FP_TA_SENSOR_MIN_SIZE);
    } else if (strcmp(cmd, "wakeup") == 0) {
        exit_code = run_simple_cmd(fd, "wakeup", SHENG_FP_TA_TARGET_SENSOR,
                                   SHENG_FP_TA_SENSOR_WAKEUP_SETUP, SHENG_FP_TA_SENSOR_MIN_SIZE);
    } else if (strcmp(cmd, "capture") == 0) {
        exit_code = run_simple_cmd(fd, "capture", SHENG_FP_TA_TARGET_SENSOR,
                                   SHENG_FP_TA_SENSOR_CAPTURE_IMAGE, SHENG_FP_TA_SENSOR_MIN_SIZE);
    } else if (strcmp(cmd, "deep-sleep") == 0) {
        exit_code = run_simple_cmd(fd, "deep-sleep", SHENG_FP_TA_TARGET_SENSOR,
                                   SHENG_FP_TA_SENSOR_DEEP_SLEEP, SHENG_FP_TA_SENSOR_MIN_SIZE);
    } else if (strcmp(cmd, "bio-init") == 0) {
        exit_code = sheng_fp_bio_ready(fd, fp_send_ta) == 0 ? 0 : 1;
    } else if (strcmp(cmd, "wait-finger") == 0) {
        unsigned timeout_ms = (argc >= 3) ? (unsigned)strtoul(argv[2], NULL, 0) : 15000u;
        int rc = wait_finger_down_and_capture(fd, timeout_ms, 0);
        if (rc == 0) printf("capture_image ok!\n");
        else exit_code = 1;
    } else if (strcmp(cmd, "db-save") == 0) {
        exit_code = save_encrypted_db(fd, argc >= 3 ? argv[2] : DEFAULT_DB_PATH) == 0 ? 0 : 1;
    } else if (strcmp(cmd, "enroll") == 0) {
        const char *db_path = (argc >= 3) ? argv[2] : DEFAULT_DB_PATH;
        exit_code = cmd_enroll(fd, db_path);
    } else if (strcmp(cmd, "identify") == 0) {
        unsigned timeout_ms = (argc >= 3) ? (unsigned)strtoul(argv[2], NULL, 0) : 15000u;
        const char *db_path = (argc >= 4) ? argv[3] : DEFAULT_DB_PATH;
        exit_code = cmd_identify(fd, timeout_ms, db_path);
    } else if (strcmp(cmd, "list") == 0) {
        const char *db_path = (argc >= 3) ? argv[2] : DEFAULT_DB_PATH;
        exit_code = cmd_list(fd, db_path);
    } else if (strcmp(cmd, "delete") == 0 && argc >= 3) {
        uint32_t fid = (uint32_t)strtoul(argv[2], NULL, 0);
        const char *db_path = (argc >= 4) ? argv[3] : DEFAULT_DB_PATH;
        exit_code = cmd_delete(fd, fid, db_path);
    } else if (strcmp(cmd, "hat-test") == 0) {
        exit_code = provision_hat(fd, 1) == 0 ? 0 : 1;
    } else if (strcmp(cmd, "km-load") == 0) {
        if (setsockopt(fd, SYSPROTO_CONTROL, SHENG_FP_CTL_LOAD_KM, NULL, 0) < 0) {
            perror("setsockopt(SHENG_FP_CTL_LOAD_KM)");
            exit_code = 1;
        } else {
            ShengFpCtlStatus st;
            if (fp_get_status(fd, &st) == 0)
                printf("keymaster64 TA loaded! km_obj=0x%x\n", st.reserved);
            else
                printf("keymaster64 TA loaded!\n");
        }
    } else if (strcmp(cmd, "km-raw") == 0 && argc >= 4) {
        uint32_t km_cmd = (uint32_t)strtoul(argv[2], NULL, 16);
        uint32_t size = (uint32_t)strtoul(argv[3], NULL, 0);
        if (size < SHENG_FP_CTL_MIN_CMD_BYTES || size > SHENG_FP_KM_MAX_CMD_BYTES) {
            fprintf(stderr, "size must be between %u and %u\n",
                    SHENG_FP_CTL_MIN_CMD_BYTES, SHENG_FP_KM_MAX_CMD_BYTES);
            exit_code = 2;
        } else {
            uint32_t sel = SHENG_FP_TA_SEL_KM;
            if (setsockopt(fd, SYSPROTO_CONTROL, SHENG_FP_CTL_LOAD_KM, NULL, 0) < 0 ||
                setsockopt(fd, SYSPROTO_CONTROL, SHENG_FP_CTL_SELECT_TA, &sel, sizeof(sel)) < 0) {
                perror("select keymaster64 TA");
                exit_code = 1;
            } else {
                uint32_t cap = size < 4096u ? 4096u : size;
                uint8_t *buf = (uint8_t *)calloc(1, cap);
                if (!buf) {
                    exit_code = 1;
                } else {
                    sheng_fp_put_le32(buf + 0, km_cmd);
                    for (int i = 4; i < argc; ++i) {
                        char *colon = strchr(argv[i], ':');
                        if (!colon) continue;
                        uint32_t off = (uint32_t)strtoul(argv[i], NULL, 16);
                        uint32_t val = (uint32_t)strtoul(colon + 1, NULL, 16);
                        if (off + 4 <= size) sheng_fp_put_le32(buf + off, val);
                    }
                    const size_t req_len = SHENG_FP_CTL_REQ_HDR_BYTES + (size_t)size;
                    const size_t rsp_cap = SHENG_FP_CTL_RSP_HDR_BYTES + (size_t)cap;
                    uint8_t *req = (uint8_t *)malloc(req_len);
                    uint8_t *rsp = (uint8_t *)malloc(rsp_cap);
                    if (req && rsp) {
                        sheng_fp_put_le32(req, size);
                        memcpy(req + SHENG_FP_CTL_REQ_HDR_BYTES, buf, size);
                        ssize_t s = send(fd, req, req_len, 0);
                        ssize_t r = (s == (ssize_t)req_len) ? recv(fd, rsp, rsp_cap, 0) : -1;
                        int32_t st_rc = -1;
                        uint32_t rlen = 0;
                        if (r >= (ssize_t)SHENG_FP_CTL_RSP_HDR_BYTES &&
                            sheng_fp_ctl_parse_rsp_hdr(rsp, (size_t)r, &st_rc, &rlen) == 0) {
                            printf("km-raw(cmd=0x%x, req=%u): rc=%d rsp_len=%u\n", km_cmd, size, st_rc, rlen);
                            dump_words(rsp + SHENG_FP_CTL_RSP_HDR_BYTES, rlen, rlen < 0x80 ? rlen : 0x80);
                        } else {
                            perror("km-raw send/recv");
                            exit_code = 1;
                        }
                    } else {
                        exit_code = 1;
                    }
                    free(req);
                    free(rsp);
                    free(buf);
                }
            }
        }
    } else if (strcmp(cmd, "raw") == 0 && argc >= 5) {
        uint32_t target = (uint32_t)strtoul(argv[2], NULL, 16);
        uint32_t cid = (uint32_t)strtoul(argv[3], NULL, 0);
        uint32_t size = (uint32_t)strtoul(argv[4], NULL, 0);
        if (size < SHENG_FP_CTL_MIN_CMD_BYTES || size > SHENG_FP_CTL_MAX_CMD_BYTES) {
            fprintf(stderr, "size must be between %u and %u\n",
                    SHENG_FP_CTL_MIN_CMD_BYTES, SHENG_FP_CTL_MAX_CMD_BYTES);
            exit_code = 2;
        } else {
            uint8_t *buf = (uint8_t *)calloc(1, size);
            if (!buf) {
                exit_code = 1;
            } else {
                sheng_fp_pack_ta_cmd(buf, size, target, cid, size);
                for (int i = 5; i < argc; ++i) {
                    char *colon = strchr(argv[i], ':');
                    if (!colon) continue;
                    uint32_t off = (uint32_t)strtoul(argv[i], NULL, 16);
                    uint32_t val = (uint32_t)strtoul(colon + 1, NULL, 16);
                    if (off + 4 <= size) sheng_fp_put_le32(buf + off, val);
                }
                int32_t ta_status = -1;
                if (fp_send_ta(fd, buf, size, &ta_status) == 0) {
                    printf("raw(target=0x%x, cmd=%u, size=%u): ta_status=%d (0x%x)\n",
                           target, cid, size, ta_status, (uint32_t)ta_status);
                    dump_words(buf, size, size < 0x80 ? size : 0x80);
                } else {
                    exit_code = 1;
                }
                free(buf);
            }
        }
    } else {
        usage(argv[0]);
        exit_code = 2;
    }

    close(fd);
    return exit_code;
}
