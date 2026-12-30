/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stdint.h>
#include <stddef.h>

/* Shared with NativeHexagon. This selector accepts only a contiguous
 * single-chain NativeAnePlan v1 with external X/W and rank-one FP16 rows.
 * Use integer loads for unaligned wire fields and epsilon in the kernel. */
#define NH_DIRECT_SC 0x03030100U
#define NH_DIRECT_MAX 64U
#define NH_DIRECT_BYTES 16384U
struct nh_direct_op {
    uint32_t op,x,w,y,m,n,k,ih,iw,r,s,t,p,epsilon;
};
struct nh_direct_plan {
    struct nh_direct_op ops[NH_DIRECT_MAX];
    uint32_t count, bytes[3];
};

static inline uint32_t nh_word(const uint8_t *p)
{
    uint32_t v;
    __builtin_memcpy(&v,p,4);
    return v;
}

static inline int nh_table(uint32_t off,uint32_t bytes,uint32_t total)
{
    return !(off & 3U) && off>=84U && off<=total && bytes<=total-off;
}

static inline int nh_disjoint(uint32_t a,uint32_t na,uint32_t b,uint32_t nb)
{
    return a<=b ? na<=b-a : nb<=a-b;
}

static inline int nh_direct_lower(const void *raw,size_t size,struct nh_direct_plan *out)
{
    if (!out) return 0;
    out->count=0;
    if (!raw || size<84 || size>NH_DIRECT_BYTES) return 0;
    const uint8_t *p=(const uint8_t *)raw;
    if (nh_word(p)!=0x454e414eU || nh_word(p+4)!=1 || nh_word(p+8)!=84 ||
        nh_word(p+12)!=size || nh_word(p+16)!=73 || nh_word(p+20) ||
        nh_word(p+40) || nh_word(p+44) || nh_word(p+48)) return 0;
    uint32_t count=nh_word(p+24), nt=nh_word(p+28);
    uint32_t ops=nh_word(p+32), ts=nh_word(p+36);
    if (!count || count>NH_DIRECT_MAX || nt!=count+2 ||
        !nh_table(ops,36*count,(uint32_t)size) || !nh_table(ts,36*nt,(uint32_t)size) ||
        !nh_disjoint(ops,36*count,ts,36*nt)) return 0;
    const uint32_t k=nh_word(p+ts+8);
    if (!k || k>8192) return 0;
    uint32_t w=nh_word(p+ts+36+8);
    if (w!=k && w!=2*k) return 0;
    for (uint32_t i=0;i<nt;i++) {
        const uint8_t *t=p+ts+i*36;
        uint32_t n=i==1?w:k;
        if (nh_word(t) || nh_word(t+4)!=1 || nh_word(t+8)!=n || nh_word(t+12) ||
            nh_word(t+16) || nh_word(t+20) || nh_word(t+24) || nh_word(t+28)!=2*n ||
            nh_word(t+32)) return 0;
    }
    uint32_t stride=(k*2+127U)&~127U;
    __builtin_memset(out->ops,0,count*sizeof(out->ops[0]));
    for (uint32_t i=0;i<count;i++) {
        const uint8_t *s=p+ops+i*36;
        uint32_t op=nh_word(s), weight=nh_word(s+12);
        if (op<9 || op>16 || nh_word(s+4) || nh_word(s+8)!=(i?i+1:0) ||
            nh_word(s+16)!=0xffffffffU || nh_word(s+20)!=0xffffffffU || nh_word(s+24)!=i+2)
            return 0;
        if (op<=10 || op>=15) {
            if (weight!=1 || w!=(op==9?2*k:k)) return 0;
        } else if (weight!=1 && weight!=0xffffffffU) return 0;
        struct nh_direct_op *d=&out->ops[i];
        uint32_t off=nh_word(s+28), len=nh_word(s+32);
        if (op==9 || op==10) {
            if (len!=4 || !nh_table(off,len,(uint32_t)size) ||
                !nh_disjoint(off,len,ts,36*nt) || !nh_disjoint(off,len,ops,36*count)) return 0;
            d->epsilon=nh_word(p+off);
            if (!d->epsilon || d->epsilon>=0x7f800000U) return 0;
        } else if (len || off) return 0;
        d->op=op; d->m=d->n=1; d->k=k;
        d->x=i ? 0x80000000U | ((i-1)*stride) : 0;
        d->y=i*stride;
    }
    out->bytes[0]=2*k; out->bytes[1]=2*w; out->bytes[2]=(count-1)*stride+2*k;
    out->count=count;
    return 1;
}

/* Pass the session's own descriptor metadata, never a client-supplied IOVA. */
static inline int nh_direct_range(uint32_t base,uint32_t capacity,uint64_t offset,
                                  uint32_t len,uint32_t need,int input_only,int output)
{
    return base && !(capacity&4095U) && (uint64_t)base+capacity<=0x100000000ULL && !(base&4095U) && !(offset&4095U) && offset<=capacity &&
           len>=need && need && len<=capacity-offset &&
           (uint64_t)base+offset+len<=0x100000000ULL && !(input_only && output);
}
