/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Publish the kernel orientation state on the device-tree /chosen node and provide a kernel clock.
 * User space can read ShengOrient (0..3 -> 0/90/180/270 deg) and ShengOrientSeq from IODeviceTree:/chosen. */
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSNumber.h>
#include <kern/clock.h>
#include <mach/mach_time.h>

static bool shengOrientSetU32(IORegistryEntry *node, const char *key, uint32_t value)
{
    OSNumber *number = OSNumber::withNumber((unsigned long long)value, 32);
    if (!number) return false;
    const bool ok = node->setProperty(key, number);
    number->release();
    return ok;
}

extern "C" void sheng_orient_registry_update(int32_t orient, uint32_t seq)
{
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (!chosen) return;
    (void)shengOrientSetU32(chosen, "ShengOrient", (uint32_t)orient);
    (void)shengOrientSetU32(chosen, "ShengOrientSeq", seq);
    chosen->release();
}

extern "C" uint64_t sheng_orient_now_ms(void)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000ULL;
}
