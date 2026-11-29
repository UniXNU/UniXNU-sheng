/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "../../hal/ShengAudioVolume.h"
#include "../ShengSpeakerEffects.h"
/* Post-av3 curve (DAP Volume Leveler/AGC disabled): step 1 starts at -51 dB
 * (old av2/av3 step 5, verified on device as the minimum normal audible level)
 * and rises monotonically to 0 dB with non-decreasing increments capped at 4 dB. */
static double response(unsigned mode,double hz,int side) {
    ShengSpeakerEffects s={0};double sum=0;
    for(unsigned p=0;p<200;p++) {
        int16_t pcm[960];
        for(unsigned i=0;i<480;i++){int16_t a=(int16_t)(3000*sin(6.283185307179586*hz*(p*480+i)/48000));pcm[2*i]=a;pcm[2*i+1]=side?-a:a;}
        sheng_effects_process(&s,pcm,480,p,mode,1u<<24);
        if(p>=100)for(unsigned i=0;i<480;i++)sum+=(double)pcm[2*i]*pcm[2*i];
    }
    return 20*log10(sqrt(sum/48000)/(3000/sqrt(2)));
}
int main(void) {
    float previous=-73;
    for(unsigned i=0;i<=10000;i++) {
        float v=i/10000.0f,db=sheng_volume_to_db(v);
        assert(isfinite(db)&&db>=previous&&db>=-72&&db<=0);previous=db;
        assert(fabsf(sheng_volume_to_scalar(db)-v)<.000002f);
    }
    assert(fabsf(sheng_volume_to_db(.0625f)+51.0f)<.001f);
    const float expected[]={-72,-51,-48.5f,-46,-43.5f,-40.5f,-37.5f,-34.5f,-31,-27.5f,-24,-20,-16,-12,-8,-4,0};
    for (unsigned i=1;i<=16;++i) {
        assert(fabsf(sheng_volume_to_db(i/16.0f)-expected[i])<.0001f);
        if(i>1) assert(expected[i]-expected[i-1]<=4.0001f);
        if(i>1&&i<=4) assert(fabsf((expected[i]-expected[i-1])-2.5f)<.0001f);
        if(i>2) assert((expected[i]-expected[i-1])>=(expected[i-1]-expected[i-2])-.0001f);
    }
    assert(sheng_volume_to_db(NAN)==-72&&sheng_volume_to_scalar(NAN)==0);
    assert(sheng_audio_quantize(NAN,0,1)==0&&sheng_audio_quantize(100,0,1)==32767);
    double error=0,energy=0;
    for(unsigned i=0;i<480000;i++) {
        double x=.2*sin(6.283185307179586*1000*i/48000);
        int16_t q=sheng_audio_quantize((float)(x*pow(10,-72.0/20)),i,1);
        double e=q-x*pow(10,-72.0/20)*32767;error+=e;energy+=e*e;
    }
    assert(fabs(error/480000)<.01&&energy/480000>.1&&energy/480000<.4);
    for(unsigned mode=0;mode<4;mode++) {
        ShengSpeakerEffects s={0};
        for(unsigned p=0;p<100;p++) {
            int16_t pcm[960],orig[960];
            for(unsigned i=0;i<960;i++)pcm[i]=orig[i]=(int16_t)((i*7919+p*577)%65536-32768);
            sheng_effects_process(&s,pcm,480,p,mode,1u<<24);
            for(unsigned i=0;i<960;i++)if(!mode)assert(pcm[i]==orig[i]);else assert(abs(pcm[i])<=29205);
        }
        for(unsigned p=100;p<104;p++) {
            int16_t z[960]={0};sheng_effects_process(&s,z,480,p,(mode+1)%4,1u<<24);
        }
        int16_t z[960]={0};sheng_effects_process(&s,z,480,10000,mode,1u<<24);
        for(unsigned i=0;i<960;i++)assert(z[i]==0);
    }
    assert(sheng_effect_compressor_gain(8192,8192)==65536);
    assert(sheng_effect_compressor_gain(16384,8192)==46341);
    assert(sheng_effect_compressor_gain(32768,8192)==32768);
    // Channel linking, mode changes, low-volume thresholds and long silence tails.
    ShengSpeakerEffects linked={0};
    for(unsigned p=0;p<500;p++) {
        int16_t pcm[960];
        for(unsigned i=0;i<480;i++)pcm[2*i]=pcm[2*i+1]=p<50?20000:0;
        sheng_effects_process(&linked,pcm,480,p,1,1u<<24);
        for(unsigned i=0;i<480;i++){assert(pcm[2*i]==pcm[2*i+1]);if(p>490)assert(pcm[2*i]==0);}
    }
    assert(linked.active.gain[0]>65000&&linked.active.gain[1]>65000);
    double low=response(1,30,0),mid=response(1,1000,0),presence=response(1,3500,0);
    assert(low < -12&&mid > -1&&mid < .1&&presence < -1.4&&presence > -1.8);
    assert(response(2,60,0)<-12);
    double mono=response(3,1000,0),side=response(3,1000,1);
    assert(side-mono>1.4&&side-mono<1.7);
    printf("PASS volume curve/inverse/quiet dither, bypass, bounded stereo peaks, transition/reset, spectral response and M/S width; low=%.2f mid=%.2f presence=%.2f width=%.2f dB\n",low,mid,presence,side-mono);
}
