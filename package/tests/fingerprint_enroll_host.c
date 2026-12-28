/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include "../../drivers/NativeTouchID/FingerprintEnroll.h"
int main(void){
 ShengFpEnrollIdle s;sheng_fp_enroll_activity(&s,0);
 assert(!sheng_fp_enroll_idle(&s,29999));assert(sheng_fp_enroll_idle(&s,30000));
 assert(!sheng_fp_enroll_remaining(&s,30000));assert(!sheng_fp_enroll_remaining(&s,999999));
 // Continue for an hour, well beyond both the former 40-touch and 300s caps.
 for(unsigned i=1;i<=720;i++) {uint64_t now=(uint64_t)i*5000;assert(!sheng_fp_enroll_idle(&s,now));sheng_fp_enroll_activity(&s,now);}
 assert(!sheng_fp_enroll_idle(&s,3600000+29999));assert(sheng_fp_enroll_idle(&s,3600000+30000));
 puts("PASS enrollment idle renewal: 720 touches/1h, idle boundary and clamped remaining time");return 0;
}
