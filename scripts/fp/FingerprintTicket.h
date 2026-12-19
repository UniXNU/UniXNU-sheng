/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Single-use root-owned authentication tickets bridging SecurityAgent UI to privileged authorizationhost. */
#ifndef SHENG_FP_TICKET_H
#define SHENG_FP_TICKET_H

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define SHENG_FP_TICKET_DIR        "/var/run/sheng-fp-tickets"
#define SHENG_FP_TICKET_CTX_KEY    "org.unixnu.sheng-fp.ticket"
#define SHENG_FP_TICKET_HEX_LEN    32u
#define SHENG_FP_TICKET_TTL_MS     8000ULL
#define SHENG_FP_TICKET_MAX_BYTES  128u

static inline uint64_t sheng_fp_mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static inline int sheng_fp_ticket_nonce_valid(const char *nonce, size_t len) {
    if (!nonce || len != SHENG_FP_TICKET_HEX_LEN) return 0;
    for (size_t i = 0; i < len; ++i) {
        const char c = nonce[i];
        const int is_digit = (c >= '0' && c <= '9');
        const int is_hex = (c >= 'a' && c <= 'f');
        if (!is_digit && !is_hex) return 0;
    }
    return 1;
}

static inline int sheng_fp_ticket_mode_valid(const char *mode) {
    return mode && (strcmp(mode, "unlock") == 0 || strcmp(mode, "admin") == 0);
}

static inline int sheng_fp_ticket_dir_safe(const char *dir, uid_t expected_uid) {
    struct stat st;
    if (!dir || lstat(dir, &st) != 0) return 0;
    return S_ISDIR(st.st_mode) && st.st_uid == expected_uid && (st.st_mode & 077) == 0;
}

/* Atomically read and unlink a single-use ticket. Returns 1 iff valid and matching mode/owner/TTL. */
static inline int sheng_fp_ticket_consume_at(
    const char *dir,
    uid_t expected_dir_uid,
    const char *nonce,
    size_t nonce_len,
    const char *expected_mode,
    uid_t expected_owner,
    uint64_t now_ms
) {
    if (!dir || !sheng_fp_ticket_mode_valid(expected_mode) ||
        !sheng_fp_ticket_nonce_valid(nonce, nonce_len) || now_ms == 0) {
        return 0;
    }
    if (!sheng_fp_ticket_dir_safe(dir, expected_dir_uid)) return 0;

    char path[512];
    const int n = snprintf(path, sizeof(path), "%s/%.*s.ticket", dir, (int)nonce_len, nonce);
    if (n <= 0 || (size_t)n >= sizeof(path)) return 0;

    const int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return 0;

    struct stat st;
    int valid_meta = (fstat(fd, &st) == 0 &&
                      S_ISREG(st.st_mode) &&
                      st.st_uid == expected_dir_uid &&
                      (st.st_mode & 077) == 0 &&
                      st.st_nlink == 1 &&
                      st.st_size > 0 &&
                      (uint64_t)st.st_size <= SHENG_FP_TICKET_MAX_BYTES);

    char buf[SHENG_FP_TICKET_MAX_BYTES + 1];
    ssize_t r = 0;
    if (valid_meta) {
        r = read(fd, buf, SHENG_FP_TICKET_MAX_BYTES);
    }
    close(fd);
    /* Single-use: unlink immediately once metadata proves it is a safe regular file in our safe dir. */
    if (valid_meta) {
        (void)unlink(path);
    }
    if (!valid_meta || r <= 0 || (size_t)r > SHENG_FP_TICKET_MAX_BYTES) return 0;
    buf[r] = '\0';

    char mode_buf[16] = {0};
    unsigned long owner_val = 0;
    unsigned long long expires_val = 0;
    char extra = 0;
    if (sscanf(buf, "mode=%15s\nowner=%lu\nexpires_mono_ms=%llu\n%c",
               mode_buf, &owner_val, &expires_val, &extra) != 3) {
        return 0;
    }
    if (strcmp(mode_buf, expected_mode) != 0) return 0;
    if (owner_val < 500UL || owner_val >= 65534UL || (uid_t)owner_val != expected_owner) return 0;
    if (expires_val == 0ULL || now_ms > (uint64_t)expires_val) return 0;
    /* Guard against absurdly distant expiry timestamps (> 2x TTL). */
    if ((uint64_t)expires_val - now_ms > SHENG_FP_TICKET_TTL_MS * 2ULL) return 0;
    return 1;
}

static inline int sheng_fp_ticket_consume(
    const char *nonce,
    size_t nonce_len,
    const char *expected_mode,
    uid_t expected_owner
) {
    return sheng_fp_ticket_consume_at(
        SHENG_FP_TICKET_DIR, 0, nonce, nonce_len, expected_mode, expected_owner, sheng_fp_mono_ms()
    );
}

#endif /* SHENG_FP_TICKET_H */
