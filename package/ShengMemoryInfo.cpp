// SPDX-License-Identifier: BSD-2-Clause-Patent
// Reads SMEM item 603 (SMEM_DDR_INFO) and publishes the per-unit LPDDR type and
// vendor on IODeviceTree:/chosen as NUL-terminated data strings for System
// Information's SPMemoryReporter. This is sheng board code: the SMEM window,
// v12 item layout and DDR encodings are SM8550 platform details, not generic
// platform-expert knowledge.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSData.h>
#include <string.h>
#include "ShengMemoryInfo.h"

static void
shengSetChosenString (IORegistryEntry *chosen, const char *key, const char *value)
{
  OSData *data = OSData::withBytes (value, (UInt32)(strlen (value) + 1));
  if (data == nullptr) {
    return;
  }
  chosen->setProperty (key, data);
  data->release ();
}

extern "C" void
sheng_memory_info_probe (void)
{
  IORegistryEntry *chosen = IORegistryEntry::fromPath ("/chosen", gIODTPlane);
  if (chosen == nullptr) {
    return;
  }
  IODeviceMemory *memory = IODeviceMemory::withRange (SHENG_SMEM_BASE, SHENG_SMEM_SIZE);
  IOMemoryMap *map = memory ? memory->map (kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
  if (memory != nullptr) {
    memory->release ();
  }
  if (map != nullptr) {
    const volatile uint8_t *base =
        reinterpret_cast<const volatile uint8_t *>(map->getVirtualAddress ());
    uint8_t manufacturer = 0, deviceType = 0;
    uint32_t itemOffset = 0, itemLength = 0;
    if (base != nullptr &&
        sheng_smem_ddr_info (base, SHENG_SMEM_SIZE, &manufacturer, &deviceType,
                             &itemOffset, &itemLength) == 0) {
      const uint32_t maxFreqKhz =
          sheng_smem_ddr_max_freq_khz (base + itemOffset, itemLength);
      const char *type = sheng_dram_type_name (deviceType, maxFreqKhz);
      const char *vendor = sheng_dram_vendor_name (manufacturer);
      if (type != nullptr) {
        shengSetChosenString (chosen, "dram-type", type);
      }
      if (vendor != nullptr) {
        shengSetChosenString (chosen, "dram-vendor", vendor);
      }
      IOLog ("sheng memory: SMEM DDR vendor=%u type=%u max=%u kHz -> %s / %s\n",
             manufacturer, deviceType, maxFreqKhz,
             type != nullptr ? type : "?", vendor != nullptr ? vendor : "?");
    }
    map->release ();
  }
  chosen->release ();
}
