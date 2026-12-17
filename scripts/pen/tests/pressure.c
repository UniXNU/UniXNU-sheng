// SPDX-License-Identifier: Apache-2.0
#include <assert.h>
#include <stdio.h>
#include "../FocusPenPressure.h"
int main(void) {
    uint8_t body[]={0x34,0x12},full[]={5,0x34,0x12},zero[]={0,0},max[]={0xff,0x1f},over[]={0xff,0xff},bad[]={4,0x34,0x12},longer[]={5,1,2,3};
    uint32_t out=9;
    assert(focus_pen_pressure(5,body,2,&out)&&out==0x1234);
    assert(focus_pen_pressure(5,full,3,&out)&&out==0x1234);
    assert(focus_pen_pressure(5,zero,2,&out)&&out==0);
    assert(focus_pen_pressure(5,max,2,&out)&&out==8191);
    assert(focus_pen_pressure(5,over,2,&out)&&out==8191);
    assert(focus_pen_pressure(5,longer,4,&out)&&out==513); // upstream accepts trailing full-report bytes
    out=42;
    assert(!focus_pen_pressure(4,body,2,&out)); assert(!focus_pen_pressure(5,bad,3,&out));
    assert(!focus_pen_pressure(5,body,1,&out));
    assert(!focus_pen_pressure(5,NULL,2,&out)); assert(!focus_pen_pressure(5,body,2,NULL)); assert(out==42);
    puts("PASS pressure: separate/full report ID, little-endian, zero/release, clamp, malformed input");
}
