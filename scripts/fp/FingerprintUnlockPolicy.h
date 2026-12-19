/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SHENG_FP_UNLOCK_POLICY_H
#define SHENG_FP_UNLOCK_POLICY_H
#include <sys/stat.h>
#include <sys/types.h>
static inline int sheng_fp_unlock_allowed(uid_t service,uid_t owner,uid_t console,int is_locked,int disabled){
 return service==0 && owner>=500 && owner<65534 && owner==console && is_locked && !disabled;
}
static inline int sheng_fp_admin_allowed(uid_t service,uid_t owner,uid_t console,int is_locked,int disabled){
 return service==0 && owner>=500 && owner<65534 && owner==console && !is_locked && !disabled;
}
static inline int sheng_fp_db_enrolled(const struct stat *st){
 return st && S_ISREG(st->st_mode) && st->st_uid==0 && !(st->st_mode&077) && st->st_nlink==1 && st->st_size>0;
}
#endif
