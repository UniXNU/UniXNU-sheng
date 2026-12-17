/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Board stereo enhancement, 48 kHz. Generic filters, not Dolby DAP/Atmos.
 * No extra bass gain, hardware gain or speaker-protection claims. */
#ifndef SHENG_SPEAKER_EFFECTS_H
#define SHENG_SPEAKER_EFFECTS_H
#include <stdint.h>
#include <string.h>
#define SHENG_EFFECTS_MODES 4u
#define SHENG_EFFECTS_FADE 480u
#define SHENG_EFFECTS_Q30 1073741824LL
/* mode 1 balanced, 2 dialogue, 3 wide; 0 exact bypass when settled. */
static const int64_t sheng_effects_coeff[3][3][5] = {
    {{1067794324LL, -2135588649LL, 1067794324LL, -2135555715LL, 1061879759LL}, {1036111985LL, -1500443971LL, 636861115LL, -1500443971LL, 599231276LL}, {1070783744LL, -2091468009LL, 1022297956LL, -2091468009LL, 1019339875LL}},
    {{1061879776LL, -2123759553LL, 1061879776LL, -2123628543LL, 1050148738LL}, {1068788422LL, -2098191619LL, 1030527197LL, -2098191619LL, 1025573795LL}, {997503449LL, -927121967LL, 408620539LL, -927121967LL, 332382164LL}},
    {{1066806283LL, -2133612566LL, 1066806283LL, -2133567781LL, 1059915528LL}, {1036111985LL, -1500443971LL, 636861115LL, -1500443971LL, 599231276LL}, {1070783744LL, -2091468009LL, 1022297956LL, -2091468009LL, 1019339875LL}},
};
typedef struct { int32_t x1,x2,y1,y2; } ShengEffectBiquad;
typedef struct {
    ShengEffectBiquad band[2][3];
    int32_t low[2], envelope[2];
    uint32_t gain[2];
} ShengEffectBank;
typedef struct {
    ShengEffectBank active, old;
    uint64_t next_period;
    uint32_t valid, mode, old_mode, fade, limiter_q16;
} ShengSpeakerEffects;
static inline int32_t sheng_effect_clamp(int64_t x, int32_t bound) {
    return x > bound ? bound : x < -bound ? -bound : (int32_t)x;
}
static inline int32_t sheng_effect_filter(ShengEffectBiquad *s, int32_t x, const int64_t *c) {
    int64_t a=c[0]*x+c[1]*s->x1+c[2]*s->x2-c[3]*s->y1-c[4]*s->y2;
    /* Q8 samples retain low-level filter precision. Bound state to avoid overflow. */
    int32_t y=sheng_effect_clamp(a/SHENG_EFFECTS_Q30, 1<<27);
    s->x2=s->x1;s->x1=x;s->y2=s->y1;s->y1=y;
    return y;
}
/* Piecewise gain law approximates a 2:1 dB compressor at octave envelope ratios.
 * Stereo linking keeps a loud source from moving across the stereo image. */
static inline uint32_t sheng_effect_compressor_gain(int32_t envelope,int32_t threshold) {
    static const uint32_t gains[]={65536,46341,32768,23170,16384,11585,8192};
    if(envelope<=threshold || threshold<=0)return 65536;
    int64_t lower=threshold;
    for(unsigned i=0;i<6;i++) {
        if(envelope<=lower*2)return gains[i]-(uint32_t)(((int64_t)(gains[i]-gains[i+1])*(envelope-lower))/lower);
        lower*=2;
    }
    return 8192;
}
static inline void sheng_effect_frame(ShengEffectBank *s,uint32_t mode,int32_t *l,int32_t *r,uint32_t volume_q24) {
    if (!mode) return;
    for (unsigned b=0;b<3;b++) {
        *l=sheng_effect_filter(&s->band[0][b],*l,sheng_effects_coeff[mode-1][b]);
        *r=sheng_effect_filter(&s->band[1][b],*r,sheng_effects_coeff[mode-1][b]);
    }
    /* Complementary 220 Hz first-order split: low+high reconstruct the signal.
     * Program-dependent reduction only; no makeup gain or sub-bass boost. */
    int32_t input[2]={*l,*r},low[2],high[2];
    for(unsigned ch=0;ch<2;ch++) {
        s->low[ch]+=(int32_t)(((int64_t)(input[ch]-s->low[ch])*30480318)/SHENG_EFFECTS_Q30);
        low[ch]=s->low[ch];high[ch]=input[ch]-low[ch];
    }
    uint32_t gain[2];
    for(unsigned b=0;b<2;b++) {
        int32_t x=b?high[0]:low[0],y=b?high[1]:low[1];
        int32_t peak=x<0?-x:x,other=y<0?-y:y;if(other>peak)peak=other;
        int32_t delta=peak-s->envelope[b];
        s->envelope[b]+=delta>=0?(delta+239)/240:(delta-7199)/7200; /* 5 ms attack, 150 ms release */
        int32_t base=b?(mode==2?4096:16384):8192;
        int32_t threshold=(int32_t)(((int64_t)base*256*volume_q24)/(1<<24));
        if(threshold<256)threshold=256;
        uint32_t target=sheng_effect_compressor_gain(s->envelope[b],threshold);
        uint32_t before=s->gain[b]?s->gain[b]:65536;
        int32_t step=((int32_t)target-(int32_t)before)/240;
        if(!step && target!=before)step=target>before?1:-1;
        gain[b]=s->gain[b]=(uint32_t)((int32_t)before+step);
    }
    for(unsigned ch=0;ch<2;ch++) {
        low[ch]=(int32_t)((int64_t)low[ch]*gain[0]/65536);
        high[ch]=(int32_t)((int64_t)high[ch]*gain[1]/65536);
    }
    if(mode==3) { /* Widen only above the split; keep bass positions stable. */
        int32_t mid=(high[0]+high[1])/2,side=(high[0]-high[1])/2;
        high[0]=mid*5/6+side;high[1]=mid*5/6-side;
    }
    *l=low[0]+high[0];*r=low[1]+high[1];
}
static inline void sheng_effects_reset(ShengSpeakerEffects *s) { memset(s,0,sizeof *s); }
static inline void sheng_effects_process(ShengSpeakerEffects *s,int16_t *pcm,uint32_t frames,uint64_t period,uint32_t mode,uint32_t volume_q24) {
    if(volume_q24>(1u<<24))volume_q24=1u<<24;
    if(mode>=SHENG_EFFECTS_MODES) mode=0;
    if(!s->valid || s->next_period!=period) {
        sheng_effects_reset(s);s->mode=s->old_mode=mode;s->limiter_q16=65536;
    } else if(mode!=s->mode) {
        s->old=s->active;s->old_mode=s->mode;s->mode=mode;s->fade=SHENG_EFFECTS_FADE;
        memset(&s->active,0,sizeof s->active);
    }
    if(!mode && !s->fade) {s->next_period=period+1;s->valid=1;return;}
    for(uint32_t i=0;i<frames;i++) {
        int32_t l=(int32_t)pcm[2*i]*256,r=(int32_t)pcm[2*i+1]*256;
        int32_t ol=l,orr=r;
        sheng_effect_frame(&s->active,s->mode,&l,&r,volume_q24);
        if(s->fade) {
            sheng_effect_frame(&s->old,s->old_mode,&ol,&orr,volume_q24);
            l=(int32_t)(((int64_t)l*(SHENG_EFFECTS_FADE-s->fade)+(int64_t)ol*s->fade)/SHENG_EFFECTS_FADE);
            r=(int32_t)(((int64_t)r*(SHENG_EFFECTS_FADE-s->fade)+(int64_t)orr*s->fade)/SHENG_EFFECTS_FADE);
            --s->fade;
        }
        if(s->mode || s->fade) {
            int32_t peak=l<0?-l:l,ar=r<0?-r:r;if(ar>peak)peak=ar;
            /* Stereo-linked peak ceiling -1 dBFS; immediate attack, ~100 ms release.
             * This controls digital peaks only, not cone excursion or temperature. */
            const int32_t ceiling=29204*256;
            uint32_t target=peak>ceiling?(uint32_t)(((int64_t)ceiling*65536)/peak):65536;
            if(target<s->limiter_q16)s->limiter_q16=target;
            else if(s->limiter_q16<65536)s->limiter_q16+=(65536-s->limiter_q16+4799)/4800;
            if(s->limiter_q16>target)s->limiter_q16=target;
            l=(int32_t)((int64_t)l*s->limiter_q16/65536);r=(int32_t)((int64_t)r*s->limiter_q16/65536);
        }
        pcm[2*i]=(int16_t)sheng_effect_clamp((l+(l>=0?128:-128))/256,32767);
        pcm[2*i+1]=(int16_t)sheng_effect_clamp((r+(r>=0?128:-128))/256,32767);
    }
    s->next_period=period+1;s->valid=1;
}
#endif
