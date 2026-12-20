// SPDX-License-Identifier: BSD-2-Clause-Patent
// Extracted production lifecycle with deterministic DMA, APM and six-amp peers.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "ShengAudioStream.h"
#include "ShengCs35l43.h"
#include "ShengStockAudio.h"
#include "ShengCs35Halo.h"
#include "ShengStockFallbackEq.h"
#include "ShengAudioOob.h"
#include "ShengAudioAbi.h"
static unsigned checks;
#define CHECK(v) do {++checks;if(!(v)){std::fprintf(stderr,"FAIL %d: %s\n",__LINE__,#v);std::exit(1);}} while(0)
#define IOLog(...) ((void)0)
constexpr uint32_t kPort=0x2001,kRate=48000,kChannels=2,kPeriodFrames=480,kPeriodBytes=1920;
constexpr uint32_t kSlots=8,kInFlight=4,kRingFrames=SHENG_AUDIO_RING_FRAMES,kBufferBytes=65536,kRing=16;
constexpr uint32_t kCapBytes=960,kCapSlots=8,kCapOffset=32768;
constexpr uint32_t kAudioOutputMuted=1u<<4;
static volatile uint32_t sheng_audio_mic_active,sheng_audio_muted;
static unsigned micEdgeCalls;
static void setMicActive(bool active){
    const uint32_t next=active?1u:0u;
    if(sheng_audio_mic_active!=next){sheng_audio_mic_active=next;++micEdgeCalls;}
}
const uint32_t kMicUp[2]={AR_SG_MIC,AR_SG_CAPTURE},kMicDown[2]={AR_SG_CAPTURE,AR_SG_MIC};
static uint64_t clockMs;
static uint64_t nowMs(){return clockMs;}
static uint64_t framesNow(){return 960;}
static uint64_t mach_absolute_time(){return clockMs*1000000;}
static void nanoseconds_to_absolutetime(uint64_t n,uint64_t *v){*v=n;}
static void cacheClean(const void *,size_t){}
static void syncPlayback(){}
static void syncCapture(){}
static void notePeak(const int16_t *,uint32_t,uint32_t){}
static int32_t native_audio_stats[16],native_mic_capture[8],native_audio_sync[5];
static uint32_t native_audio_amps[6][4];
static unsigned ampCalls,ampDown,statusReads,loads,starts,plays,outputs,mutes,pauses,health,shutdowns;
static int ampFailure,loadFailure,phaseFailure,shutdownFailure;
static bool autoProgress,injectLate,dropDsp,seedUserRing;
static int commandFailure,sendFailure,stockFailure,exchangeFailure,policyFault;
static unsigned stockCalls;
static uint32_t gpioValue;
static bool gpioFailure,busFailure;
static unsigned identityFailure;
static std::vector<std::string> events;
static void IOSleep(uint32_t ms){clockMs+=ms;}
static uint32_t rd32(uintptr_t,uint32_t){return gpioFailure?0:gpioValue;}
static void wr32(uintptr_t,uint32_t,uint32_t v){gpioValue=v;}
static bool setupBus(unsigned){return !busFailure;}
static int haloRead(void *,uint32_t,uint8_t *,uint32_t){return 0;}
static int haloWrite(void *,uint32_t,const uint8_t *,uint32_t){return 0;}
static void haloDelay(void *,uint32_t){}
static ShengAudioControl control;
static uint8_t dma[kBufferBytes];
static int16_t playbackRing[kRingFrames*2],captureRing[kRingFrames];
static struct {
    uint32_t token,handle,captureHandle,up,want,serving;
    uintptr_t ampReset;
    uint64_t dspAddr;
    uint8_t *bufferVa;
    int16_t *out,*in;
    ShengAudioControl *ctl;
    bool running,statusRead,tone,micReady,capturing,outputFault,inputFault,outputBlocked,inputBlocked;
    bool legacyGraphs,stockGraphs,priming,stockDapEnabled,outputMapUncertain,inputMapUncertain,micHardwareReady,hwMuted;
    uint32_t recoveryAttempts,inputRecoveryAttempts,micGraphMask;
    uint64_t next,done,first,capNext,capDone,capPos,outputProgress,inputProgress,outputRetry,inputRetry,ampProgress;
    uint32_t inFlight,capInFlight;
    uint32_t periodFrames,periodBytes,capBytes,inFlightMax;
    ArStream playback,capture;
    ArOobLease configuration;
    Cs35HaloRuntime ampRuntime[CS35_AMPS];
    ShengFbEqState legacyEq;
} gAudio;
static ShengStockAudio descriptor;
#define native_stock_audio descriptor
struct Record {uint32_t opcode;std::vector<uint8_t> wire;};
static std::vector<Record> commands,sends;
static void handle(const ArAnswer &);
static bool submit(uint64_t);
static void stopOutput();
static void stopInput();
static bool command(uint32_t,const uint8_t *,uint32_t);
static bool exchange(uint32_t,const uint8_t *,uint32_t,ArAnswer &,bool * = nullptr);
static bool send(const uint8_t *,uint32_t);
static bool nextAnswer(ArAnswer &,uint32_t);
static void pumpStockPlayback();
static bool stageStockGraph();
static ArAnswer completion(const ArStream &s,unsigned slot){
    ArAnswer a={};a.kind=s.capture?ArReadDone:ArWriteDone;a.opcode=s.capture?AR_OP_READ_DONE:AR_OP_WRITE_DONE;
    a.src_domain=GPR_DOMAIN_ADSP;a.dst_domain=GPR_DOMAIN_APPS;a.src_port=s.endpoint;a.dst_port=s.port;
    a.token=s.slot[slot].token;a.address=s.base+slot*s.bytes;a.handle=s.handle;a.data_bytes=s.bytes;return a;
}
static void readAmpStatus(){++statusReads;}
static void powerDownAmps(){++ampDown;}
static bool runProgram(unsigned amp,const Cs35Step *,unsigned,Cs35Run &run){
    ++ampCalls;std::memset(&run,0,sizeof run);run.reads[0]=identityFailure==2?0:identityFailure==3?UINT32_MAX:identityFailure?0xdead:0x35a43;run.reads[1]=0xb2;
    return int(amp)!=ampFailure;
}
static void fail(int stage){native_audio_stats[0]=-stage;}
static void capStage(int stage){native_mic_capture[0]=stage;}
extern "C" int cs35_halo_load(const Cs35HaloIo *,const ShengStockAudio *,unsigned amp,Cs35HaloRuntime *r){
    ++loads;r->phase=int(amp)==loadFailure?Cs35HaloPoisoned:Cs35HaloLoaded;
    return r->phase==Cs35HaloLoaded;
}
static int phase(const Cs35HaloIo *io,Cs35HaloRuntime *r,unsigned from,unsigned to,unsigned &count,const char *label){
    unsigned amp=(unsigned)(uintptr_t)io->context;++count;events.push_back(std::string(label)+std::to_string(amp));
    CHECK(r->phase==from);if(int(count)==phaseFailure){r->phase=Cs35HaloPoisoned;return 0;}
    r->phase=to;return 1;
}
extern "C" int cs35_halo_start(const Cs35HaloIo *io,Cs35HaloRuntime *r){
    CHECK(gAudio.priming && gAudio.playback.pending==kInFlight);
    if(seedUserRing) for(auto &v:playbackRing)v=777;
    return phase(io,r,Cs35HaloLoaded,Cs35HaloRunning,starts,"start");
}
extern "C" int cs35_halo_play(const Cs35HaloIo *io,Cs35HaloRuntime *r){
    return phase(io,r,Cs35HaloRunning,Cs35HaloPlaying,plays,"play");
}
extern "C" int cs35_halo_output(const Cs35HaloIo *io,Cs35HaloRuntime *r){
    if(!gAudio.hwMuted){
        CHECK(gAudio.done-gAudio.first>=kInFlight && gAudio.priming);
        CHECK(!(control.state&ShengAudioOutputRunning));
    } else {
        CHECK(gAudio.running && !gAudio.priming);
    }
    if(dropDsp)gAudio.up=0;
    return phase(io,r,Cs35HaloPlaying,Cs35HaloAudible,outputs,"output");
}
extern "C" int cs35_halo_mute(const Cs35HaloIo *io,Cs35HaloRuntime *r){
    CHECK(r->phase==Cs35HaloAudible || r->phase==Cs35HaloPlaying);
    return phase(io,r,r->phase,Cs35HaloPlaying,mutes,"mute");
}
extern "C" int cs35_halo_pause(const Cs35HaloIo *io,Cs35HaloRuntime *r){
    return phase(io,r,Cs35HaloPlaying,Cs35HaloRunning,pauses,"pause");
}
extern "C" int cs35_halo_check(const Cs35HaloIo *io,Cs35HaloRuntime *r){
    return phase(io,r,r->phase,r->phase,health,"check");
}
extern "C" int cs35_halo_shutdown(const Cs35HaloIo *io,Cs35HaloRuntime *r){
    ++shutdowns;const int amp=int((uintptr_t)io->context);events.push_back("shutdown"+std::to_string(amp));
    bool ok=amp!=shutdownFailure && r->phase!=Cs35HaloPoisoned;r->phase=ok?Cs35HaloIdle:Cs35HaloPoisoned;return ok;
}
static bool stockCommand(uint32_t opcode,const uint8_t *,uint32_t){
    CHECK(opcode==AR_OP_GRAPH_OPEN || opcode==AR_OP_SET_CFG);return int(++stockCalls)!=stockFailure;
}
static void stockFault(uint32_t, int = -1) {}
#include "audio-lifecycle-production.inc"
static bool record(uint32_t n,const uint8_t *b,uint32_t opcode){
    GprPacket p={};CHECK(gpr_decode(b,n,&p)==GprOk && p.opcode==opcode);
    commands.push_back({opcode,std::vector<uint8_t>(b,b+n)});events.push_back("cmd"+std::to_string(opcode));
    if(injectLate && opcode==AR_OP_GRAPH_STOP){ArAnswer late=completion(gAudio.playback,0);size_t before=sends.size();handle(late);CHECK(sends.size()==before);}
    return p.token && int(commands.size())!=commandFailure;
}
static bool command(uint32_t n,const uint8_t *b,uint32_t opcode){
    bool ok=record(n,b,opcode);if(ok && opcode==AR_OP_MEM_MAP)gAudio.handle=7;return ok;
}
static bool exchange(uint32_t n,const uint8_t *b,uint32_t opcode,ArAnswer &a,bool *answered){
    bool ok=record(n,b,opcode);a={};if(answered)*answered=exchangeFailure!=1;
    if(exchangeFailure){a.status=exchangeFailure==2?5:0;return false;}
    if(!ok)return false;
    if(opcode==AR_OP_MEM_MAP){GprPacket p={};CHECK(gpr_decode(b,n,&p)==GprOk);a.handle=ar_oob_word(p.payload+8)==uint32_t(gAudio.dspAddr)?7:9;return true;}
    CHECK(opcode==AR_OP_GET_CFG);a.kind=ArGetCfg;a.param_count=1;a.payload_bytes=4;a.payload[0]=1;
    a.params[0].module_instance_id=descriptor.dap_iid;a.params[0].param_id=0x10904;a.params[0].payload_bytes=4;
    switch(policyFault){case 1:a.status=5;break;case 2:a.kind=ArBasicResult;break;case 3:a.param_count=0;break;
        case 4:a.params[0].module_instance_id++;break;case 5:a.params[0].param_id++;break;
        case 6:a.params[0].error_code=1;break;case 7:a.params[0].payload_bytes=8;break;
        case 8:a.params[0].payload_offset=5;break;case 9:a.payload_bytes=3;break;case 10:a.payload[0]=0;break;case 11:a.params[0].payload_offset=UINT32_MAX;break;case 12:a.param_count=2;break;}
    return true;
}
static bool send(const uint8_t *b,uint32_t n){
    GprPacket p={};CHECK(gpr_decode(b,n,&p)==GprOk);sends.push_back({p.opcode,std::vector<uint8_t>(b,b+n)});
    if(p.opcode==AR_OP_WRITE){CHECK(p.dst_port==gAudio.playback.endpoint);
        if(gAudio.priming){static const uint8_t zero[kPeriodBytes]={0};const uint32_t offset=ar_oob_word(p.payload)-uint32_t(gAudio.dspAddr);CHECK(offset+kPeriodBytes<=kCapOffset);CHECK(!std::memcmp(dma+offset,zero,kPeriodBytes));}}
    return p.token && int(sends.size())!=sendFailure;
}
static bool nextAnswer(ArAnswer &a,uint32_t ms){
    clockMs+=ms;
    if(autoProgress && gAudio.playback.active)for(unsigned i=0;i<kSlots;++i)if(gAudio.playback.slot[i].active){a=completion(gAudio.playback,i);return true;}
    return false;
}
static void reset(bool stock=false){
    gAudio={};control={};descriptor={};std::memset(dma,0,sizeof dma);std::memset(playbackRing,0,sizeof playbackRing);std::memset(captureRing,0,sizeof captureRing);
    std::memset(native_audio_stats,0,sizeof native_audio_stats);std::memset(native_mic_capture,0,sizeof native_mic_capture);
    native_audio_stats[6]=63;gAudio.up=1;gAudio.handle=7;gAudio.captureHandle=9;gAudio.dspAddr=0x1d0000000ULL;
    gAudio.bufferVa=dma;gAudio.out=playbackRing;gAudio.in=captureRing;gAudio.ctl=&control;gAudio.micReady=true;gAudio.micHardwareReady=true;gAudio.micGraphMask=3;
    gAudio.ampReset=1;gAudio.serving=1;clockMs=100;commands.clear();sends.clear();events.clear();
    gAudio.periodFrames=kPeriodFrames;gAudio.periodBytes=kPeriodBytes;gAudio.capBytes=kCapBytes;gAudio.inFlightMax=kInFlight;
    ampCalls=ampDown=statusReads=loads=starts=plays=outputs=mutes=pauses=health=shutdowns=stockCalls=0;
    ampFailure=loadFailure=phaseFailure=shutdownFailure=commandFailure=sendFailure=stockFailure=-1;exchangeFailure=policyFault=0;
    autoProgress=injectLate=dropDsp=seedUserRing=gpioFailure=busFailure=identityFailure=false;gpioValue=2;
    for(unsigned amp=0;amp<6;++amp){native_audio_amps[amp][0]=0x35a43;native_audio_amps[amp][1]=0xb2;}
    if(stock){static const uint32_t sg[]={0xb0000002,0xb0000008,0xb000001c,0xb0000001};
        descriptor.available=1;descriptor.subgraphs=sg;descriptor.subgraph_count=4;
        descriptor.write_iid=0x4001;descriptor.decoder_iid=0x4003;descriptor.converter_iid=0x4004;descriptor.dap_iid=0x4615;
        const unsigned rx[]={0,2,2,3,3,1},tx[]={0,1,0,3,0,2},mask[]={0,1,1,1,0,1};
        for(unsigned amp=0;amp<6;++amp){auto &s=descriptor.amps[amp];s.rx1=rx[amp];s.rx2=rx[amp]+4;s.gain=18;s.noise_gate=16245;
            s.tx_mask=mask[amp];s.tx_sources[0]=mask[amp]?0x36:0;for(auto &v:s.tx_slots)v=tx[amp];}}
    control.state=ShengAudioOutputReady|ShengAudioInputReady;
}
static void stage(){CHECK(stageStockGraph());CHECK(gAudio.stockGraphs && gAudio.stockDapEnabled && loads==6 && !starts && !outputs);}
static void start(){autoProgress=true;startOutput();CHECK(gAudio.running && !gAudio.priming && outputs==6 && gAudio.first==gAudio.done && !control.out_frames);}
int main(){
    // Accepted legacy route and DMA fencing remain unchanged without stock inputs.
    reset();startOutput();CHECK(gAudio.running && gAudio.inFlight==4 && gAudio.playback.pending==4);
    CHECK(ampCalls==6 && commands.size()==4 && sends.size()==4 && control.state&ShengAudioOutputRunning);
    ArAnswer a=completion(gAudio.playback,1),stale=a;handle(a);CHECK(gAudio.done==gAudio.first+1 && sends.size()==5);
    handle(stale);CHECK(sends.size()==5);a=completion(gAudio.playback,2);a.handle++;handle(a);CHECK(sends.size()==5);
    a=completion(gAudio.playback,2);a.status=6;handle(a);CHECK(gAudio.outputFault);injectLate=true;stopOutput();CHECK(!gAudio.running && !gAudio.playback.pending && ampDown==1);
    for(int step=1;step<=4;++step){reset();commandFailure=step;startOutput();CHECK(!gAudio.running && !gAudio.playback.active && ampDown==1);}
    reset();sendFailure=3;startOutput();CHECK(!gAudio.running && !gAudio.playback.pending);
    reset();startOutput();commandFailure=int(commands.size())+1;stopOutput();CHECK(gAudio.outputBlocked && gAudio.playback.poisoned);
    reset();startInput();CHECK(gAudio.capturing && gAudio.capInFlight==4);a=completion(gAudio.capture,0);a.offset=4;a.data_bytes=8;
    for(unsigned i=0;i<4;++i)reinterpret_cast<int16_t*>(dma+kCapOffset+4)[i]=int16_t(20+i);
    uint64_t pos=gAudio.capPos;handle(a);CHECK(gAudio.capPos==pos+4 && captureRing[pos%kRingFrames]==20);
    handle(a);CHECK(gAudio.capPos==pos+4);a=completion(gAudio.capture,1);a.offset=kCapBytes-2;a.data_bytes=4;handle(a);CHECK(gAudio.capPos==pos+4);
    commandFailure=int(commands.size())+1;stopInput();CHECK(gAudio.inputBlocked && !gAudio.micReady && gAudio.capture.poisoned);
    for(int step=1;step<=6;++step){reset();commandFailure=step;CHECK(!openGraphs());CHECK(commands.back().opcode==AR_OP_GRAPH_CLOSE);}
    reset();CHECK(openGraphs() && gAudio.legacyGraphs && !stageStockGraph());
    reset(true);CHECK(setupAmps() && native_audio_stats[6]==63 && ampCalls==6);
    for(int amp=0;amp<6;++amp){reset(true);ampFailure=amp;CHECK(!setupAmps() && native_audio_stats[6]==(63^(1<<amp)));}
    reset();ampFailure=2;CHECK(setupAmps() && native_audio_stats[6]==59);
    for(unsigned bad=2;bad<=3;++bad){reset(true);identityFailure=bad;CHECK(!setupAmps() && !native_audio_stats[6]);}
    // Stock is boot-selectable; it cannot fall back to the bypass writer.
    reset(true);startOutput();CHECK(!gAudio.running && !ampCalls);stage();CHECK(!openGraphs());
    seedUserRing=true;start();CHECK(starts==6 && plays==6 && !statusReads && gAudio.playback.endpoint==0x4001);
    CHECK(playbackRing[0]==777 && playbackRing[kRingFrames*2-1]==777);CHECK(checkStockAmps() && health==6);
    autoProgress=false;events.clear();injectLate=true;stopOutput();CHECK(!gAudio.running && !gAudio.outputBlocked && mutes==6 && pauses==6 && !ampDown);
    for(unsigned i=0;i<6;++i)CHECK(events[i]=="mute"+std::to_string(i));
    clockMs+=1000;autoProgress=true;startOutput();CHECK(gAudio.running && starts==6 && plays==12 && outputs==12);stopOutput();
    // Every amp position and each startup phase fails closed.
    for(int amp=0;amp<6;++amp){
        reset(true);ampFailure=amp;CHECK(!stageStockGraph() && gAudio.outputBlocked && shutdowns==12);
        reset(true);loadFailure=amp;CHECK(!stageStockGraph() && gAudio.outputBlocked && shutdowns==12);
        for(unsigned op=0;op<3;++op){reset(true);stage();phaseFailure=amp+1;autoProgress=true;
            if(op==1)starts=100;if(op==2)starts=plays=100;startOutput();CHECK(!gAudio.running && gAudio.outputBlocked && !(control.state&ShengAudioOutputRunning));}}
    for(int step=1;step<=3;++step){reset(true);stockFailure=step;CHECK(!stageStockGraph() && gAudio.outputBlocked && !gAudio.stockGraphs);}
    for(int step=1;step<=3;++step){reset(true);commandFailure=step;CHECK(!stageStockGraph() && gAudio.outputBlocked);}
    for(int bad=1;bad<=12;++bad){reset(true);policyFault=bad;CHECK(!stageStockGraph() && gAudio.outputBlocked && !gAudio.stockDapEnabled);}
    reset(true);stage();startOutput();CHECK(!gAudio.running && gAudio.outputBlocked && !outputs); // no owned completion
    reset(true);stage();dropDsp=true;startOutput();CHECK(!gAudio.running && !outputs); // no completions is also fail-closed
    reset(true);stage();autoProgress=true;dropDsp=true;startOutput();CHECK(!gAudio.running && gAudio.outputBlocked);
    for(int amp=0;amp<6;++amp){
        reset(true);stage();start();autoProgress=false;phaseFailure=amp+1;stopOutput();CHECK(!gAudio.running && gAudio.outputBlocked);
        reset(true);stage();start();autoProgress=false;mutes=100;phaseFailure=amp+1;stopOutput();CHECK(!gAudio.running && gAudio.outputBlocked);
        reset(true);stage();start();autoProgress=false;phaseFailure=amp+1;CHECK(!checkStockAmps() && gAudio.outputBlocked && shutdowns==6);
    }
    reset(true);stage();startInput();autoProgress=false;gAudio.outputBlocked=true;CHECK(recoverStockOutput());
    CHECK(gAudio.capturing && gAudio.capture.active && gAudio.captureHandle==9);
    // CLOSE and UNMAP ACKs fence recovery; physical reset verifies all identities.
    reset(true);stage();start();autoProgress=false;gAudio.outputFault=true;stopOutput();CHECK(gAudio.outputBlocked);
    const uint32_t captureHandle=gAudio.captureHandle;clockMs+=5000;CHECK(recoverStockOutput());
    CHECK(!gAudio.outputBlocked && gAudio.stockGraphs && gAudio.captureHandle==captureHandle && control.state&ShengAudioOutputReady);
    for(int step=2;step<=3;++step){reset(true);stage();gAudio.outputBlocked=true;commandFailure=int(commands.size())+step;
        CHECK(!recoverStockOutput() && gAudio.outputBlocked && gAudio.handle==7 && gAudio.recoveryAttempts==1);}
    for(int bad=0;bad<3;++bad){reset(true);stage();gAudio.outputBlocked=true;gpioFailure=bad==0;busFailure=bad==1;identityFailure=bad==2;
        CHECK(!recoverStockOutput() && gAudio.outputBlocked && !gAudio.handle);}
    reset(true);gAudio.outputMapUncertain=true;CHECK(!recoverStockOutput() && !gAudio.recoveryAttempts);
    reset(true);gAudio.handle=0;exchangeFailure=1;CHECK(!stageStockGraph() && gAudio.outputMapUncertain);CHECK(!recoverStockOutput());
    reset(true);gAudio.handle=0;exchangeFailure=2;CHECK(!stageStockGraph() && !gAudio.outputMapUncertain);exchangeFailure=0;CHECK(recoverStockOutput());
    reset(true);stage();gAudio.outputBlocked=true;for(int n=0;n<3;++n){commandFailure=int(commands.size())+2;CHECK(!recoverStockOutput());clockMs+=5000;}
    size_t count=commands.size();CHECK(!recoverStockOutput() && commands.size()==count);
    reset(true);stage();gAudio.up=0;observeStockDspState();
    CHECK(gAudio.outputBlocked && gAudio.inputBlocked && !gAudio.stockDapEnabled && !gAudio.micReady);
    CHECK(!(control.state&(ShengAudioOutputReady|ShengAudioInputReady)));
    reset();gAudio.up=0;observeStockDspState();CHECK(!gAudio.outputBlocked && !gAudio.inputBlocked);
    // Capture has its own map and recovery does not touch output graph, amps or map.
    reset(true);gAudio.captureHandle=0;CHECK(mapCaptureBuffer() && gAudio.captureHandle && gAudio.handle==7);
    reset(true);gAudio.captureHandle=0;exchangeFailure=1;CHECK(!mapCaptureBuffer() && gAudio.inputMapUncertain);CHECK(!recoverStockInput());
    reset(true);stage();startInput();CHECK(gAudio.capture.handle==9);gAudio.inputFault=true;stopInput();CHECK(gAudio.inputBlocked);
    clockMs+=5000;unsigned beforeLoads=loads;CHECK(recoverStockInput());CHECK(gAudio.handle==7 && gAudio.micReady && !gAudio.inputBlocked && loads==beforeLoads);
    for(int step=1;step<=5;++step){reset(true);gAudio.inputBlocked=true;commandFailure=step;CHECK(!recoverStockInput() && gAudio.inputBlocked && gAudio.captureHandle==9);}
    reset(true);gAudio.inputBlocked=true;gAudio.inputRecoveryAttempts=3;CHECK(!recoverStockInput() && commands.empty());
    for(int step=1;step<=8;++step){reset();commandFailure=step;CHECK(!openMicGraphs() && !gAudio.micReady);CHECK(commands.back().opcode==AR_OP_GRAPH_CLOSE);}
    reset();CHECK(openMicGraphs() && commands.size()==8 && gAudio.micGraphMask==3);CHECK(closeMicGraphs(true,true,true) && !gAudio.micGraphMask);
    reset();gAudio.token=UINT32_MAX-1;CHECK(nextToken()==UINT32_MAX);CHECK(!nextToken() && gAudio.token==UINT32_MAX);
    // Hardware mute/unmute on stock route: CS35L43 mutes & unmutes cleanly without dropping stream, and starting muted skips outputStockAmps.
    reset(true);stage();start();autoProgress=false;CHECK(gAudio.running && !gAudio.hwMuted && outputs==6);
    control.state|=kAudioOutputMuted;syncOutputMute();
    CHECK(sheng_audio_muted==1 && gAudio.hwMuted && mutes==6 && gAudio.running);
    for(unsigned i=0;i<6;++i)CHECK(gAudio.ampRuntime[i].phase==Cs35HaloPlaying);
    CHECK(checkStockAmps()); // health check succeeds while hardware-muted in Cs35HaloPlaying
    control.state&=~kAudioOutputMuted;syncOutputMute();
    CHECK(sheng_audio_muted==0 && !gAudio.hwMuted && outputs==12);
    for(unsigned i=0;i<6;++i)CHECK(gAudio.ampRuntime[i].phase==Cs35HaloAudible);
    stopOutput();CHECK(!gAudio.running && !gAudio.hwMuted && mutes==12 && pauses==6);
    // Start while already muted: skips outputStockAmps(), keeps amps in Cs35HaloPlaying until unmuted.
    clockMs+=1000;autoProgress=true;control.state|=kAudioOutputMuted;startOutput();
    CHECK(gAudio.running && gAudio.hwMuted && outputs==12);
    for(unsigned i=0;i<6;++i)CHECK(gAudio.ampRuntime[i].phase==Cs35HaloPlaying);
    autoProgress=false;stopOutput();CHECK(!gAudio.running && !gAudio.hwMuted && pauses==12);
    // Legacy mute/unmute powers down / powers up CS35L43 amps.
    reset(false);native_audio_stats[6]=63;startOutput();CHECK(gAudio.running && !gAudio.hwMuted);
    const unsigned downBefore=ampDown,upBefore=ampCalls;
    control.state|=kAudioOutputMuted;syncOutputMute();CHECK(gAudio.hwMuted && ampDown==downBefore+1);
    control.state&=~kAudioOutputMuted;syncOutputMute();CHECK(!gAudio.hwMuted && ampCalls==upBefore+6);
    stopOutput();
    // Mic active edge notifications fire on startInput success and stopInput.
    reset(true);stage();sheng_audio_mic_active=0;micEdgeCalls=0;
    startInput();CHECK(gAudio.capturing && sheng_audio_mic_active==1 && micEdgeCalls==1);
    stopInput();CHECK(!gAudio.capturing && sheng_audio_mic_active==0 && micEdgeCalls==2);
    std::printf("PASS audio lifecycle: %u checks\n",checks);
}
