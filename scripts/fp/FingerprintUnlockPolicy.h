/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SHENG_FP_UNLOCK_POLICY_H
#define SHENG_FP_UNLOCK_POLICY_H
#include <sys/types.h>
static inline int sheng_fp_unlock_allowed(uid_t service,uid_t owner,uid_t console,int is_locked,int disabled){
 return service==0 && owner>=500 && owner<65534 && owner==console && is_locked && !disabled;
}
#endif
