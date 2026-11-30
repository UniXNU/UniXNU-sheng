// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../PenConnectionPolicy.h"
static PenConnectionInput input(uint64_t t,uint32_t seq) {
    PenConnectionInput in={0};in.address=0x123456789abcULL;in.sampled_ms=t;in.sequence=seq;
    in.valid=in.docked=in.powered=1;return in;
}
int main(void) {
    PenConnectionInput empty={0};
    assert(!pen_retain_paired_identity(empty,0x123456789abcULL,0,1000).address);
    assert(pen_retain_paired_identity(empty,0x123456789abcULL,1,1000).address==0x123456789abcULL);
    empty.address=0x123456789abdULL;
    assert(pen_retain_paired_identity(empty,0x123456789abcULL,1,1000).address==empty.address);
    PenConnectionPolicy p={0};PenConnectionInput in=input(1000,1);
    assert(pen_connection_step(&p,in,1000)==PenWait);
    assert(pen_connection_step(&p,in,1100)==PenWait&&!p.deadline_ms);
    in.sampled_ms=2000;in.sequence++;
    assert(pen_connection_step(&p,in,2000)==PenScan&&p.deadline_ms==32000);
    assert(pen_connection_step(&p,in,3999)==PenWait);
    // Undocked + unpaired must immediately cancel pairing rather than prompting off-dock.
    in.docked=0;assert(pen_connection_step(&p,in,3999)==PenWait&&!p.deadline_ms);
    in.sampled_ms=4000;assert(pen_connection_step(&p,in,4000)==PenWait&&!p.deadline_ms);
    // Redocking starts a fresh bounded pairing attempt.
    in.docked=1;in.sequence++;assert(pen_connection_step(&p,in,4001)==PenWait&&!p.deadline_ms);
    in.sequence++;in.sampled_ms=4002;assert(pen_connection_step(&p,in,4002)==PenScan&&p.deadline_ms==34002);
    in.found=1;in.sampled_ms=6002;assert(pen_connection_step(&p,in,6002)==PenConnect);
    in.sampled_ms=34002;assert(pen_connection_step(&p,in,34002)==PenExpired&&p.retry_ms==49002);
    in.docked=0;in.paired=1;in.sampled_ms=49002;assert(pen_connection_step(&p,in,49002)==PenExpired); // no off-dock retry
    in.docked=1;in.paired=0;in.sequence++;assert(pen_connection_step(&p,in,49003)==PenWait&&!p.deadline_ms);
    in.sequence++;assert(pen_connection_step(&p,in,49004)==PenConnect); // same address redock
    in.connected=in.paired=1;assert(pen_connection_step(&p,in,49005)==PenConnected&&!p.deadline_ms);
    in.connected=in.paired=in.found=0;in.sampled_ms=50000;
    assert(pen_connection_step(&p,in,50000)==PenScan); // forgotten while docked: discovery, not cached profile route
    in.sampled_ms=80000;assert(pen_connection_step(&p,in,80000)==PenExpired);
    in.sampled_ms=94999;assert(pen_connection_step(&p,in,94999)==PenExpired);
    in.sampled_ms=95000;assert(pen_connection_step(&p,in,95000)==PenScan&&p.deadline_ms==125000);
    in.valid=0;assert(pen_connection_step(&p,in,95001)==PenUnavailable&&!p.deadline_ms&&!p.retry_ms);
    in=input(100000,1);assert(pen_connection_step(&p,in,105001)==PenUnavailable);
    in.sampled_ms=100001;assert(pen_connection_step(&p,in,100000)==PenUnavailable);
    in=input(110000,1);in.address=0;assert(pen_connection_step(&p,in,110000)==PenUnavailable);
    in.address=0xffffffffffffULL;assert(pen_connection_step(&p,in,110000)==PenUnavailable);
    memset(&p,0,sizeof p);in=input(120000,UINT32_MAX);in.powered=0;
    assert(pen_connection_step(&p,in,120000)==PenWait);
    in.sequence=0;assert(pen_connection_step(&p,in,120001)==PenWait&&!p.deadline_ms);
    in.powered=1;assert(pen_connection_step(&p,in,120002)==PenScan);
    // The physical PMIC identity is a runtime input, not a device-specific whitelist.
    for(unsigned i=1;i<=256;++i) {
        in=input(200000,1);in.address=((uint64_t)i<<32)|((uint64_t)i*0x1020304);
        memset(&p,0,sizeof p);assert(pen_connection_step(&p,in,200000)==PenWait);
        in.sequence++;assert(pen_connection_step(&p,in,200001)==PenScan&&p.address==in.address);
        in.address^=0x100;in.sequence++;assert(pen_connection_step(&p,in,200002)==PenWait);
        in.sequence++;assert(pen_connection_step(&p,in,200003)==PenScan&&p.address==in.address);
    }
    puts("PASS policy: dynamic identities, exact stability, cadence, forget-to-discovery, same-pen redock, bounded docked retries, off-dock expiry, stale/power-off, sequence wrap");
}
