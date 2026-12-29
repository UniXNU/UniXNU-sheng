/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "../../drivers/NativeTouchID/FingerprintDb.h"
static uint8_t *source;
static uint32_t cursor, total_bytes, calls;
static int loading, active, corrupt;
static int send_mock(int fd, uint8_t *packet, uint32_t size, int32_t *status) {
    (void)fd; ++calls;
    assert(size >= 128 && size <= 4096);
    assert(sheng_fp_get_le32(packet) == SHENG_FP_TA_TARGET_DB);
    uint32_t cmd = sheng_fp_get_le32(packet + 4);
    *status = 0;
    if (cmd == 15) { active = 0; return 0; }
    if (cmd == 14) {
        active = 1; cursor = 0;
        loading = sheng_fp_get_le32(packet + 0x18) != 0;
        assert(sheng_fp_get_le32(packet + 0x1c) == total_bytes);
        return 0;
    }
    assert(active && cmd == (loading ? 17u : 16u));
    uint32_t n = sheng_fp_get_le32(packet + 0x14);
    assert(n && n <= total_bytes - cursor && n + 0x18 <= size);
    if (loading) assert(!memcmp(packet + 0x18, source + cursor, n));
    else memcpy(packet + 0x18, source + cursor, n);
    cursor += n;
    *status = (int32_t)(total_bytes - cursor) + corrupt;
    return 0;
}
int main(void) {
    const uint32_t sizes[] = {1, 4064, 4065, 772495, SHENG_FP_DB_MAX_BYTES};
    for (unsigned i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
        total_bytes = sizes[i]; source = malloc(total_bytes); uint8_t *out = calloc(1,total_bytes);
        assert(source && out);
        for (uint32_t j=0;j<total_bytes;++j) source[j]=(uint8_t)(j*37u);
        assert(!sheng_fp_db_transfer(0,out,total_bytes,0,send_mock));
        assert(!active && cursor==total_bytes && !memcmp(source,out,total_bytes));
        assert(!sheng_fp_db_transfer(0,source,total_bytes,1,send_mock));
        corrupt=1; assert(sheng_fp_db_transfer(0,out,total_bytes,0,send_mock));
        assert(!active); corrupt=0;
        free(source); free(out);
    }
    uint8_t byte=1; unsigned before=calls;
    assert(sheng_fp_db_transfer(0,&byte,0,0,send_mock));
    assert(sheng_fp_db_transfer(0,&byte,SHENG_FP_DB_MAX_BYTES+1u,0,send_mock));
    assert(before==calls);
    char path[]="/tmp/fingerprint-db-test.XXXXXX";int fd=mkstemp(path);assert(fd>=0);close(fd);
    assert(!sheng_fp_db_store(path,(uint8_t *)"original",8));
    assert(sheng_fp_db_store(path,&byte,0));
    FILE *f=fopen(path,"rb");char contents[8];assert(f && fread(contents,1,8,f)==8);fclose(f);
    assert(!memcmp(contents,"original",8));
    assert(!sheng_fp_db_store(path,(uint8_t *)"new",3));unlink(path);
    puts("PASS DB chunks: 772495-byte/8MiB round trips, remaining-count validation, cancellation, bounds and atomic replacement");
}
