/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SHENG_FP_BIO_H
#define SHENG_FP_BIO_H
#include <sys/sysctl.h>
#ifndef SHENG_FP_BIO_STATE_PATH
#define SHENG_FP_BIO_STATE_PATH "/var/run/sheng-fp-bio-state"
#endif
#ifndef SHENG_FP_BIO_OWNER_UID
#define SHENG_FP_BIO_OWNER_UID 0
#endif
/* Caller holds fp_operation_lock. The stock TA leaks algorithm instances on
 * repeated BIO_INIT (pool limit 8); never retry initialization in this boot.
 * A root-only boot UUID receipt is shared by CLI and PAM. Pending/failed
 * receipts fail closed after interrupted initialization. No biometric data. */
static inline int sheng_fp_bio_ready(int fd, ShengFpDbSend send) {
    const char *path=SHENG_FP_BIO_STATE_PATH;
    char boot[64]={0}, ready[80], pending[80], saved[80]={0};
    size_t size=sizeof(boot);
    if(sysctlbyname("kern.bootsessionuuid",boot,&size,NULL,0)||!boot[0])return -1;
    snprintf(ready,sizeof(ready),"%s ready\n",boot);
    snprintf(pending,sizeof(pending),"%s pending\n",boot);
    int receipt=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(receipt>=0) {
        struct stat st;
        if(fstat(receipt,&st)||!S_ISREG(st.st_mode)||st.st_uid!=SHENG_FP_BIO_OWNER_UID||(st.st_mode&077)||st.st_nlink!=1){close(receipt);return -1;}
        ssize_t n=read(receipt,saved,sizeof(saved)-1);close(receipt);
        if(n<0)return -1;
        if(strcmp(saved,ready)==0)return 0;
        if(strncmp(saved,boot,strlen(boot))==0){fprintf(stderr,"Fingerprint initialization failed or interrupted in this boot; restart required\n");return -1;}
    } else if(errno!=ENOENT)return -1;
    if(sheng_fp_db_store(path,(const uint8_t*)pending,(uint32_t)strlen(pending)))return -1;
    uint8_t buf[SHENG_FP_TA_BIO_MIN_SIZE];int32_t status=-1;
    sheng_fp_pack_ta_cmd(buf,sizeof(buf),SHENG_FP_TA_TARGET_BIO,SHENG_FP_TA_BIO_INIT,sizeof(buf));
    if(send(fd,buf,sizeof(buf),&status)||status!=0){fprintf(stderr,"bio_init failed: %d; restart required\n",status);return -1;}
    return sheng_fp_db_store(path,(const uint8_t*)ready,(uint32_t)strlen(ready));
}
#endif
