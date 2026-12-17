/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* One kernel lock for the yielding (standard) secure world calls of every board driver, as Linux holds qcom_scm_lock around each
 * yielding SCM call (qcom_scm-smc.c __scm_smc_do): from the first SMC through its INTERRUPTED resumes and any wait-queue resumes, and
 * released before a busy call's pause. The secure world serves one yielding call at a time; an unserialized second one gets busy
 * (-12) back while the first is interrupted. Fast calls (bit 31 of the function id: PSCI, IS_CALL_AVAIL, WAITQ_GET_*) take no lock.
 * The lock is a mutex: callers run on a kernel thread that may sleep, with no spin lock held and interrupts and preemption enabled.
 * It is the innermost lock: nothing else is taken while it is held, and no callback runs under it. */
#ifndef SHENG_SCM_H
#define SHENG_SCM_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void sheng_scm_lock(void);
void sheng_scm_unlock(void);
static inline int sheng_scm_yielding(uint64_t function) {return !(function & 0x80000000u);}
#ifdef __cplusplus
}
#endif
#endif
