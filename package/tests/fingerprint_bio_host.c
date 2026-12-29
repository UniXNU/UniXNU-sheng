/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include "../ShengFingerprint.h"
#include "../../drivers/NativeTouchID/FingerprintDb.h"
static char receipt[1024];
static const char *boot="boot-a";
static int calls, failure;
static int fake_sysctl(const char *n,void *v,size_t *s,void *nv,size_t ns) {
 (void)n;(void)nv;(void)ns;assert(*s>strlen(boot));strcpy(v,boot);return 0;
}
#define sysctlbyname fake_sysctl
#define SHENG_FP_BIO_STATE_PATH receipt
#define SHENG_FP_BIO_OWNER_UID getuid()
#include "../../drivers/NativeTouchID/FingerprintBio.h"
static int send_ta(int fd,uint8_t *b,uint32_t n,int32_t *st) {
 (void)fd;assert(n==SHENG_FP_TA_BIO_MIN_SIZE);assert(sheng_fp_get_le32(b+4)==SHENG_FP_TA_BIO_INIT);++calls;*st=failure;return 0;
}
int main(void) {
 char dir[]="/tmp/fp-bio.XXXXXX";assert(mkdtemp(dir));snprintf(receipt,sizeof(receipt),"%s/state",dir);
 assert(!sheng_fp_bio_ready(1,send_ta));assert(calls==1);
 for(int i=0;i<30;i++)assert(!sheng_fp_bio_ready(2,send_ta));assert(calls==1);
 boot="boot-b";assert(!sheng_fp_bio_ready(1,send_ta));assert(calls==2);
 boot="boot-c";failure=-243285912;assert(sheng_fp_bio_ready(1,send_ta));assert(calls==3);
 assert(sheng_fp_bio_ready(1,send_ta));assert(calls==3);
 boot="boot-d";failure=0;assert(!sheng_fp_bio_ready(1,send_ta));assert(calls==4);
 assert(!chmod(receipt,0666));assert(sheng_fp_bio_ready(1,send_ta));assert(calls==4);
 unlink(receipt);assert(!symlink("/dev/null",receipt));assert(sheng_fp_bio_ready(1,send_ta));assert(calls==4);
 unlink(receipt);rmdir(dir);puts("PASS BIO_INIT once per boot, shared reuse, reboot, failed receipt and unsafe paths");return 0;
}
