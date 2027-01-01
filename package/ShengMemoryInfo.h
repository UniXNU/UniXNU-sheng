/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Read Qualcomm SMEM item 603 (DDR info) so sheng can publish the real LPDDR
 * type and vendor on IODeviceTree:/chosen as dram-type and dram-vendor.
 * Units use mixed LPDDR suppliers, so both strings come from the running
 * device's SMEM, never from a build-time vendor constant.
 */
#ifndef SHENG_MEMORY_INFO_H
#define SHENG_MEMORY_INFO_H

#include <stdint.h>

#define SHENG_SMEM_BASE       0x81d00000u
#define SHENG_SMEM_SIZE       0x00200000u
#define SHENG_SMEM_DDR_ITEM   603u

#ifdef __cplusplus
extern "C" {
#endif

static inline uint16_t
sheng_le16 (const volatile uint8_t *p)
{
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
sheng_le32 (const volatile uint8_t *p)
{
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static inline int
sheng_fits (uint64_t at, uint64_t length, uint64_t limit)
{
  return at <= limit && length <= limit - at;
}

/* Locate SMEM_DDR_INFO (item 603) in the global partition and return the
 * first two bytes of its data: manufacturer_id and device_type. Both are
 * at the same offset in every known ddr_details layout (v3..v7).
 * Returns 0 on success, -1 when SMEM or the item is absent or malformed.
 */
static inline int
sheng_smem_ddr_info (const volatile uint8_t *base, uint32_t size,
                     uint8_t *manufacturer_id, uint8_t *device_type,
                     uint32_t *item_offset, uint32_t *item_length)
{
  const uint32_t toc_header = 32u, toc_entry = 48u;
  const uint32_t part_header = 32u, entry_header = 16u;
  uint32_t toc, count, part_offset = 0, part_size = 0, part_cacheline = 0;

  if (base == 0 || manufacturer_id == 0 || device_type == 0 ||
      item_offset == 0 || item_length == 0 ||
      size < 0x2000u || (size & 0xfffu) != 0) {
    return -1;
  }

  /* smem_header: proc_comm[4] (64), version[32] (128) at 64..191,
   * initialized at 192, reserved at 204. SBL version is version[7]. */
  if (sheng_le32 (base + 192u) != 1u || sheng_le32 (base + 204u) != 0u) {
    return -1;
  }
  if ((sheng_le32 (base + 64u + 7u * 4u) >> 16) != 12u) {
    return -1;
  }

  /* SMEM v12 global partition: "$TOC" table in the last 4 KiB. */
  toc = size - 0x1000u;
  if (sheng_le32 (base + toc) != 0x434f5424u ||
      sheng_le32 (base + toc + 4u) != 1u) {
    return -1;
  }
  count = sheng_le32 (base + toc + 8u);
  if (count > (0x1000u - toc_header) / toc_entry) {
    return -1;
  }
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t e = toc + toc_header + i * toc_entry;
    const uint32_t offset = sheng_le32 (base + e);
    const uint32_t length = sheng_le32 (base + e + 4u);
    const uint32_t hosts = sheng_le32 (base + e + 12u);
    const uint16_t host0 = (uint16_t)hosts;
    const uint16_t host1 = (uint16_t)(hosts >> 16);
    if (offset == 0 || length == 0) {
      continue;
    }
    if (host0 == 0xfffeu && host1 == 0xfffeu) {
      part_offset = offset;
      part_size = length;
      part_cacheline = sheng_le32 (base + e + 16u);
      break;
    }
  }
  if (part_offset == 0 || part_size < part_header ||
      !sheng_fits (part_offset, part_size, toc)) {
    return -1;
  }

  const volatile uint8_t *part = base + part_offset;
  const uint32_t free_uncached = sheng_le32 (part + 12u);
  const uint32_t free_cached = sheng_le32 (part + 16u);
  if (sheng_le32 (part) != 0x54525024u ||
      sheng_le16 (part + 4u) != 0xfffeu ||
      sheng_le16 (part + 6u) != 0xfffeu ||
      sheng_le32 (part + 8u) != part_size ||
      free_uncached < part_header || free_uncached > free_cached ||
      free_cached > part_size) {
    return -1;
  }
  if (part_cacheline == 0) {
    part_cacheline = 8u;
  }
  if ((part_cacheline & (part_cacheline - 1u)) != 0u) {
    return -1;
  }

  /* Uncached items grow up from the partition header. */
  uint32_t at = part_header;
  while (at < free_uncached) {
    uint32_t w0, bytes, pads, pad_data, pad_header, data_len, data_offset;
    uint64_t next;
    if (!sheng_fits (at, entry_header, free_uncached)) {
      return -1;
    }
    w0 = sheng_le32 (part + at);
    bytes = sheng_le32 (part + at + 4u);
    pads = sheng_le32 (part + at + 8u);
    pad_data = pads & 0xffffu;
    pad_header = pads >> 16;
    if ((w0 & 0xffffu) != 0xa5a5u || pad_data > bytes) {
      return -1;
    }
    next = (uint64_t)at + entry_header + pad_header + bytes;
    if (next > free_uncached) {
      return -1;
    }
    if ((w0 >> 16) == SHENG_SMEM_DDR_ITEM) {
      data_len = bytes - pad_data;
      if (data_len < 2u) {
        return -1;
      }
      data_offset = part_offset + at + entry_header + pad_header;
      *manufacturer_id = base[data_offset];
      *device_type = base[data_offset + 1u];
      *item_offset = data_offset;
      *item_length = data_len;
      return 0;
    }
    at = (uint32_t)next;
  }
  if (at != free_uncached) {
    return -1;
  }

  /* Cached items grow down from the end of the partition; each entry header
   * sits after its data, aligned to cacheline. */
  const uint32_t cached_header =
      (entry_header + part_cacheline - 1u) & ~(part_cacheline - 1u);
  if (part_size < cached_header) {
    return -1;
  }
  uint32_t e = part_size - cached_header;
  while (e > free_cached) {
    if (e < entry_header) {
      return -1;
    }
    const uint32_t w0 = sheng_le32 (part + e);
    const uint32_t bytes = sheng_le32 (part + e + 4u);
    const uint32_t pads = sheng_le32 (part + e + 8u);
    const uint32_t pad_data = pads & 0xffffu;
    if ((w0 & 0xffffu) != 0xa5a5u || bytes > e || pad_data > bytes) {
      return -1;
    }
    if ((w0 >> 16) == SHENG_SMEM_DDR_ITEM) {
      const uint32_t data_len = bytes - pad_data;
      const uint32_t data_offset = part_offset + e - bytes;
      if (data_len < 2u) {
        return -1;
      }
      *manufacturer_id = base[data_offset];
      *device_type = base[data_offset + 1u];
      *item_offset = data_offset;
      *item_length = data_len;
      return 0;
    }
    if (e < bytes + cached_header) {
      return -1;
    }
    e -= bytes + cached_header;
  }
  return -1;
}

/* SMEM item 603 carries the same frequency table layout in v3..v7:
 * ddr_params[8] (64 bytes) after manufacturer_id/device_type, padded to
 * offset 72; 14 entries of { le32 freq_khz; u8 enabled; 3 pad }, max 14. */
#define SHENG_DDR_FREQ_OFFSET  72u
#define SHENG_DDR_FREQ_ENTRY   8u
#define SHENG_DDR_FREQ_SLOTS   14u

static inline uint32_t
sheng_smem_ddr_max_freq_khz (const volatile uint8_t *item, uint32_t length)
{
  uint32_t max_khz = 0;
  if (item == 0) {
    return 0;
  }
  for (uint32_t i = 0; i < SHENG_DDR_FREQ_SLOTS; ++i) {
    const uint32_t at = SHENG_DDR_FREQ_OFFSET + i * SHENG_DDR_FREQ_ENTRY;
    if (!sheng_fits (at, SHENG_DDR_FREQ_ENTRY, length)) {
      break;
    }
    const uint32_t freq_khz = sheng_le32 (item + at);
    const uint8_t enabled = item[at + 4u];
    if (enabled == 1u && freq_khz >= 100000u && freq_khz <= 6000000u &&
        freq_khz > max_khz) {
      max_khz = freq_khz;
    }
  }
  return max_khz;
}

static inline const char *
sheng_dram_type_name (uint8_t device_type, uint32_t max_freq_khz)
{
  switch (device_type) {
    case 3: return "DDR2";
    case 4: return "DDR3";
    case 5: return "LPDDR3";
    case 6: return "LPDDR4";
    case 7: return "LPDDR4X";
    case 8:
      /* XBL often reports LPDDR5X (8) as plain LPDDR5 (8); frequencies above
       * LPDDR5's 3200 MHz ceiling identify LPDDR5X without guessing. */
      return max_freq_khz > 3400000u ? "LPDDR5X" : "LPDDR5";
    case 9: return "LPDDR5X";
    default: return 0;
  }
}

static inline const char *
sheng_dram_vendor_name (uint8_t manufacturer_id)
{
  switch (manufacturer_id) {
    case 1:   return "Samsung";
    case 6:   return "SK Hynix";
    case 255: return "Micron";
    default:  return 0;
  }
}

#ifdef __cplusplus
}
#endif

#endif /* SHENG_MEMORY_INFO_H */
