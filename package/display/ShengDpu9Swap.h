// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included once by the sheng legacy display, at file scope.
#pragma once
#include <stdint.h>

namespace sheng_swap {
enum Kind : unsigned { Desktop, Cursor, Other };
enum Counter : unsigned {
    Waits, HeadChange, CursorPreempt, OtherPreempt, Disappeared, Abandoned,
    AbandonedUs, Rewait, BeforeWait, Adjacent, BudgetExpired, Combined, Deferred,
    DesktopOk, CursorOk, OtherOk, DesktopFail, CursorFail, OtherFail,
    DesktopTiming, CursorTiming=DesktopTiming+3, OtherTiming=CursorTiming+3,
    CursorHist=OtherTiming+3, Words=CursorHist+9
};
static_assert(Words==37, "sheng swap v1 wire size");
static uint64_t counters[Words];
static inline void add(unsigned index,uint64_t value=1) {
    __atomic_fetch_add(&counters[index],value,__ATOMIC_RELAXED);
}
static inline void confirm(Kind kind,uint64_t validated,uint64_t submitted,uint64_t now) {
    add(DesktopOk+kind);
    const unsigned base=DesktopTiming+3*kind;
    const uint64_t total=now-validated;
    add(base,submitted-validated);
    add(base+1,now-submitted);
    add(base+2,total);
    if(kind==Cursor) {
        static constexpr unsigned bounds[]={100,250,500,1000,2000,4000,8000,16000};
        unsigned bin=0;
        while(bin<8 && total>bounds[bin])++bin;
        add(CursorHist+bin);
    }
}
} // namespace sheng_swap

extern "C" __attribute__((visibility("default"))) unsigned sheng_swap_snapshot_v1(uint64_t *values,unsigned count) {
    if(!values || count!=sheng_swap::Words)return 0;
    for(unsigned i=0;i<count;++i)values[i]=__atomic_load_n(&sheng_swap::counters[i],__ATOMIC_RELAXED);
    return 1;
}
