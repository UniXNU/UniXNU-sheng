// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <stdbool.h>
#include <assert.h>
#include <stdio.h>
#include "../FocusPenKeymap.h"
int main(void) {
    (void)&penKeyboardService;
    for(unsigned a=0;a<3;++a)for(unsigned b=0;b<3;++b) {
        unsigned options=(PEN_MOTION_DEFAULT&~((3u<<17)|(3u<<19)))|(a<<17)|(b<<19);
        assert(pen_motion_valid(options));
        CFMutableArrayRef map=penKeymap(NULL,options);assert(map);
        assert(CFArrayGetCount(map)==(a!=1)+(b!=1));
        for(CFIndex i=0;i<CFArrayGetCount(map);++i) {
            CFDictionaryRef entry=CFArrayGetValueAtIndex(map,i);
            uint64_t source=penCFNumber(CFDictionaryGetValue(entry,CFSTR("HIDKeyboardModifierMappingSrc")));
            assert(source==penPageKeys[0] || source==penPageKeys[1]);
            assert(penCFNumber(CFDictionaryGetValue(entry,CFSTR("HIDKeyboardModifierMappingDst")))==0x700000000ull);
            assert(pen_motion_key_mode(options,source==penPageKeys[1])!=1);
        }
        CFMutableArrayRef again=penKeymap(map,options);assert(CFEqual(map,again));
        CFRelease(again);CFRelease(map);
    }
    const void *keys[]={CFSTR("HIDKeyboardModifierMappingSrc"),CFSTR("HIDKeyboardModifierMappingDst")};
    int64_t src=0x700000004,dst=0x700000005;
    CFNumberRef n1=CFNumberCreate(NULL,kCFNumberSInt64Type,&src),n2=CFNumberCreate(NULL,kCFNumberSInt64Type,&dst);
    const void *values[]={n1,n2};CFDictionaryRef entry=CFDictionaryCreate(NULL,keys,values,2,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    const void *entries[]={entry};CFArrayRef original=CFArrayCreate(NULL,entries,1,&kCFTypeArrayCallBacks);
    CFMutableArrayRef map=penKeymap(original,PEN_MOTION_DEFAULT);assert(CFEqual(CFArrayGetValueAtIndex(map,0),entry));
    CFRelease(map);CFRelease(original);CFRelease(entry);CFRelease(n1);CFRelease(n2);
    puts("PASS per-key scroll/page/disabled mapping, native-key exclusion, unrelated mapping preservation and idempotence; no live service writes");
}
