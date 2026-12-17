/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The secure world call lock (ShengScm.h): allocated by its first user, race-free, and never freed. */
#include <stdbool.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include "ShengScm.h"

static IOLock *scm_lock;

static IOLock *get_scm_lock(void)
{
    IOLock *lock = __atomic_load_n(&scm_lock, __ATOMIC_ACQUIRE);
    while (!lock) {
        IOLock *candidate = IOLockAlloc();
        if (!candidate) {IOSleep(1); continue;}   /* the lock is not optional: wait for memory rather than run unserialized */
        if (__atomic_compare_exchange_n(&scm_lock, &lock, candidate, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) lock = candidate;
        else IOLockFree(candidate);   /* another caller won; lock now holds its lock */
    }
    return lock;
}

void sheng_scm_lock(void) {IOLockLock(get_scm_lock());}

/* Only after sheng_scm_lock, so the lock exists. */
void sheng_scm_unlock(void) {IOLockUnlock(__atomic_load_n(&scm_lock, __ATOMIC_ACQUIRE));}
