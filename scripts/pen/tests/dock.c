// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include "../PenDockPolicy.h"
static PenDockInput input(unsigned seq,int docked,uint64_t time) {return (PenDockInput){.sampled_ms=time,.sequence=seq,.valid=1,.docked=docked};}
int main(void) {
    PenDockPolicy p={0};
    assert(!pen_dock_step(&p,input(1,0,1000),1000));
    assert(!pen_dock_step(&p,input(2,1,2000),2000));
    assert(!pen_dock_step(&p,input(2,1,2000),2100)); // repeated cached snapshot is not confirmation
    assert(pen_dock_step(&p,input(3,1,3000),3000)==PenDockNoticeAttached);
    assert(!pen_dock_step(&p,input(4,1,4000),4000));
    assert(!pen_dock_step(&p,input(5,0,5000),5000));
    assert(!pen_dock_step(&p,input(6,1,6000),6000)); // physical bounce cancels
    assert(!pen_dock_step(&p,input(7,0,7000),7000));
    assert(pen_dock_step(&p,input(8,0,8000),8000)==PenDockNoticeRemoved);
    PenDockInput bad=input(9,1,9000);bad.valid=0;
    assert(!pen_dock_step(&p,bad,9000));
    assert(!pen_dock_step(&p,input(10,1,10000),16000)); // stale
    assert(!pen_dock_step(&p,input(11,1,20000),19000)); // future
    assert(!pen_dock_step(&p,input(12,1,21000),21000));
    assert(!pen_dock_step(&p,input(13,1,20000),21000)); // out of order
    assert(pen_dock_step(&p,input(14,1,22000),22000)==PenDockNoticeAttached);
    p.sequence=UINT32_MAX;
    assert(!pen_dock_step(&p,input(0,0,23000),23000));
    assert(pen_dock_step(&p,input(1,0,24000),24000)==PenDockNoticeRemoved);
    p=(PenDockPolicy){0};assert(!pen_dock_step(&p,input(1,1,1000),1000)); // startup docked is silent too
    puts("PASS dock UI policy: silent startup, distinct fresh confirmations, bounce/invalid/stale/future/order rejection, sequence wrap, one notice per edge");
}
