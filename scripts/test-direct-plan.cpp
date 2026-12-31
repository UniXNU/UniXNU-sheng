// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compile the actual submission body against host memory and the portable HTP skel.
#include <cassert>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include "BaldurCdspAbi.h"
#include "BaldurCdspProto.h"
#include "QcomDirectPlan.h"
struct Entry { bool used; uint32_t handle, iova, size; void *desc; bool inputOnly; };
struct CdspSession {
    int clientId; uint32_t pd; bool attached;
    uint32_t initHandle, shellHandle, poolHandle;
    Entry dmas[3];
};
struct Reverse {
    CdspSession *owner; bool draining, stopping;
    struct Image { void *data; uint32_t dmaHandle; } images[2];
};
struct CdspRuntime {
    struct { bool sync_failed; } mmu;
    bool mmuInited, attrsValid; uint32_t dspAttrs[7];
    Reverse *reverse; int lock;
};
static CdspRuntime *gCdsp;
static bool locked, fault, timeout, noMemory;
static unsigned calls;
static void IOLockLock(int) { assert(!locked); locked=true; }
static void IOLockUnlock(int) { assert(locked); locked=false; }
static void *IOMallocData(size_t n) { return noMemory ? nullptr : malloc(n); }
static void IOFreeData(void *p,size_t) { free(p); }
static int copyin(uintptr_t a,void *p,size_t n) {
    if (fault) return 1;
    memcpy(p,(void *)a,n);
    return 0;
}
struct Arg { void *ptr; size_t len; };
extern "C" int baldur_htp_skel_handle_invoke(uint64_t,uint32_t,Arg *);
static int cdspInvokeRaw(CdspRuntime *rt,uint32_t pd,int id,uint32_t h,uint32_t sc,
                         baldur_cdsp_karg *args,unsigned n,uint32_t,int32_t *ret) {
    assert(!locked && id==42 && pd==1 && h==99 && n==4 && sc==NH_DIRECT_SC);
    calls++;
    if (timeout) { rt->mmu.sync_failed=true; return -ETIMEDOUT; }
    Arg a[4]={{args[0].ptr,args[0].len}};
    for (unsigned i=1;i<4;i++) {
        auto &m=rt->reverse->owner->dmas[i-1];
        unsigned off=args[i].dma_iova-m.iova;
        assert(args[i].is_dma && off==(i==3?4096U:0U));
        assert(args[i].dma_span==4096 && args[i].len<=4096);
        a[i]={(char *)m.desc+off,args[i].len};
    }
    *ret=baldur_htp_skel_handle_invoke(1,sc,a);
    return 0;
}
extern "C" int
#include "direct.inc"

extern "C" {
int remote_session_control(uint32_t,void *,uint32_t) { return 0; }
int remote_handle64_open(const char *,uint64_t *h) { *h=99; return 0; }
int remote_handle64_close(uint64_t) { return 0; }
int remote_handle64_invoke(uint64_t,uint32_t,Arg *) { abort(); }
void *rpcmem_alloc(int,uint32_t,int n) { return malloc(n); }
int rpcmem_to_fd(void *) { return 1; }
void rpcmem_free(void *p) { free(p); }
void rpcmem_deinit() {}
int qcom_htp_direct_plan(uint64_t h,const void *p,size_t len,void *x,void *w,void *y) {
    CdspSession s={42,1,true,1,2,3,{}};
    Reverse r={&s,false,false,{{x,4},{w,5}}};
    CdspRuntime rt={{false},true,true,{0,0,0,0,0,0,0x1008c73},&r,0};
    gCdsp=&rt;
    baldur_cdsp_invoke_req q={};
    q.handle=h; q.sc=NH_DIRECT_SC; q.nbufs=4;
    q.args[0].ptr=(uintptr_t)p; q.args[0].len=len;
    void *ptrs[]={x,w,(char *)y-4096};
    for (unsigned i=0;i<3;i++) {
        s.dmas[i]={true,i+8,0x60000000U+i*8192,i==2?8192U:4096U,ptrs[i],false};
        auto &a=q.args[i+1];
        a.flags=BALDUR_CDSP_ARG_DMA_HANDLE; a.dma_handle=i+8;
        a.len=4096; a.ptr=i==2?4096:0;
    }
    baldur_cdsp_invoke_out out={};
    unsigned before=calls;
    auto submit=[&]{return baldur_cdsp_session_direct(&s,&q,&out);};
#define REJECT(field,value) do { auto old=field; field=value; int rc=submit(); assert(rc!=0 && rc==out.transport_rc && out.dsp_retval==-1 && !locked && calls==before); field=old; } while(0)
    REJECT(s.attached,false); REJECT(s.pd,0); REJECT(q.handle,2); REJECT(q.handle,8);
    REJECT(q.sc,0); REJECT(q.nbufs,3); REJECT(q.timeout_ms,60001);
    REJECT(q.args[0].len,len-1); REJECT(fault,true);
    REJECT(noMemory,true); REJECT(q.args[0].reserved,1); REJECT(q.args[0].dma_handle,9);
    REJECT(rt.mmuInited,false); REJECT(rt.attrsValid,false); REJECT(r.draining,true);
    REJECT(q.args[1].reserved,1); REJECT(q.args[3].dma_handle,9);
    REJECT(r.owner,nullptr); REJECT(r.stopping,true); REJECT(rt.mmu.sync_failed,true);
    REJECT(rt.dspAttrs[6],0x75); REJECT(s.poolHandle,8); REJECT(r.images[1].dmaHandle,8);
    REJECT(q.args[2].dma_handle,100); REJECT(q.args[3].dma_handle,8);
    REJECT(s.dmas[2].inputOnly,true); REJECT(q.args[3].len,1);
    REJECT(q.args[3].ptr,1); REJECT(q.args[3].ptr,UINT64_MAX-4095);
    REJECT(s.dmas[2].iova,0xfffff000U); REJECT(s.dmas[1].size,4095);
    timeout=true;
    assert(submit()==-ETIMEDOUT && out.transport_rc==-ETIMEDOUT && !locked && calls==before+1);
    timeout=false;
    assert(submit()!=0 && !locked && calls==before+1); // no retry on poisoned state
    rt.mmu.sync_failed=false; // simulate a fresh runtime
    assert(!submit() && !locked && calls==before+2);
    gCdsp=nullptr;
    return out.dsp_retval;
}
}
