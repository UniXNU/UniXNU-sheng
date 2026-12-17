/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SHENG_FP_ENROLL_H
#define SHENG_FP_ENROLL_H
#include <stdint.h>
#define SHENG_FP_ENROLL_IDLE_MS 30000u
/* No enrollment-wide timeout or touch-count limit. Call on actual activity. */
typedef struct { uint64_t last_activity_ms; } ShengFpEnrollIdle;
static inline void sheng_fp_enroll_activity(ShengFpEnrollIdle *s,uint64_t now) { s->last_activity_ms=now; }
static inline int sheng_fp_enroll_idle(const ShengFpEnrollIdle *s,uint64_t now) {
 return now>=s->last_activity_ms && now-s->last_activity_ms>=SHENG_FP_ENROLL_IDLE_MS;
}
static inline unsigned sheng_fp_enroll_remaining(const ShengFpEnrollIdle *s,uint64_t now) {
 if(sheng_fp_enroll_idle(s,now))return 0;
 return now>=s->last_activity_ms ? SHENG_FP_ENROLL_IDLE_MS-(unsigned)(now-s->last_activity_ms) : SHENG_FP_ENROLL_IDLE_MS;
}
#endif
