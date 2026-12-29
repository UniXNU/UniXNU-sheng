// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../../package/ShengPenPower.h"
static const uint32_t all = (1u << PenPowerFields) - 1;
static const unsigned order[] = {0,1,5,6,8,4,7,2,3,0,1};
static void response(uint8_t r[24], unsigned field, uint32_t value, uint32_t error) {
    pen_power_put(r,32778); pen_power_put(r+4,1); pen_power_put(r+8,0x50);
    pen_power_put(r+12,0x53+field); pen_power_put(r+16,value); pen_power_put(r+20,error);
}
static void cycle(ShengPenPower *p, uint64_t now, int errorField, int timeoutField, int changed) {
    unsigned steps=0;
    while(p->active) {
        uint8_t q[24],r[24],spare[24];
        unsigned cursor=p->cursor, field=order[cursor];
        assert(pen_power_next(p,q)==24 && p->in_flight);
        assert(pen_power_u32(q)==32778 && pen_power_u32(q+4)==1 && pen_power_u32(q+8)==0x50);
        assert(pen_power_u32(q+12)==0 && pen_power_u32(q+16)==0x53+field && pen_power_u32(q+20)==0);
        assert(!pen_power_next(p,spare));
        response(r,field,0x100+field+(changed && cursor>=9),field==(unsigned)errorField?1:0);
        uint8_t bad[24]; memcpy(bad,r,24);
        pen_power_put(bad+8,0x51); assert(!pen_power_receive(p,bad,24,now));
        memcpy(bad,r,24); pen_power_put(bad+12,0xff); assert(!pen_power_receive(p,bad,24,now));
        memcpy(bad,r,24); pen_power_put(bad,32779); assert(!pen_power_receive(p,bad,24,now));
        memcpy(bad,r,24); pen_power_put(bad+4,2); assert(!pen_power_receive(p,bad,24,now));
        assert(!pen_power_receive(p,r,23,now));
        assert(p->cursor==cursor && p->in_flight);
        int result=field==(unsigned)timeoutField ? pen_power_timeout(p,now) : pen_power_receive(p,r,24,now);
        assert(result==(cursor==10?2:1));
        assert(++steps<=11);
    }
    assert(steps==11);
}
int main(void) {
    ShengPenPower p; uint8_t q[24],r[24]; pen_power_init(&p);
    assert(!p.valid && !pen_power_next(&p,q) && !pen_power_timeout(&p,1));
    pen_power_begin(&p,1000); pen_power_begin(&p,2000); assert(p.started_ms==1000);
    cycle(&p,1010,-1,-1,0);
    assert(p.valid==all && p.sequence==1 && p.sampled_ms==1000);
    for(unsigned i=0;i<PenPowerFields;i++)assert(p.value[i]==0x100+i);
    for(unsigned field=0;field<PenPowerFields;field++) {
        pen_power_begin(&p,2000); cycle(&p,2010,(int)field,-1,0);
        assert(p.valid==(all&~(1u<<field)));
        pen_power_begin(&p,3000); cycle(&p,3010,-1,(int)field,0);
        assert(p.valid==(all&~(1u<<field)));
    }
    pen_power_begin(&p,4000); cycle(&p,4010,-1,-1,1); assert((p.valid&3)==0);
    pen_power_begin(&p,5000); cycle(&p,10000,-1,-1,0); assert(p.valid==all);
    pen_power_begin(&p,10000); cycle(&p,15001,-1,-1,0); assert(!p.valid);
    pen_power_begin(&p,20000); cycle(&p,19999,-1,-1,0); assert(!p.valid);
    pen_power_begin(&p,22000); assert(pen_power_next(&p,q)==24);
    unsigned seq=p.sequence; pen_power_invalidate(&p);
    assert(!p.active && !p.in_flight && !p.valid && p.sequence==seq+1 && !p.sampled_ms);
    response(r,0,0x100,0); assert(!pen_power_receive(&p,r,24,22001));
    puts("PASS power: exact read-only wire IDs, serialization, errors/timeouts, double address, freshness, channel loss");
}
