// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdio>
#include <mutex>
#include <thread>
#include "ShengAudioClient.h"

using IOReturn=int;
using IOLock=std::mutex;
constexpr int kIOReturnSuccess=0, kIOReturnNotReady=-1, kIOReturnBadArgument=-2;
static void IOLockLock(IOLock *lock) {lock->lock();}
static void IOLockUnlock(IOLock *lock) {lock->unlock();}
static int native_audio_service[8];
static uint32_t live, calls[4];
static int rejected=-1;
static int sheng_audio_request(uint32_t selector) {
    assert(selector<4);
    if (int(selector)==rejected) return -1;
    ++calls[selector];
    if (selector&1) live&=~(1u<<(selector>>1));
    else live|=1u<<(selector>>1);
    return 0;
}
struct Audio {
    std::mutex lock;
    IOLock *requestLock=&lock;
    ShengAudioUsers users={};
    #include "audio-owner-production.inc"
};
struct IOExternalMethodDispatch {};
struct OSObject {};
struct IOExternalMethodArguments {
    uint32_t scalarInputCount=0, structureInputSize=0;
    uint64_t *scalarInput=nullptr;
};
static IOReturn setHostClock(int, uint64_t) {return 0;}
struct Client {
    Audio *audio;
    ShengAudioClient client={};
    int owner=0;
    bool terminated=false;
    explicit Client(Audio &a):audio(&a) {}
    void terminate() {terminated=true;}
    #include "audio-client-production.inc"
    int request(uint32_t selector) {
        IOExternalMethodArguments args;
        return externalMethod(selector,&args,nullptr,nullptr,nullptr);
    }
};
int main() {
    Audio audio;
    Client hal(audio), observer(audio), second(audio), input(audio);
    assert(hal.request(ShengAudioStartOutput)==0 && live==1 && calls[0]==1);
    assert(observer.request(ShengAudioStopOutput)==0 && live==1 && !calls[1]);
    observer.clientClose();
    assert(observer.terminated && live==1 && !calls[1] && !calls[3]);
    assert(hal.request(ShengAudioStartOutput)==0 && audio.users.users[0]==1 && calls[0]==1);
    assert(second.request(ShengAudioStartOutput)==0 && audio.users.users[0]==2 && calls[0]==1);
    assert(input.request(ShengAudioStartInput)==0 && live==3 && calls[2]==1);
    second.clientClose();
    assert(live==3 && audio.users.users[0]==1 && !calls[1]);
    second.clientClose();
    assert(second.request(ShengAudioStartOutput)==kIOReturnNotReady && audio.users.users[0]==1);
    assert(hal.request(ShengAudioStopInput)==0 && live==3 && !calls[3]);
    hal.clientClose();
    assert(live==2 && calls[1]==1 && audio.users.users[0]==0);
    input.clientClose();
    assert(!live && calls[3]==1 && !audio.users.users[1]);
    Client failed(audio);
    rejected=ShengAudioStartOutput;
    assert(failed.request(ShengAudioStartOutput)==kIOReturnNotReady && !failed.client.directions && !audio.users.users[0]);
    rejected=-1;
    assert(failed.request(ShengAudioStartOutput)==0);
    rejected=ShengAudioStopOutput;
    assert(failed.request(ShengAudioStopOutput)==kIOReturnNotReady && failed.client.directions==1 && audio.users.users[0]==1);
    rejected=-1;
    assert(failed.request(ShengAudioStopOutput)==0 && !live && !audio.users.users[0]);
    assert(failed.request(ShengAudioStopOutput)==0 && !audio.users.users[0]);
    assert(failed.request(99)==kIOReturnBadArgument);
    assert(failed.externalMethod(0,nullptr,nullptr,nullptr,nullptr)==kIOReturnBadArgument);
    IOExternalMethodArguments invalid; invalid.structureInputSize=1;
    assert(failed.externalMethod(0,&invalid,nullptr,nullptr,nullptr)==kIOReturnBadArgument);
    failed.clientClose();
    // Last-owner process death drops both directions; observer death drops none.
    Client both(audio);
    assert(!both.request(0) && !both.request(2) && live==3);
    both.clientClose();
    assert(!live && !audio.users.users[0] && !audio.users.users[1]);
    ShengAudioClient overflow={};
    audio.users.users[0]=UINT32_MAX;
    assert(audio.request(overflow,0)==kIOReturnNotReady && !overflow.directions);
    audio.users.users[0]=0;
    // Exercise the actual service lock with simultaneous independent owners.
    auto work=[&audio]() {
        for (unsigned i=0;i<1000;++i) {
            ShengAudioClient owner={},reader={};
            assert(!audio.request(owner,0) && !audio.request(owner,2));
            audio.close(reader);
            assert(!audio.request(owner,0));
            if (i&1) assert(!audio.request(owner,1));
            audio.close(owner);
            audio.close(owner);
        }
    };
    std::thread a(work),b(work),c(work);
    a.join();b.join();c.join();
    assert(!live && !audio.users.users[0] && !audio.users.users[1]);
    assert(calls[0]==calls[1] && calls[2]==calls[3]);
    puts("PASS production audio client close/request adapters: observers, multiple owners, independent directions, retries, duplicate/invalid requests, death/close, overflow and 3000 concurrent lifetimes; no device opened");
}
