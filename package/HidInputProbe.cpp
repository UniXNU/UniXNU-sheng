// SPDX-License-Identifier: BSD-2-Clause-Patent
// Default-off original HID observation; a separate explicit gate starts an
// owned offline input source. No entitlement or original provider is replaced.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSKext.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#include <mach/mach_time.h>
#include <kern/clock.h>
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
#include <IOKit/pwr_mgt/RootDomain.h>
#endif
extern kmod_info_t g_kernel_kmod_info;
extern "C" void native_hid_static_init(void) __asm__("__GLOBAL__sub_I_NativeHidInput.cpp");
extern "C" IOService *native_hid_input_allocate(void);
extern "C" IOService *native_hid_touch_allocate(void);
extern "C" IOService *native_hid_power_key_allocate(void) __attribute__((weak_import));
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
extern "C" IOService *native_hid_pen_allocate(unsigned) __attribute__((weak_import));
extern "C" IOService *native_hid_pen_pointer_allocate(void) __attribute__((weak_import));
extern "C" void native_hid_pen_ble_start(void) __attribute__((weak_import));
extern "C" void sheng_pen_hid_static_init(void) __asm__("__GLOBAL__sub_I_ShengPenHidService.cpp") __attribute__((weak_import));
extern "C" IOService *sheng_pen_hid_allocate(unsigned, unsigned, unsigned, unsigned) __attribute__((weak_import));
#endif
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
extern "C" void sheng_als_hid_static_init(void) __asm__("__GLOBAL__sub_I_ShengAlsHidService.cpp") __attribute__((weak_import));
extern "C" IOService *sheng_als_hid_allocate(void) __attribute__((weak_import));
#endif
extern "C" {
extern kern_return_t OSKextLoadKextWithIdentifier(const char *);
volatile uint32_t native_hid_stage,native_hid_resource_found;
volatile int native_hid_load_status=-1;
volatile int native_hid_matching_load_status=-1;
volatile uint32_t native_hid_class_sizes[5];
volatile int native_hid_input_meta_status=-1;
volatile uint64_t native_hid_input_object;
volatile uint32_t native_hid_input_events[8];
volatile int native_hid_input_results[8]={-1,-1,-1,-1,-1,-1,-1,-1};
volatile uint32_t native_hid_input_command;
char native_hid_input_registry[2048];
char native_hid_input_props[1024];
extern volatile uint32_t native_legacy_transfer_calls;
// Optional unattended Home presses for hardware, which has no external harness writing the mailbox:
// offline-hid-auto-home=<seconds after the second presented frame>, offline-hid-auto-home-count (default 1)
// and offline-hid-auto-home-interval (default 20 s). Disabled unless the first argument is set.
static unsigned autoConfigured,autoFirst,autoCount,autoInterval,autoSent;
static uint64_t autoNext,autoFrequency;
static uint64_t counterNow(void){uint64_t v;__asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(v));return v;}
bool native_hid_input_requested(void) {
    if(native_legacy_transfer_calls<2)return false;
    if(!autoConfigured) {
        autoConfigured=1;autoFirst=0;autoCount=1;autoInterval=20;
        PE_parse_boot_argn("offline-hid-auto-home",&autoFirst,sizeof(autoFirst));
        PE_parse_boot_argn("offline-hid-auto-home-count",&autoCount,sizeof(autoCount));
        PE_parse_boot_argn("offline-hid-auto-home-interval",&autoInterval,sizeof(autoInterval));
        if(autoCount>8)autoCount=8;if(autoInterval<5)autoInterval=5;
        __asm__ volatile("mrs %0, cntfrq_el0":"=r"(autoFrequency));
        if(autoFirst && autoFrequency)autoNext=counterNow()+(uint64_t)autoFirst*autoFrequency;
    }
    if(autoFirst && autoFrequency && autoSent<autoCount && counterNow()>=autoNext) {
        ++autoSent;autoNext+=(uint64_t)autoInterval*autoFrequency;return true;
    }
    if(native_hid_input_command!=1)return false;
    native_hid_input_command=0;return true;
}
static void describeInput(IORegistryEntry *entry,unsigned depth,size_t &used) {
    if(depth>4 || used>=sizeof(native_hid_input_registry)-128)return;
    int count=snprintf(native_hid_input_registry+used,sizeof(native_hid_input_registry)-used,
        "%u %s [%s]\n",depth,entry->getName(),entry->getMetaClass()->getClassName());
    if(count<=0 || (size_t)count>=sizeof(native_hid_input_registry)-used)return;
    used+=count;OSIterator *it=entry->getChildIterator(gIOServicePlane);
    if(!it)return;
    while(OSObject *child=it->getNextObject()) {
        IORegistryEntry *next=OSDynamicCast(IORegistryEntry,child);
        if(next)describeInput(next,depth+1,used);
    }
    it->release();
}
// Compact one property of the first IOHIDEventDriver below entry: XML tags dropped, key end -> '=', value end -> ' '.
static IORegistryEntry *findEventDriver(IORegistryEntry *parent,unsigned depth) {
    if(!depth)return nullptr;
    OSIterator *it=parent->getChildIterator(gIOServicePlane);if(!it)return nullptr;
    IORegistryEntry *found=nullptr;
    while(OSObject *child=it->getNextObject()) {
        IORegistryEntry *entry=OSDynamicCast(IORegistryEntry,child);
        if(!entry)continue;
        if(entry->metaCast("IOHIDEventDriver")){found=entry;break;}
        if((found=findEventDriver(entry,depth-1)))break;
    }
    it->release();return found;
}
static void appendProperty(IORegistryEntry *driver,const char *key,const char *label,size_t &used) {
    OSObject *value=driver->copyProperty(key);
    int n=snprintf(native_hid_input_props+used,sizeof(native_hid_input_props)-used,"%s:",label);
    if(n>0)used+=n;
    if(value) {
        OSSerialize *text=OSSerialize::withCapacity(4096);
        if(text && value->serialize(text)) {
            const char *in=text->text();bool tag=false;char name[16];unsigned nameLen=0;
            for(unsigned i=0;in && in[i] && used<sizeof(native_hid_input_props)-2;++i) {
                char c=in[i];
                if(c=='<'){tag=true;nameLen=0;continue;}
                if(tag) {
                    if(c=='>') {
                        tag=false;name[nameLen]=0;
                        if(!strcmp(name,"/key"))native_hid_input_props[used++]='=';
                        else if(name[0]=='/')native_hid_input_props[used++]=' ';
                        else if(!strcmp(name,"true/")||!strcmp(name,"false/")){
                            used+=snprintf(native_hid_input_props+used,sizeof(native_hid_input_props)-used,"%s ",name[0]=='t'?"T":"F");
                        }
                    } else if(nameLen<sizeof(name)-1)name[nameLen++]=c;
                    continue;
                }
                if(c=='\n'||c=='\t')continue;
                native_hid_input_props[used++]=c;
            }
        }
        OSSafeReleaseNULL(text);OSSafeReleaseNULL(value);
    } else if(used<sizeof(native_hid_input_props)-6) {memcpy(native_hid_input_props+used,"none ",5);used+=5;}
    native_hid_input_props[used]=0;
}
static bool hasDigitizerPair(IORegistryEntry *driver) {
    // The event driver can replace either property while this thread reads it.
    OSObject *pageValue=driver->copyProperty("PrimaryUsagePage");
    OSObject *usageValue=driver->copyProperty("PrimaryUsage");
    OSNumber *page=OSDynamicCast(OSNumber,pageValue);
    OSNumber *usage=OSDynamicCast(OSNumber,usageValue);
    bool paired=page && usage && page->unsigned32BitValue()==0x0d && usage->unsigned32BitValue()==4;
    OSSafeReleaseNULL(usageValue);
    OSSafeReleaseNULL(pageValue);
    return paired;
}
static void publishDigitizer(IORegistryEntry *driver) {
    driver->setProperty("Built-In",kOSBooleanTrue);driver->setProperty("DisplayIntegrated",kOSBooleanTrue);
    // backboardd (-[BKHIDDirectTouchEventProcessor processEvent:sender:dispatcher:], decoded from the target) drops a
    // digitizer event unless the sending service has PrimaryUsagePage 0x0D and PrimaryUsage 1, 4 or 0x20
    // ("ignoring digitizer event ... from unsupported service"). The combined device lists its keyboard collection
    // first, so the services would publish (1,6); publish Digitizer/Touch Screen on the services after they have
    // matched (setting it on the device would change driver matching, which is observed to depend on the layout).
    driver->setProperty("PrimaryUsagePage",(unsigned long long)0x0d,32);driver->setProperty("PrimaryUsage",(unsigned long long)4,32);
    // backboardd's digitizer filter is {DeviceUsagePage, DeviceUsage, Built-In}; make the flag visible on the
    // interface (the event service's provider) as well, not only on the device two levels down.
    if(IORegistryEntry *interface=driver->getParentEntry(gIOServicePlane)) {
        interface->setProperty("Built-In",kOSBooleanTrue);interface->setProperty("DisplayIntegrated",kOSBooleanTrue);
        interface->setProperty("PrimaryUsagePage",(unsigned long long)0x0d,32);interface->setProperty("PrimaryUsage",(unsigned long long)4,32);
    }
}
// backboardd caches the pair when it first sees the service, about 110 ms after the DriverKit driver writes (1,6) and registers it. When
// backboardd is already matching at that moment, the once-per-second check is too late and every touch is dropped for the whole boot. This
// thread closes that window: it checks every 2 ms until the service has been registered for 10 s, at most 180 s.
static void digitizerPairGuard(void *context,wait_result_t) {
    IORegistryEntry *device=static_cast<IORegistryEntry *>(context);
    unsigned stopAt=180000;
    for(unsigned ms=0;ms<stopAt;ms+=2) {
        if(IORegistryEntry *driver=findEventDriver(device,4)) {
            if(device->getProperty("Built-In") && !hasDigitizerPair(driver)) {
                publishDigitizer(driver);
                IOLog("[hid] digitizer usage pair published at +%u ms\n",ms);
            }
            IOService *service=OSDynamicCast(IOService,driver);
            if(stopAt==180000 && service && (service->getState()&kIOServiceRegisteredState) && ms+10000<stopAt)stopAt=ms+10000;
        }
        IOSleep(2);
    }
}
__attribute__((noinline)) void native_hid_live_checkpoint(IOService *device) {
    size_t used=0;native_hid_input_registry[0]=0;describeInput(device,0,used);
    if(IORegistryEntry *driver=findEventDriver(device,4)) {
        size_t props=0;native_hid_input_props[0]=0;
        // backboardd's digitizer service classification reads Built-In/DisplayIntegrated from the event service it
        // opened, not from the HID device below it; publish them on the service itself (idempotent, once per second).
        // Set once only: every setProperty on a service with attached user clients is a registry property-change
        // notification, and repeating it each second keeps backboardd/hidd busy re-evaluating the service.
        // iPadOS 27: the event service is the kernel side of a DriverKit driver, which publishes its own usage pair (1,6) after it
        // starts, later than the first check here; a pair read back as anything but (0x0d,4) is therefore published again.
        static IORegistryEntry *publishedFor;
        if(device->getProperty("Built-In") && (publishedFor!=driver || !hasDigitizerPair(driver))) {
            publishedFor=driver;
            publishDigitizer(driver);
        }
        // The Digitizer/DebugState dumps (appendProperty) are not read on hardware runs without a photograph and walk
        // driver-internal state from a foreign thread; only the cheap Built-In readback stays.
        appendProperty(driver,"Built-In","BI",props);
        appendProperty(driver,"PrimaryUsagePage","PP",props);appendProperty(driver,"PrimaryUsage","PU",props);
    }
    __asm__ volatile("" ::: "memory");
}
// The time (mach units) of every touch report handed to the HID event driver (event 6), the newest 65536: the touch windows the
// latency analysis is limited to. Allocated by BootDiagExport.c once the home screen draws (a static array of this size does not fit
// the kernel's data segment).
volatile uint64_t *native_touch_report_ring;
volatile uint32_t native_touch_report_count;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
extern volatile uint32_t native_keyboard_lid_closed __attribute__((weak_import));
extern volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
extern volatile uint32_t sheng_system_sleeping __attribute__((weak_import));
static volatile uint64_t gHidLastUserActivityMs;
static void hidTickleUserActivity(void) {
    if (&native_keyboard_lid_closed && __atomic_load_n(&native_keyboard_lid_closed, __ATOMIC_ACQUIRE) != 0u) return;
    if (&native_legacy_panel_off && __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) != 0u) return;
    if (&sheng_system_sleeping && __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE) != 0u) return;
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    const uint64_t nowMs = ns / 1000000ull;
    const uint64_t stamped = nowMs ? nowMs : 1ull;
    uint64_t prev = __atomic_load_n(&gHidLastUserActivityMs, __ATOMIC_ACQUIRE);
    if (prev && stamped >= prev && stamped - prev < 3000ull) return;
    if (!__atomic_compare_exchange_n(&gHidLastUserActivityMs, &prev, stamped, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;
    if (IOPMrootDomain *root = IOService::getPMRootDomain()) {
        IOService *src = reinterpret_cast<IOService *>(static_cast<uintptr_t>(native_hid_input_object));
        root->requestUserActive(src ? src : static_cast<IOService *>(root), "sheng hid");
    }
}
#endif
void native_hid_input_observed(unsigned event,int result) {
    if(event<8){native_hid_input_events[event]=native_hid_input_events[event]+1;native_hid_input_results[event]=result;}
    if(event==6 && native_touch_report_ring) {
        const uint32_t n=native_touch_report_count;
        native_touch_report_ring[n&65535]=mach_absolute_time();
        native_touch_report_count=n+1;
    }
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    if (result == 0 && (event == 5 || event == 6)) hidTickleUserActivity();
#endif
}
__attribute__((noinline)) void native_hid_checkpoint(void) { __asm__ volatile("" ::: "memory"); }
void native_hid_input_probe(void) {
    unsigned enabled=0;
    if(!PE_parse_boot_argn("offline-hid-input",&enabled,sizeof(enabled)) || enabled!=1)return;
    if(native_hid_stage)return;
    native_hid_stage=1;
    native_hid_load_status=OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDFamily");
    if(!native_hid_load_status)
        native_hid_matching_load_status=OSKext::loadKextWithIdentifier("com.apple.iokit.IOHIDEventDriver",
            true,false,kOSKextExcludeNone,kOSKextExcludeNone,nullptr);
    native_hid_stage=2;
    const char *names[]={"IOHIDUserDevice","IOHIDEventDriver","IOHIDEventService","IOHIDResourceDeviceUserClient","IOHIDDevice"};
    for(unsigned i=0;i<5;++i) {
        const OSSymbol *name=OSSymbol::withCString(names[i]);
        const OSMetaClass *meta=name?OSMetaClass::getMetaClassWithName(name):nullptr;
        if(meta)native_hid_class_sizes[i]=meta->getClassSize();
        OSSafeReleaseNULL(name);
    }
    if(native_hid_load_status==0) {
        OSDictionary *match=IOService::serviceMatching("IOHIDResource");
        IOService *resource=match?IOService::waitForMatchingService(match,5000000000ULL):nullptr;
        native_hid_resource_found=resource!=nullptr;
        unsigned sendHome=0;PE_parse_boot_argn("offline-hid-home",&sendHome,sizeof(sendHome));
        if(resource && sendHome==1 && native_hid_class_sizes[4]==208) {
            void *handle=OSMetaClass::preModLoad(g_kernel_kmod_info.name);
            if(handle) {
                native_hid_static_init();native_hid_input_meta_status=OSMetaClass::postModLoad(handle);
                if(!native_hid_input_meta_status) {
                    IOService *device=native_hid_input_allocate();
                    native_hid_input_object=(uintptr_t)device;
                    bool valid=device && device->metaCast("IOHIDDevice") && device->init();
                    native_hid_input_observed(0,valid?0:kIOReturnError);
                    bool attached=valid && device->attach(resource);
                    native_hid_input_observed(1,attached?0:kIOReturnError);
                    bool started=attached && device->start(resource);
                    if(!started) {
                        native_hid_input_observed(7,kIOReturnError);
                        if(attached)device->detach(resource);
                        OSSafeReleaseNULL(device);native_hid_input_object=0;
                    }
                    unsigned touchHid=0;
                    unsigned split=0;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
                    split=1;
#endif
                    PE_parse_boot_argn("touch-split",&split,sizeof(split));
                    if(started && split==1 && PE_parse_boot_argn("touch-hid",&touchHid,sizeof(touchHid)) && touchHid==1) {
                        // Separate digitizer service (primary usage Digitizer/Touch Screen, Built-In).
                        IOService *touch=native_hid_touch_allocate();
                        bool touchStarted=touch && touch->metaCast("IOHIDDevice") && touch->init() && touch->attach(resource) && touch->start(resource);
                        if(!touchStarted && touch){touch->detach(resource);OSSafeReleaseNULL(touch);}
                    }
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
                    unsigned penMode=0;
                    if(started && &native_hid_pen_allocate && PE_parse_boot_argn("touch-pen",&penMode,sizeof(penMode)) && penMode>=1u && penMode<=3u) {
                        IOService *pen=native_hid_pen_allocate(penMode);
                        const bool penAttached=pen && pen->metaCast("IOHIDDevice") && pen->init() && pen->attach(resource);
                        if(!penAttached || !pen->start(resource)) {
                            if(penAttached)pen->detach(resource);
                            OSSafeReleaseNULL(pen);
                        }
                        if(penMode==3u && &native_hid_pen_pointer_allocate) {
                            IOService *ptr=native_hid_pen_pointer_allocate();
                            const bool ptrAttached=ptr && ptr->metaCast("IOHIDDevice") && ptr->init() && ptr->attach(resource);
                            if(!ptrAttached || !ptr->start(resource)) {
                                if(ptrAttached)ptr->detach(resource);
                                OSSafeReleaseNULL(ptr);
                            }
                        }
                    }
#endif
                    if(started && split!=1) {
                        thread_t guard=nullptr;
                        if(kernel_thread_start(digitizerPairGuard,device,&guard)==KERN_SUCCESS)thread_deallocate(guard);
                    }
#if !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
                    unsigned buttons = 0;
                    if (started && native_hid_power_key_allocate &&
                        PE_parse_boot_argn("buttons", &buttons, sizeof buttons) && buttons == 1) {
                        // Dedicated Consumer Control (0x0C/0x01) power/volume key HID service for iPadOS 27.
                        IOService *powerKey = native_hid_power_key_allocate();
                        const bool pkAttached = powerKey && powerKey->metaCast("IOHIDDevice") && powerKey->init() && powerKey->attach(resource);
                        if (!pkAttached || !powerKey->start(resource)) {
                            if (pkAttached) powerKey->detach(resource);
                            OSSafeReleaseNULL(powerKey);
                        }
                    }
#endif
                    // The offline devices live for this bounded boot. Its
                    // service attachment and timer remain genuine live objects.
                }
            }
        }
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        unsigned alsMode = 0;
        if (resource && native_hid_class_sizes[2] == 200 &&
            &sheng_als_hid_static_init && &sheng_als_hid_allocate &&
            PE_parse_boot_argn("als", &alsMode, sizeof(alsMode)) && alsMode != 0) {
            void *alsHandle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
            if (alsHandle) {
                sheng_als_hid_static_init();
                if (OSMetaClass::postModLoad(alsHandle) == 0) {
                    IOService *als = sheng_als_hid_allocate();
                    const bool alsAttached = als && als->metaCast("IOHIDEventService") && als->init() && als->attach(resource);
                    if (!alsAttached || !als->start(resource)) {
                        if (alsAttached) als->detach(resource);
                        OSSafeReleaseNULL(als);
                    }
                }
            }
        }
#endif
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        unsigned penSvcMode = 0;
        if (resource && native_hid_class_sizes[2] == 200 &&
            &sheng_pen_hid_static_init && &sheng_pen_hid_allocate &&
            PE_parse_boot_argn("touch-pen", &penSvcMode, sizeof(penSvcMode)) &&
            (penSvcMode >= 4u && penSvcMode <= 6u)) {
            unsigned penModel = 1u, penPmax = 0u, penTiltScale = 2u, penPscale = 1u;
            PE_parse_boot_argn("touch-pen-model", &penModel, sizeof(penModel));
            PE_parse_boot_argn("touch-pen-pmax", &penPmax, sizeof(penPmax));
            PE_parse_boot_argn("touch-pen-tilt-scale", &penTiltScale, sizeof(penTiltScale));
            PE_parse_boot_argn("touch-pen-pscale", &penPscale, sizeof(penPscale));
            if (penPmax < 256u || penPmax > 65535u) penPmax = (penModel == 2u) ? 8191u : 4095u;
            void *penHandle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
            if (penHandle) {
                sheng_pen_hid_static_init();
                if (OSMetaClass::postModLoad(penHandle) == 0) {
                    IOService *penSvc = sheng_pen_hid_allocate(penSvcMode, penPmax, penTiltScale, penPscale);
                    const bool penSvcAttached = penSvc && penSvc->metaCast("IOHIDEventService") && penSvc->init() && penSvc->attach(resource);
                    if (!penSvcAttached || !penSvc->start(resource)) {
                        if (penSvcAttached) penSvc->detach(resource);
                        OSSafeReleaseNULL(penSvc);
                    } else if (&native_hid_pen_ble_start) {
                        native_hid_pen_ble_start();
                    }
                }
            }
        }
#endif
        OSSafeReleaseNULL(resource);OSSafeReleaseNULL(match);
    }
    native_hid_stage=3;native_hid_checkpoint();
}
}

