// SPDX-License-Identifier: BSD-2-Clause-Patent
// sheng board entry of the QcomDwc3 driver: the controller's classes register here, after the hardware answered, the way a module
// load would register them (see HidInputProbe.cpp for the same deferred metaclass registration).
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/OSKextLib.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#endif
#if defined(__APPLE__)
#define SHENG_USB_WEAK_IMPORT __attribute__((weak_import))
#else
#define SHENG_USB_WEAK_IMPORT __attribute__((weak))
#endif
extern kmod_info_t g_kernel_kmod_info;
extern "C" bool qcom_dwc3_bring_up(void);
extern "C" void qcom_dwc3_publish(void);
extern "C" void qcom_dwc3_diag(bool);
extern "C" void qcom_dwc3_static_init(void) __asm__("__GLOBAL__sub_I_QcomDwc3.cpp");
extern "C" volatile uint32_t native_usb_stats[54];
extern "C" void qcom_dwc3_host_load(int);
extern "C" int qcom_dwc3_set_role_mode(int) SHENG_USB_WEAK_IMPORT;
extern "C" void qcom_dwc3_sleep_quiesce(void) SHENG_USB_WEAK_IMPORT;
extern "C" void qcom_dwc3_wake_resume(void) SHENG_USB_WEAK_IMPORT;

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
namespace {
IONotifier *gUsbSleepNotifier;
IOReturn usbSleepWake(void *, void *, natural_t message, IOService *, void *, vm_size_t) {
    switch (message) {
    case kIOMessageSystemWillSleep:
        if (qcom_dwc3_sleep_quiesce) qcom_dwc3_sleep_quiesce();
        break;
    case kIOMessageSystemHasPoweredOn:
    case kIOMessageSystemWillNotSleep:
        if (qcom_dwc3_wake_resume) qcom_dwc3_wake_resume();
        break;
    default:
        break;
    }
    return kIOReturnSuccess;
}
void usbSleepRegisterThread(void *, wait_result_t) {
    for (unsigned tries = 0; tries <= 240 && !gUsbSleepNotifier; ++tries) {
        if (IOService::getPMRootDomain()) gUsbSleepNotifier = registerSleepWakeInterest(usbSleepWake, nullptr, nullptr);
        if (!gUsbSleepNotifier) IOSleep(250);
    }
    thread_terminate(current_thread());
}
void registerUsbSleepWake() {
    if (!qcom_dwc3_sleep_quiesce && !qcom_dwc3_wake_resume) return;
    if (IOService::getPMRootDomain()) gUsbSleepNotifier = registerSleepWakeInterest(usbSleepWake, nullptr, nullptr);
    if (!gUsbSleepNotifier) {
        thread_t thread = nullptr;
        if (kernel_thread_start(usbSleepRegisterThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    }
}
}  // namespace
#endif

static void worker(void *, wait_result_t) {
    int roleMode = -1;
    if (qcom_dwc3_set_role_mode && PE_parse_boot_argn("usb-role", &roleMode, sizeof roleMode))
        (void)qcom_dwc3_set_role_mode(roleMode);
    IOSleep(3000);
    if (qcom_dwc3_bring_up()) {
        // AppleUSBXDCI has no personality of its own, so nothing has loaded it: its constructors and metaclasses, and those of
        // IOUSBDeviceFamily below it, run on this load.
        const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.driver.AppleUSBXDCI");
        native_usb_stats[21] = (uint32_t)loaded;
        if (loaded != kOSReturnSuccess && loaded != kOSKextReturnStartStopError) {native_usb_stats[0] = (uint32_t)-9; thread_terminate(current_thread());}
        // The same for host mode: Apple's xHCI driver and the USB host family below it.
        qcom_dwc3_host_load((int)OSKextLoadKextWithIdentifier("com.apple.driver.usb.AppleUSBXHCI"));
        void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
        if (!handle) native_usb_stats[0] = (uint32_t)-10;
        else {
            qcom_dwc3_static_init();
            if (OSMetaClass::postModLoad(handle)) native_usb_stats[0] = (uint32_t)-11;
            else {
                qcom_dwc3_publish();
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
                registerUsbSleepWake();
#endif
                unsigned mode = 0;
                PE_parse_boot_argn("usb", &mode, sizeof mode);
                if (mode == 2 || mode == 3) qcom_dwc3_diag(mode == 3);
            }
        }
    }
    thread_terminate(current_thread());
}
extern "C" void sheng_usb_probe(void) {
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("usb", &enabled, sizeof enabled) || !enabled) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
