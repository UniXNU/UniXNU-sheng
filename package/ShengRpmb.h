// SPDX-License-Identifier: BSD-2-Clause-Patent
// RPMB listener (0x2000) command dispatcher. The secure world asks the normal world, through a shared buffer, to read and write the UFS
// RPMB partition for it. Pure C shared by the host tests and the kernel; storage is injected.
#ifndef SHENG_RPMB_H
#define SHENG_RPMB_H

#include <stddef.h>
#include <stdint.h>

#define SHENG_RPMB_LISTENER 0x2000u
#define SHENG_RPMB_BUF_LEN 20040u          /* TZ_MAX_BUF_LEN */
#define SHENG_RPMB_FRAME 512u

struct sheng_rpmb_storage {
    void *ctx;
    /* The RPMB size and frames per command; asked for INIT and again for every READ and WRITE. 0 or an error. */
    int (*info)(void *ctx, uint32_t *sectors512, uint32_t *rel_wr_count);
    /* to_device 1: SECURITY PROTOCOL OUT of frames*512 bytes from buf; 0: SECURITY PROTOCOL IN into buf. 0 or an error. With
     * to_device 1 it must only read buf, never write it: the WRITE's READ_RESULT_REG frame is a static const passed through a cast. */
    int (*transfer)(void *ctx, int to_device, void *buf, uint32_t frames);
};

struct sheng_rpmb_stats {uint32_t inits, reads, writes, partitions, errors, last_cmd; int32_t last_status;};

/* One listener request at buf[0..len) (request and response in place). Returns 0 (a response was written) or -1 (unknown command,
 * buffer too small); the response status carries storage errors. Not re-entrant: a multi-batch READ keeps its request frames in a
 * file-scope cache, so only one thread (the devauth thread) may call it. */
int sheng_rpmb_dispatch(const struct sheng_rpmb_storage *st, uint8_t *buf, uint32_t len, struct sheng_rpmb_stats *stats);

#endif
