// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Minimal, guarded UFS GPT A/B slot switcher for Qualcomm SM8550 (boot_a / boot_b).
// Updates ONLY the A/B attribute byte (offset 54) of boot_a and boot_b in both
// primary and backup GPTs, recomputing entry-array and header CRC32s.
// Writes nothing if signature, geometry, CRC32 or mirror checks fail.
// The caller must serialize the entire operation and provide a private,
// metadata-only writer. The ordinary userdata/log writer must remain unchanged.
// Commit the backup first and verify it before touching the primary copy.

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

static inline char ss_slot_suffix(const uint8_t *entry) {
  size_t len = 0;
  for (; len < 36; ++len) {
    uint16_t ch = uint16_t(entry[56 + len * 2]) | (uint16_t(entry[56 + len * 2 + 1]) << 8);
    if (ch == 0) break;
    if (ch > 0x7fu) return 0;
  }
  if (len < 3) return 0;
  uint16_t u = uint16_t(entry[56 + (len - 2) * 2]) | (uint16_t(entry[56 + (len - 2) * 2 + 1]) << 8);
  uint16_t s = uint16_t(entry[56 + (len - 1) * 2]) | (uint16_t(entry[56 + (len - 1) * 2 + 1]) << 8);
  if (u != uint16_t('_')) return 0;
  if (s == uint16_t('a') || s == uint16_t('b')) return char(s);
  return 0;
}

static inline bool ss_header_ok(const uint8_t *hdr, uint32_t *hdrSize,
                                uint64_t *altLba, uint64_t *entriesLba,
                                uint32_t *entryCount, uint32_t *entrySize,
                                uint32_t *entriesCrc) {
  if (memcmp(hdr, "EFI PART", 8) != 0 || ss_le32(hdr+8)!=0x10000u ||
      ss_le32(hdr+20)!=0) return false;
  bool diskGuid=false;
  for (unsigned i=56;i<72;++i) diskGuid |= hdr[i]!=0;
  if (!diskGuid) return false;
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

static inline bool ss_sum_le(uint64_t first, uint64_t count, uint64_t limit) {
  return first <= limit && count <= limit - first;
}

static inline bool ss_partition_ok(const uint8_t *e, uint64_t first, uint64_t last) {
  bool type = false, unique = false;
  for (unsigned i = 0; i < 16; ++i) {
    type |= e[i] != 0;
    unique |= e[16 + i] != 0;
  }
  const uint64_t a = ss_le64(e + 32), b = ss_le64(e + 40);
  return type && unique && a >= first && a <= b && b <= last;
}

// The callback receives precisely the metadata writes authorized by this
// validated transaction; neither partition data nor LUN 0 may be written.
// Return codes -5/-6 (primary writes), -7/-8 (backup writes), -9/-10
// (primary verification) are retained for existing diagnostic consumers.
template <typename CapacityFn, typename ReadFn, typename WriteFn>
static int ss_set_active_slot(int targetSlot, CapacityFn capacity4k, ReadFn read4k, WriteFn write4k) {
  if (targetSlot != 1) return -1; // Only the macOS -> HyperOS transition.
  static uint8_t priHdr[4096], bakHdr[4096], scanHdr[4096];
  static uint8_t entries[16384], backupEntries[16384], scanEntries[16384], checkEntries[16384];
  static uint8_t checkHdr[4096];
  uint8_t selected = 0;
  uint32_t hs = 0, ec = 0, es = 0, entCrc = 0, entBytes = 0, entBlocks = 0;
  uint64_t altLba = 0, entLba = 0;
  // LUN 0 is deliberately excluded. Find a unique boot pair, not a guessed LUN.
  for (uint8_t lun = 1; lun < 8; ++lun) {
    uint64_t capacityLast=0;
    if (!capacity4k(lun,&capacityLast) || !read4k(lun,1,1,scanHdr)) continue;
    uint32_t shs=0, sec=0, ses=0, scrc=0;
    uint64_t salt=0, sent=0;
    if (!ss_header_ok(scanHdr, &shs, &salt, &sent, &sec, &ses, &scrc)) continue;
    const uint32_t bytes = sec * ses, blocks = (bytes + 4095u) / 4096u;
    const uint64_t first = ss_le64(scanHdr + 40), last = ss_le64(scanHdr + 48);
    if (ss_le64(scanHdr + 24) != 1 || salt != capacityLast || salt > 0xffffffffULL ||
        first > last || last >= salt || sent < 2 || !ss_sum_le(sent, blocks, first)) continue;
    if (!read4k(lun, sent, blocks, scanEntries) || ss_crc32(scanEntries, bytes) != scrc) continue;
    int a=-1, b=-1;
    for (uint32_t i=0; i<sec; ++i) {
      const uint8_t *e = scanEntries + i * ses;
      if (ss_name_eq(e, "boot_a")) { if (a >= 0) return -12; a=int(i); }
      if (ss_name_eq(e, "boot_b")) { if (b >= 0) return -12; b=int(i); }
    }
    if (a < 0 || b < 0) continue;
    if (selected != 0) return -12; // Ambiguous location.
    const uint8_t *ea=scanEntries + a * ses, *eb=scanEntries + b * ses;
    if (!ss_partition_ok(ea, first, last) || !ss_partition_ok(eb, first, last) ||
        !memcmp(ea+16, eb+16, 16) ||
        !(ss_le64(ea+40) < ss_le64(eb+32) || ss_le64(eb+40) < ss_le64(ea+32))) return -13;
    // Reject overlap of either boot partition with any other used entry.
    for (uint32_t i=0;i<sec;++i) {
      if (int(i)==a || int(i)==b) continue;
      const uint8_t *e=scanEntries+i*ses;
      bool used=false;
      for (unsigned n=0;n<16;++n) used |= e[n]!=0;
      if (!used) continue;
      if (!ss_partition_ok(e,first,last)) return -13;
      if (!(ss_le64(e+40)<ss_le64(ea+32) || ss_le64(e+32)>ss_le64(ea+40)) ||
          !(ss_le64(e+40)<ss_le64(eb+32) || ss_le64(e+32)>ss_le64(eb+40))) return -13;
    }
    selected=lun; hs=shs; ec=sec; es=ses; entCrc=scrc; entBytes=bytes; entBlocks=blocks;
    altLba=salt; entLba=sent;
    memcpy(priHdr, scanHdr, 4096);
    memcpy(entries, scanEntries, entBlocks * 4096u);
  }
  if (!selected) return -11;
  if (!read4k(selected, altLba, 1, bakHdr)) return -2;
  uint32_t bHs=0,bEc=0,bEs=0,bEntCrc=0;
  uint64_t bAltLba=0,bEntLba=0;
  if (!ss_header_ok(bakHdr,&bHs,&bAltLba,&bEntLba,&bEc,&bEs,&bEntCrc)) return -3;
  const uint64_t first=ss_le64(priHdr+40), last=ss_le64(priHdr+48);
  if (bHs!=hs || bEc!=ec || bEs!=es || bEntCrc!=entCrc || bAltLba!=1 ||
      ss_le64(bakHdr+24)!=altLba || ss_le64(bakHdr+40)!=first ||
      ss_le64(bakHdr+48)!=last || memcmp(bakHdr+56,priHdr+56,16) ||
      bEntLba<=last || !ss_sum_le(bEntLba,entBlocks,altLba)) return -4;
  if (!read4k(selected,bEntLba,entBlocks,backupEntries) ||
      ss_crc32(backupEntries,entBytes)!=entCrc || memcmp(backupEntries,entries,entBytes)) return -14;
  // Recheck the originals immediately before committing, including padding.
  if (!read4k(selected,1,1,checkHdr) || memcmp(checkHdr,priHdr,4096) ||
      !read4k(selected,entLba,entBlocks,checkEntries) || memcmp(checkEntries,entries,entBlocks*4096u) ||
      !read4k(selected,altLba,1,checkHdr) || memcmp(checkHdr,bakHdr,4096) ||
      !read4k(selected,bEntLba,entBlocks,checkEntries) || memcmp(checkEntries,backupEntries,entBlocks*4096u)) return -15;

  // Retain the existing Qualcomm A/B attribute policy, updating byte 54 for
  // every used *_a / *_b partition on the selected LUN (matching bootctl).
  // Preserve each copy's padding.
  bool changed = false;
  for (uint32_t i = 0; i < ec; ++i) {
    uint8_t *e = entries + i * es;
    bool used = false;
    for (unsigned n = 0; n < 16; ++n) used |= e[n] != 0;
    if (!used) continue;
    const char suf = ss_slot_suffix(e);
    if (suf != 'a' && suf != 'b') continue;
    const uint8_t oldAttr = e[54];
    const uint8_t newAttr = suf == 'a' ? uint8_t((oldAttr & 0x40u) | 0x02u)
                                       : uint8_t((oldAttr & 0x40u) | 0x3fu);
    if (oldAttr != newAttr) {
      e[54] = backupEntries[i * es + 54] = newAttr;
      changed = true;
    }
  }
  if (!changed) return 0;
  const uint32_t newCrc=ss_crc32(entries,entBytes);
  ss_put_le32(priHdr+88,newCrc);
  ss_put_le32(priHdr+16,ss_crc32(priHdr,hs,true));
  ss_put_le32(bakHdr+88,newCrc);
  ss_put_le32(bakHdr+16,ss_crc32(bakHdr,bHs,true));
  const auto same = [&](uint64_t h,uint64_t e,const uint8_t *expectedHdr,const uint8_t *expectedEntries) {
    return read4k(selected,h,1,checkHdr) && !memcmp(checkHdr,expectedHdr,4096) &&
           read4k(selected,e,entBlocks,checkEntries) && !memcmp(checkEntries,expectedEntries,entBlocks*4096u);
  };
  // If any write fails (including a partial transfer), stop. Do not attempt a
  // second raw write as rollback: the untouched mirror remains the recovery
  // source until the first new mirror is verified.
  if (!write4k(selected,bEntLba,entBlocks,backupEntries)) return -7;
  if (!write4k(selected,altLba,1,bakHdr)) return -8;
  if (!same(altLba,bEntLba,bakHdr,backupEntries)) return -16;
  if (!write4k(selected,entLba,entBlocks,entries)) return -5;
  if (!write4k(selected,1,1,priHdr)) return -6;
  if (!same(1,entLba,priHdr,entries)) return -10;
  if (!same(altLba,bEntLba,bakHdr,backupEntries)) return -16;
  return 0;
}
