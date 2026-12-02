/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ShengCs35Halo.h"
#include "../ShengCs35l43.h"
static unsigned checks;
#define CHECK(x) do {++checks;if (!(x)) {fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x);exit(1);}} while (0)
static uint32_t regs[2048][2], used, calls, fault, stuck, bad_audio, dsp_error, delays, touches;
static unsigned shutdown_seen, mpu_error;
static uint8_t table[140], payload[4]={0};
static uint32_t get(uint32_t reg) {for (unsigned i=0;i<used;++i) if (regs[i][0]==reg) return regs[i][1];return 0;}
static void set(uint32_t reg,uint32_t v) {
    for (unsigned i=0;i<used;++i) if (regs[i][0]==reg) {regs[i][1]=v;return;}
    CHECK(used<2048);regs[used][0]=reg;regs[used++][1]=v;
}
static void be(uint8_t *p,uint32_t v) {p[0]=(uint8_t)(v>>24);p[1]=(uint8_t)(v>>16);p[2]=(uint8_t)(v>>8);p[3]=(uint8_t)v;}
static uint32_t word(const uint8_t *p) {return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];}
#define XM(w) (0x2800000u+4u*(w))
static int read_reg(void *ctx,uint32_t reg,uint8_t *p,uint32_t bytes) {
    (void)ctx;++calls;CHECK(bytes && !(bytes&3) && bytes<=128 && !(reg&3));
    if (calls==fault) return 0;
    if (reg>=0x2800000 && reg-0x2800000+bytes<=sizeof table) memcpy(p,table+(reg-0x2800000),bytes);
    else {CHECK(bytes==4);be(p,reg==0x2bc3000 ? get(reg)&3u : get(reg));}
    return 1;
}
static int write_reg(void *ctx,uint32_t reg,const uint8_t *p,uint32_t bytes) {
    (void)ctx;++calls;CHECK(bytes==4 && !(reg&3));
    if (reg==CS35_DACPCM1_INPUT) shutdown_seen|=1;
    if (reg==CS35_BLOCK_ENABLES) shutdown_seen|=2;
    if (reg==0x2bc1000) shutdown_seen|=4;
    if (reg==0x2bc3140) shutdown_seen|=8;
    if (calls==fault) return 0;
    const uint32_t value=word(p),old=get(reg);
    set(reg,reg==0x10018 ? old&~value : value);
    if (reg==0x2bc1000 && (value&1)) {
        CHECK((value&0x281)==0x281);
        CHECK(!(get(CS35_BLOCK_ENABLES)&1) && !(get(CS35_DACPCM1_INPUT)&0x3f));
        CHECK(get(0x2bc3140)==0 && get(XM(200+357))==30 && get(XM(100))==0);
        for (unsigned bank=0;bank<4;++bank) {
            const unsigned offsets[]={0,4,8,12,20};
            for (unsigned i=0;i<5;++i) CHECK(get(0x2bc3000+24*bank+offsets[i])==UINT32_MAX);
        }
        if (mpu_error) {set(0x10018,0x40);set(0x2bc3104,0x10001);}
        if (!stuck && !mpu_error && get(CS35_GLOBAL_ENABLES) &&
            (get(CS35_ASP_ENABLES1)&0x30000)==0x30000 &&
            (get(CS35_BLOCK_ENABLES)&0x3700)==0x3700) set(XM(100),2);
        set(XM(700+16),dsp_error);
        set(CS35_DACPCM1_INPUT,0x36); // observed firmware routing initialization
    }
    if (reg==0x13020 && value==0x0b000001) {
        CHECK(get(CS35_GLOBAL_ENABLES)==1);
        CHECK(get(XM(900+36))==1 && (get(CS35_ASP_ENABLES1)&0x30000)==0x30000);
        CHECK((get(CS35_BLOCK_ENABLES)&0x3300)==0x3300 && !(get(CS35_BLOCK_ENABLES)&1));
        set(XM(700+11),bad_audio?3:2);
        set(CS35_DACPCM1_INPUT,0x36); // PLAY may also restore its DSP route
    }
    if (reg==0x13020 && value==0x0b000002) set(XM(700+11),bad_audio?4:0);
    if (reg==CS35_GLOBAL_ENABLES && value && !(get(CS35_BLOCK_ENABLES)&1)) {
        /* Global clock/power may start before HALO, while PCM is still Zero. */
        CHECK(!(get(CS35_DACPCM1_INPUT)&0x3f) || get(0x2bc1000)&1);
    }
    if (reg==CS35_BLOCK_ENABLES && (value&1) && !(old&1)) {
        CHECK(get(0x2bc1000)&1);CHECK((get(CS35_DACPCM1_INPUT)&0x3f)==0x36);
        CHECK(get(XM(700+11))==2);++touches;
    }
    return 1;
}
static void delay(void *ctx,uint32_t ms) {(void)ctx;delays+=ms;}
static Cs35HaloIo io={NULL,read_reg,write_reg,delay};
static Cs35Control controls[]={
    {0x1820d6,5,0,4,"HALO_STATE"}, {0x5f212,5,11,4,"AUDIO_STATE"},
    {0x5f212,5,16,4,"ERROR"}, {0x5f224,5,36,4,"ALLOW_ACT_BOOT"},
    {0x5f210,5,357,4,"CAL_AMBIENT"}, {0x5f20e,5,1,4,"INP_CND_CH_BAL"}, {0x1820d6,5,0,4,"HALO_STATE"}};
static Cs35FirmwareSegment fw={0x3800000,4,payload};
static Cs35Coefficient coefficient={5,12,0x5f210,0x6060300,4,payload};
static ShengStockAudio stock;
static Cs35HaloRuntime runtime;
static void reset(void) {
    used=calls=fault=stuck=bad_audio=dsp_error=delays=touches=shutdown_seen=mpu_error=0;
    memset(table,0,sizeof table);memset(&runtime,0,sizeof runtime);memset(&stock,0,sizeof stock);
    be(table+12,0x1820d6);be(table+16,0x10300);be(table+20,100);be(table+24,40);
    be(table+36,4);be(table+136,0xbedead);
    const uint32_t ids[]={0x5f210,0x5f212,0x5f224,0x5f20e}, bases[]={200,700,900,1000}, sizes[]={500,50,50,50};
    for (unsigned i=0;i<4;++i) {
        uint8_t *p=table+40+24*i;be(p,ids[i]);be(p+4,0x60603);be(p+8,bases[i]);be(p+12,sizes[i]);
    }
    stock.available=1;stock.firmware=&fw;stock.firmware_count=1;stock.controls=controls;stock.control_count=6;
    for (unsigned i=0;i<6;++i) {stock.amps[i].coefficients=&coefficient;stock.amps[i].count=1;}
}
static void muted(void) {CHECK(!(get(CS35_BLOCK_ENABLES)&1));CHECK(!(get(CS35_DACPCM1_INPUT)&0x3f));}
static void stopped(void) {muted();CHECK(!(get(0x2bc1000)&1));CHECK(!get(CS35_GLOBAL_ENABLES));CHECK(!get(0x2bc3140));}
static void boot(void) {CHECK(cs35_halo_boot(&io,&stock,0,&runtime));CHECK(runtime.phase==Cs35HaloRunning);muted();}
static void play(void) {boot();CHECK(cs35_halo_play(&io,&runtime));CHECK(runtime.phase==Cs35HaloPlaying);muted();}
static void output(void) {play();CHECK(cs35_halo_output(&io,&runtime));CHECK(runtime.phase==Cs35HaloAudible);}
static void transport(void) {
    const unsigned rx1[]={0,2,2,3,3,1};
    for (unsigned amp=0;amp<6;++amp) {
        reset();Cs35Step steps[CS35_MAX_STEPS];Cs35Run runner;
        Cs35StockAmp config={0};config.rx1=rx1[amp];config.rx2=rx1[amp]+4;config.gain=18;config.noise_gate=16245;
        config.tx_mask=(amp==1 || amp==2 || amp==3 || amp==5)?1:0;
        config.tx_sources[0]=config.tx_mask?0x36:0;
        const unsigned slots[]={0,1,0,3,0,2};for(unsigned i=0;i<4;++i)config.tx_slots[i]=slots[amp];
        unsigned n=cs35_stock_amp_program(steps,&config);
        CHECK(n && n<CS35_MAX_STEPS);cs35_run_start(&runner,steps,n);
        for (;;) {
            Cs35Action a;int k=cs35_run_next(&runner,&a);if (k==Cs35Finished) break;
            if (k==Cs35Wait) continue;
            uint32_t reg=word(a.bytes),v=get(reg);
            if (!a.read_length) {v=word(a.bytes+4);set(reg,v);}
            cs35_run_result(&runner,v);muted();
        }
        CHECK((get(CS35_ASP_CONTROL2)&0xffff0755)==0x20200000);
        CHECK((get(CS35_ASP_DATA_CONTROL5)&0x3f)==24 && (get(CS35_ASP_DATA_CONTROL1)&0x3f)==24);
        CHECK((get(CS35_REFCLK_INPUT)&0xff7)==(0x28<<5|0x10));
        CHECK(get(CS35_FS_MON_0)==(18|33<<12));
        CHECK((get(CS35_ASP_FRAME_CONTROL5)&0x3f3f)==(rx1[amp]|(rx1[amp]+4)<<8));
        CHECK(get(0x4c40)==8 && get(0x4c44)==9 && get(0x4c48)==0x29 && get(0x4c4c)==0x19);
        CHECK(get(0x4c50)==0x18 && get(0x4c54)==0x28);
        CHECK((get(0x6808)&0x3fff)==16245 && !(get(CS35_BLOCK_ENABLES2)&0x100000));
        CHECK((get(0x4810)&0x3f3f3f3f)==slots[amp]*0x01010101);
        for(unsigned i=0;i<4;++i)CHECK((get(0x4c20+4*i)&0x3f)==config.tx_sources[i]);
        config.tx_mask^=1;CHECK(!cs35_stock_amp_program(steps,&config));config.tx_mask^=1;
        config.tx_slots[2]=8;CHECK(!cs35_stock_amp_program(steps,&config));config.tx_slots[2]=0;
        config.tx_sources[0]=1;CHECK(!cs35_stock_amp_program(steps,&config));
    }
    Cs35Step s[CS35_MAX_STEPS];CHECK(!cs35_stock_transport_program(s,4,8,18));
    CHECK(!cs35_stock_transport_program(s,1,4,18));CHECK(!cs35_stock_transport_program(s,0,4,19));
}
int main(void) {
    transport();
    for(unsigned mask=0;mask<16;++mask) {
        reset();stock.amps[0].tx_mask=mask;
        CHECK(cs35_halo_load(&io,&stock,0,&runtime) && runtime.phase==Cs35HaloLoaded);stopped();
        CHECK(!touches && !cs35_halo_play(&io,&runtime) && !cs35_halo_output(&io,&runtime));
        CHECK(cs35_halo_start(&io,&runtime) && runtime.phase==Cs35HaloRunning && !get(XM(1001)));
        CHECK(!cs35_halo_start(&io,&runtime));
        CHECK(cs35_halo_play(&io,&runtime) && (get(CS35_ASP_ENABLES1)&0x3000f)==(0x30000|mask));
        CHECK(cs35_halo_output(&io,&runtime) && cs35_halo_check(&io,&runtime));
        CHECK(cs35_halo_mute(&io,&runtime) && runtime.phase==Cs35HaloPlaying);muted();
        CHECK(cs35_halo_pause(&io,&runtime) && !(get(CS35_ASP_ENABLES1)&0x3000f));
    }
    reset();output();set(XM(700+11),4);CHECK(!cs35_halo_check(&io,&runtime));stopped();
    reset();output();CHECK(touches==1);
    CHECK(cs35_halo_pause(&io,&runtime) && runtime.phase==Cs35HaloRunning);muted();
    CHECK(cs35_halo_play(&io,&runtime));CHECK(cs35_halo_output(&io,&runtime));
    CHECK(cs35_halo_shutdown(&io,&runtime) && runtime.phase==Cs35HaloIdle);stopped();
    reset();set(0x10018,0x40);set(0x2bc3104,0x10001);boot(); // stopped-core stale status is cleared
    reset();mpu_error=1;CHECK(!cs35_halo_boot(&io,&stock,0,&runtime));stopped();
    CHECK(runtime.fault_hw[12]==0x10001); // fresh execution faults stay terminal
    reset();stock.control_count=4;CHECK(!cs35_halo_boot(&io,&stock,0,&runtime) && !calls);
    reset();stock.control_count=7;CHECK(!cs35_halo_boot(&io,&stock,0,&runtime) && !calls);
    reset();controls[4].words=500;CHECK(!cs35_halo_boot(&io,&stock,0,&runtime));stopped();controls[4].words=357;
    reset();CHECK(!cs35_halo_play(&io,&runtime) && !cs35_halo_output(&io,&runtime) && !calls);
    reset();stuck=1;CHECK(!cs35_halo_boot(&io,&stock,0,&runtime) && delays>=100);stopped();
    reset();dsp_error=1;CHECK(!cs35_halo_boot(&io,&stock,0,&runtime));stopped();
    reset();set(XM(100),2);stuck=1;CHECK(!cs35_halo_boot(&io,&stock,0,&runtime));stopped();
    reset();play();set(0x2bc1000,0);CHECK(!cs35_halo_output(&io,&runtime));stopped();
    reset();play();set(CS35_IRQ1_EINT_1,CS35_EINT1_ERRORS);CHECK(!cs35_halo_output(&io,&runtime));stopped();
    for(unsigned i=0;i<4;++i){reset();output();set(0x2b805c0+8*i,1);CHECK(!cs35_halo_check(&io,&runtime));stopped();}
    reset();play();set(0x10018,0x40);CHECK(!cs35_halo_output(&io,&runtime));stopped();
    reset();boot();bad_audio=1;CHECK(!cs35_halo_play(&io,&runtime));stopped();
    reset();output();bad_audio=1;CHECK(!cs35_halo_pause(&io,&runtime));stopped();
    for (unsigned operation=0;operation<5;++operation) {
        reset();
        if (operation==1) boot();if (operation==2) play();if (operation==3 || operation==4) output();
        unsigned start=calls;
        int (*op)(const Cs35HaloIo *,Cs35HaloRuntime *)=operation==1?cs35_halo_play:operation==2?cs35_halo_output:
            operation==3?cs35_halo_pause:cs35_halo_shutdown;
        CHECK(operation?op(&io,&runtime):cs35_halo_boot(&io,&stock,0,&runtime));
        unsigned count=calls-start;
        for (unsigned i=1;i<=count;++i) {
            reset();if (operation==1) boot();if (operation==2) play();if (operation==3 || operation==4) output();
            fault=calls+i;shutdown_seen=0;
            CHECK(!(operation?op(&io,&runtime):cs35_halo_boot(&io,&stock,0,&runtime)));
            CHECK(runtime.phase==Cs35HaloPoisoned);
            if (operation!=4) {stopped();CHECK(shutdown_seen==15);}
            fault=0;CHECK(!cs35_halo_shutdown(&io,&runtime));stopped(); // poison cannot be cleared by retry
            unsigned prior=calls;CHECK(!cs35_halo_boot(&io,&stock,0,&runtime) && calls==prior);
        }
    }
    printf("PASS CS35 stock transport/HALO runtime: %u checks\n",checks);return 0;
}
