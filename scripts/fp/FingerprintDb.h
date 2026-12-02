/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SHENG_FINGERPRINT_DB_H
#define SHENG_FINGERPRINT_DB_H
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include "ShengFingerprint.h"
/* File bound, independent of the kernel's per-command shared-memory size. */
#define SHENG_FP_DB_MAX_BYTES (8u * 1024u * 1024u)
#define SHENG_FP_DB_PACKET_BYTES 4096u
#define SHENG_FP_DB_CHUNK_BYTES (SHENG_FP_DB_PACKET_BYTES - 0x20u)
typedef int (*ShengFpDbSend)(int, uint8_t *, uint32_t, int32_t *);
/* Verified stock module at 0x58a8: commands 16/17 advance an internal cursor;
 * the nonnegative return value is bytes remaining, including zero on completion. */
static inline int sheng_fp_db_transfer(int fd, uint8_t *blob, uint32_t total,
                                     int loading, ShengFpDbSend send_cmd)
{
    if (!blob || !total || total > SHENG_FP_DB_MAX_BYTES) return -1;
    uint8_t packet[SHENG_FP_DB_PACKET_BYTES];
    int32_t status = -1;
    sheng_fp_pack_ta_cmd(packet, SHENG_FP_TA_DB_MIN_SIZE, SHENG_FP_TA_TARGET_DB, 15u, SHENG_FP_TA_DB_MIN_SIZE);
    if (send_cmd(fd, packet, SHENG_FP_TA_DB_MIN_SIZE, &status) || status) return -1;
    sheng_fp_pack_ta_cmd(packet, SHENG_FP_TA_DB_MIN_SIZE, SHENG_FP_TA_TARGET_DB, 14u, SHENG_FP_TA_DB_MIN_SIZE);
    sheng_fp_put_le32(packet + 0x18, loading ? 1u : 0u);
    sheng_fp_put_le32(packet + 0x1c, total);
    int result = -1;
    if (send_cmd(fd, packet, SHENG_FP_TA_DB_MIN_SIZE, &status) || status) goto cancel;
    for (uint32_t offset = 0; offset < total;) {
        uint32_t bytes = total - offset;
        if (bytes > SHENG_FP_DB_CHUNK_BYTES) bytes = SHENG_FP_DB_CHUNK_BYTES;
        uint32_t size = bytes + 0x20u;
        if (size < SHENG_FP_TA_DB_MIN_SIZE) size = SHENG_FP_TA_DB_MIN_SIZE;
        sheng_fp_pack_ta_cmd(packet, size, SHENG_FP_TA_TARGET_DB, loading ? 17u : 16u, size);
        sheng_fp_put_le32(packet + 0x14, bytes);
        if (loading) memcpy(packet + 0x18, blob + offset, bytes);
        if (send_cmd(fd, packet, size, &status) || status != (int32_t)(total - offset - bytes)) goto cancel;
        if (!loading) memcpy(blob + offset, packet + 0x18, bytes);
        offset += bytes;
    }
    result = 0;
cancel:
    sheng_fp_pack_ta_cmd(packet, SHENG_FP_TA_DB_MIN_SIZE, SHENG_FP_TA_TARGET_DB, 15u, SHENG_FP_TA_DB_MIN_SIZE);
    if (send_cmd(fd, packet, SHENG_FP_TA_DB_MIN_SIZE, &status) || status) result = -1;
    return result;
}
/* Never truncate the previous DB until the new encrypted blob is fully written. */
static inline int sheng_fp_db_store(const char *path, const uint8_t *blob, uint32_t total)
{
    if (!path || !blob || !total || total > SHENG_FP_DB_MAX_BYTES) return -1;
    char *tmp = (char *)malloc(strlen(path) + sizeof(".tmp.XXXXXX"));
    if (!tmp) return -1;
    snprintf(tmp, strlen(path) + sizeof(".tmp.XXXXXX"), "%s.tmp.XXXXXX", path);
    int fd = mkstemp(tmp), ok = -1;
    if (fd < 0) { free(tmp); return -1; }
    uint32_t offset = 0;
    while (offset < total) {
        ssize_t n = write(fd, blob + offset, total - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) goto done;
        offset += (uint32_t)n;
    }
    if (fsync(fd) != 0) goto done;
    if (close(fd) != 0) { fd = -1; goto done; }
    fd = -1;
    if (rename(tmp, path) == 0) ok = 0;
done:
    if (fd >= 0) close(fd);
    if (ok) unlink(tmp);
    free(tmp);
    return ok;
}
#endif
