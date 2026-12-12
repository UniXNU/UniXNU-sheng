#!/usr/bin/env python3
"""Exercise production WifiNet receive batching with an owning mbuf test sink."""
from pathlib import Path
import hashlib
import json
import subprocess

root = Path(__file__).resolve().parents[1]
source = (root / "package/WifiNet.cpp").read_text()
production = "void free_rx_list(mbuf_t list)" + source.split("void free_rx_list(mbuf_t list)", 1)[1].split("const struct nw_wifi_events gEvents", 1)[0]
out = root / "build/wifi-rx"
out.mkdir(parents=True, exist_ok=True)
prefix = r'''
#include <array>
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <vector>
struct Mbuf {
  std::array<uint8_t, 2048> data{};
  size_t offset{}, length{}, packet_length{};
  Mbuf *next{}, *nextpkt{};
  void *header{};
  uint32_t csum_flags{}, csum_val{};
};
using mbuf_t = Mbuf *; using errno_t = int;
using nw_packet_reader = int (*)(void *, size_t, void *, size_t);
enum {
  NW_CSUM_RX_VALID     = 1u << 0,
  MBUF_CSUM_DID_IP     = 0x0100,
  MBUF_CSUM_IP_GOOD    = 0x0200,
  MBUF_CSUM_DID_DATA   = 0x0400,
  MBUF_CSUM_PSEUDO_HDR = 0x0800,
};
static int gIf = 1;
static uint32_t gRxFrames, gRxErrors; static int gRxLastError;
static uint32_t gRxNoBuffer, gRxChains, gRxLongest;
static mbuf_t gRxHead, gRxTail;
static mbuf_t gRxSpare, gRxSpareParked;
static uint32_t gRxBulkAllocations, gRxAllocRetries;
static uint32_t gRxPendingPackets, gRxPendingBytes, gRxBatches, gRxLargestBatch;
static uint32_t gRxBatchSizes[7];
static bool gRxProfile = true;
static bool gHwCsum = true;
static struct { uint64_t alloc, copy, input; } gRxTime;
static uint64_t ticks;
static uint64_t rx_now() { return gRxProfile ? ++ticks : 0; }
static unsigned noted, noted_bytes, ordered;
static unsigned live, input_calls, reported_packets, reported_bytes;
static unsigned stat_inc_calls;
#if SHENG_WIFI_ETHERNET
static unsigned stat_inc_packets, stat_inc_bytes;
#endif
static bool fail_allocation; static int input_error;
static std::vector<std::vector<uint8_t>> delivered;
static std::vector<std::pair<uint32_t, uint32_t>> delivered_csum;
static std::vector<std::vector<uint8_t>> tapped;
enum { MBUF_DONTWAIT = 1, DLT_EN10MB = 1 };
#ifndef SHENG_WIFI_ETHERNET
#define SHENG_WIFI_ETHERNET 1
#endif
struct ifnet_stat_increment_param { uint32_t packets_in{}, bytes_in{}; };
#if SHENG_WIFI_ETHERNET
static int sheng_ethernet_ifnet() { return gIf; }
static int ifnet_stat_increment_in(int, uint32_t packets_in, uint32_t bytes_in, uint32_t errors_in) {
  assert(!errors_in);
  stat_inc_calls++; stat_inc_packets += packets_in; stat_inc_bytes += bytes_in;
  return 0;
}
#endif
static void note_frame(const uint8_t *, size_t n, bool) { noted++; noted_bytes += n; }
static void note_order(const uint8_t *, size_t) { ordered++; }
static void mbuf_freem(mbuf_t m) {
  while (m) { auto next = m->next; delete m; live--; m = next; }
}
static int mbuf_allocpacket(int, size_t size, void *, mbuf_t *out) {
  if (fail_allocation) return ENOMEM;
  *out = nullptr; mbuf_t *link = out;
  while (size) { *link = new Mbuf; live++; size -= size < 2048 ? size : 2048; link = &(*link)->next; }
  return 0;
}
static int mbuf_allocpacket_list(unsigned count, int how, size_t size, unsigned *chunks, mbuf_t *out) {
  assert(count == 64 && size == 2048 && *chunks == 1);
  if (fail_allocation) return ENOMEM;
  *out = nullptr; mbuf_t *next = out;
  for (unsigned i = 0; i < count; i++) { assert(!mbuf_allocpacket(how, size, nullptr, next)); next = &(*next)->nextpkt; }
  return 0;
}
static errno_t mbuf_set_csum_performed(mbuf_t m, uint32_t flags, uint32_t val) {
  m->csum_flags = flags; m->csum_val = val; return 0;
}
static mbuf_t mbuf_nextpkt(mbuf_t m) { return m->nextpkt; }
static mbuf_t mbuf_next(mbuf_t m) { return m->next; }
static size_t mbuf_maxlen(mbuf_t m) { return m->data.size(); }
static size_t mbuf_leadingspace(mbuf_t m) { return m->offset; }
static void *mbuf_datastart(mbuf_t m) { return m->data.data(); }
static void *mbuf_data(mbuf_t m) { return m->data.data() + m->offset; }
static size_t mbuf_len(mbuf_t m) { return m->length; }
static void mbuf_setdata(mbuf_t m, void *p, size_t n) { m->offset = static_cast<uint8_t *>(p) - m->data.data(); m->length = n; }
static void mbuf_setlen(mbuf_t m, size_t n) { assert(m->offset + n <= m->data.size()); m->length = n; }
static void mbuf_pkthdr_setlen(mbuf_t m, size_t n) { m->packet_length = n; }
static void mbuf_pkthdr_setrcvif(mbuf_t, int) {}
static void mbuf_pkthdr_setheader(mbuf_t m, void *p) { m->header = p; }
static void mbuf_setnextpkt(mbuf_t m, mbuf_t next) { m->nextpkt = next; }
static void bpf_tap_in(int ifp, uint32_t dlt, mbuf_t m, void *hdr, size_t hlen) {
  assert(ifp == gIf && ifp != 0 && dlt == DLT_EN10MB && hdr == nullptr && hlen == 0);
  // Must be tapped before mbuf_adj(m, 14) strips the Ethernet header so BPF sees the full L2 frame.
  assert(m->header == nullptr && m->packet_length >= 14);
  std::vector<uint8_t> frame;
  for (auto p = m; p; p = p->next) {
    auto data = static_cast<const uint8_t *>(mbuf_data(p));
    frame.insert(frame.end(), data, data + p->length);
  }
  assert(frame.size() == m->packet_length);
  tapped.push_back(std::move(frame));
}
static void mbuf_adj(mbuf_t m, size_t n) {
  m->packet_length -= n;
  for (; m && n; m = m->next) { size_t take = n < m->length ? n : m->length; m->offset += take; m->length -= take; n -= take; }
  assert(!n);
}
static int ifnet_input(int, mbuf_t m, const ifnet_stat_increment_param *stats) {
  input_calls++;
#if SHENG_WIFI_ETHERNET
  assert(stats == nullptr);
#else
  assert(stats != nullptr);
  reported_packets += stats->packets_in; reported_bytes += stats->bytes_in;
#endif
  unsigned packets = 0, bytes = 0;
  while (m) {
    auto next = m->nextpkt;
    auto h = static_cast<const uint8_t *>(m->header);
    std::vector<uint8_t> frame(h, h + 14);
    assert((reinterpret_cast<uintptr_t>(mbuf_data(m)) & 3) == 0);
    for (auto p = m; p; p = p->next) {
      auto data = static_cast<const uint8_t *>(mbuf_data(p)); frame.insert(frame.end(), data, data + p->length);
    }
    assert(frame.size() == m->packet_length + 14); bytes += frame.size(); packets++;
    delivered.push_back(frame); delivered_csum.push_back({m->csum_flags, m->csum_val}); mbuf_freem(m); m = next;
  }
#if !SHENG_WIFI_ETHERNET
  assert(packets == stats->packets_in && bytes == stats->bytes_in);
#else
  reported_packets += packets; reported_bytes += bytes;
#endif
  return input_error;
}
'''
tests = r'''
static std::vector<uint8_t> frame(unsigned size, uint8_t salt) {
  std::vector<uint8_t> data(size); for (unsigned i = 0; i < size; i++) data[i] = uint8_t(i ^ salt); return data;
}
int main() {
  auto a = frame(1500, 0x5a), b = frame(14, 0x99), c = frame(4096, 0x27);
  for (unsigned i = 0; i < 64; i++) on_rx(a.data(), a.size());
  assert(!input_calls && gRxPendingPackets == 64 && gRxBulkAllocations == 1 && tapped.size() == 64); flush_rx();
  assert(input_calls == 1 && reported_packets == 64 && gRxFrames == 64 && !live && !gRxSpare && !gRxSpareParked);
#if SHENG_WIFI_ETHERNET
  assert(stat_inc_calls == 1 && stat_inc_packets == 64 && stat_inc_bytes == 64 * 1500);
#else
  assert(stat_inc_calls == 0);
#endif
  assert(noted == 64 && noted_bytes == 64 * 1500 && ordered == 64 && gRxBatchSizes[6] == 1);
  assert(gRxTime.alloc == 64 && gRxTime.copy == 64 && gRxTime.input == 1);
  for (const auto &packet : delivered) assert(packet == a);
  for (const auto &packet : tapped) assert(packet == a);
  delivered.clear(); delivered_csum.clear(); tapped.clear();
  // Verify ARP reply frame (EtherType 0x0806, 42 bytes) reaches BPF tap intact for IPConfiguration router ARP check.
  std::vector<uint8_t> arp(42, 0);
  arp[12] = 0x08; arp[13] = 0x06; arp[21] = 0x02;
  on_rx(arp.data(), arp.size()); flush_rx();
  assert(tapped.size() == 1 && tapped[0] == arp && delivered.size() == 1 && delivered[0] == arp);
  age_rx_spares(); age_rx_spares();
  delivered.clear(); delivered_csum.clear(); tapped.clear();
  for (unsigned i = 0; i < 128; i++) on_rx(b.data(), b.size());
  assert(input_calls == 3 && gRxLargestBatch == 128 && gRxBatchSizes[6] == 2 && !live && tapped.size() == 128); flush_rx(); assert(input_calls == 3);
  for (const auto &packet : delivered) assert(packet == b);
  for (const auto &packet : tapped) assert(packet == b);
  delivered.clear(); delivered_csum.clear(); tapped.clear(); const unsigned before = noted_bytes; on_rx(c.data(), c.size()); flush_rx();
  assert(delivered.size() == 1 && delivered[0] == c && tapped.size() == 1 && tapped[0] == c && gRxLongest == c.size() && !live);
  assert(noted_bytes - before == 2046);   // a chained frame is classified by what its first buffer holds
  tapped.clear();
  fail_allocation = true; on_rx(a.data(), a.size()); fail_allocation = false;
  assert(gRxNoBuffer == 1 && !gRxHead && !live && tapped.empty());
  // One frame takes one of 64 spare packets; the other 63 wait for the next batch instead of being freed.
  const auto bulks = gRxBulkAllocations;
  on_rx(a.data(), a.size());
  assert(gRxSpare && live == 64 && gRxBulkAllocations == bulks + 1);
  flush_rx(); assert(!gRxSpare && gRxSpareParked && live == 63);
  on_rx(a.data(), a.size()); assert(gRxSpare && !gRxSpareParked && gRxBulkAllocations == bulks + 1);
  flush_rx(); assert(gRxSpareParked && live == 62);
  // The traffic thread's check: spare packets stay while batches arrive and go back after a second without one.
  age_rx_spares(); assert(gRxSpareParked && live == 62);
  on_rx(a.data(), a.size()); flush_rx(); age_rx_spares(); assert(gRxSpareParked && live == 61);
  age_rx_spares(); assert(!gRxSpareParked && !live);
  // Under pressure the pending frames are handed over before the single retry.
  on_rx(a.data(), a.size()); assert(gRxHead && live == 64);
  free_rx_list(gRxSpare); gRxSpare = nullptr; fail_allocation = true;
  on_rx(a.data(), a.size()); fail_allocation = false;
  assert(gRxAllocRetries == 1 && gRxNoBuffer == 2 && !gRxSpare && !gRxSpareParked && !gRxHead && !live);
  const auto accepted = gRxFrames; input_error = EIO;
  for (unsigned i = 0; i < 3; i++) on_rx(a.data(), a.size());
  flush_rx(); assert(gRxErrors == 3 && gRxLastError == EIO && gRxFrames == accepted && live == 61);
  input_error = 0;
  age_rx_spares(); age_rx_spares(); assert(!live);
  // Hardware RX checksum offload classification (IPv4 TCP/UDP/zero-UDP/fragment, IPv6 TCP/UDP, kill switch).
  delivered.clear(); delivered_csum.clear(); tapped.clear();
  std::vector<uint8_t> tcp4(14 + 20 + 20, 0);
  tcp4[12] = 0x08; tcp4[13] = 0x00; tcp4[14] = 0x45; tcp4[17] = 40; tcp4[23] = 6;
  on_rx_packet_ex(tcp4.data(), tcp4.size(), flat_read, NW_CSUM_RX_VALID);
  std::vector<uint8_t> udp4(14 + 20 + 8, 0);
  udp4[12] = 0x08; udp4[13] = 0x00; udp4[14] = 0x45; udp4[17] = 28; udp4[23] = 17; udp4[40] = 0x12; udp4[41] = 0x34;
  on_rx_packet_ex(udp4.data(), udp4.size(), flat_read, NW_CSUM_RX_VALID);
  udp4[40] = 0; udp4[41] = 0; /* IPv4 UDP checksum == 0 -> IP good only, not DID_DATA */
  on_rx_packet_ex(udp4.data(), udp4.size(), flat_read, NW_CSUM_RX_VALID);
  std::vector<uint8_t> frag4(tcp4); frag4[20] = 0x20; /* MF fragment -> no offload */
  on_rx_packet_ex(frag4.data(), frag4.size(), flat_read, NW_CSUM_RX_VALID);
  std::vector<uint8_t> tcp6(14 + 40 + 20, 0);
  tcp6[12] = 0x86; tcp6[13] = 0xdd; tcp6[14] = 0x60; tcp6[19] = 20; tcp6[20] = 6;
  on_rx_packet_ex(tcp6.data(), tcp6.size(), flat_read, NW_CSUM_RX_VALID);
  gHwCsum = false;
  on_rx_packet_ex(tcp4.data(), tcp4.size(), flat_read, NW_CSUM_RX_VALID);
  gHwCsum = true;
  flush_rx();
  assert(delivered_csum.size() == 6);
  const uint32_t kIpL4 = MBUF_CSUM_DID_IP | MBUF_CSUM_IP_GOOD | MBUF_CSUM_DID_DATA | MBUF_CSUM_PSEUDO_HDR;
  const uint32_t kIpOnly = MBUF_CSUM_DID_IP | MBUF_CSUM_IP_GOOD;
  const uint32_t kL4Only = MBUF_CSUM_DID_DATA | MBUF_CSUM_PSEUDO_HDR;
  assert(delivered_csum[0] == std::make_pair(kIpL4, 0xffffu));
  assert(delivered_csum[1] == std::make_pair(kIpL4, 0xffffu));
  assert(delivered_csum[2] == std::make_pair(kIpOnly, 0u));
  assert(delivered_csum[3] == std::make_pair(0u, 0u));
  assert(delivered_csum[4] == std::make_pair(kL4Only, 0xffffu));
  assert(delivered_csum[5] == std::make_pair(0u, 0u));
  age_rx_spares(); age_rx_spares(); assert(!live);
  const auto calls = input_calls; const auto tapped_before_drop = tapped.size();
  on_rx(b.data(), 13); gIf = 0; on_rx(a.data(), a.size()); flush_rx();
  assert(input_calls == calls && tapped.size() == tapped_before_drop && !gRxHead && !live);
  // Without log-wifi=1 no clock is read and no segment order is kept.
  gIf = 1; gRxProfile = false; const auto times = gRxTime; const auto clock = ticks; const auto orders = ordered;
  on_rx(a.data(), a.size()); flush_rx(); age_rx_spares(); age_rx_spares();
  assert(ticks == clock && ordered == orders && gRxTime.alloc == times.alloc && gRxTime.copy == times.copy && gRxTime.input == times.input && !live);
  puts("PASS: production RX batching (128), HW RX checksum offload, BPF input tap, 64-packet refill kept between batches and aged out when idle, pressure flush/retry, packet chains, "
       "alignment, classification from the copy, stage timing only on request and input-error ownership");
}
'''
(out / "test.cpp").write_text(prefix + production + tests)
outputs = []
for eth_mode in (1, 0):
    exe = out / f"test_eth{eth_mode}"
    subprocess.run(["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                    f"-DSHENG_WIFI_ETHERNET={eth_mode}",
                    "-fsanitize=address,undefined", str(out / "test.cpp"), "-o", str(exe)], check=True)
    result = subprocess.run([str(exe)], check=True, text=True, capture_output=True)
    print(f"[eth={eth_mode}] {result.stdout}", end="")
    outputs.append(f"[eth={eth_mode}] {result.stdout}")
(out / "report.json").write_text(json.dumps({
    "passed": True, "source_sha256": hashlib.sha256(source.encode()).hexdigest(),
    "mbuf_and_ifnet_substituted": True, "hardware_verified": False,
    "output": "".join(outputs),
}, indent=2) + "\n")
