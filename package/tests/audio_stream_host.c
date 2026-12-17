/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ShengAudioStream.h"
static unsigned checks;
#define CHECK(x) do {++checks; if (!(x)) {fprintf(stderr,"FAIL %u: %s\n",__LINE__,#x); exit(1);}} while (0)
static ArAnswer answer(const ArStream *s, unsigned slot, unsigned token) {
    ArAnswer a = {0};
    a.opcode = s->capture ? AR_OP_READ_DONE : AR_OP_WRITE_DONE;
    a.kind = s->capture ? ArReadDone : ArWriteDone;
    a.src_domain = GPR_DOMAIN_ADSP; a.dst_domain = GPR_DOMAIN_APPS;
    a.src_port = s->endpoint; a.dst_port = s->port; a.token = token;
    a.address = s->base + slot * s->bytes; a.handle = s->handle;
    a.data_bytes = s->capture ? s->bytes : 0;
    return a;
}
int main(void) {
    for (unsigned capture = 0; capture < 2; ++capture) {
        ArStream s = {0}; unsigned slot = 99, result = 99;
        CHECK(!ar_stream_begin(&s, UINT64_MAX-8, 960, 8, 4, 0x2001, 0x6001, capture));
        CHECK(!ar_stream_begin(&s, 0x1d0000000ULL, 960, 9, 4, 0x2001, 0x6001, capture));
        CHECK(ar_stream_begin(&s, 0x1d0000000ULL, 960, 8, 4, 0x2001, 0x6001, capture));
        CHECK(!ar_stream_reserve(&s, 0, &slot));
        for (unsigned n = 1; n <= 8; ++n) {CHECK(ar_stream_reserve(&s,n,&slot)); CHECK(slot==n-1);}
        CHECK(s.pending==8 && !ar_stream_reserve(&s,9,&slot));
        ArAnswer valid = answer(&s, 3, 4), a;
        for (unsigned n = 0; n < 13; ++n) {
            a = valid;
            switch (n) {
            case 0: a.token++; break; case 1: a.handle++; break;
            case 2: a.address--; break; case 3: a.address=s.base-1; break;
            case 4: a.address=s.base+8*960; break; case 5: a.address=UINT64_MAX; break;
            case 6: a.src_domain++; break; case 7: a.dst_domain++; break;
            case 8: a.src_port++; break; case 9: a.dst_port++; break;
            case 10: a.kind=ArUnknown; break; case 11: a.opcode++; break; default: a.token=0;
            }
            CHECK(ar_stream_complete(&s,&a,&result)==0); CHECK(s.pending==8);
        }
        if (capture) {
            for (unsigned n=0; n<6; ++n) {
                a=valid;
                switch(n) {
                case 0: a.offset=1; break; case 1: a.data_bytes=3; break;
                case 2: a.offset=962; break; case 3: a.data_bytes=962; break;
                case 4: a.offset=960; a.data_bytes=2; break;
                default: a.offset=UINT32_MAX; a.data_bytes=UINT32_MAX;
                }
                CHECK(!ar_stream_complete(&s,&a,&result)); CHECK(s.pending==8);
            }
            a=valid; a.offset=960; a.data_bytes=0;
            CHECK(ar_stream_complete(&s,&a,&result)==1); CHECK(result==3 && s.pending==7);
        } else CHECK(ar_stream_complete(&s,&valid,&result)==1);
        CHECK(!ar_stream_complete(&s,&valid,&result)); CHECK(s.pending==7);
        CHECK(ar_stream_reserve(&s,9,&slot) && slot==3);
        CHECK(!ar_stream_complete(&s,&valid,&result));
        a=answer(&s,3,9); a.status=1;
        CHECK(ar_stream_complete(&s,&a,&result)==-1 && s.pending==7);
        ar_stream_retire(&s); CHECK(s.pending==0 && !s.active);
        CHECK(!ar_stream_complete(&s,&a,&result));
        CHECK(ar_stream_begin(&s,s.base,960,8,4,0x2001,0x6001,capture));
        CHECK(ar_stream_reserve(&s,100,&slot));
        CHECK(!ar_stream_complete(&s,&valid,&result));
        a=answer(&s,slot,100); CHECK(ar_stream_complete(&s,&a,&result)==1);
        s.poisoned=1; CHECK(!ar_stream_begin(&s,s.base,960,8,4,0x2001,0x6001,capture));
    }
    printf("PASS audio-stream: %u checks\n",checks);
    return 0;
}
