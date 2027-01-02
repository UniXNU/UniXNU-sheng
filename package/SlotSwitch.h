// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Minimal, guarded UFS GPT A/B slot switcher for Qualcomm SM8550 (boot_a / boot_b).
// Updates ONLY the A/B attribute byte (offset 54) of boot_a and boot_b in both
// primary and backup GPTs, recomputing entry-array and header CRC32s.
// Writes nothing if any signature, geometry, or CRC32 pre-check fails.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline uint32_t ss_le32(const uint8_t *p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
         (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

static inline void ss_put_le32(uint8_t *p, uint32_t v) {
  p[0] = uint8_t(v & 0xffu);
  p[1] = uint8_t((v >> 8) & 0xffu);
  p[2] = uint8_t((v >> 16) & 0xffu);
  p[3] = uint8_t((v >> 24) & 0xffu);
}

static inline uint64_t ss_le64(const uint8_t *p) {
  return uint64_t(ss_le32(p)) | (uint64_t(ss_le32(p + 4)) << 32);
}

static inline uint32_t ss_crc32(const uint8_t *data, size_t bytes, bool header = false) {
  uint32_t crc = 0xffffffffU;
  for (size_t i = 0; i < bytes; ++i) {
    crc ^= (header && i >= 16 && i < 20) ? 0u : data[i];
    for (unsigned bit = 0; bit < 8; ++bit)
      crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1u)));
  }
  return ~crc;
}

static inline bool ss_name_eq(const uint8_t *entry, const char *ascii) {
  for (size_t i = 0; i < 36; ++i) {
    uint16_t ch = uint16_t(entry[56 + i * 2]) | (uint16_t(entry[56 + i * 2 + 1]) << 8);
    if (ascii[i] == '\0') return ch == 0;
    if (ch != uint16_t(uint8_t(ascii[i]))) return false;
  }
  return false;
}

static inline bool ss_header_ok(const uint8_t *hdr, uint32_t *hdrSize,
                                uint64_t *altLba, uint64_t *entriesLba,
                                uint32_t *entryCount, uint32_t *entrySize,
                                uint32_t *entriesCrc) {
  if (memcmp(hdr, "EFI PART", 8) != 0) return false;
  uint32_t hs = ss_le32(hdr + 12);
  if (hs < 92 || hs > 4096) return false;
  if (ss_crc32(hdr, hs, true) != ss_le32(hdr + 16)) return false;
  uint32_t es = ss_le32(hdr + 84);
  uint32_t ec = ss_le32(hdr + 80);
  if (es != 128 || ec == 0 || ec > 128) return false;
  *hdrSize = hs;
  *altLba = ss_le64(hdr + 32);
  *entriesLba = ss_le64(hdr + 72);
  *entryCount = ec;
  *entrySize = es;
  *entriesCrc = ss_le32(hdr + 88);
  return true;
}

template <typename ReadFn, typename WriteFn>
static int ss_set_active_slot(int targetSlot, ReadFn read4k, WriteFn write4k) {
  if (targetSlot != 0 && targetSlot != 1) return -1;

  static uint8_t priHdr[4096];
  static uint8_t bakHdr[4096];
  static uint8_t entries[16384]; // max 128 * 128 = 16 KiB (4 x 4096)

  for (uint8_t lun = 0; lun < 8; ++lun) {
    if (!read4k(lun, 1, 1, priHdr)) continue;
    uint32_t hs = 0, ec = 0, es = 0, entCrc = 0;
    uint64_t altLba = 0, entLba = 0;
    if (!ss_header_ok(priHdr, &hs, &altLba, &entLba, &ec, &es, &entCrc)) continue;

    uint32_t entBytes = ec * es;
    uint32_t entBlocks = (entBytes + 4095u) / 4096u;
    if (entBlocks == 0 || entBlocks > 4) continue;
    if (!read4k(lun, entLba, entBlocks, entries)) continue;
    if (ss_crc32(entries, entBytes, false) != entCrc) continue;

    int idxA = -1, idxB = -1;
    for (uint32_t i = 0; i < ec; ++i) {
      const uint8_t *e = entries + i * es;
      if (ss_name_eq(e, "boot_a")) idxA = int(i);
      else if (ss_name_eq(e, "boot_b")) idxB = int(i);
    }
    if (idxA < 0 || idxB < 0) continue;

    // Verify backup GPT before writing anything.
    if (altLba <= 1 || !read4k(lun, altLba, 1, bakHdr)) return -2;
    uint32_t bHs = 0, bEc = 0, bEs = 0, bEntCrc = 0;
    uint64_t bAltLba = 0, bEntLba = 0;
    if (!ss_header_ok(bakHdr, &bHs, &bAltLba, &bEntLba, &bEc, &bEs, &bEntCrc)) return -3;
    if (bEc != ec || bEs != es || bEntCrc != entCrc || bAltLba != 1) return -4;

    uint8_t *eTarget = entries + (targetSlot == 0 ? idxA : idxB) * es;
    uint8_t *eOther  = entries + (targetSlot == 0 ? idxB : idxA) * es;

    // Qualcomm A/B GPT attributes byte 54 (bits 48..55):
    //   [1:0] priority, [2] active, [5:3] tries, [6] successful, [7] unbootable
    eTarget[54] = uint8_t((eTarget[54] & 0x40u) | 0x3Fu); // prio=3, active=1, tries=7, keep successful
    eOther[54]  = uint8_t((eOther[54]  & 0x40u) | 0x02u); // prio=2, active=0, tries=0, clear unbootable

    uint32_t newEntCrc = ss_crc32(entries, entBytes, false);
    ss_put_le32(priHdr + 88, newEntCrc);
    ss_put_le32(priHdr + 16, ss_crc32(priHdr, hs, true));
    ss_put_le32(bakHdr + 88, newEntCrc);
    ss_put_le32(bakHdr + 16, ss_crc32(bakHdr, bHs, true));

    if (!write4k(lun, entLba, entBlocks, entries)) return -5;
    if (!write4k(lun, 1, 1, priHdr)) return -6;
    if (!write4k(lun, bEntLba, entBlocks, entries)) return -7;
    if (!write4k(lun, altLba, 1, bakHdr)) return -8;

    uint8_t check[4096];
    if (!read4k(lun, 1, 1, check)) return -9;
    if (memcmp(check, priHdr, hs) != 0) return -10;
    return 0;
  }
  return -11; // boot_a/boot_b GPT not found
}
