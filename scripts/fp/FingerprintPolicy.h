/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SHENG_FP_POLICY_H
#define SHENG_FP_POLICY_H
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdlib.h>
#include <errno.h>
#define FP_OWNER_FILE "/var/db/sheng-fp/owner_uid"
static inline int fp_operation_lock(void) {
    int fd=open("/var/run/sheng-fp-operation.lock",O_CREAT|O_RDWR|O_NOFOLLOW|O_CLOEXEC,0600);
    if(fd<0)return -1;
    struct stat st;
    if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_uid!=0||(st.st_mode&022)||st.st_nlink!=1||flock(fd,LOCK_EX|LOCK_NB)) {close(fd);return -1;}
    return fd;
}
static inline int fp_owner_parse(const char *buf, uid_t *uid) {
    if (!buf || !uid || buf[0]<'0' || buf[0]>'9') return -1;
    errno=0;char *end;unsigned long v=strtoul(buf,&end,10);
    if (*end=='\n') ++end;
    if(errno || *end || v==0 || v>0xfffffffeUL) return -1;
    *uid=(uid_t)v;return 0;
}
static inline int fp_owner_metadata(const struct stat *st) {
    return S_ISREG(st->st_mode) && st->st_uid==0 && !(st->st_mode&077) && st->st_nlink==1;
}
static inline int fp_owner_uid(uid_t *uid) {
    int fd=open(FP_OWNER_FILE,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(fd<0)return -1;
    struct stat st;char buf[32];
    if(fstat(fd,&st)||!fp_owner_metadata(&st)){close(fd);return -1;}
    ssize_t n=read(fd,buf,sizeof(buf)-1);close(fd);
    if(n<=0)return -1;buf[n]=0;
    return fp_owner_parse(buf,uid);
}
#endif
