/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Apple80211 IOUserClient shared-memory event pipe ring writer for awdl0.
 * Pure C/C++ types only so both ShengEthernet.cpp (XNU) and host ASan/UBSan
 * tests compile and verify the exact IO80211.framework wire format. */
#ifndef SHENG_WIFI_AWDL_IOUC_RING_H
#define SHENG_WIFI_AWDL_IOUC_RING_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHENG_AWDL_IOUC_RING_BYTES   65536u
#define SHENG_AWDL_IOUC_STATE_BYTES  16384u
#define SHENG_AWDL_IOUC_STATE_VALID  0x57u  /* 'W': valid event metadata header */
#define SHENG_AWDL_IOUC_STATE_PAD    0x50u  /* 'P': 4-byte wraparound padding word */
#define SHENG_AWDL_IOUC_MAX_PAYLOAD  4080u

struct sheng_awdl_iouc_ring_state {
  uint32_t read_offset;
  uint32_t write_offset;
};

/* Matches IO80211.framework SIZEOF_IOUCMETADATA (0x30 = 48 bytes). */
struct sheng_awdl_iouc_event_meta {
  uint32_t state;
  uint16_t flags;
  uint16_t sequence;
  uint64_t timestamp_sec;
  uint64_t timestamp_usec;
  uint16_t payload_length;
  uint16_t padding;
  uint32_t event_code;
  char ifname[16];
};

/* Write one 4-byte-aligned event record into the shared ring buffer without
 * splitting across the wrap boundary. Returns 1 on success, 0 if full or
 * invalid (including untrusted/corrupted userspace read_offset). */
static inline int sheng_awdl_iouc_ring_write(
    uint8_t *ring,
    uint32_t ring_size,
    volatile struct sheng_awdl_iouc_ring_state *state,
    uint16_t *seq,
    uint32_t event_code,
    const char *ifname,
    const void *payload,
    size_t payload_len,
    uint64_t ts_sec,
    uint64_t ts_usec) {
  if (!ring || !state || ring_size < 4096u || (ring_size & 3u) != 0u) return 0;
  if (payload_len > SHENG_AWDL_IOUC_MAX_PAYLOAD) return 0;
  if (payload_len > 0u && !payload) return 0;

  const uint32_t r = __atomic_load_n(&state->read_offset, __ATOMIC_ACQUIRE);
  const uint32_t w = __atomic_load_n(&state->write_offset, __ATOMIC_RELAXED);
  if (r >= ring_size || w >= ring_size || (r & 3u) != 0u || (w & 3u) != 0u) return 0;

  const uint16_t pad_bytes = (uint16_t)((4u - (payload_len & 3u)) & 3u);
  const uint32_t rec_size = (uint32_t)(sizeof(struct sheng_awdl_iouc_event_meta) + payload_len + pad_bytes);
  if (rec_size >= ring_size) return 0;

  uint32_t pos = 0u;
  uint32_t w_next = 0u;
  if (w + rec_size <= ring_size) {
    if (w < r && w + rec_size >= r) return 0;
    w_next = (w + rec_size == ring_size) ? 0u : (w + rec_size);
    if (w_next == r) return 0;
    pos = w;
  } else {
    if (w < r || r <= rec_size) return 0;
    const uint32_t pad_word = SHENG_AWDL_IOUC_STATE_PAD;
    for (uint32_t off = w; off + 4u <= ring_size; off += 4u) {
      memcpy(ring + off, &pad_word, sizeof(pad_word));
    }
    pos = 0u;
    w_next = rec_size;
  }

  struct sheng_awdl_iouc_event_meta meta;
  memset(&meta, 0, sizeof(meta));
  meta.state = SHENG_AWDL_IOUC_STATE_VALID;
  meta.flags = 0u;
  meta.sequence = seq ? ++(*seq) : 0u;
  meta.timestamp_sec = ts_sec;
  meta.timestamp_usec = ts_usec;
  meta.payload_length = (uint16_t)payload_len;
  meta.padding = pad_bytes;
  meta.event_code = event_code;
  if (ifname) {
    size_t n = 0u;
    while (n + 1u < sizeof(meta.ifname) && ifname[n] != '\0') {
      meta.ifname[n] = ifname[n];
      n++;
    }
    meta.ifname[n] = '\0';
  }

  memcpy(ring + pos, &meta, sizeof(meta));
  if (payload_len > 0u) {
    memcpy(ring + pos + sizeof(meta), payload, payload_len);
  }
  if (pad_bytes > 0u) {
    memset(ring + pos + sizeof(meta) + payload_len, 0, pad_bytes);
  }

  __atomic_store_n(&state->write_offset, w_next, __ATOMIC_RELEASE);
  return 1;
}

#ifdef __cplusplus
}
#endif

#endif /* SHENG_WIFI_AWDL_IOUC_RING_H */
