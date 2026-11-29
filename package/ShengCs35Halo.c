/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "ShengCs35Halo.h"
#include "ShengCs35l43.h"

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | (uint32_t)p[2]<<8 | p[3];
}
static int window(uint32_t kind, uint32_t *base, uint32_t *span, uint32_t *stride) {
    switch (kind) {
    case 5: *base=0x2800000; *span=0x8000; *stride=4; break;
    case 6: *base=0x3400000; *span=0x1ff8; *stride=4; break;
    case 0x10: *base=0x3800000; *span=0x4fec; *stride=5; break;
    case 0x11: *base=0x2000000; *span=0x6000; *stride=3; break;
    case 0x12: *base=0x2c00000; *span=0x17f4; *stride=3; break;
    default: return 0;
    }
    return 1;
}
static int region(uint32_t kind, uint32_t word, uint32_t bytes, uint32_t *reg) {
    uint32_t base,span,stride;
    if (!reg || !window(kind,&base,&span,&stride) || !bytes || (bytes&3) || word>UINT32_MAX/stride) return 0;
    uint32_t offset=word*stride;
    if (stride==3) offset&=~3u;
    if ((offset&3) || offset>span || bytes>span-offset) return 0;
    *reg=base+offset;return 1;
}
static int valid_algorithm(const Cs35Algorithm *a) {
    return a->id && a->xm<=8192 && a->xm_words<=8192-a->xm &&
        a->ym<=2046 && a->ym_words<=2046-a->ym;
}
int cs35_halo_algorithms(const uint8_t *p, uint32_t n, Cs35Algorithms *out) {
    if (!out) return 0;
    out->count=0;
    if (!p || n<44) return 0;
    const uint32_t count=be32(p+36);
    if (!count || count>CS35_HALO_MAX_ALGORITHMS || n!=44+24*count || be32(p+n-4)!=0xbedead) return 0;
    /* The firmware itself owns an algorithm region in addition to n_algs. */
    Cs35Algorithm first={be32(p+12),be32(p+16),be32(p+20),be32(p+24),be32(p+28),be32(p+32)};
    if (!valid_algorithm(&first)) return 0;
    out->algorithms[0]=first;
    for (uint32_t i=0;i<count;++i) {
        const uint8_t *q=p+40+24*i;
        Cs35Algorithm a={be32(q),be32(q+4),be32(q+8),be32(q+12),be32(q+16),be32(q+20)};
        if (!valid_algorithm(&a)) return 0;
        for (uint32_t j=0;j<=i;++j) if (out->algorithms[j].id==a.id) return 0;
        out->algorithms[i+1]=a;
    }
    out->count=count+1;return 1;
}
int cs35_halo_read_algorithms(const Cs35HaloIo *io, Cs35Algorithms *out) {
    uint8_t bytes[44+24*CS35_HALO_MAX_ALGORITHMS];
    if (!out) return 0;
    out->count=0;
    if (!io || !io->read || !io->read(io->context,0x2800000,bytes,40)) return 0;
    const uint32_t count=be32(bytes+36);
    if (!count || count>CS35_HALO_MAX_ALGORITHMS) return 0;
    const uint32_t size=44+24*count;
    for (uint32_t at=40;at<size;) {
        const uint32_t take=size-at>CS35_HALO_TRANSFER_BYTES?CS35_HALO_TRANSFER_BYTES:size-at;
        if (!io->read(io->context,0x2800000+at,bytes+at,take)) return 0;
        at+=take;
    }
    return cs35_halo_algorithms(bytes,size,out);
}
static const Cs35Algorithm *find(const Cs35Algorithms *t, uint32_t id) {
    if (!t || !t->count || t->count>CS35_HALO_MAX_ALGORITHMS+1) return 0;
    for (uint32_t i=0;i<t->count;++i) if (t->algorithms[i].id==id) return &t->algorithms[i];
    return 0;
}
int cs35_halo_coefficient_register(const Cs35Algorithms *t, const Cs35Coefficient *c, uint32_t *reg) {
    if (!c || !c->data || !c->bytes || (c->bytes&3) || (c->offset&3)) return 0;
    const Cs35Algorithm *a=find(t,c->algorithm);
    if (!a || !valid_algorithm(a) || c->kind==0x10 || (c->version>>8)!=a->version) return 0;
    uint32_t base,span,stride;
    if (!window(c->kind,&base,&span,&stride)) return 0;
    const int xm=c->kind==5 || c->kind==0x11;
    const uint32_t word=xm?a->xm:a->ym, words=xm?a->xm_words:a->ym_words;
    if (!words || words>UINT32_MAX/stride) return 0;
    uint32_t start;
    if (!region(c->kind,word,4,&start)) return 0;
    /* Packed bases are rounded down. Count that leading alignment only within
     * the physical algorithm window; preserve WMDR's byte-offset semantics. */
    const uint32_t available=words*stride+(word*stride-(start-base));
    if (c->offset>available || c->bytes>available-c->offset ||
        c->offset>span-(start-base) || c->bytes>span-(start-base)-c->offset) return 0;
    if (!reg) return 0;
    *reg=start+c->offset;return 1;
}
int cs35_halo_control_register(const Cs35Algorithms *t, const Cs35Control *c, uint32_t *reg) {
    if (!c || (c->kind!=5 && c->kind!=6) || !c->bytes || (c->bytes&3)) return 0;
    const Cs35Algorithm *a=find(t,c->algorithm);
    if (!a || !valid_algorithm(a)) return 0;
    const uint32_t base=c->kind==5?a->xm:a->ym, words=c->kind==5?a->xm_words:a->ym_words;
    if (c->words>words || c->bytes/4>words-c->words) return 0;
    return region(c->kind,base+c->words,c->bytes,reg);
}
static int valid_segment(const Cs35FirmwareSegment *s) {
    if (!s->data || !s->bytes || (s->bytes&3) || (s->reg&3)) return 0;
    const uint32_t types[]={5,6,0x10,0x11,0x12};
    for (unsigned i=0;i<5;++i) {
        uint32_t base,span,stride;window(types[i],&base,&span,&stride);
        if (s->reg>=base && s->reg-base<=span && s->bytes<=span-(s->reg-base)) return 1;
    }
    return 0;
}
static int write_span(const Cs35HaloIo *io,uint32_t reg,const uint8_t *data,uint32_t n) {
    for (uint32_t at=0;at<n;) {
        const uint32_t take=n-at>CS35_HALO_TRANSFER_BYTES?CS35_HALO_TRANSFER_BYTES:n-at;
        if (!io->write(io->context,reg+at,data+at,take)) return 0;
        at+=take;
    }
    return 1;
}
int cs35_halo_preload(const Cs35HaloIo *io,const ShengStockAudio *s,unsigned amp,Cs35Algorithms *t) {
    if (t) t->count=0;
    if (!t || !io || !io->read || !io->write || !s || !s->available || amp>=6 ||
        !s->firmware || !s->firmware_count || s->firmware_count>1024 ||
        !s->amps[amp].coefficients || !s->amps[amp].count || s->amps[amp].count>4096) return 0;
    for (uint32_t i=0;i<s->firmware_count;++i) if (!valid_segment(s->firmware+i)) return 0;
    uint8_t state[4];
    if (!io->read(io->context,0x2bc1000,state,4) || (be32(state)&1) ||
        !io->read(io->context,0x2900,state,4) || !(be32(state)&2)) return 0;
    for (uint32_t i=0;i<s->firmware_count;++i) {
        const Cs35FirmwareSegment *f=s->firmware+i;
        if (!write_span(io,f->reg,f->data,f->bytes)) return 0;
    }
    if (!cs35_halo_read_algorithms(io,t)) return 0;
    /* Resolve every relocation before applying any coefficient. */
    for (uint32_t i=0;i<s->amps[amp].count;++i) {
        uint32_t reg;
        if (!cs35_halo_coefficient_register(t,s->amps[amp].coefficients+i,&reg)) {t->count=0;return 0;}
    }
    for (uint32_t i=0;i<s->amps[amp].count;++i) {
        const Cs35Coefficient *c=s->amps[amp].coefficients+i;uint32_t reg;
        if (!cs35_halo_coefficient_register(t,c,&reg) || !write_span(io,reg,c->data,c->bytes)) {t->count=0;return 0;}
    }
    return 1;
}

/* Register protocol from the manufacturer's sheng-u-oss CS35L43 driver.
 * Runtime control locations always come from the loaded firmware's metadata
 * and algorithm table, rather than compiled-in XM addresses. */
#define HALO_CORE 0x2bc1000u
#define HALO_SOFT_RESET 0x2b80010u
#define HALO_MPU_LOCK 0x2bc3140u
#define HALO_MBOX 0x13020u
/* HALO operations have one serialized audio-thread owner. Copy the last
 * transaction into the failing runtime before cleanup changes registers. */
static uint32_t last_reg, last_value, last_io;
static int read_word(const Cs35HaloIo *io, uint32_t reg, uint32_t *value) {
    uint8_t b[4];
    last_reg=reg; last_value=0; last_io=2;
    if (!io->read(io->context,reg,b,4)) return 0;
    *value=be32(b); last_value=*value; last_io=1; return 1;
}
static int write_word(const Cs35HaloIo *io, uint32_t reg, uint32_t value) {
    const uint8_t b[]={(uint8_t)(value>>24),(uint8_t)(value>>16),(uint8_t)(value>>8),(uint8_t)value};
    const int ok=io->write(io->context,reg,b,4);
    last_reg=reg; last_value=value; last_io=ok?3:4; return ok;
}
static int update_word(const Cs35HaloIo *io, uint32_t reg, uint32_t mask, uint32_t value) {
    uint32_t old;
    return read_word(io,reg,&old) && write_word(io,reg,(old&~mask)|(value&mask));
}
static int valid_io(const Cs35HaloIo *io) {return io && io->read && io->write && io->delay_ms;}
static int equal_name(const char *a, const char *b) {
    if (!a || !b) return 0;
    for (unsigned i=0;i<64;++i) {if (a[i]!=b[i]) return 0;if (!a[i]) return 1;}
    return 0;
}
static const Cs35Control *control(const ShengStockAudio *s, const char *name, uint32_t algorithm) {
    if (!s || !s->controls || !s->control_count || s->control_count>4096) return 0;
    const Cs35Control *found=0;
    for (uint32_t i=0;i<s->control_count;++i) {
        const Cs35Control *c=s->controls+i;
        if (!equal_name(c->name,name) || c->algorithm!=algorithm) continue;
        if (found || c->kind!=5 || c->bytes!=4) return 0;
        found=c;
    }
    return found;
}
static int resolve_controls(const ShengStockAudio *s, Cs35HaloRuntime *r, int resolve) {
    static const char *const names[]={"HALO_STATE","AUDIO_STATE","ERROR","ALLOW_ACT_BOOT","CAL_AMBIENT","INP_CND_CH_BAL"};
    const uint32_t algorithms[]={0x1820d6,0x5f212,0x5f212,0x5f224,0x5f210,0x5f20e};
    uint32_t *const regs[]={&r->halo,&r->audio,&r->error,&r->allow_boot,&r->ambient,&r->balance};
    for (unsigned i=0;i<6;++i) {
        const Cs35Control *c=control(s,names[i],algorithms[i]);
        if (!c || (resolve && !cs35_halo_control_register(&r->algorithms,c,regs[i]))) return 0;
    }
    if (resolve) for (unsigned i=0;i<6;++i) for (unsigned j=0;j<i;++j) if (*regs[i]==*regs[j]) return 0;
    return 1;
}
int cs35_halo_shutdown(const Cs35HaloIo *io, Cs35HaloRuntime *r) {
    if (!r || !valid_io(io)) return 0;
    const int poisoned=r->phase==Cs35HaloPoisoned;
    int ok=1;
    /* A failed mute must not prevent disabling the amplifier or the core. */
    if (!update_word(io,CS35_DACPCM1_INPUT,0x3f,0)) ok=0;
    if (!update_word(io,CS35_BLOCK_ENABLES,1,0)) ok=0;
    io->delay_ms(io->context,2);
    if (!write_word(io,CS35_GLOBAL_ENABLES,0)) ok=0;
    if (!update_word(io,HALO_CORE,1,0)) ok=0;
    if (!update_word(io,HALO_SOFT_RESET,1,1)) ok=0;
    if (!update_word(io,CS35_ASP_ENABLES1,0x3000f,0)) ok=0;
    if (!update_word(io,CS35_BLOCK_ENABLES,0x3700,0)) ok=0;
    /* Re-lock MPU even if configuration failed while its key was open. */
    if (!write_word(io,HALO_MPU_LOCK,0)) ok=0;
    r->algorithms.count=0;
    r->phase=ok && !poisoned?Cs35HaloIdle:Cs35HaloPoisoned;
    return ok && !poisoned;
}
static int failed(const Cs35HaloIo *io, Cs35HaloRuntime *r) {
    r->fault_reg=last_reg; r->fault_value=last_value; r->fault_io=last_io; r->fault_phase=r->phase;
    /* Startup is still AMP_EN=0/PCM Zero. Capture clock/reset evidence only
     * here; audible faults must go straight to shutdown without extra I/O. */
    if (r->phase==Cs35HaloLoaded) {
        const uint32_t regs[]={HALO_CORE,HALO_SOFT_RESET,0x2900,0x290c,
            CS35_REFCLK_INPUT,CS35_ASP_ENABLES1,CS35_BLOCK_ENABLES,CS35_GLOBAL_ENABLES,
            CS35_IRQ1_EINT_1,CS35_IRQ1_EINT_2,0x10018,0x2b80000,
            0x2bc3104,0x2bc310c,0x2bc3114,0x2bc7008,
            0x2bc3100,0x2bc3108,0x2bc3110,0x2bc3000,0x2bc3004,0x2bc3008,0x25e2040,0x25e2044};
        for (unsigned i=0;i<24;++i) {
            uint8_t bytes[4]; r->fault_hw[i]=UINT32_MAX;
            if (io->read(io->context,regs[i],bytes,4)) r->fault_hw[i]=be32(bytes);
        }
    }
    r->phase=Cs35HaloPoisoned;
    (void)cs35_halo_shutdown(io,r);return 0;
}
static int healthy(const Cs35HaloIo *io, const Cs35HaloRuntime *r) {
    uint32_t v;
    if (!(read_word(io,HALO_CORE,&v) && (v&1) && read_word(io,r->halo,&v) && v==2 &&
        read_word(io,r->error,&v) && !v &&
        read_word(io,CS35_IRQ1_EINT_1,&v) && !(v&CS35_EINT1_ERRORS) &&
        read_word(io,0x10018,&v) && !(v&0xc1))) return 0; // NMI, MPU, stream arbiter
    // Manufacturer check_dsp_regs also requires all four fault scratch words
    // to be zero; a stable HALO_STATE alone cannot qualify a faulted core.
    for (unsigned i=0;i<4;++i) if (!read_word(io,0x2b805c0u+8*i,&v) || v) return 0;
    return 1;
}
int cs35_halo_load(const Cs35HaloIo *io, const ShengStockAudio *s, unsigned amp, Cs35HaloRuntime *r) {
    if (!r || r->phase!=Cs35HaloIdle || !valid_io(io) || !s || !s->available || amp>=6 ||
        !resolve_controls(s,r,0) || s->amps[amp].tx_mask>15) return 0;
    r->tx_mask=s->amps[amp].tx_mask;
    uint32_t v;
    if (!read_word(io,CS35_BLOCK_ENABLES,&v) || (v&1) ||
        !read_word(io,CS35_DACPCM1_INPUT,&v) || (v&0x3f) ||
        /* Manufacturer cold-start baseline (cs35l43_dsp_reset): stopped0x80,
         * then run0x281. Keep the board-specific core configuration. */
        !write_word(io,HALO_CORE,0x80) || !update_word(io,HALO_SOFT_RESET,1,1) ||
        !update_word(io,0x2900,2,2) || !cs35_halo_preload(io,s,amp,&r->algorithms) ||
        !resolve_controls(s,r,1)) return failed(io,r);
    /* Stock startup default, not a fabricated factory resistance/checksum.
     * Per-unit CAL_R_SEL remains in the selected coefficients unless genuine
     * device calibration has been supplied by its owner. */
    /* HALO_STATE is writable metadata. Clear the prior generation so a stale
     * value of 2 cannot qualify a core that failed to execute after reset. */
    if (!write_word(io,r->halo,0) || !write_word(io,r->ambient,30)) return failed(io,r);
    r->phase=Cs35HaloLoaded;return 1;
}
int cs35_halo_start(const Cs35HaloIo *io, Cs35HaloRuntime *r) {
    if (!r || !valid_io(io) || r->phase!=Cs35HaloLoaded) return 0;
    uint32_t v;
    if (!read_word(io,CS35_BLOCK_ENABLES,&v) || (v&1) ||
        !read_word(io,CS35_DACPCM1_INPUT,&v) || (v&0x3f) ||
        !read_word(io,HALO_CORE,&v) || (v&1) || !write_word(io,r->halo,0) ||
        /* GLOBAL_EN brings the clock/power state machine out of standby.
         * AMP_EN remains clear and PCM Zero: no speaker output is enabled.
         * Establish the active domain before qualifying HALO. */
        !update_word(io,CS35_ASP_ENABLES1,0x3000f,0x30000|r->tx_mask) ||
        !update_word(io,CS35_BLOCK_ENABLES,0x3700,0x3700) ||
        !write_word(io,CS35_GLOBAL_ENABLES,1)) return failed(io,r);
    /* Configure permissions in the live clock/power domain immediately before
     * core execution, as wm_halo_configure_mpu does in the original start path.
     * Clear pre-execution sticky violations only with the core stopped; any
     * newly raised fault still causes the normal protected shutdown. */
    if (!write_word(io,HALO_MPU_LOCK,0x5555) || !write_word(io,HALO_MPU_LOCK,0xaaaa)) return failed(io,r);
    const uint32_t offsets[]={0,4,8,12,20};
    for (unsigned bank=0;bank<4;++bank) for (unsigned i=0;i<5;++i) {
        const uint32_t reg=0x2bc3000+bank*24+offsets[i];
        /* Preserve the exact manufacturer request. No published implemented-bit
         * mask supports comparing every readback bit with0xffffffff. */
        if (!write_word(io,reg,UINT32_MAX) || !read_word(io,reg,&v)) return failed(io,r);
    }
    const uint32_t statuses[]={0x2bc3104,0x2bc310c,0x2bc3114};
    for (unsigned i=0;i<3;++i)
        if (!write_word(io,statuses[i],0) || !read_word(io,statuses[i],&v) || v) return failed(io,r);
    if (!write_word(io,HALO_MPU_LOCK,0) || !write_word(io,0x10018,0xc1) ||
        !read_word(io,0x10018,&v) || (v&0xc1) ||
        !update_word(io,HALO_CORE,0x281,0x281)) return failed(io,r);
    /* Finite software deadline; no busy wait or assumed successful boot. */
    for (unsigned ms=0;ms<100;++ms) {
        if (!read_word(io,r->halo,&v)) return failed(io,r);
        if (v==2) {
            /* The stock firmware initializes peripheral routing, including
             * DACPCM1=DSP. Re-establish the muted host-owned boundary after
             * core initialization before handing this phase to PLAY. */
            if (!healthy(io,r) || !update_word(io,CS35_BLOCK_ENABLES,1,0) ||
                !update_word(io,CS35_DACPCM1_INPUT,0x3f,0) || !write_word(io,r->balance,0) ||
                !read_word(io,r->balance,&v) || v) return failed(io,r);
            r->phase=Cs35HaloRunning;return 1;
        }
        io->delay_ms(io->context,1);
    }
    return failed(io,r);
}
int cs35_halo_boot(const Cs35HaloIo *io, const ShengStockAudio *s, unsigned amp, Cs35HaloRuntime *r) {
    return cs35_halo_load(io,s,amp,r) && cs35_halo_start(io,r);
}
int cs35_halo_check(const Cs35HaloIo *io, Cs35HaloRuntime *r) {
    if (!r || !valid_io(io) || (r->phase!=Cs35HaloRunning && r->phase!=Cs35HaloPlaying &&
        r->phase!=Cs35HaloAudible)) return 0;
    uint32_t state;
    if (!healthy(io,r) || !read_word(io,r->audio,&state) ||
        (r->phase==Cs35HaloAudible && state!=1 && state!=2 && state!=7)) return failed(io,r);
    return 1;
}
int cs35_halo_play(const Cs35HaloIo *io, Cs35HaloRuntime *r) {
    if (!r || !valid_io(io) || r->phase!=Cs35HaloRunning) return 0;
    uint32_t state;
    /* pause leaves the core loaded but the global/ASP/monitor domain off.
     * Restore its inputs before mailbox execution, for every resume as well. */
    if (!read_word(io,CS35_BLOCK_ENABLES,&state) || (state&1) ||
        !read_word(io,CS35_DACPCM1_INPUT,&state) || (state&0x3f) ||
        !update_word(io,CS35_ASP_ENABLES1,0x3000f,0x30000|r->tx_mask) ||
        !update_word(io,CS35_BLOCK_ENABLES,0x3700,0x3700) || !write_word(io,CS35_GLOBAL_ENABLES,1) ||
        !healthy(io,r) || !write_word(io,HALO_MBOX,0x02000003) ||
        !write_word(io,r->allow_boot,1) || !write_word(io,HALO_MBOX,0x0b000001)) return failed(io,r);
    io->delay_ms(io->context,2);
    if (!read_word(io,r->audio,&state) || (state!=1 && state!=2 && state!=6 && state!=7) ||
        !healthy(io,r) || !update_word(io,CS35_BLOCK_ENABLES,1,0) ||
        !update_word(io,CS35_DACPCM1_INPUT,0x3f,0)) return failed(io,r);
    r->phase=Cs35HaloPlaying;return 1;
}
int cs35_halo_output(const Cs35HaloIo *io, Cs35HaloRuntime *r) {
    if (!r || !valid_io(io) || r->phase!=Cs35HaloPlaying) return 0;
    uint32_t state;
    if (!healthy(io,r) || !read_word(io,r->audio,&state) || (state!=1 && state!=2 && state!=7) ||
        !update_word(io,CS35_DACPCM1_INPUT,0x3f,0x36) || !write_word(io,CS35_GLOBAL_ENABLES,1) ||
        !update_word(io,CS35_BLOCK_ENABLES,1,1)) return failed(io,r);
    r->phase=Cs35HaloAudible;return 1;
}
int cs35_halo_mute(const Cs35HaloIo *io, Cs35HaloRuntime *r) {
    if (!r || !valid_io(io) || (r->phase!=Cs35HaloPlaying && r->phase!=Cs35HaloAudible)) return 0;
    if (!update_word(io,CS35_DACPCM1_INPUT,0x3f,0) || !update_word(io,CS35_BLOCK_ENABLES,1,0)) return failed(io,r);
    r->phase=Cs35HaloPlaying;return 1;
}
int cs35_halo_pause(const Cs35HaloIo *io, Cs35HaloRuntime *r) {
    if (!r || !valid_io(io) || (r->phase!=Cs35HaloPlaying && r->phase!=Cs35HaloAudible)) return 0;
    uint32_t state;
    if (!update_word(io,CS35_DACPCM1_INPUT,0x3f,0) || !update_word(io,CS35_BLOCK_ENABLES,1,0) ||
        !write_word(io,HALO_MBOX,0x0b000002)) return failed(io,r);
    io->delay_ms(io->context,2);
    if (!read_word(io,r->audio,&state) || (state!=0 && state!=2 && state!=6) ||
        !write_word(io,CS35_GLOBAL_ENABLES,0) || !update_word(io,CS35_ASP_ENABLES1,0x3000f,0) ||
        !update_word(io,CS35_BLOCK_ENABLES,0x3700,0) || !healthy(io,r)) return failed(io,r);
    r->phase=Cs35HaloRunning;return 1;
}
