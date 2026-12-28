// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../../../drivers/ShengHidInput/PenMotion.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
int main() {
    using namespace penMotion;
    assert(valid(defaults)&&valid(PEN_MOTION_V2)&&valid(PEN_MOTION_V2|5000u|(3u<<13)));
    assert(!valid(0)&&!valid(PEN_MOTION_V2|5001u)&&!valid(PEN_MOTION_V2|(3u<<17)));
    assert(pen_motion_gain(PEN_MOTION_V2)==0);
    for(unsigned units=1;units<=5000;++units) {
        assert(pen_motion_slider_units(pen_motion_slider_position(units))==units);
        assert(pen_motion_gain(PEN_MOTION_V2|units)>=100);
    }
    // Same deterministic resting noise for each mode, after a settling period.
    for(unsigned mode=1;mode<=3;++mode) {
        Filter f;long long rawEnergy=0,filteredEnergy=0;
        for(int i=0;i<2400;++i) {
            int noise=((i*73)%41)-20, x=16000+noise,y=10000-noise;
            f.update(x,y,10000ull*(i+1),mode,true);
            if(i>100) {rawEnergy+=noise*noise;filteredEnergy+=(x-16000)*(x-16000);}
        }
        assert(filteredEnergy<rawEnergy/3);
        std::printf("mode %u resting variance ratio %.4f\n",mode,double(filteredEnergy)/rawEnergy);
    }
    // A steady fast stroke should not acquire a long smoothing tail. Variable
    // intervals represent IRQ scheduling, rather than assuming fixed 100 Hz.
    Filter f;uint64_t now=1;int worstLag=0;
    for(int i=0;i<160;++i) {
        now+=(i%2?5000:15000);int raw=1000+int(now/100),x=raw,y=raw;
        f.update(x,y,now,2,true);
        if(i>30&&raw-x>worstLag)worstLag=raw-x;
    }
    assert(worstLag<220); // <22 ms at this 10k units/s ramp, synthetic only.
    std::printf("balanced variable-rate fast ramp lag <= %d units\n",worstLag);
    int x=30000,y=20000;f.update(x,y,now+200000,2,true);assert(x==30000&&y==20000);
    f.update(x,y,now+210000,2,false);x=100;y=200;f.update(x,y,now+220000,2,true);assert(x==100&&y==200);
    Scroll resting;
    for(int i=0;i<2000;++i)assert(resting.update(16000+(i%41)-20,10000ull*(i+1),true,defaults)==0);
    auto travel=[](unsigned speed) {
        Scroll s;int total=0;
        for(int i=0;i<=1000;++i)total+=s.update(20000-i*10,10000ull*(i+1),true,speed);
        return total;
    };
    const int slow=travel(PEN_MOTION_V2|100u),half=travel(PEN_MOTION_V2|1000u),fast=travel(PEN_MOTION_V2|5000u);
    assert(slow>=0&&half>slow&&fast>half);
    assert(travel(PEN_MOTION_V2)==0);
    assert(travel(PEN_MOTION_V2|32768u|5000u)==-fast);
    Scroll ultra;int ultraTotal=0;
    for(int i=0;i<=3000;++i)ultraTotal+=ultra.update(30000-i*10,10000ull*(i+1),true,PEN_MOTION_V2|1);
    assert(ultraTotal==1); // Lowest nonzero speed still works in one panel traversal.
    Scroll s;assert(!s.update(20000,1,true,PEN_MOTION_V2|5000u));
    assert(s.update(0,10001,true,PEN_MOTION_V2|5000u)==2);
    assert(!s.update(0,20001,true,PEN_MOTION_V2|5000u)); // no queued burst
    assert(!s.update(20000,220001,true,defaults)); // gap reanchors
    assert(!s.update(0,230001,false,defaults));
    assert(!s.update(30000,240001,true,defaults));
    assert(!s.update(1000,250001,true,100)); // setting change reanchors
    std::printf("scroll rates %d/%d/%d; quiet noise, burst cap, gap/mode/settings reset PASS\n",slow,half,fast);
}
