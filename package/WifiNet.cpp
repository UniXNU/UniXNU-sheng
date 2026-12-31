// SPDX-License-Identifier: BSD-2-Clause-Patent
// The WiFi module's network side: the Ethernet interface the system routes through, the registry entries by which the wireless daemon and
// the network configuration find a wireless interface, and the Apple80211 requests (ioctls on that interface) the daemon uses to scan,
// join and read state. Nothing here talks to the radio: it calls the module's station interface (nw_abi.h) and turns what it answers into
// the structures the system's wireless framework reads.
//
// Layouts below are those the framework reads and writes; where a field's meaning is not known it is left zero. Every request is written
// to the log (type, direction, length) and a request that is not handled is refused, so which ones the framework needs shows in the log.
#ifndef SHENG_WIFI_TX_HOST_TEST
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOUserClient.h>
#include <libkern/OSAtomic.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSerialize.h>
#include <sys/kern_event.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_media.h>
#include <net/if_ether.h>
#include <net/kpi_interface.h>
extern "C" {
#include <net/bpf.h>
}
#include <net/if_types.h>
#include <netinet/in.h>
#include <sys/kpi_mbuf.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <sys/systm.h>
#include <stdarg.h>
#include "nw_abi.h"
#include "nw_control_endpoint.h"
#include "WifiScan.h"
#include "WifiScanResult.h"
#include "WifiScanPolicy.h"
#include "WifiLink.h"
#include "ShengPowerPolicy.h"
static_assert(SHENG_WIFI_SCAN_FREQUENCIES == NW_WIFI_SCAN_FREQUENCIES_MAX, "the frequencies a scan request carries");

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
// macOS: en0 is ShengEthernet (an IOEthernetController of the original IONetworkingFamily, ShengEthernet.cpp), which carries this
// module's frames; the family's IONetworkInterface, IONetworkStack and IO80211 classes exist there, so none is defined here, and no
// ifnet of its own is made. The interface's ifnet exists once the network configuration has named it.
#define SHENG_WIFI_ETHERNET 1
extern "C" bool sheng_ethernet_wifi_attach(int (*output)(mbuf_t), int (*request)(unsigned long, void *),
                                           int (*kernelRequest)(unsigned long, void *, void *, uint32_t));
extern "C" void sheng_ethernet_wifi_link(bool up);
extern "C" void sheng_ethernet_wifi_speed(uint64_t bps);
extern "C" ifnet_t sheng_ethernet_ifnet(void);
#else
#define SHENG_WIFI_ETHERNET 0
#endif
extern "C" void sheng_wifi_awdl_radio_power(int on) __attribute__((weak_import));
extern "C" void native_wifi_logf(int level, const char *fmt, ...);
extern "C" int sheng_wifi_file(const char *name, const uint8_t **data, size_t *size);
extern "C" void sheng_wifi_wake(void);   // WifiProbe.cpp: the WiFi thread sends the queued frame now

#define SIOCSA80211 0x802869c8UL   // _IOW('i', 200, struct apple80211req)
#define SIOCGA80211 0xc02869c9UL   // _IOWR('i', 201, struct apple80211req)

// (the header declares it without C linkage; the symbol is the C one)
extern "C" int sheng_kev_post(struct kev_msg *) __asm__("_kev_post_msg");
extern "C" int boot_kthread_report(const char *name, char *out, unsigned size);   // BootUiTraceProbe.c
extern "C" unsigned boot_cpu_kick(char *out, unsigned size);                      // BootUiTraceProbe.c

namespace {

struct apple80211req {
  char req_if_name[16];
  int32_t req_type;
  int32_t req_val;
  uint32_t req_len;
  uint32_t req_kernel;   // the layout's padding: nonzero when req_data is a kernel buffer (a user client's request); an ioctl clears it
  user_addr_t req_data;
};
static_assert(sizeof(apple80211req) == 40 && __builtin_offsetof(apple80211req, req_data) == 32, "request layout");

// request types
enum {
  kSsid = 1, kAuthType = 2, kCipherKey = 3, kChannel = 4, kPowerSave = 5, kTxPower = 7, kRate = 8, kBssid = 9, kScanReq = 10, kScanResult = 11,
  kCardCaps = 12, kState = 13, kPhyMode = 14, kOpMode = 15, kRssi = 16, kNoise = 17, kPower = 19, kAssociate = 20, kAssociateResult = 21,
  kDisassociate = 22, kSupportedChannels = 27, kLocale = 28, kDeauth = 29, kDriverVersion = 43, kHardwareVersion = 44, kCountryCode = 51,
  kRadioInfo = 54, kMcs = 57, kScanReqMultiple = 86, kScanCacheClear = 90, kCurrentNetwork = 103, kChannelsInfo = 207, kHwSupportedChannels = 254,
  kAbortScan = 382, kVirtualIfState = 503, kDeviceTypeInDhcpAllow = 552, kProtocolCleanupComplete = 560, kConnectionId = 563,
};
// The scan request's type field (offset 0x34): 3 asks for the results already held; the framework reads them at once, without waiting
// for the scan-done event.
enum { kScanTypeCached = 3 };
// events
enum { kEvPowerChanged = 1, kEvSsidChanged = 2, kEvBssidChanged = 3, kEvLinkChanged = 4, kEvAssocDone = 9, kEvScanDone = 10,
       kEvScanCacheUpdated = 15 };   // APPLE80211_M_SCAN_CACHE_UPDATED on 26C5035r
// results of an association, as the framework numbers them
enum { kAssocPending = 0, kAssocOk = 1, kAssocFailed = 2, kAssocTimeout = 9, kAssocBadKey = 21 };

// 26C5035r apple80211_join_status (548 bytes): ten 52-byte AP records, retVal/ieeeStatus/reason,
// result at 0x214, has_result at 0x218, and joined candidate MAC at 0x21c..0x221 (+2 B pad).
struct assoc_event27 {
  uint8_t attempts[10][52];
  uint32_t reserved[2], reason, result, has_result;
  uint8_t join_addr[6], join_pad[2];
};
static_assert(sizeof(assoc_event27) == 548 && __builtin_offsetof(assoc_event27, result) == 0x214 &&
              __builtin_offsetof(assoc_event27, has_result) == 0x218 &&
              __builtin_offsetof(assoc_event27, join_addr) == 0x21c, "26C5035r association event");

// 26C5035r APPLE80211_M_BSSID_CHANGED (28 bytes): CoreWiFi CWFXPCRequestProxy validates length == 28 and reads
// reason at offset 0x18 (2 = BSSID_CHANGE_REASON_LINK_DOWN, 3 = BSSID_CHANGE_REASON_LINK_UP_JOIN).
enum { kBssidChangeLinkDown = 2, kBssidChangeLinkUpJoin = 3 };
struct bssid_changed_event {
  uint32_t reserved[6];
  uint32_t reason;
};
static_assert(sizeof(bssid_changed_event) == 28 && __builtin_offsetof(bssid_changed_event, reason) == 0x18,
              "26C5035r bssid changed event");

using channel = sheng_wifi_channel;
struct channels_list { uint32_t version, count; channel list[401]; uint32_t unused; };           // 4824 bytes
using scan_result = sheng_wifi_scan_result;                                                       // 0x8e8 bytes (WifiScanResult.h)
struct assoc_parameters {
  uint32_t ssid_length; uint8_t ssid[32]; uint8_t bssid[6], unused[2];
  uint32_t key_version, key_length, key_cipher; uint16_t key_flags, key_index; uint8_t key[64];
};
struct assoc_request {                                                                            // legacy: 592 bytes
  uint32_t version; uint16_t mode, auth_lower, auth_upper, unused;
  assoc_parameters network; uint8_t rest[0x250 - 0x88];
};
// 24A446 IO80211 __performAssociation uses 32-bit authentication fields. The network
// prefix moves by four bytes; the trailing fields also grow. Both requests use version 1.
struct assoc_request27 {                                                                          // 656 bytes
  uint32_t version; uint16_t mode, unused; uint32_t auth_lower, auth_upper;
  assoc_parameters network; uint8_t rest[0x290 - 0x8c];
};
struct link_event { uint8_t down, unused0[3]; int32_t rssi; uint16_t snr, noise; uint8_t unused1[4]; uint8_t involuntary, unused2[3]; uint32_t reason, subreason; uint8_t unused3[4]; };
static_assert(sizeof(scan_result) == SHENG_WIFI_SCAN_RESULT_BYTES && __builtin_offsetof(scan_result, ssid_length) == 0x60 &&
              __builtin_offsetof(scan_result, age_ms) == 0x84 && __builtin_offsetof(scan_result, elements) == SHENG_WIFI_SCAN_ELEMENTS &&
              __builtin_offsetof(scan_result, timestamp) == SHENG_WIFI_SCAN_TIMESTAMP, "scan result layout");
static_assert(sizeof(assoc_parameters) == 0x7c && __builtin_offsetof(assoc_parameters, key) == 0x3c &&
              __builtin_offsetof(assoc_parameters, key_length) == 0x30 &&
              __builtin_offsetof(assoc_parameters, key_cipher) == 0x34, "association network prefix");
static_assert(sizeof(assoc_request) == 592 && __builtin_offsetof(assoc_request, network) == 0x0c, "legacy association layout");
static_assert(sizeof(assoc_request27) == 656 && __builtin_offsetof(assoc_request27, network) == 0x10, "24A446 association layout");
static_assert(sizeof(channels_list) == 4824, "channel list layout");
static_assert(sizeof(link_event) == 32, "link event layout");

ifnet_t gIf;
uint8_t gMac[6];
lck_grp_t *gGrp;
lck_mtx_t *gLock;
bool gPower = true;
bool gLinkSuppressed;   // hide the old station snapshot while an explicit disconnect drains
bool gKeepJoin;         // wifi-aj=2: the unattended test join owns the association; the wireless daemon's disconnects are not carried out
bool gKeyed;   // the last join used a passphrase
uint32_t gRxFrames, gRxErrors; int gRxLastError;
uint32_t gRxNoBuffer, gRxChains, gRxLongest;   // frames dropped for want of a buffer, frames that took a chain, the longest frame
mbuf_t gRxHead, gRxTail;
mbuf_t gRxSpare;         // spare packets of the batch being received (WiFi thread only)
mbuf_t gRxSpareParked;   // the same list between two batches: the next batch takes it back, the traffic thread frees it once receive is quiet
uint32_t gRxBulkAllocations, gRxAllocRetries;
uint32_t gRxPendingPackets, gRxPendingBytes, gRxBatches, gRxLargestBatch;
uint32_t gRxBatchSizes[7];   // batches of 1, 2-3, 4-7, 8-15, 16-31, 32-63 and 64 frames
uint32_t gTxRefused;         // frames the module's transmit queue did not take
// log-wifi=1: the time each stage of a received frame takes on the WiFi thread (mach time units) and the order of TCP segments.
bool gRxProfile;
bool gHwCsum = true;
struct { uint64_t alloc, copy, input; } gRxTime;
struct { unsigned count, kicks, cleared, longest; bool kicked; } gStall;   // input thread stalls (check_input)   // frames handed to the stack, refused ones and the last refusal
int gAssocResult = kAssocPending;
bool gAssocModern;
bool gJoinPending;
uint32_t gConnectionId, gLastCleanedConnectionId;
uint32_t gVirtualIfState[5];
volatile uint32_t gPowerSaveMode;   // Apple80211 kPowerSave setting (0 disabled, 1 802.11 PS, 2 vendor/max PS, ..., 7 max throughput)
// Platform sleep: the radio is powered off, but Apple80211 keeps seeing the
// station as it was so CoreWiFi does not see a WiFi-off transition and schedule
// a stale auto-join retry. The wake timer clears this and posts a real link-down.
volatile uint32_t gSleepStatusValid;
nw_wifi_status gSleepStatus;
uint32_t gSleepWakeSeq, gWakeFinishSeq;
bool gSleepRadioOff;
uint64_t gLastPsScanMs;
unsigned gScanCursor, gScanning;
// Mode 4 restarts the Wi-Fi stack asynchronously at wake. CoreWiFi sends
// power/scan requests as soon as the wake message arrives, before the driver
// has finished reloading; hold those until WifiProbe signals the loop ready.
volatile uint32_t gColdStarting;
bool gDeferredScanPending;
uint32_t gDeferredScanCount, gDeferredScanSsidLen;
uint32_t gDeferredScanMhz[SHENG_WIFI_SCAN_FREQUENCIES];
uint8_t gDeferredScanSsid[32];
bool gDeferredJoinPending, gDeferredJoinHasBssid;
uint32_t gDeferredJoinSsidLen, gDeferredJoinKeyLen, gDeferredJoinCipher, gDeferredJoinReqLen;
uint8_t gDeferredJoinSsid[32], gDeferredJoinBssid[6], gDeferredJoinKey[64];
// When the channels were last scanned on the air and since when the link is up (WifiScanPolicy.h), in ms of the clock that counts sleep.
sheng_wifi_air gAir;
uint64_t gLinkUpMs;
// The scan submitted to the module: recorded channels are only marked once it completes successfully as a wildcard sweep.
struct {
  uint32_t mhz[SHENG_WIFI_SCAN_FREQUENCIES];
  uint32_t count;
  bool wildcard, success;
  unsigned active;
} gScanPending;
uint64_t continuous_ms() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_continuous_time(), &ns); return ns / 1000000; }
bool gUserJoin;  // the wireless daemon joined, left or switched the radio itself: the unattended test join steps aside
uint32_t gLogged[256 / 32];

void log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void log(int level, const char *fmt, ...) {
  char line[160]; va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
  native_wifi_logf(level, "%s", line);
}

// ---- events to the framework: class IEEE 802.11 (6), subclass 1, data starting with the interface name ----
void post_event(uint32_t code, const void *payload, size_t length) {
  char name[16] = "en0";
  struct kev_msg msg; memset(&msg, 0, sizeof msg);
  msg.vendor_code = KEV_VENDOR_APPLE; msg.kev_class = 6; msg.kev_subclass = 1; msg.event_code = code;
  msg.dv[0].data_length = sizeof name; msg.dv[0].data_ptr = name;
  msg.dv[1].data_length = static_cast<uint32_t>(length); msg.dv[1].data_ptr = const_cast<void *>(payload);
  const int error = sheng_kev_post(&msg);
  if ((code != kEvScanDone && code != kEvScanCacheUpdated) || error) log(6, "wifi-net: event %u bytes %u -> %d", code, static_cast<unsigned>(length), error);
}
// link state for the network configuration: the interface's flags and the stack's own link events
void post_link(bool up) {
  gLinkUpMs = up ? continuous_ms() : 0;
#if SHENG_WIFI_ETHERNET
  sheng_ethernet_wifi_link(up);   // the family posts the link events and sets the interface's flags
#else
  if (!gIf) return;
  ifnet_set_flags(gIf, up ? IFF_RUNNING : 0, IFF_RUNNING);
  struct { struct net_event_data data; } payload; memset(&payload, 0, sizeof payload);
  payload.data.if_family = IFNET_FAMILY_ETHERNET; payload.data.if_unit = 0; snprintf(payload.data.if_name, sizeof payload.data.if_name, "en");
  struct kev_msg msg; memset(&msg, 0, sizeof msg);
  msg.vendor_code = KEV_VENDOR_APPLE; msg.kev_class = KEV_NETWORK_CLASS; msg.kev_subclass = KEV_DL_SUBCLASS; msg.event_code = up ? KEV_DL_LINK_ON : KEV_DL_LINK_OFF;
  msg.dv[0].data_length = sizeof payload; msg.dv[0].data_ptr = &payload;
  sheng_kev_post(&msg);
#endif
}

void post_link_down(bool involuntary, int reason) {
  post_link(false);
  memset(&gAir, 0, sizeof gAir);
  gLastPsScanMs = 0;
  __atomic_store_n(&gScanPending.active, 0u, __ATOMIC_RELEASE);
  gScanPending.success = false;
  link_event ev{}; ev.down = 1; ev.involuntary = involuntary; ev.reason = static_cast<uint32_t>(reason);
  post_event(kEvLinkChanged, &ev, sizeof ev);
  bssid_changed_event bev{}; bev.reason = kBssidChangeLinkDown;
  post_event(kEvSsidChanged, nullptr, 0); post_event(kEvBssidChanged, &bev, sizeof bev);
}
void post_association_result() {
  if (gAssocModern) {
    assoc_event27 event{}; event.result = gAssocResult; event.has_result = 1;
    nw_wifi_status current; nw_wifi_status_get(&current);
    memcpy(event.attempts[0], current.bssid, 6);
    memcpy(event.join_addr, current.bssid, 6);
    post_event(kEvAssocDone, &event, sizeof event);
  } else post_event(kEvAssocDone, nullptr, 0);
}
void disconnect_user() {
  // The unattended test join (wifi-aj=2) keeps its network: the wireless daemon, which did not make this association, asks to
  // leave it within seconds (run108: joined three times, "link lost: reason 3" four times, no address).
  if (gKeepJoin) { log(6, "wifi-net: a disconnect request is not carried out (wifi-aj=2)"); return; }
  const bool pending = __atomic_exchange_n(&gJoinPending, false, __ATOMIC_ACQ_REL);
  gUserJoin = true; gLinkSuppressed = true; gAssocResult = kAssocFailed;
  nw_wifi_disconnect();
  sheng_wifi_wake();
  // A requested disconnect suppresses the station's link_lost callback. Notify
  // both BSD and Apple80211 here, before asynchronous firmware teardown completes.
  log(6, "wifi-net: explicit link down");
  post_link_down(false, 0);
  if (pending) post_association_result();
}
int wait_teardown() {
  sheng_wifi_wake();
  // Ioctls run on the requesting process, independently of the station worker.
  // Do not replace its one-slot DISCONNECT request with CONNECT before teardown drains.
  for (unsigned waited = 0; waited < 2000; waited += 10) {
    nw_wifi_status current; nw_wifi_status_get(&current);
    if (current.state < NW_STA_AUTH && !nw_wifi_teardown_pending()) { gLinkSuppressed = false; return 0; }
    IOSleep(10);
  }
  log(4, "wifi-net: disconnect did not drain within 2000 ms");
  return ETIMEDOUT;
}
int drain_disconnect() {
  disconnect_user();
  return wait_teardown();
}
void visible_status(nw_wifi_status &st) {
  if (__atomic_load_n(&gSleepStatusValid, __ATOMIC_ACQUIRE) != 0u) {
    st = gSleepStatus;
    return;
  }
  nw_wifi_status_get(&st);
  if (gPower && gLinkSuppressed && st.state < NW_STA_AUTH && !nw_wifi_teardown_pending()) gLinkSuppressed = false;
  if (!gPower || gLinkSuppressed) {
    st.state = NW_STA_IDLE; st.ssid_len = 0; memset(st.ssid, 0, sizeof st.ssid);
    memset(st.bssid, 0, sizeof st.bssid); st.freq_mhz = 0; st.signal_dbm = 0;
  }
}

// ---- what the module tells us ----
void on_scan_done(int success) {
  const uint64_t now = continuous_ms();
  const bool active = __atomic_exchange_n(&gScanPending.active, 0u, __ATOMIC_ACQ_REL) != 0u;
  gScanPending.success = false;
  if (success && active) {
    if (gScanPending.wildcard) sheng_wifi_air_mark(&gAir, gScanPending.mhz, gScanPending.count, now);
    gScanPending.success = true;
  }
  __atomic_store_n(&gScanning, 0u, __ATOMIC_RELEASE); gScanCursor = 0; post_event(kEvScanDone, nullptr, 0);
}
void on_scan_cache_updated() {
  if (gPower && gScanPending.success) post_event(kEvScanCacheUpdated, nullptr, 0);
  gScanPending.success = false;
}
// A scan answered from the cache finishes after the time a short scan takes: answered at once, the daemon asks again straight away.
thread_call_t gCachedScan;
void cached_scan_done(thread_call_param_t, thread_call_param_t) {
  __atomic_store_n(&gScanning, 0u, __ATOMIC_RELEASE); gScanCursor = 0; post_event(kEvScanDone, nullptr, 0);
}
void on_connect_done(int result) {
  if (!gPower || gLinkSuppressed) {
    log(6, "wifi-net: ignore join completion after explicit disconnect: %d", result);
    return;
  }
  nw_wifi_status snapshot; nw_wifi_status_get(&snapshot);
  if (result == NW_RES_OK && snapshot.state != NW_STA_UP) {
    log(6, "wifi-net: ignore authorization without an active link"); return;
  }
  gAssocResult = result == NW_RES_OK ? kAssocOk : result == NW_RES_BAD_KEY ? kAssocBadKey : result == NW_RES_TIMEOUT ? kAssocTimeout : kAssocFailed;
  const bool pending = __atomic_exchange_n(&gJoinPending, false, __ATOMIC_ACQ_REL);
  log(6, "wifi-net: join finished: module result %d", result);
  if (result == NW_RES_OK && ++gConnectionId == 0) gConnectionId = 1;
  post_link(result == NW_RES_OK);
  if (pending) post_association_result();
  if (result == NW_RES_OK) {
    bssid_changed_event bev{}; bev.reason = kBssidChangeLinkUpJoin;
    post_event(kEvSsidChanged, nullptr, 0); post_event(kEvBssidChanged, &bev, sizeof bev);
    nw_wifi_status st; nw_wifi_status_get(&st);
    link_event ev; memset(&ev, 0, sizeof ev); ev.rssi = st.signal_dbm; ev.noise = static_cast<uint16_t>(-95); ev.snr = st.signal_dbm > -95 ? st.signal_dbm + 95 : 0;
    post_event(kEvLinkChanged, &ev, sizeof ev);
  }
}
void on_link_lost(int reason) {
  if (__atomic_load_n(&gSleepStatusValid, __ATOMIC_ACQUIRE) != 0u) {
    log(6, "wifi-net: link lost during sleep ignored: reason %d", reason);
    return;
  }
  log(6, "wifi-net: link lost: reason %d", reason);
  gAssocResult = kAssocFailed;
  post_link_down(true, reason);
}
void on_link_update(const nw_wifi_status *status) {
  if (!gPower || gLinkSuppressed || status->state != NW_STA_UP) return;
#if SHENG_WIFI_ETHERNET
  if (status->tx_rate_100kbps) sheng_ethernet_wifi_speed(static_cast<uint64_t>(status->tx_rate_100kbps) * 100000ULL);
#endif
  if (status->signal_dbm >= 0) return;
  link_event event{}; event.rssi = status->signal_dbm;
  event.noise = static_cast<uint16_t>(-95); event.snr = status->signal_dbm > -95 ? status->signal_dbm + 95 : 0;
  post_event(kEvLinkChanged, &event, sizeof event);
}
// What the address configuration exchanges, as it crosses the interface: DHCP messages (type, transaction, offered address) and ARP, the first
// ones of each direction, and per-kind counts for the traffic line.
struct Kinds { uint32_t arp, ip4, dhcp, ip6, other; } gKindsIn, gKindsOut;
void note_frame(const uint8_t *e, size_t n, bool out) {
  Kinds &k = out ? gKindsOut : gKindsIn; const unsigned type = n >= 14 ? (e[12] << 8 | e[13]) : 0; const char *dir = out ? "out" : "in";
  if (type == 0x0806) {
    k.arp++; static unsigned shown[2];
    if (n >= 42 && shown[out]++ < 12) log(6, "wifi-net: arp %s op %u %u.%u.%u.%u asks %u.%u.%u.%u", dir, e[21], e[28], e[29], e[30], e[31], e[38], e[39], e[40], e[41]);
    return; }
  if (type == 0x86dd) { k.ip6++; return; }
  if (type != 0x0800 || n < 34) { k.other++; return; }
  k.ip4++; const uint8_t *ip = e + 14; const unsigned ihl = (ip[0] & 15) * 4;
  if (ip[9] != 17 || n < 14 + ihl + 8) return;
  const uint8_t *udp = ip + ihl; const unsigned sp = udp[0] << 8 | udp[1], dp = udp[2] << 8 | udp[3];
  if (!((sp == 67 || sp == 68) && (dp == 67 || dp == 68))) return;
  k.dhcp++; const uint8_t *b = udp + 8; const size_t bl = n - (b - e); unsigned msg = 0;
  for (size_t o = 240; bl >= 240 && o + 2 <= bl && b[o] != 255; o += b[o] ? 2 + b[o + 1] : 1) if (b[o] == 53 && o + 2 < bl) { msg = b[o + 2]; break; }
  static unsigned shown[2]; if (shown[out]++ < 24 && bl >= 240)
    log(6, "wifi-net: dhcp %s type %u xid %02x%02x%02x%02x flags %02x%02x to %02x:%02x:%02x:%02x:%02x:%02x yiaddr %u.%u.%u.%u", dir, msg, b[4], b[5], b[6], b[7], b[10], b[11],
        e[0], e[1], e[2], e[3], e[4], e[5], b[16], b[17], b[18], b[19]);
  // An offer or acknowledgement: the network settings the server hands out (mask, router, name servers, lease), to tell a server that
  // gives no IPv4 name server from a client that drops one.
  if (out || (msg != 2 && msg != 5)) return;
  char opts[124]; int at = 0;   // fits the 160-byte log line
  for (size_t o = 240; o + 2 <= bl && b[o] != 255 && at >= 0 && at < static_cast<int>(sizeof opts) - 24; o += b[o] ? 2 + b[o + 1] : 1) {
    if (!b[o]) continue;
    const unsigned code = b[o], len = b[o + 1]; const uint8_t *v = b + o + 2;
    if (o + 2 + len > bl) break;
    if ((code == 1 || code == 3 || code == 6 || code == 54) && len >= 4)
      for (unsigned i = 0; i + 4 <= len && at < static_cast<int>(sizeof opts) - 24; i += 4)
        at += snprintf(opts + at, sizeof opts - at, " %u=%u.%u.%u.%u", code, v[i], v[i + 1], v[i + 2], v[i + 3]);
    else if (code == 51 && len == 4) at += snprintf(opts + at, sizeof opts - at, " 51=%u", v[0] << 24 | v[1] << 16 | v[2] << 8 | v[3]);
    else at += snprintf(opts + at, sizeof opts - at, " %u", code);
  }
  log(6, "wifi-net: dhcp %s type %u options%s", dir, msg, opts);
}
// Receive measurements (log-wifi=1; nothing is read or counted without it).
inline uint64_t rx_now() { return gRxProfile ? mach_absolute_time() : 0; }
// Whether TCP segments reach the stack in sequence order, and how old a gap in the sequence is when its first byte arrives. A frame the
// radio delivered late (a retry inside the block acknowledgement window) follows within milliseconds; a segment lost before the radio,
// or dropped on this board, comes back with the sender's retransmission a round trip later. Flows are told apart by a hash of the
// source address and the ports; the eight most recent are followed, and of each only its oldest open gap.
struct TcpFlow { uint32_t key, next, gap, stamp; uint64_t opened; };
struct { uint32_t inOrder, ahead, late, clock, closed[5]; TcpFlow flow[8]; } gTcp;
void note_order(const uint8_t *e, size_t n) {
  if (n < 14 + 20 + 20) return;
  const unsigned type = e[12] << 8 | e[13]; const uint8_t *ip = e + 14, *tcp; uint32_t key; unsigned payload;
  if (type == 0x0800) {
    const unsigned ihl = (ip[0] & 15) * 4, total = ip[2] << 8 | ip[3];
    if (ip[0] >> 4 != 4 || ihl < 20 || ip[9] != 6 || (ip[6] & 0x3f) || ip[7] || n < 14 + ihl + 20) return;   // TCP, not a fragment
    tcp = ip + ihl; const unsigned header = ihl + (tcp[12] >> 4) * 4;
    if (total < header) return;
    payload = total - header; memcpy(&key, ip + 12, 4);
  } else if (type == 0x86dd) {
    const unsigned length = ip[4] << 8 | ip[5];
    if (ip[0] >> 4 != 6 || ip[6] != 6 || n < 14 + 40 + 20) return;   // TCP right after the fixed header
    tcp = ip + 40; const unsigned header = (tcp[12] >> 4) * 4;
    if (length < header) return;
    payload = length - header; memcpy(&key, ip + 20, 4);
  } else return;
  if (!payload) return;
  uint32_t ports; memcpy(&ports, tcp, 4); key = (key ^ ports) * 2654435761u; if (!key) key = 1;
  const uint32_t seq = static_cast<uint32_t>(tcp[4]) << 24 | tcp[5] << 16 | tcp[6] << 8 | tcp[7], end = seq + payload;
  TcpFlow *flow = nullptr, *oldest = &gTcp.flow[0];
  for (TcpFlow &f : gTcp.flow) {
    if (f.key == key) { flow = &f; break; }
    if (static_cast<int32_t>(f.stamp - oldest->stamp) < 0) oldest = &f;
  }
  const uint32_t stamp = ++gTcp.clock;
  if (!flow) { *oldest = TcpFlow{key, end, 0, stamp, 0}; return; }
  flow->stamp = stamp;
  const int32_t ahead = static_cast<int32_t>(seq - flow->next);
  if (ahead == 0) { gTcp.inOrder++; flow->next = end; return; }
  if (ahead > 0) {   // sequence space was skipped: a gap opens
    gTcp.ahead++;
    if (!flow->opened) { flow->opened = mach_absolute_time(); flow->gap = flow->next; }
    flow->next = end; return;
  }
  gTcp.late++;       // below the highest byte seen: a late or repeated segment
  if (flow->opened && static_cast<int32_t>(seq - flow->gap) <= 0 && static_cast<int32_t>(end - flow->gap) > 0) {
    uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time() - flow->opened, &ns);
    gTcp.closed[ns < 2000000 ? 0 : ns < 10000000 ? 1 : ns < 50000000 ? 2 : ns < 150000000 ? 3 : 4]++;
    flow->opened = 0;
  }
  if (static_cast<int32_t>(end - flow->next) > 0) flow->next = end;
}
void free_rx_list(mbuf_t list) {
  while (list) {
    mbuf_t packet = list; list = mbuf_nextpkt(packet);
    mbuf_setnextpkt(packet, nullptr); mbuf_freem(packet);
  }
}
// The traffic thread, once a second: spare packets that no batch took back during that second go back to the system.
void age_rx_spares() {
  static uint32_t seen;
  const uint32_t batches = gRxBatches;
  if (batches == seen) free_rx_list(__atomic_exchange_n(&gRxSpareParked, static_cast<mbuf_t>(nullptr), __ATOMIC_ACQ_REL));
  seen = batches;
}
void flush_rx() {
  if (gRxHead) {
    mbuf_t packets = gRxHead; const uint32_t count = gRxPendingPackets, bytes = gRxPendingBytes;
    gRxHead = gRxTail = nullptr; gRxPendingPackets = gRxPendingBytes = 0;
    struct ifnet_stat_increment_param inc{}; inc.packets_in = count; inc.bytes_in = bytes;
    const uint64_t began = rx_now();
#if defined(SHENG_WIFI_ETHERNET) && SHENG_WIFI_ETHERNET
    const errno_t error = ifnet_input(gIf, packets, nullptr);
    (void)inc;
#else
    const errno_t error = ifnet_input(gIf, packets, &inc);
#endif
    gRxTime.input += rx_now() - began;
    gRxBatches++; if (count > gRxLargestBatch) gRxLargestBatch = count;
    gRxBatchSizes[count >= 64 ? 6 : count >= 32 ? 5 : count >= 16 ? 4 : count >= 8 ? 3 : count >= 4 ? 2 : count >= 2 ? 1 : 0]++;
    if (error) { gRxErrors += count; gRxLastError = error; }
    else {
#if defined(SHENG_WIFI_ETHERNET) && SHENG_WIFI_ETHERNET
      // IOEthernetInterface attaches a host-only Skywalk compat nexus (IFCAP_SKYWALK set without nx_netif_compat_receive), so
      // dlil_input_sync skips dlil_input_stats_sync and leaves ifi_ipackets at 0 unless incremented here like if_output.
      ifnet_stat_increment_in(gIf, count, bytes, 0);
#endif
      gRxFrames += count;
    }
  }
  // The spare packets of a refill (at most 15) wait for the next batch instead of being freed and allocated again around every
  // batch of a few frames. They are parked where the traffic thread finds them: it frees them when a second passes without a batch.
  if (gRxSpare) {
    free_rx_list(__atomic_exchange_n(&gRxSpareParked, gRxSpare, __ATOMIC_ACQ_REL));
    gRxSpare = nullptr;
  }
}
mbuf_t allocate_rx(size_t length) {
  if (length <= 2048) {
    if (!gRxSpare) gRxSpare = __atomic_exchange_n(&gRxSpareParked, static_cast<mbuf_t>(nullptr), __ATOMIC_ACQ_REL);
    if (!gRxSpare) {
      unsigned chunks = 1;
      if (!mbuf_allocpacket_list(64, MBUF_DONTWAIT, 2048, &chunks, &gRxSpare)) gRxBulkAllocations++;
    }
    if (gRxSpare) {
      mbuf_t packet = gRxSpare; gRxSpare = mbuf_nextpkt(packet);
      mbuf_setnextpkt(packet, nullptr); return packet;
    }
  }
  mbuf_t packet = nullptr;
  if (mbuf_allocpacket(MBUF_DONTWAIT, length, nullptr, &packet)) return nullptr;
  return packet;
}
void note_packet(void *context, size_t length, nw_packet_reader reader, bool out) {
  uint8_t header[64]; const size_t peek = length < sizeof(header) ? length : sizeof(header);
  if (reader(context, 0, header, peek)) return;
  bool dhcp = false;
  if (peek >= 42 && header[12] == 8 && header[13] == 0 && header[23] == 17) {
    const unsigned offset = 14 + (header[14] & 15) * 4;
    if (offset + 4 <= peek) {
      const unsigned source = header[offset] << 8 | header[offset + 1], destination = header[offset + 2] << 8 | header[offset + 3];
      dhcp = (source == 67 || source == 68) && (destination == 67 || destination == 68);
    }
  }
  if (dhcp && length <= 2000) {
    uint8_t frame[2000]; if (!reader(context, 0, frame, length)) note_frame(frame, length, out);
  } else note_frame(header, peek, out);
}
void apply_rx_csum(mbuf_t m, const uint8_t *frame, size_t held, size_t length, uint32_t csum_flags) {
  if (!gHwCsum || !(csum_flags & NW_CSUM_RX_VALID) || held < 34) return;
  const unsigned ethType = static_cast<unsigned>(frame[12]) << 8 | frame[13];
  if (ethType == 0x0800u) {
    const uint8_t *ip = frame + 14;
    const unsigned ihl = static_cast<unsigned>(ip[0] & 0x0fu) * 4u;
    const unsigned total = static_cast<unsigned>(ip[2]) << 8 | ip[3];
    const unsigned frag = (static_cast<unsigned>(ip[6]) << 8 | ip[7]) & 0x3fffu;
    if ((ip[0] >> 4) != 4u || ihl != 20u || frag != 0u || total < 20u || 14u + total > length) return;
    const uint8_t proto = ip[9];
    if (proto == 6u && total >= 40u) {
      mbuf_set_csum_performed(m, MBUF_CSUM_DID_IP | MBUF_CSUM_IP_GOOD | MBUF_CSUM_DID_DATA | MBUF_CSUM_PSEUDO_HDR, 0xffffu);
    } else if (proto == 17u && total >= 28u && held >= 42u && (frame[40] | frame[41]) != 0u) {
      mbuf_set_csum_performed(m, MBUF_CSUM_DID_IP | MBUF_CSUM_IP_GOOD | MBUF_CSUM_DID_DATA | MBUF_CSUM_PSEUDO_HDR, 0xffffu);
    } else {
      mbuf_set_csum_performed(m, MBUF_CSUM_DID_IP | MBUF_CSUM_IP_GOOD, 0u);
    }
  } else if (ethType == 0x86ddu && held >= 62u) {
    const uint8_t *ip6 = frame + 14;
    const unsigned plen = static_cast<unsigned>(ip6[4]) << 8 | ip6[5];
    const uint8_t nh = ip6[6];
    if ((ip6[0] >> 4) != 6u || 14u + 40u + plen > length) return;
    if (nh == 6u && plen >= 20u) {
      mbuf_set_csum_performed(m, MBUF_CSUM_DID_DATA | MBUF_CSUM_PSEUDO_HDR, 0xffffu);
    } else if (nh == 17u && plen >= 8u && (frame[60] | frame[61]) != 0u) {
      mbuf_set_csum_performed(m, MBUF_CSUM_DID_DATA | MBUF_CSUM_PSEUDO_HDR, 0xffffu);
    }
  }
}
void on_rx_packet_ex(void *context, size_t length, nw_packet_reader reader, uint32_t csum_flags) {
#if SHENG_WIFI_ETHERNET
  if (!gIf) gIf = sheng_ethernet_ifnet();
#endif
  if (!gIf || length < 14) return;
  // Two bytes ahead of the Ethernet header put the IP header on a 4-byte boundary. The packet may come back as a chain (a frame larger
  // than one cluster, or no large cluster free): each buffer gets only what fits in it. Setting the whole length on the first one (as
  // before) let the stack read past that buffer's end (i469: a data abort in m_copydata reading across a page).
  enum : size_t { Align = 2 };
  const uint64_t began = rx_now();
  mbuf_t m = allocate_rx(length + Align);
  if (!m && gRxHead) {
    // Hand already received packets to the input thread before retrying once.
    flush_rx(); gRxAllocRetries++; m = allocate_rx(length + Align);
  }
  if (!m) { gRxNoBuffer++; return; }
  const uint64_t allocated = rx_now();
  if (length > gRxLongest) gRxLongest = static_cast<uint32_t>(length);
  if (mbuf_next(m)) gRxChains++;
  size_t done = 0; bool first = true;
  for (mbuf_t n = m; n; n = mbuf_next(n)) {
    size_t room = mbuf_maxlen(n) - mbuf_leadingspace(n);
    if (first) { if (room < Align + 14) break; mbuf_setdata(n, static_cast<uint8_t *>(mbuf_datastart(n)) + mbuf_leadingspace(n) + Align, 0); room -= Align; }
    const size_t take = length - done < room ? length - done : room;
    if (reader(context, done, mbuf_data(n), take)) { done = 0; break; }
    mbuf_setlen(n, take); done += take; first = false;
  }
  if (done != length) { gRxNoBuffer++; mbuf_freem(m); return; }
  gRxTime.alloc += allocated - began; gRxTime.copy += rx_now() - allocated;
  // Classify and inspect headers from the cached mbuf copy. The first buffer holds the whole frame unless it took a chain.
  const uint8_t *frame = static_cast<const uint8_t *>(mbuf_data(m)); const size_t held = mbuf_len(m);
  note_frame(frame, held, false);
  if (gRxProfile) note_order(frame, held);
  mbuf_pkthdr_setlen(m, length); mbuf_pkthdr_setrcvif(m, gIf);
  apply_rx_csum(m, frame, held, length, csum_flags);
  // Deliver inbound Ethernet frames to /dev/bpf before stripping the 14-byte header: ifnet_input() does not call
  // bpf_tap_in(), and macOS IPConfiguration's arp_client_detect() reads router ARP replies through /dev/bpf (without
  // this tap, RouterARPTimedOut stalls IPv4 publish and status-bar Wi-Fi sync for 60 s). Lock-free early return when idle.
  bpf_tap_in(gIf, DLT_EN10MB, m, nullptr, 0);
  mbuf_pkthdr_setheader(m, mbuf_data(m)); mbuf_adj(m, 14);   // the stack wants the Ethernet header apart from the payload
  mbuf_setnextpkt(m, nullptr);
  if (gRxTail) mbuf_setnextpkt(gRxTail, m); else gRxHead = m;
  gRxTail = m; gRxPendingPackets++; gRxPendingBytes += static_cast<uint32_t>(length);
  if (gRxPendingPackets >= 128) flush_rx();
}
void on_rx_packet(void *context, size_t length, nw_packet_reader reader) { on_rx_packet_ex(context, length, reader, 0u); }
int flat_read(void *context, size_t offset, void *destination, size_t length) { memcpy(destination, static_cast<uint8_t *>(context) + offset, length); return 0; }
void on_rx(const uint8_t *eth, size_t length) { on_rx_packet_ex(const_cast<uint8_t *>(eth), length, flat_read, 0u); }
const struct nw_wifi_events gEvents = { on_scan_done, on_connect_done, on_link_lost, on_rx, flush_rx, on_rx_packet, on_link_update, on_rx_packet_ex,
                                        on_scan_cache_updated };

// ---- the interface ----
#endif
int mbuf_read(void *context, size_t offset, void *destination, size_t length) { return mbuf_copydata(static_cast<mbuf_t>(context), offset, length, destination); }
void mbuf_release(void *context) { mbuf_freem(static_cast<mbuf_t>(context)); }
// nw_wifi_tx_packet() returns Linux negative errnos (-ENOMEM=-12, -EINVAL=-22, -ENOBUFS=-105);
// map explicitly to Darwin errno_t so XNU never sees Linux ABI numbers (and -INT_MIN cannot overflow).
errno_t wifi_tx_errno(int result) {
  switch (result) {
    case -12: return ENOMEM;
    case -22: return EINVAL;
    case -105: return ENOBUFS;
    default: return ENOBUFS;
  }
}
errno_t if_output(ifnet_t ifp, mbuf_t m) {
  size_t length = mbuf_pkthdr_len(m);
  errno_t error = EINVAL;
  if (length >= 14 && length <= 2000) {
    // The frame's kind, read in place when its first buffer holds all of it (an acknowledgement does).
    if (mbuf_len(m) >= length) note_frame(static_cast<const uint8_t *>(mbuf_data(m)), length, true);
    else note_packet(m, length, mbuf_read, true);
#if !(defined(SHENG_WIFI_ETHERNET) && SHENG_WIFI_ETHERNET)
    // On macOS (SHENG_WIFI_ETHERNET), IONetworkInterface::dequeueOutputPackets already invokes feedPacketOutputTap
    // before ShengEthernet::outputPacket(); tap outbound frames here only on raw ifnet builds (iPadOS) before handing
    // ownership of m to nw_wifi_tx_packet().
    if (ifp) bpf_tap_out(ifp, DLT_EN10MB, m, nullptr, 0);
#endif
    uint32_t csumFlags = 0;
    if (gHwCsum) {
      mbuf_csum_request_flags_t req = 0;
      uint32_t val = 0;
      mbuf_get_csum_requested(m, &req, &val);
      if (req & MBUF_CSUM_REQ_TCP) csumFlags |= NW_CSUM_TX_TCP4;
      if (req & MBUF_CSUM_REQ_UDP) csumFlags |= NW_CSUM_TX_UDP4;
      if (req & MBUF_CSUM_REQ_TCPIPV6) csumFlags |= NW_CSUM_TX_TCP6;
      if (req & MBUF_CSUM_REQ_UDPIPV6) csumFlags |= NW_CSUM_TX_UDP6;
    }
    // A refused frame is counted (the traffic line shows the count); the first ones are also written out.
    int wakeNeeded = 0;
    int result = nw_wifi_tx_packet_ex(m, length, mbuf_read, mbuf_release, csumFlags, &wakeNeeded);
    if (result) {
      if (gTxRefused++ < 8) log(6, "wifi-net: a frame was dropped (queue full)");
      error = wifi_tx_errno(result);
    } else {
      if (ifp) ifnet_stat_increment_out(ifp, 1, static_cast<uint32_t>(length), 0);
      if (wakeNeeded) sheng_wifi_wake();
      return 0;
    }
  }
  mbuf_freem(m);
  if (ifp) ifnet_stat_increment_out(ifp, 0, 0, 1);
  return error;
}
#ifndef SHENG_WIFI_TX_HOST_TEST
void if_event_stub(ifnet_t, const struct kev_msg *) {}
#if SHENG_WIFI_ETHERNET
int ethernet_output(mbuf_t m) { return if_output(gIf, m); }
#endif

// ---- Apple80211 ----
void fill_channel(channel &c, uint32_t mhz, uint8_t bw_code = NW_BW_UNKNOWN) {
  c.version = 1;
  c.channel = sheng_wifi_channel_number(mhz);
  c.flags = sheng_wifi_channel_flags(mhz, bw_code);
}
// The time the network was heard goes out with the record: now on the clock that counts sleep, less the age (WifiScanResult.h).
void fill_result(scan_result &r, const nw_bss_info &b, uint32_t requestBytes) {
  memset(&r, 0, sizeof r); r.version = 1; fill_channel(r.ch, b.freq_mhz); r.noise_known = 1; r.noise = -95; r.rssi = b.signal_dbm; r.snr = b.signal_dbm + 95;
  r.beacon_interval = b.beacon_int; r.capability = b.caps; memcpy(r.bssid, b.bssid, 6); r.ssid_length = b.ssid_len; memcpy(r.ssid, b.ssid, 32);
  uint64_t now = 0; absolutetime_to_nanoseconds(mach_continuous_time(), &now);
  sheng_wifi_scan_result_stamp(&r, b.ie, b.ie_len, b.age_ms, now, requestBytes);
  r.rate_count = 0;
}
int copy_out(const apple80211req &rq, const void *src, size_t size) {
  if (rq.req_len == 0 || !rq.req_data) return EINVAL;
  const size_t n = rq.req_len < size ? rq.req_len : size;
  if (rq.req_kernel) { memcpy(reinterpret_cast<void *>(rq.req_data), src, n); return 0; }
  return copyout(src, rq.req_data, n);
}
// A get that gives no buffer takes a single value in req_val; one with a buffer gets {version, value}.
int answer_value(apple80211req &rq, uint32_t value) {
  if (rq.req_len == 0 || !rq.req_data) { rq.req_val = static_cast<int32_t>(value); return 0; }
  const uint32_t w[2] = { 1, value }; return copy_out(rq, w, sizeof w);
}
// The raw bytes, their length in req_len.
int answer_bytes(apple80211req &rq, const void *src, uint32_t size) {
  if (!rq.req_data) return EINVAL;
  const uint32_t n = rq.req_len < size ? rq.req_len : size; rq.req_len = size;
  // A request the kernel made (the user client's) carries a kernel buffer: copyout refuses it with EFAULT.
  if (rq.req_kernel) { memcpy(reinterpret_cast<void *>(rq.req_data), src, n); return 0; }
  return copyout(src, rq.req_data, n);
}
int copy_in(const apple80211req &rq, void *dst, size_t size) {
  if (!rq.req_data) return EINVAL;
  memset(dst, 0, size);
  const size_t n = rq.req_len < size ? rq.req_len : size;
  if (rq.req_kernel) { memcpy(dst, reinterpret_cast<const void *>(rq.req_data), n); return 0; }
  return copyin(rq.req_data, dst, n);
}
int copy_association(const apple80211req &rq, assoc_parameters &out) {
  // Select only an observed wire layout, never infer it from credential contents.
  if (rq.req_len != sizeof(assoc_request) && rq.req_len != sizeof(assoc_request27)) {
    log(4, "wifi-net: unsupported association layout: %u bytes", rq.req_len);
    return EINVAL;
  }
  union { assoc_request legacy; assoc_request27 current; } wire;
  int error = copy_in(rq, &wire, sizeof wire);
  if (!error) {
    if (rq.req_len == sizeof(assoc_request27)) {
      if (wire.current.version != 1) error = EINVAL;
      else { out = wire.current.network; log(6, "wifi-net: join auth lower %x upper %x", wire.current.auth_lower, wire.current.auth_upper); }
    } else {
      if (wire.legacy.version != 1) error = EINVAL;
      else { out = wire.legacy.network; log(6, "wifi-net: join auth lower %x upper %x", wire.legacy.auth_lower, wire.legacy.auth_upper); }
    }
  }
  memset(&wire, 0, sizeof wire);
  return error;
}
unsigned gResultsShown;
// The regulatory country as the access points announce it (802.11d: the Country element, id 7, of the strongest network that has one),
// falling back to the firmware/wiphy regulatory alpha2 when set, else "XX".
void country(char cc[3]) {
  cc[0] = 'X'; cc[1] = 'X'; cc[2] = 0; int best = -200; nw_bss_info b;
  for (int i = 0, n = nw_wifi_bss_count(); i < n; ++i) {
    if (nw_wifi_bss_get(i, &b) || b.signal_dbm <= best) continue;
    for (unsigned o = 0; o + 2 <= b.ie_len && o + 2 + b.ie[o + 1] <= b.ie_len; o += 2 + b.ie[o + 1])
      if (b.ie[o] == 7 && b.ie[o + 1] >= 2 && b.ie[o + 2] >= 'A' && b.ie[o + 2] <= 'Z' && b.ie[o + 3] >= 'A' && b.ie[o + 3] <= 'Z') {
        cc[0] = static_cast<char>(b.ie[o + 2]); cc[1] = static_cast<char>(b.ie[o + 3]); best = b.signal_dbm; break; }
  }
  if (best == -200) {
    char fw[3] = { 'X', 'X', 0 };
    nw_wifi_country_get(fw);
    if (fw[0] >= 'A' && fw[0] <= 'Z' && fw[1] >= 'A' && fw[1] <= 'Z') { cc[0] = fw[0]; cc[1] = fw[1]; }
  }
}
uint32_t effective_power_save() {
  const uint32_t req = __atomic_load_n(&gPowerSaveMode, __ATOMIC_ACQUIRE);
  if (req != 0u) return req;
  return sheng_power_read_mode() == SHENG_PM_LOW_POWER ? 1u : 0u;
}

int map_state(unsigned s) { switch (s) { case NW_STA_SCANNING: return 1; case NW_STA_AUTH: return 2; case NW_STA_ASSOC: case NW_STA_KEYS: return 3; case NW_STA_UP: return 4; default: return 0; } }

int apple80211(bool set, apple80211req &rq) {
  nw_wifi_status st; visible_status(st);
  const int type = rq.req_type;
  // (not on the stack: the largest answer is 4824 bytes)
  union Out { uint8_t raw[5120]; channels_list chans; scan_result res; };
  Out *outp = static_cast<Out *>(IOMallocData(sizeof(Out)));
  if (!outp) return ENOMEM;
  memset(outp, 0, sizeof(Out));
  struct Free { Out *p; ~Free() { IOFreeData(p, sizeof(Out)); } } freeOut{outp};
  Out &out = *outp;
  uint32_t *w = reinterpret_cast<uint32_t *>(out.raw);
  if (set) {
    switch (type) {
    case kPower: { uint32_t in[6]; if (copy_in(rq, in, sizeof in)) return EFAULT; const bool next = in[2] != 0; gUserJoin = true; if (__atomic_load_n(&gColdStarting, __ATOMIC_ACQUIRE)) { gPower = next; log(6, "wifi-net: power set %u (cold stack starting)", in[2]); post_event(kEvPowerChanged, nullptr, 0); return 0; } nw_wifi_status raw; nw_wifi_status_get(&raw); if (next == gPower && (!next || raw.state != NW_STA_OFF)) { log(6, "wifi-net: power set %u (unchanged, state %u)", in[2], raw.state); post_event(kEvPowerChanged, nullptr, 0); return 0; } gPower = next; log(6, "wifi-net: power set %u", in[2]); if (!gPower) disconnect_user(); nw_wifi_power(gPower); if (sheng_wifi_awdl_radio_power) sheng_wifi_awdl_radio_power(gPower ? 1 : 0); sheng_wifi_wake(); post_event(kEvPowerChanged, nullptr, 0); return 0; }
    case kScanReq: case kScanReqMultiple: {
      if (!gPower) return ENETDOWN;
      if (gLinkSuppressed) {
        nw_wifi_status current; nw_wifi_status_get(&current);
        if (current.state >= NW_STA_AUTH || nw_wifi_teardown_pending()) return EBUSY; // preserve pending teardown
        gLinkSuppressed = false;
      }
      // The channels asked for go with it (WifiScan.h sheng_wifi_scan_frequencies): every band took longer than the scan is waited for.
      uint32_t ssidLength = 0, scanType = 0, frequencies = 0, mhz[SHENG_WIFI_SCAN_FREQUENCIES]; const uint8_t *ssid = nullptr;
      if (type == kScanReq) {
        const uint32_t copied = SHENG_WIFI_SCAN_ONE_CHANNELS + SHENG_WIFI_SCAN_CHANNELS_READ * SHENG_WIFI_SCAN_CHANNEL_ENTRY;
        if (copy_in(rq, out.raw, copied)) return EFAULT;
        memcpy(&ssidLength, out.raw + 16, 4); ssid = out.raw + 20; memcpy(&scanType, out.raw + 0x34, 4);
        frequencies = sheng_wifi_scan_frequencies(out.raw, rq.req_len < copied ? rq.req_len : copied, SHENG_WIFI_SCAN_ONE_CHANNEL_COUNT,
                                                  SHENG_WIFI_SCAN_ONE_CHANNELS, mhz);
      } else {
        // Names the networks (WifiScan.h): what airportd sends for a saved network it counts as hidden. The names stay in out.raw,
        // behind the channels read.
        const uint32_t copied = SHENG_WIFI_SCAN_MULTIPLE_CHANNELS + SHENG_WIFI_SCAN_CHANNELS_READ * SHENG_WIFI_SCAN_CHANNEL_ENTRY;
        static_assert(0x900 >= SHENG_WIFI_SCAN_MULTIPLE_CHANNELS + SHENG_WIFI_SCAN_CHANNELS_READ * SHENG_WIFI_SCAN_CHANNEL_ENTRY &&
                      0x900 + sizeof(sheng_wifi_scan_multiple) <= sizeof(Out), "parsed names fit behind the request");
        if (copy_in(rq, out.raw, copied)) return EFAULT;
        sheng_wifi_scan_multiple *names = reinterpret_cast<sheng_wifi_scan_multiple *>(out.raw + 0x900);
        const uint32_t held = rq.req_len < copied ? rq.req_len : copied;
        const int bad = sheng_wifi_scan_multiple_parse(out.raw, held, names);
        if (!bad) frequencies = sheng_wifi_scan_frequencies(out.raw, held, SHENG_WIFI_SCAN_MULTIPLE_CHANNEL_COUNT, SHENG_WIFI_SCAN_MULTIPLE_CHANNELS, mhz);
        if (bad) return EINVAL;
        scanType = names->scan_type; sheng_wifi_scan_multiple_target(names, &ssid, &ssidLength);
      }
      { static unsigned said; if (said++ < 16) log(6, "wifi-net: scan request: scan type %u, ssid length %u, %d networks held", scanType, ssidLength, nw_wifi_bss_count()); }
      if (__atomic_load_n(&gColdStarting, __ATOMIC_ACQUIRE)) {
        if (!__atomic_load_n(&gDeferredScanPending, __ATOMIC_ACQUIRE) || frequencies == 0 || frequencies > gDeferredScanCount) {
          gDeferredScanCount = frequencies;
          if (frequencies) memcpy(gDeferredScanMhz, mhz, frequencies * sizeof(uint32_t));
          gDeferredScanSsidLen = ssid && ssidLength && ssidLength <= 32 ? ssidLength : 0;
          if (gDeferredScanSsidLen) memcpy(gDeferredScanSsid, ssid, gDeferredScanSsidLen);
        }
        __atomic_store_n(&gDeferredScanPending, true, __ATOMIC_RELEASE);
        __atomic_store_n(&gScanning, 1u, __ATOMIC_RELEASE); gScanCursor = 0; gResultsShown = 0;
        __atomic_store_n(&gScanPending.active, 1u, __ATOMIC_RELEASE); gScanPending.success = false;
        log(6, "wifi-net: scan deferred until cold stack ready");
        return 0;
      }
      // The held results are asked for: the list is read from its start and no scan runs (none held yet: a scan, as for the other types).
      if (scanType == kScanTypeCached && nw_wifi_bss_count() > 0) { gScanCursor = 0; gResultsShown = 24; return 0; }
      // A join under way or a new link keeps the channel: off it the access point's handshake frames and the DHCP answers are missed. On
      // a settled link the scan goes on the air unless its channels were just there (WifiScanPolicy.h). Otherwise the daemon gets the
      // held results.
      const uint64_t now = continuous_ms();
      if (st.state != NW_STA_UP) gLinkUpMs = 0; else if (!gLinkUpMs) gLinkUpMs = now;
      const sheng_wifi_link link = st.state == NW_STA_UP ? ShengWifiLinkUp : st.state >= NW_STA_AUTH ? ShengWifiLinkJoining : ShengWifiLinkNone;
      const uint32_t psMode = effective_power_save();
      const bool psThrottle = link == ShengWifiLinkUp && nw_wifi_bss_count() > 0 &&
                              (psMode == 1u || psMode == 2u || sheng_power_read_mode() == SHENG_PM_LOW_POWER) &&
                              gLastPsScanMs != 0u && now >= gLastPsScanMs && (now - gLastPsScanMs) < 60000u;
      if (psThrottle || !sheng_wifi_scan_on_air(&gAir, link, now - gLinkUpMs, nw_wifi_bss_count() > 0, mhz, frequencies, now)) {
        if (!gCachedScan) gCachedScan = thread_call_allocate(cached_scan_done, nullptr);
        static unsigned answered; if (++answered <= 8 || answered % 64 == 0) log(6, "wifi-net: scan %u while joined: answered from the cache", answered);
        gScanning = 1; gScanCursor = 0; gResultsShown = 24; uint64_t at; clock_interval_to_deadline(2000, kMillisecondScale, &at); thread_call_enter_delayed(gCachedScan, at); return 0; }
      // (a request that meets a scan under way is merged into it by the module, and its own channels may not be visited)
      const bool merged = __atomic_load_n(&gScanning, __ATOMIC_ACQUIRE) != 0;
      gScanning = 1; gScanCursor = 0; gResultsShown = link == ShengWifiLinkNone ? 0 : 24;
      if (!merged) {
        gScanPending.count = frequencies;
        if (frequencies) memcpy(gScanPending.mhz, mhz, frequencies * sizeof(uint32_t));
        gScanPending.wildcard = !ssid || !ssidLength;
        gScanPending.success = false;
        __atomic_store_n(&gScanPending.active, 1u, __ATOMIC_RELEASE);
        gLastPsScanMs = now;
      }
      int result = nw_wifi_scan_frequencies(ssid && ssidLength && ssidLength <= 32 ? ssid : nullptr, ssid && ssidLength <= 32 ? ssidLength : 0,
                                            frequencies ? mhz : nullptr, frequencies);
      if (result) {
        if (!merged) __atomic_store_n(&gScanPending.active, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&gScanning, 0u, __ATOMIC_RELEASE);
        return ENETDOWN;
      }
      sheng_wifi_wake(); return 0; }
    case kAssociate: {
      assoc_parameters a{};
      struct Clear { assoc_parameters &p; ~Clear() { memset(&p, 0, sizeof p); } } clear{a};
      int error = copy_association(rq, a); if (error) return error;
      if (!a.ssid_length || a.ssid_length > 32 || a.key_length > 64) return EINVAL;
      // The station accepts open networks, WPA passphrases and a 32-byte PMK.
      // Do not silently interpret an unknown cipher as a password or an open network.
      if (a.key_length && !((a.key_cipher == 6 && a.key_length == 32) ||
                            (a.key_cipher == 10 && a.key_length >= 8 && a.key_length <= 63))) return EINVAL;
      const bool hasBssid = (a.bssid[0] | a.bssid[1] | a.bssid[2] | a.bssid[3] | a.bssid[4] | a.bssid[5]) != 0;
      const bool hasKey = a.key_length != 0 && a.key_length <= 64;
      if (!gPower) return ENETDOWN;
      if (__atomic_load_n(&gColdStarting, __ATOMIC_ACQUIRE)) {
        gDeferredJoinPending = true;
        gDeferredJoinSsidLen = a.ssid_length; memcpy(gDeferredJoinSsid, a.ssid, a.ssid_length);
        gDeferredJoinHasBssid = hasBssid; memcpy(gDeferredJoinBssid, a.bssid, 6);
        gDeferredJoinKeyLen = a.key_length; if (a.key_length) memcpy(gDeferredJoinKey, a.key, a.key_length);
        gDeferredJoinCipher = a.key_cipher; gDeferredJoinReqLen = rq.req_len;
        gAssocResult = kAssocPending; gAssocModern = rq.req_len == sizeof(assoc_request27);
        gUserJoin = true; gLinkSuppressed = false;
        __atomic_store_n(&gJoinPending, true, __ATOMIC_RELEASE);
        log(6, "wifi-net: join deferred until cold stack ready (layout %u, ssid length %u, bssid given %d, key length %u cipher %u)",
            rq.req_len, a.ssid_length, hasBssid, a.key_length, a.key_cipher);
        return 0;
      }
      // Consult the physical snapshot too: a just-requested disconnect may not
      // have drained yet, even though getters already report the link as down.
      nw_wifi_status current; nw_wifi_status_get(&current);
      if (current.state >= NW_STA_AUTH) {
        // A matching name does not authenticate the supplied credential.
        // Each explicit request must obtain its own authorization result.
        log(6, "wifi-net: switching network: draining state %u", current.state);
        int error = drain_disconnect(); if (error) return error;
        if (!gPower) return ENETDOWN;
      } else if (nw_wifi_teardown_pending()) {
        // A preceding kDisassociate or radio transition has not yet drained on the worker.
        log(6, "wifi-net: waiting for pending teardown before join");
        int error = wait_teardown(); if (error) return error;
        if (!gPower) return ENETDOWN;
      }
      char pass[65]; memset(pass, 0, sizeof pass); if (hasKey) memcpy(pass, a.key, a.key_length);
      // cipher 6: the daemon already derived the pairwise master key (32 bytes); the module takes it as 64 hex digits
      unsigned keyLength = a.key_length;
      if (hasKey && a.key_cipher == 6 && a.key_length == 32) { static const char hex[] = "0123456789abcdef"; for (int i = 0; i < 32; i++) { pass[2 * i] = hex[a.key[i] >> 4]; pass[2 * i + 1] = hex[a.key[i] & 15]; } keyLength = 64; }
      gAssocResult = kAssocPending; gAssocModern = rq.req_len == sizeof(assoc_request27);
      gUserJoin = true; gLinkSuppressed = false;
      __atomic_store_n(&gJoinPending, true, __ATOMIC_RELEASE);
      log(6, "wifi-net: join: layout %u, ssid length %u, bssid given %d, key length %u cipher %u", rq.req_len, a.ssid_length, hasBssid, a.key_length, a.key_cipher);
      gKeyed = hasKey; int r = nw_wifi_connect(a.ssid, a.ssid_length, hasBssid ? a.bssid : nullptr, hasKey ? pass : nullptr, hasKey ? keyLength : 0);
      if (!r) sheng_wifi_wake();
      else { gAssocResult = kAssocFailed; __atomic_store_n(&gJoinPending, false, __ATOMIC_RELEASE); }
      memset(pass, 0, sizeof pass); memset(&a, 0, sizeof a);
      return r ? EINVAL : 0; }
    case kDisassociate: case kDeauth: log(6, "wifi-net: leave"); disconnect_user(); return 0;
    case kPowerSave: {
      // Safe driver-level power-save state (throttles joined background scans & trims idle DMA pool; never powers off PCIe0/WCN).
      uint32_t mode = 0;
      if (rq.req_len >= 8 && rq.req_data) {
        uint32_t v[2] = {};
        if (copy_in(rq, v, sizeof v)) return EFAULT;
        mode = v[1];
      } else if (rq.req_len >= 4 && rq.req_data) {
        if (copy_in(rq, &mode, sizeof mode)) return EFAULT;
      } else {
        mode = static_cast<uint32_t>(rq.req_val);
      }
      if (mode > 7u) return EINVAL;
      const uint32_t prev = __atomic_exchange_n(&gPowerSaveMode, mode, __ATOMIC_ACQ_REL);
      if (mode != 0u && prev == 0u) nw_wifi_buffer_pool_trim();
      log(6, "wifi-net: powersave set %u (pm=%u)", mode, sheng_power_read_mode());
      return 0;
    }
    case kScanCacheClear: memset(&gAir, 0, sizeof gAir); gLastPsScanMs = 0; return 0;
    case kLocale: case kCountryCode: case kAuthType: case kCipherKey: return 0;
    case kAbortScan:
      __atomic_store_n(&gScanPending.active, 0u, __ATOMIC_RELEASE);
      gScanPending.success = false;
      return 0;   // accepted; a running scan still runs to its end (seconds) and reports it
    case kVirtualIfState: {
      // Verified 26C5035r setVIRTUAL_IF_STATE: 20-byte apple80211_virtual_if_state
      // ({isActive, type, apple80211_channel}) sent by wifip2pd on en0 when awdl0 activates.
      if (rq.req_len != sizeof gVirtualIfState || !rq.req_data) return EINVAL;
      uint32_t vif[5] = {};
      if (copy_in(rq, vif, sizeof vif)) return EFAULT;
      memcpy(gVirtualIfState, vif, sizeof gVirtualIfState);
      return 0;
    }
    case kProtocolCleanupComplete: {
      uint32_t id = 0;
      if (rq.req_len >= sizeof id && rq.req_data) {
        if (copy_in(rq, &id, sizeof id)) return EFAULT;
      } else {
        id = static_cast<uint32_t>(rq.req_val);
      }
      gLastCleanedConnectionId = id;
      return 0;
    }
    default: return EOPNOTSUPP;
    }
  }
  switch (type) {
  case kPower: w[0] = 1; w[1] = 1; w[2] = gPower && st.state != NW_STA_OFF ? 1 : 0; return copy_out(rq, w, 24);
  case kState: return answer_value(rq, static_cast<uint32_t>(gPower ? map_state(st.state) : 0));
  case kOpMode: return answer_value(rq, 1);   // station
  case kAuthType: w[0] = 1; w[1] = 1; w[2] = gKeyed ? 0x10 : 0; w[3] = 0; return copy_out(rq, w, 16);   // {version, lower: open system, upper: WPA2 personal, extension}
  case kPowerSave: return answer_value(rq, effective_power_save());
  case kCardCaps: sheng_wifi_caps_fill(out.raw); return answer_bytes(rq, out.raw, SHENG_WIFI_CAPS_BYTES);   // WifiScan.h
  case kPhyMode: w[0] = 1; w[1] = SHENG_APPLE80211_SUPPORTED_MODES; w[2] = st.state == NW_STA_UP ? sheng_wifi_apple_phy_mode(st.phy_mode, st.freq_mhz) : 0; return copy_out(rq, w, 12);
  case kSsid: if (st.state < NW_STA_ASSOC) return ENOENT; return answer_bytes(rq, st.ssid, st.ssid_len);
  case kBssid: if (st.state < NW_STA_ASSOC) return ENOENT; return answer_bytes(rq, st.bssid, 6);
  case kChannel: if (st.state < NW_STA_AUTH) return ENOENT; w[0] = 1; fill_channel(*reinterpret_cast<channel *>(out.raw + 4), st.freq_mhz, st.bw_code); return copy_out(rq, w, 16);
  case kRssi: case kNoise: {   // {version, radios, unit (0: dBm), per chain[4], aggregate, extension per chain[4], its aggregate}
    if (type == kRssi && st.state != NW_STA_UP) return ENOENT;
    const uint32_t v = static_cast<uint32_t>(type == kRssi ? static_cast<int32_t>(st.signal_dbm) : -95);
    w[0] = 1; w[1] = 1; w[2] = 0; for (int i = 3; i < 13; i++) w[i] = v; return copy_out(rq, w, 13 * 4); }
  case kRate: return answer_value(rq, st.state == NW_STA_UP ? st.tx_rate_100kbps / 10 : 0);
  case kMcs: return answer_value(rq, st.state == NW_STA_UP ? st.mcs : 0);
  case kTxPower: return answer_value(rq, 15);
  case kDriverVersion: case kHardwareVersion: { const char *v = type == kDriverVersion ? "nativewifi 1" : "WCN7850"; strlcpy(reinterpret_cast<char *>(out.raw), v, 256); return copy_out(rq, out.raw, 256); }
  case kCountryCode: { char cc[3]; country(cc); return answer_bytes(rq, cc, 3); }   // the two letters and a NUL (the daemon asks with a 3-byte buffer)
  case kAssociateResult: return answer_value(rq, static_cast<uint32_t>(gAssocResult));
  case kSupportedChannels: case kHwSupportedChannels: {
    out.chans.version = 1; unsigned n = 0;
    const uint16_t *known = nullptr; const size_t count = sheng_wifi_supported_frequencies(&known);
    for (size_t i = 0; i < count; ++i) { fill_channel(*reinterpret_cast<channel *>(&out.chans.list[n]), known[i]); out.chans.list[n].flags |= SHENG_APPLE80211_C_FLAG_ACTIVE; n++; }
    out.chans.count = n; return copy_out(rq, &out.chans, sizeof out.chans); }
  case kScanResult: {
    // A held network that has not been heard for a minute is passed over (WifiScanPolicy.h).
    nw_bss_info b; const int count = nw_wifi_bss_count();
    do {
      if (gScanCursor >= static_cast<unsigned>(count) || nw_wifi_bss_get(static_cast<int>(gScanCursor), &b)) { gScanCursor = 0; return EIO; }   // after the last record
      gScanCursor++;
    } while (sheng_wifi_held_stale(b.age_ms));
    fill_result(out.res, b, rq.req_len);
    if (gResultsShown < 24) { ++gResultsShown; log(6, "wifi-net: scan result %u: %u MHz, %d dBm, %.*s", gScanCursor, b.freq_mhz, b.signal_dbm, b.ssid_len, reinterpret_cast<const char *>(b.ssid)); }
    return copy_out(rq, &out.res, sizeof out.res); }
  case kCurrentNetwork: {
    if (st.state < NW_STA_ASSOC) return ENOENT;
    nw_bss_info b; const int count = nw_wifi_bss_count();
    for (int i = 0; i < count; i++) if (!nw_wifi_bss_get(i, &b) && !memcmp(b.bssid, st.bssid, 6)) {
      fill_result(out.res, b, rq.req_len); out.res.rssi = st.signal_dbm;
      out.res.snr = st.signal_dbm > -95 && st.signal_dbm < 0 ? st.signal_dbm + 95 : 0;
      return copy_out(rq, &out.res, sizeof out.res);
    }
    return ENOENT; }
  case kChannelsInfo: {
    // IO80211 passes a 0x2720-byte buffer and reads uint16_t channel count at offset 0xc.
    // Returning version=1, count=0 yields an empty list cleanly instead of -3903.
    const uint32_t hdr[4] = { 1, 0, 0, 0 };
    return copy_out(rq, hdr, sizeof hdr);
  }
  case kDeviceTypeInDhcpAllow: {
    // IO80211 passes req_len=0 and reads rq.req_val (0 = false, 1 = true).
    if (rq.req_len == 0 || !rq.req_data) { rq.req_val = 0; return 0; }
    const uint32_t allow = 0;
    return copy_out(rq, &allow, sizeof allow);
  }
  case kConnectionId: {
    // IO80211 passes req_len=4 and reads the raw uint32_t connection ID from req_data.
    const uint32_t id = st.state == NW_STA_UP ? gConnectionId : 0;
    if (rq.req_len == 0 || !rq.req_data) { rq.req_val = static_cast<int32_t>(id); return 0; }
    return copy_out(rq, &id, sizeof id);
  }
  default: return EOPNOTSUPP;
  }
}

// if_ioctl's interface argument for a request whose data is a kernel buffer (wifi_kernel_request).
static const ifnet_t kKernelRequest = reinterpret_cast<ifnet_t>(static_cast<uintptr_t>(1));
errno_t if_ioctl(ifnet_t ifp, unsigned long cmd, void *data) {
  switch (cmd) {
  case SIOCGA80211: case SIOCSA80211: {
    apple80211req *rq = static_cast<apple80211req *>(data);
    if (ifp != kKernelRequest) rq->req_kernel = 0;   // the caller of an ioctl owns those bytes
    const uint32_t len = rq->req_len; const int32_t val = rq->req_val;
    int e = apple80211(cmd == SIOCSA80211, *rq);
    // every request with its answer, for the first few hundred; then a type's first one only
    static unsigned shown; const int type = rq->req_type; const bool first = type >= 0 && type < 256 && !(gLogged[type / 32] & (1u << (type % 32)));
    if (type >= 0 && type < 256) gLogged[type / 32] |= 1u << (type % 32);
    const bool joinState = type == kAssociate || type == kAssociateResult || type == kAuthType || type == kState || type == kDisassociate;
    bool repeat = false;
    if (joinState) {
      nw_wifi_status current; visible_status(current);
      const unsigned pending = __atomic_load_n(&gJoinPending, __ATOMIC_ACQUIRE);
      // airportd polls the join state tens of times a second while a join hangs; an identical poll is logged at most
      // every 2 s, with the number of polls it stands for, so they cannot push everything else out of the 512-line log
      static uint64_t lastSig, lastMs; static unsigned same;
      const uint64_t sig = (uint64_t)(uint8_t)type | (uint64_t)(cmd == SIOCSA80211) << 8 | (uint64_t)(uint8_t)e << 9 |
                           (uint64_t)(uint8_t)current.state << 17 | (uint64_t)(pending & 0xff) << 25 |
                           (uint64_t)(uint8_t)gAssocResult << 33 | (uint64_t)(uint32_t)rq->req_val << 41;
      const uint64_t now = continuous_ms();
      if (sig == lastSig && now - lastMs < 2000) { ++same; repeat = true; }
      else {
        log(6, "wifi-net: state op %d %c ret %d sta %u pending %u res %d rssi %d (+%u same)", type,
            cmd == SIOCSA80211 ? 'S' : 'G', e, current.state, pending, gAssocResult, current.signal_dbm, same);
        lastSig = sig; lastMs = now; same = 0;
      }
    }
    // (uc: through the interface's user client, which hands the caller this result; ioctl: the caller sees -1 and errno)
    if (!repeat && (shown < 300 || first || joinState)) { ++shown; log(6, "wifi-net: request %u: %s type %d %s len %u val %d -> %d (len %u val %d)", shown, ifp == kKernelRequest ? "uc" : "ioctl", type, cmd == SIOCSA80211 ? "set" : "get", len, val, e, rq->req_len, rq->req_val); }
    return e;
  }
  case SIOCGIFMEDIA: {
    struct ifmediareq *m = static_cast<struct ifmediareq *>(data);
    nw_wifi_status st; visible_status(st);
    // the framework lists wireless interfaces by this media type
    m->ifm_current = IFM_IEEE80211 | IFM_AUTO; m->ifm_mask = 0; m->ifm_status = IFM_AVALID | (st.state == NW_STA_UP ? IFM_ACTIVE : 0);
    m->ifm_active = IFM_IEEE80211 | IFM_AUTO; m->ifm_count = 1;
    return 0;
  }
  case SIOCSIFFLAGS: case SIOCSIFMTU: case SIOCADDMULTI: case SIOCDELMULTI: case SIOCSIFADDR: case SIOCSIFMEDIA: return 0;
  default: { static unsigned said; if (said++ < 16) log(6, "wifi-net: interface request %lx not handled", cmd); return EOPNOTSUPP; }
  }
}

// ---- registry entries (see the top of the file in the build: the classes are registered late) ----
}  // namespace

#ifdef NW_M3_BUSY
static inline bool wifiM3Available() { return true; }
#else
#define NW_M3_AWAKE 0
#define NW_M3_SUSPENDED 1
#define NW_M3_BUSY 2
extern "C" int nw_wifi_m3_request(int enter) __attribute__((weak_import));
extern "C" int nw_wifi_m3_state(void) __attribute__((weak_import));
static inline bool wifiM3Available() { return &nw_wifi_m3_request != nullptr && &nw_wifi_m3_state != nullptr; }
#endif
extern "C" int sheng_wifi_cold_suspend(void) __attribute__((weak_import));
extern "C" int sheng_wifi_cold_resume(void) __attribute__((weak_import));
extern "C" void sheng_wifi_stack_ready(void);

// Wi-Fi across platform sleep (kern.unixnu_wifi_sleep_off, default 4):
//   1: turn radio off on will-sleep (nw_wifi_power(0)) and back on at wake; Apple80211
//      keeps the last station snapshot during sleep so CoreWiFi does not see a
//      WiFi-off transition, and a delayed wake link-down lets the daemon join the
//      freshly reopened radio.
//   2: after radio teardown drains, queue MHI M3 (WMI WoW handshake + ath12k_hif_suspend, no firmware reload) and leave
//      back to M0 before radio on at wake.
//   3: keep the radio, interface and association up; the wireless worker runs the WoW suspend/resume (keepalive, hw filter,
//      WMI WoW enable, MHI M3) like a Mac sleeping with Wi-Fi on. Falls back to mode 1 if the driver rejects suspend.
//   4: cold power-off: stop the Wi-Fi driver, power down PCIe/WCN rails, then power up and restart the stack at wake.
// sheng_wifi_sleep_stats: [0] off, [1] on, [2] already_off, [3] now_off, [4] m3_entered, [5] last_m3_state,
//                         [6] wow_suspended, [7] last_wow_state.
extern "C" {
volatile uint32_t sheng_wifi_sleep_off_enabled = 4;
volatile uint32_t sheng_wifi_wow_events = 0;
volatile uint32_t sheng_wifi_wow_features = NW_WIFI_WOW_FEATURES_DEFAULT;
volatile uint32_t sheng_wifi_sleep_stats[8];
}
static bool gSleepM3, gSleepWow, gSleepCold;
static thread_call_t gSleepWakeCall;
static void publish_wow_offload_addresses() {
  uint32_t v4[2] = {};
  uint8_t v6[16][16] = {};
  unsigned n4 = 0, n6 = 0;
  if (gIf) {
    ifaddr_t *list = nullptr;
    if (!ifnet_get_address_list_family(gIf, &list, AF_INET) && list) {
      for (unsigned i = 0; list[i] && n4 < 2; ++i) {
        struct sockaddr_in a; memset(&a, 0, sizeof a);
        if (!ifaddr_address(list[i], reinterpret_cast<struct sockaddr *>(&a), sizeof a) && a.sin_family == AF_INET)
          memcpy(&v4[n4++], &a.sin_addr, sizeof(uint32_t));
      }
      ifnet_free_address_list(list);
    }
    list = nullptr;
    if (!ifnet_get_address_list_family(gIf, &list, AF_INET6) && list) {
      for (unsigned i = 0; list[i] && n6 < 16; ++i) {
        struct sockaddr_in6 a; memset(&a, 0, sizeof a);
        if (!ifaddr_address(list[i], reinterpret_cast<struct sockaddr *>(&a), sizeof a) && a.sin6_family == AF_INET6)
          memcpy(v6[n6++], &a.sin6_addr, 16);
      }
      ifnet_free_address_list(list);
    }
  }
  nw_wifi_set_arp_addresses(v4, n4);
  nw_wifi_set_ipv6_addresses(&v6[0][0], n6);
  log(6, "wifi-net: wow offload addresses v4 %u v6 %u", n4, n6);
}
static void cold_wake_finish() {
  if (!gPower) { __atomic_store_n(&gSleepStatusValid, 0u, __ATOMIC_RELEASE); return; }
  nw_wifi_status raw; nw_wifi_status_get(&raw);
  if (__atomic_load_n(&gJoinPending, __ATOMIC_ACQUIRE) || raw.state >= NW_STA_AUTH) {
    __atomic_store_n(&gSleepStatusValid, 0u, __ATOMIC_RELEASE);
    log(6, "wifi-net: cold stack link down skipped, join in progress");
    return;
  }
  // Same link-down as the mode 1/2 wake path; the cold resume itself has
  // already taken the firmware reload time, so no extra delay is needed.
  __atomic_store_n(&gSleepStatusValid, 0u, __ATOMIC_RELEASE);
  log(6, "wifi-net: cold stack link down");
  disconnect_user();
  sheng_wifi_wake();
}
extern "C" void sheng_wifi_stack_ready(void) {
  if (__atomic_load_n(&gColdStarting, __ATOMIC_ACQUIRE) != 1u) return;
  const bool on = gPower;
  log(6, "wifi-net: cold stack ready, radio %s", on ? "on" : "off");
  nw_wifi_power(on ? 1 : 0);
  if (sheng_wifi_awdl_radio_power) sheng_wifi_awdl_radio_power(on ? 1 : 0);
  bool joinOk = false;
  if (gDeferredJoinPending && on) {
    const bool hasKey = gDeferredJoinKeyLen != 0;
    char pass[65]; memset(pass, 0, sizeof pass); if (hasKey) memcpy(pass, gDeferredJoinKey, gDeferredJoinKeyLen);
    unsigned keyLength = gDeferredJoinKeyLen;
    if (hasKey && gDeferredJoinCipher == 6 && gDeferredJoinKeyLen == 32) {
      static const char hex[] = "0123456789abcdef";
      for (int i = 0; i < 32; i++) { pass[2 * i] = hex[gDeferredJoinKey[i] >> 4]; pass[2 * i + 1] = hex[gDeferredJoinKey[i] & 15]; }
      keyLength = 64;
    }
    gAssocResult = kAssocPending; gAssocModern = gDeferredJoinReqLen == sizeof(assoc_request27);
    gUserJoin = true; gLinkSuppressed = false;
    __atomic_store_n(&gSleepStatusValid, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gJoinPending, true, __ATOMIC_RELEASE);
    gKeyed = hasKey;
    log(6, "wifi-net: deferred cold join replay (layout %u, ssid length %u, bssid given %d, key length %u cipher %u)",
        gDeferredJoinReqLen, gDeferredJoinSsidLen, gDeferredJoinHasBssid ? 1 : 0, gDeferredJoinKeyLen, gDeferredJoinCipher);
    const int r = nw_wifi_connect(gDeferredJoinSsid, gDeferredJoinSsidLen, gDeferredJoinHasBssid ? gDeferredJoinBssid : nullptr,
                                  hasKey ? pass : nullptr, hasKey ? keyLength : 0);
    memset(pass, 0, sizeof pass);
    log(6, "wifi-net: deferred cold join replay -> %d", r);
    if (r) {
      gAssocResult = kAssocFailed;
      __atomic_store_n(&gJoinPending, false, __ATOMIC_RELEASE);
      post_association_result();
    } else joinOk = true;
    gDeferredJoinPending = false;
    gDeferredScanPending = false;
    __atomic_store_n(&gScanning, 0u, __ATOMIC_RELEASE);
  }
  while (!joinOk && __atomic_exchange_n(&gDeferredScanPending, false, __ATOMIC_ACQ_REL)) {
    const uint32_t count = gDeferredScanCount, slen = gDeferredScanSsidLen;
    uint32_t mhz[SHENG_WIFI_SCAN_FREQUENCIES] = {};
    if (count) memcpy(mhz, gDeferredScanMhz, count * sizeof(uint32_t));
    uint8_t ssid[32] = {};
    if (slen) memcpy(ssid, gDeferredScanSsid, slen);
    gScanPending.count = count;
    if (count) memcpy(gScanPending.mhz, mhz, count * sizeof(uint32_t));
    gScanPending.wildcard = !slen;
    gScanPending.success = false;
    __atomic_store_n(&gScanPending.active, 1u, __ATOMIC_RELEASE);
    const int r = on ? nw_wifi_scan_frequencies(slen ? ssid : nullptr, slen, count ? mhz : nullptr, count) : -ENETDOWN;
    log(6, "wifi-net: deferred cold scan replay -> %d", r);
    if (r) {
      __atomic_store_n(&gScanPending.active, 0u, __ATOMIC_RELEASE);
      __atomic_store_n(&gScanning, 0u, __ATOMIC_RELEASE);
      post_event(kEvScanDone, nullptr, 0);
    }
  }
  __atomic_store_n(&gColdStarting, 0u, __ATOMIC_RELEASE);
  if (on && !joinOk) cold_wake_finish();
  sheng_wifi_wake();
}
static void sleep_wake_finish(thread_call_param_t, thread_call_param_t) {
  if (!__atomic_load_n(&gSleepStatusValid, __ATOMIC_ACQUIRE) || gWakeFinishSeq != gSleepWakeSeq) return;
  __atomic_store_n(&gSleepStatusValid, 0u, __ATOMIC_RELEASE);
  if (!gPower) return;
  log(6, "wifi-net: sleep wake link down");
  disconnect_user();
  sheng_wifi_wake();
}
extern "C" void sheng_wifi_sleep_radio(int sleeping) {
  if (sleeping) {
    uint32_t level = __atomic_load_n(&sheng_wifi_sleep_off_enabled, __ATOMIC_ACQUIRE);
    if (!level || gSleepRadioOff || gSleepWow || gSleepCold) return;
    if (level == 4u) {
      const int cold = sheng_wifi_cold_suspend ? sheng_wifi_cold_suspend() : -1;
      if (cold == 0) {
        gSleepCold = true;
        sheng_wifi_sleep_stats[0] = sheng_wifi_sleep_stats[0] + 1;
        sheng_wifi_sleep_stats[3] = 1;
        // Keep the pre-sleep station visible while CoreWiFi resumes, like the
        // mode 1/2 path's snapshot; the delayed link-down then triggers auto-join.
        nw_wifi_status snapshot; nw_wifi_status_get(&snapshot);
        if (snapshot.state != NW_STA_OFF) {
          gSleepStatus = snapshot;
          __atomic_store_n(&gSleepStatusValid, 1u, __ATOMIC_RELEASE);
        } else {
          __atomic_store_n(&gSleepStatusValid, 0u, __ATOMIC_RELEASE);
        }
        gSleepWakeSeq++;
        if (gCachedScan) thread_call_cancel(gCachedScan);
        __atomic_store_n(&gScanning, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&gScanPending.active, 0u, __ATOMIC_RELEASE);
        gScanPending.success = false; gScanCursor = 0; gResultsShown = 0;
        log(6, "wifi-net: cold suspend complete");
        return;
      }
      if (cold == -3) {
        log(4, "wifi-net: cold stack teardown did not finish; leaving radio state untouched");
        return;
      }
      log(4, "wifi-net: cold suspend failed (%d), falling back to MHI M3", cold);
      level = 2u;
    }
    if (!gPower) {
      sheng_wifi_sleep_stats[2] = sheng_wifi_sleep_stats[2] + 1;
      if (level >= 2u && wifiM3Available()) {
        nw_wifi_m3_request(1);
        int state = NW_M3_BUSY;
        for (unsigned ms = 0; ms < 8000 && (state = nw_wifi_m3_state()) == NW_M3_BUSY; ms += 10) {
          sheng_wifi_wake(); IOSleep(10);
        }
        sheng_wifi_sleep_stats[5] = static_cast<uint32_t>(state);
        if (state == NW_M3_SUSPENDED) {
          sheng_wifi_sleep_stats[4] = sheng_wifi_sleep_stats[4] + 1;
          gSleepM3 = true;
          gSleepRadioOff = true;
          log(6, "wifi-net: link for sleep: M3 (radio already off, m3 %d)", state);
        }
      }
      return;
    }
    if (level == 3u && wifiM3Available()) {
      log(6, "wifi-net: wow suspend request");
      publish_wow_offload_addresses();
      const uint32_t events = __atomic_load_n(&sheng_wifi_wow_events, __ATOMIC_ACQUIRE) & NW_WIFI_WOW_EVENT_MASK;
      nw_wifi_set_wow_events(events);
      log(6, "wifi-net: wow wake events 0x%x", events);
      const uint32_t features = __atomic_load_n(&sheng_wifi_wow_features, __ATOMIC_ACQUIRE) & NW_WIFI_WOW_FEATURES_MASK;
      nw_wifi_set_wow_features(features);
      log(6, "wifi-net: wow features 0x%x", features);
      nw_wifi_m3_request(2);
      int state = NW_M3_BUSY;
      for (unsigned ms = 0; ms < 20000 && (state = nw_wifi_m3_state()) == NW_M3_BUSY; ms += 10) {
        sheng_wifi_wake(); IOSleep(10);
      }
      sheng_wifi_sleep_stats[7] = static_cast<uint32_t>(state);
      if (state == NW_M3_SUSPENDED || state == NW_M3_BUSY) {
        gSleepWow = true;
        if (state == NW_M3_SUSPENDED) sheng_wifi_sleep_stats[6] = sheng_wifi_sleep_stats[6] + 1;
        log(6, "wifi-net: wow suspended, link kept (state %d)", state);
        return;
      }
      log(4, "wifi-net: wow suspend failed (%d), falling back to radio off", state);
    }
    log(6, "wifi-net: radio off for sleep");
    const uint32_t radioLevel = level == 3u ? 1u : level;
    nw_wifi_status snapshot;
    nw_wifi_status_get(&snapshot);
    if (snapshot.state != NW_STA_OFF) {
      gSleepStatus = snapshot;
      __atomic_store_n(&gSleepStatusValid, 1u, __ATOMIC_RELEASE);
    } else {
      __atomic_store_n(&gSleepStatusValid, 0u, __ATOMIC_RELEASE);
    }
    gSleepWakeSeq++;
    gSleepRadioOff = true;
    gSleepM3 = false;
    nw_wifi_power(0);
    if (sheng_wifi_awdl_radio_power) sheng_wifi_awdl_radio_power(0);
    sheng_wifi_wake();
    sheng_wifi_sleep_stats[0] = sheng_wifi_sleep_stats[0] + 1;
    sheng_wifi_sleep_stats[3] = 1;
    if (radioLevel < 2u || !wifiM3Available()) return;
    for (unsigned ms = 0; ms < 2000 && nw_wifi_teardown_pending(); ms += 10) { sheng_wifi_wake(); IOSleep(10); }
    nw_wifi_m3_request(1);
    int state = NW_M3_BUSY;
    for (unsigned ms = 0; ms < 8000 && (state = nw_wifi_m3_state()) == NW_M3_BUSY; ms += 10) { sheng_wifi_wake(); IOSleep(10); }
    sheng_wifi_sleep_stats[5] = static_cast<uint32_t>(state);
    if (state == NW_M3_SUSPENDED) sheng_wifi_sleep_stats[4] = sheng_wifi_sleep_stats[4] + 1;
    gSleepM3 = (state == NW_M3_SUSPENDED || state == NW_M3_BUSY);
    log(6, "wifi-net: link for sleep: %s (m3 %d)", gSleepM3 ? "M3" : "on", state);
    return;
  }
  if (gSleepCold) {
    gSleepCold = false;
    sheng_wifi_sleep_stats[3] = 0;
    if (gCachedScan) thread_call_cancel(gCachedScan);
    __atomic_store_n(&gScanning, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gScanPending.active, 0u, __ATOMIC_RELEASE);
    gScanPending.success = false; gScanCursor = 0; gResultsShown = 0;
    gDeferredScanPending = false;
    gDeferredJoinPending = false;
    __atomic_store_n(&gColdStarting, 1u, __ATOMIC_RELEASE);
    log(6, "wifi-net: cold resume");
    const int rc = sheng_wifi_cold_resume ? sheng_wifi_cold_resume() : -1;
    if (rc != 0) {
      __atomic_store_n(&gColdStarting, 0u, __ATOMIC_RELEASE);
      log(4, "wifi-net: cold resume failed (%d)", rc);
    }
    return;
  }
  if (gSleepWow) {
    gSleepWow = false;
    log(6, "wifi-net: wow resume request");
    nw_wifi_m3_request(3);
    int state = NW_M3_BUSY;
    for (unsigned ms = 0; ms < 20000 && (state = nw_wifi_m3_state()) == NW_M3_BUSY; ms += 10) {
      sheng_wifi_wake(); IOSleep(10);
    }
    sheng_wifi_sleep_stats[7] = static_cast<uint32_t>(state);
    if (state == NW_M3_AWAKE) {
      log(6, "wifi-net: wow resumed, link kept");
      return;
    }
    log(4, "wifi-net: wow resume failed (%d)", state);
    if (state != NW_M3_BUSY) {
      // The worker left MHI awake but the firmware did not confirm WoW wakeup; let the daemon rejoin.
      gSleepStatusValid = 0;
      disconnect_user();
    }
    return;
  }
  if (!gSleepRadioOff) return;
  gSleepRadioOff = false;
  sheng_wifi_sleep_stats[3] = 0;
  if (gSleepM3 && wifiM3Available()) {
    nw_wifi_m3_request(0);
    int state = NW_M3_BUSY;
    // Wait for M3 exit (m3_run(0) only returns AWAKE or < 0) before queueing power-on,
    // so nw_mainline_run() cannot run nw_cfg80211_set_power(true) while still in M3.
    for (unsigned ms = 0; ms < 8000 && ((state = nw_wifi_m3_state()) == NW_M3_BUSY || state == NW_M3_SUSPENDED); ms += 10) {
      sheng_wifi_wake();
      IOSleep(10);
    }
    sheng_wifi_sleep_stats[5] = static_cast<uint32_t>(state);
    log(6, "wifi-net: woke from M3 (m3 %d)", state);
  }
  gSleepM3 = false;
  if (!gPower) return;
  log(6, "wifi-net: radio on after sleep");
  nw_wifi_power(1);
  if (sheng_wifi_awdl_radio_power) sheng_wifi_awdl_radio_power(1);
  sheng_wifi_wake();
  sheng_wifi_sleep_stats[1] = sheng_wifi_sleep_stats[1] + 1;
  if (__atomic_load_n(&gSleepStatusValid, __ATOMIC_ACQUIRE) != 0u) {
    gWakeFinishSeq = gSleepWakeSeq;
    if (!gSleepWakeCall) gSleepWakeCall = thread_call_allocate(sleep_wake_finish, nullptr);
    if (gSleepWakeCall) {
      uint64_t deadline = 0;
      clock_interval_to_deadline(2000, kMillisecondScale, &deadline);
      thread_call_enter_delayed(gSleepWakeCall, deadline);
    } else {
      sleep_wake_finish(nullptr, nullptr);
    }
  }
}
#if !SHENG_WIFI_ETHERNET

class IO80211Controller : public IOService { OSDeclareDefaultStructors(IO80211Controller); };
OSDefineMetaClassAndStructors(IO80211Controller, IOService);
class IONetworkInterface : public IOService { OSDeclareDefaultStructors(IONetworkInterface); };
OSDefineMetaClassAndStructors(IONetworkInterface, IOService);
// The system's network configuration and wireless daemon tell a wireless interface by its class name.
class IO80211Interface : public IONetworkInterface {
  OSDeclareDefaultStructors(IO80211Interface);
 public:
  IOReturn newUserClient(task_t, void *, UInt32 type, OSDictionary *, IOUserClient **) APPLE_KEXT_OVERRIDE {
    static unsigned said; if (said++ < 4) log(6, "wifi-net: a user client of type %u was asked for: none offered (ioctl path)", static_cast<unsigned>(type));
    return kIOReturnUnsupported;
  }
};
OSDefineMetaClassAndStructors(IO80211Interface, IONetworkInterface);

// The network configuration's interface namer waits for a service of this class, opens it and only then publishes that IOKit is quiet;
// everything that lists interfaces (the wireless daemon among them) waits for that. Interfaces here are named when they are made, so the
// commands it sends (as properties of its connection) are only logged.
class IONetworkStackUserClient : public IOUserClient {
  OSDeclareDefaultStructors(IONetworkStackUserClient);
 public:
  IOReturn setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE {
    static unsigned said;
    if (said++ < 16) {
      char text[200] = "?";
      if (OSSerialize *s = OSSerialize::withCapacity(512)) { if (properties && properties->serialize(s)) strlcpy(text, s->text(), sizeof text); s->release(); }
      log(6, "wifi-net: network stack command %s", text);
    }
    return kIOReturnSuccess;
  }
  IOReturn clientClose() APPLE_KEXT_OVERRIDE { terminate(); return kIOReturnSuccess; }
};
OSDefineMetaClassAndStructors(IONetworkStackUserClient, IOUserClient);
class IONetworkStack : public IOService {
  OSDeclareDefaultStructors(IONetworkStack);
 public:
  IOReturn newUserClient(task_t task, void *security, UInt32 type, OSDictionary *, IOUserClient **handler) APPLE_KEXT_OVERRIDE {
    IONetworkStackUserClient *client = OSTypeAlloc(IONetworkStackUserClient);
    if (!client || !client->initWithTask(task, security, type)) { OSSafeReleaseNULL(client); return kIOReturnNoMemory; }
    if (!client->attach(this)) { client->release(); return kIOReturnError; }
    if (!client->start(this)) { client->detach(this); client->release(); return kIOReturnError; }
    log(6, "wifi-net: the network stack was opened (type %u)", static_cast<unsigned>(type));
    *handler = client; return kIOReturnSuccess;
  }
};
OSDefineMetaClassAndStructors(IONetworkStack, IOService);

namespace {

IOService *publish(IOService *service, IOService *provider, const char *name) {
  if (!service || !service->attach(provider)) { OSSafeReleaseNULL(service); return nullptr; }
  service->setName(name);
  if (!service->start(provider)) { service->detach(provider); service->release(); return nullptr; }
  service->registerService();
  return service;
}
void publish_registry(const char *ifname) {
  IOService *platform = IOService::getPlatform();
  if (IONetworkStack *stack = OSTypeAlloc(IONetworkStack)) {
    if (!stack->init() || !publish(stack, platform, "IONetworkStack")) log(3, "wifi-net: the network stack service did not start"); else stack->release(); }
  IO80211Controller *controller = OSTypeAlloc(IO80211Controller);
  IO80211Interface *wlan = OSTypeAlloc(IO80211Interface);
  if (!platform || !controller || !wlan || !controller->init() || !wlan->init()) { OSSafeReleaseNULL(controller); OSSafeReleaseNULL(wlan); log(3, "wifi-net: registry objects not made"); return; }
  if (OSData *mac = OSData::withBytes(gMac, 6)) { controller->setProperty("IOMACAddress", mac); mac->release(); }
  controller->setProperty("IOBuiltin", true);
  controller = static_cast<IO80211Controller *>(publish(controller, platform, "ShengWLANController"));
  if (!controller) { wlan->release(); log(3, "wifi-net: the controller did not start"); return; }
  wlan->setProperty("IOInterfaceName", ifname); wlan->setProperty("BSD Name", ifname); wlan->setProperty("IOInterfaceNamePrefix", "en");
  if (OSNumber *n = OSNumber::withNumber(static_cast<unsigned long long>(IFT_ETHER), 32)) { wlan->setProperty("IOInterfaceType", n); n->release(); }
  if (OSNumber *n = OSNumber::withNumber(0ULL, 32)) { wlan->setProperty("IOInterfaceUnit", n); n->release(); }
  wlan->setProperty("IOBuiltin", true); wlan->setProperty("IOPrimaryInterface", true); wlan->setProperty("IO80211InterfaceRole", "Infrastructure");
  if (!publish(wlan, controller, "ShengWLAN")) log(3, "wifi-net: the interface service did not start"); else wlan->release();
  controller->release();
}

}  // namespace
#endif  // !SHENG_WIFI_ETHERNET
namespace {

// en0's IPv4 addresses and packet counts, for the log.
void log_traffic() {
  if (!gIf) return;
  char text[64] = "none"; ifaddr_t *list = nullptr;
  if (!ifnet_get_address_list_family(gIf, &list, AF_INET) && list) {
    if (list[0]) { struct sockaddr_in a; memset(&a, 0, sizeof a);
      if (!ifaddr_address(list[0], reinterpret_cast<struct sockaddr *>(&a), sizeof a)) { const uint8_t *b = reinterpret_cast<const uint8_t *>(&a.sin_addr); snprintf(text, sizeof text, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]); } }
    ifnet_free_address_list(list); }
  struct ifnet_stats_param stats; memset(&stats, 0, sizeof stats); ifnet_stat(gIf, &stats);
  char tx[160]; nw_wifi_tx_reasons(tx, sizeof tx);
  log(6, "wifi-net: en0 address %s, packets in %llu out %llu; frames to the stack %u, refused %u (last %d)", text, static_cast<unsigned long long>(stats.packets_in),
      static_cast<unsigned long long>(stats.packets_out), gRxFrames, gRxErrors, gRxLastError);
  log(6, "wifi-net: tx %s", tx);
  log(6, "wifi-net: in arp %u ip4 %u dhcp %u ip6 %u other %u", gKindsIn.arp, gKindsIn.ip4, gKindsIn.dhcp, gKindsIn.ip6, gKindsIn.other);
  log(6, "wifi-net: out arp %u ip4 %u dhcp %u ip6 %u other %u", gKindsOut.arp, gKindsOut.ip4, gKindsOut.dhcp, gKindsOut.ip6, gKindsOut.other);
  log(6, "wifi-net: input stalls %u, kicks %u, cleared after a kick %u, longest %u s", gStall.count, gStall.kicks, gStall.cleared, gStall.longest);
  log(6, "wifi-net: rx no buffer %u, chained %u, longest frame %u; tx refused %u", gRxNoBuffer, gRxChains, gRxLongest, gTxRefused);
  log(6, "wifi-net: rx batches %u largest %u", gRxBatches, gRxLargestBatch);
  log(6, "wifi-net: batch 1:%u 2:%u 4:%u 8:%u 16:%u 32:%u 64:%u", gRxBatchSizes[0], gRxBatchSizes[1], gRxBatchSizes[2], gRxBatchSizes[3],
      gRxBatchSizes[4], gRxBatchSizes[5], gRxBatchSizes[6]);
  if (gRxProfile) {
    // Of the WiFi thread's time (WifiProbe's "worker ... active-permille"): what this side of a received frame takes.
    uint64_t alloc = 0, copy = 0, input = 0;
    absolutetime_to_nanoseconds(gRxTime.alloc, &alloc); absolutetime_to_nanoseconds(gRxTime.copy, &copy); absolutetime_to_nanoseconds(gRxTime.input, &input);
    log(6, "wifi-net: rx time ms: buffers %llu copy %llu input %llu", static_cast<unsigned long long>(alloc / 1000000),
        static_cast<unsigned long long>(copy / 1000000), static_cast<unsigned long long>(input / 1000000));
    log(6, "wifi-net: tcp segments in order %u, ahead of a gap %u, late %u", gTcp.inOrder, gTcp.ahead, gTcp.late);
    log(6, "wifi-net: tcp gaps closed after <2ms %u <10ms %u <50ms %u <150ms %u more %u", gTcp.closed[0], gTcp.closed[1], gTcp.closed[2],
        gTcp.closed[3], gTcp.closed[4]);
    // Where the interface's input thread stands at this moment (its frames are those of its last switch away from a processor).
    char where[240];
    if (!boot_kthread_report("dlil_input_en0", where, sizeof where))
      for (size_t at = 0, n = strlen(where); at < n; at += 80) log(6, "wifi-net: input at %u: %.80s", static_cast<unsigned>(at / 80), where + at);
  }
  nw_buffer_stats buffers{}; nw_wifi_buffer_stats_get(&buffers);
  log(6, "wifi-net: buffers live %llu peak %llu dma-alloc %llu failed %llu",
      static_cast<unsigned long long>(buffers.live_dma), static_cast<unsigned long long>(buffers.peak_dma),
      static_cast<unsigned long long>(buffers.dma_allocations), static_cast<unsigned long long>(buffers.allocation_failures));
  log(6, "wifi-net: buffers clones %llu cow %llu expand %llu copied-bytes %llu",
      static_cast<unsigned long long>(buffers.clones), static_cast<unsigned long long>(buffers.cow),
      static_cast<unsigned long long>(buffers.expansions), static_cast<unsigned long long>(buffers.copied_bytes));
  log(6, "wifi-net: dma pool hits %llu misses %llu cached %llu bytes in %llu blocks",
      static_cast<unsigned long long>(buffers.pool_hits), static_cast<unsigned long long>(buffers.pool_misses),
      static_cast<unsigned long long>(buffers.pool_cached_bytes), static_cast<unsigned long long>(buffers.pool_cached_blocks));
  log(6, "wifi-net: rx bulk allocations %u pressure retries %u", gRxBulkAllocations, gRxAllocRetries);
}

// The interface's input thread made runnable and then never run while frames kept coming (i468: from 231 s on, a priority 81 thread with no
// stack, so the DHCP answers never reached the client and the lease was lost). Checked every second: on a stall where that thread is, and
// every processor asked to check its ASTs again, which is what a preemption signal that never arrived would have done.
void check_input() {
  static uint64_t lastIn; static uint32_t lastFrames; static unsigned stalled;
  struct ifnet_stats_param stats; memset(&stats, 0, sizeof stats); ifnet_stat(gIf, &stats);
  const bool moving = stats.packets_in != lastIn, offered = gRxFrames != lastFrames;
  lastIn = stats.packets_in; lastFrames = gRxFrames;
  if (moving) {
    if (stalled) { if (gStall.kicked) gStall.cleared++; log(6, "wifi-net: input moves again after %u s%s", stalled, gStall.kicked ? " and a kick" : ""); }
    stalled = 0; gStall.kicked = false; return;
  }
  if (!offered) return;   // nothing new handed over: an idle link, not a stall
  if (++stalled > gStall.longest) gStall.longest = stalled;
  if (stalled == 1) gStall.count++;
  if (stalled > 3) return;   // reported and kicked twice; the per-ten-seconds line keeps the counts
  char where[240];
  if (boot_kthread_report("dlil_input_en0", where, sizeof where)) log(6, "wifi-net: input thread not found");
  else for (size_t at = 0, n = strlen(where); at < n; at += 90) log(6, "wifi-net: input thread %u: %.90s", static_cast<unsigned>(at / 90), where + at);
  if (stalled < 2) return;   // one quiet second can be a slow thread
  char cpus[240]; const unsigned sent = boot_cpu_kick(cpus, sizeof cpus); gStall.kicks++; gStall.kicked = true;
  for (size_t at = 0, n = strlen(cpus); at < n; at += 90) log(6, "wifi-net: kick %u (%u sent) %u: %.90s", gStall.kicks, sent, static_cast<unsigned>(at / 90), cpus + at);
}

// IOKit's busy services: the network configuration waits for IOKit to be quiet before it names interfaces, and the wireless daemon waits
// for that. Logged each round until the registry is quiet once; leaves first (a busy service whose children are all quiet).
void log_busy() {
  static bool quietSeen; if (quietSeen) return;
  IOService *root = IOService::getServiceRoot(); if (!root) return;
  const UInt32 busy = root->getBusyState();
  if (!busy) { quietSeen = true; log(6, "wifi-net: IOKit is quiet"); return; }
  char line[110]; int at = snprintf(line, sizeof line, "wifi-net: IOKit busy %u:", static_cast<unsigned>(busy)); unsigned shown = 0;
  if (IORegistryIterator *it = IORegistryIterator::iterateOver(gIOServicePlane, kIORegistryIterateRecursively)) {
    while (OSObject *o = it->getNextObject()) {
      IOService *svc = OSDynamicCast(IOService, o); if (!svc || !svc->getBusyState()) continue;
      bool busyChild = false;
      if (OSIterator *ch = svc->getChildIterator(gIOServicePlane)) { while (OSObject *c = ch->getNextObject()) { IOService *cs = OSDynamicCast(IOService, c); if (cs && cs->getBusyState()) { busyChild = true; break; } } ch->release(); }
      if (busyChild) continue;
      if (at < static_cast<int>(sizeof line) - 2) at += snprintf(line + at, sizeof line - at, " %s(%s)", svc->getName(), svc->getMetaClass()->getClassName());
      if (++shown >= 6) break;
    }
    it->release();
  }
  log(6, "%s", line);
}

// While joined, every 10 s: the address, the packet counts and the kinds of traffic (whoever made the join).
void trafficLog(void *, wait_result_t) {
  uint32_t diagnostics = 0; PE_parse_boot_argn("log-wifi", &diagnostics, sizeof diagnostics);
  for (unsigned second = 1;; ++second) {
    IOSleep(1000); nw_wifi_status st; nw_wifi_status_get(&st);
    age_rx_spares();
#if SHENG_WIFI_ETHERNET
    if (!gIf) { gIf = sheng_ethernet_ifnet(); if (!gIf) continue; }
#endif
    if (diagnostics && second % 10 == 0) {
      nw_control_stats control{}; nw_wifi_control_stats_get(&control);
      log(6, "wifi-net: control session %llu opened %llu closed %llu", static_cast<unsigned long long>(control.active_session),
          static_cast<unsigned long long>(control.connections), static_cast<unsigned long long>(control.disconnections));
      log(6, "wifi-net: control rx %u tx %u accepted %llu dispatched %llu last %u status %u", control.rx_items, control.tx_items,
          static_cast<unsigned long long>(control.accepted), static_cast<unsigned long long>(control.dispatched), control.last_operation, control.last_status);
    }
    if (st.state != NW_STA_UP) continue;
#if SHENG_WIFI_ETHERNET
    if (st.tx_rate_100kbps) sheng_ethernet_wifi_speed(static_cast<uint64_t>(st.tx_rate_100kbps) * 100000ULL);
#endif
    check_input(); if (second % 10 == 0) log_traffic();
  }
}

// Unattended testing: when the firmware container holds a file named join.txt (the network name on the first line, the key on the second) the
// board joins that network by itself once a scan has found it, with the call the wireless daemon's join makes. Without the file nothing happens.
void autoJoin(void *, wait_result_t) {
  char ssid[33] = {}, psk[65] = {};
  const uint8_t *file = nullptr; size_t length = 0;
  if (sheng_wifi_file("join.txt", &file, &length) || !file || !length) { thread_terminate(current_thread()); return; }
  { size_t i = 0, o = 0; while (i < length && file[i] != '\n' && o < 32) ssid[o++] = static_cast<char>(file[i++]);
    while (i < length && file[i] != '\n') ++i; ++i; o = 0;
    while (i < length && file[i] != '\n' && o < 64) psk[o++] = static_cast<char>(file[i++]); }
  const bool hasPsk = psk[0] != 0; const size_t sl = strlen(ssid), pl = strlen(psk);
  uint32_t mode = 0; PE_parse_boot_argn("wifi-aj", &mode, sizeof mode);
  const bool keep = mode == 2;
  gKeepJoin = keep;
  log(6, "wifi-net: auto join of a network with a %zu byte name and a %zu byte key", sl, pl);
  for (unsigned round = 0; round < 40; ++round) {
    IOSleep(3000);
    log_busy();
    // wifi-aj=2 keeps joining beside the wireless daemon: an unattended run needs the network before that daemon can join one.
    if (gUserJoin && !keep) { log(6, "wifi-net: auto join stops: the wireless daemon took over"); break; }
    nw_wifi_status st; nw_wifi_status_get(&st);
    if (st.state == NW_STA_UP) continue;   // the traffic thread logs the address and the packets
    if (st.state >= NW_STA_AUTH) continue;
    bool found = false; nw_bss_info b;
    for (int i = 0, n = nw_wifi_bss_count(); i < n; ++i)
      if (!nw_wifi_bss_get(i, &b) && b.ssid_len == sl && !memcmp(b.ssid, ssid, sl)) { found = true; break; }
    log(6, "wifi-net: auto join round %u: %d networks seen, wanted one %s", round, nw_wifi_bss_count(), found ? "found" : "not found");
    if (found) { gKeyed = hasPsk; const int r = nw_wifi_connect(reinterpret_cast<const uint8_t *>(ssid), sl, nullptr, hasPsk ? psk : nullptr, hasPsk ? pl : 0); log(6, "wifi-net: auto join requested: %d", r); }
    else nw_wifi_scan(nullptr, 0);
  }
  memset(psk, 0, sizeof psk);
  thread_terminate(current_thread());
}

}  // namespace

// Rows for the board log (none before the network side started): what the receive path handed to the stack, the sizes of its
// batches and, with log-wifi=1, where its time on the WiFi thread went and in which order TCP segments arrived (note_order).
extern "C" unsigned sheng_wifi_rx_rows(char rows[][120], unsigned max) {
  unsigned n = 0;
  if (!gGrp) return 0;
  if (n < max) snprintf(rows[n++], 120, "frames %u refused %u/%d nobuf %u batches %u refills %u retries %u chained %u tx-refused %u", gRxFrames, gRxErrors,
                        gRxLastError, gRxNoBuffer, gRxBatches, gRxBulkAllocations, gRxAllocRetries, gRxChains, gTxRefused);
  if (n < max) snprintf(rows[n++], 120, "batch 1:%u 2:%u 4:%u 8:%u 16:%u 32:%u 64:%u", gRxBatchSizes[0], gRxBatchSizes[1], gRxBatchSizes[2],
                        gRxBatchSizes[3], gRxBatchSizes[4], gRxBatchSizes[5], gRxBatchSizes[6]);
  if (!gRxProfile) return n;
  uint64_t alloc = 0, copy = 0, input = 0;
  absolutetime_to_nanoseconds(gRxTime.alloc, &alloc); absolutetime_to_nanoseconds(gRxTime.copy, &copy); absolutetime_to_nanoseconds(gRxTime.input, &input);
  if (n < max) snprintf(rows[n++], 120, "time ms buffers %llu copy %llu input %llu | tcp in-order %u ahead %u late %u", static_cast<unsigned long long>(alloc / 1000000),
                        static_cast<unsigned long long>(copy / 1000000), static_cast<unsigned long long>(input / 1000000), gTcp.inOrder, gTcp.ahead, gTcp.late);
  if (n < max) snprintf(rows[n++], 120, "tcp gaps closed after <2ms %u <10ms %u <50ms %u <150ms %u more %u", gTcp.closed[0], gTcp.closed[1], gTcp.closed[2],
                        gTcp.closed[3], gTcp.closed[4]);
  return n;
}

// Called once the module has a station interface and a hardware address.
extern "C" void sheng_wifi_net_start(const uint8_t mac[6]) {
  if (gIf) return;
#if SHENG_WIFI_ETHERNET
  if (gGrp) return;   // the ifnet comes later there
#endif
  memcpy(gMac, mac, 6);
  gGrp = lck_grp_alloc_init("wifi-net", LCK_GRP_ATTR_NULL); gLock = lck_mtx_alloc_init(gGrp, LCK_ATTR_NULL);
  { uint32_t diagnostics = 0; PE_parse_boot_argn("log-wifi", &diagnostics, sizeof diagnostics); gRxProfile = diagnostics != 0; }
  { uint32_t hwCsum = 1; PE_parse_boot_argn("wifi-hw-csum", &hwCsum, sizeof hwCsum); gHwCsum = hwCsum != 0; }
#if SHENG_WIFI_ETHERNET
  (void)if_event_stub;
  // ShengEthernet starts with the late probes, long before the module's firmware is up; it is waited for a little all the same.
  // Its interface hands the wireless framework's Apple80211 requests to the same handler as the module's own interface elsewhere.
  int (*const request)(unsigned long, void *) = [](unsigned long cmd, void *data) -> int { return if_ioctl(nullptr, cmd, data); };
  // The same request from the interface's user client: the 40-byte request and its data in a kernel buffer of `capacity` bytes.
  int (*const kernelRequest)(unsigned long, void *, void *, uint32_t) = [](unsigned long cmd, void *req, void *buffer, uint32_t capacity) -> int {
    if (cmd != SIOCGA80211 && cmd != SIOCSA80211) return EOPNOTSUPP;
    apple80211req rq; memcpy(&rq, req, sizeof rq);
    rq.req_kernel = 1; rq.req_data = reinterpret_cast<user_addr_t>(buffer);
    if (rq.req_len > capacity) rq.req_len = capacity;
    if (!rq.req_len) rq.req_data = 0;
    const int e = if_ioctl(kKernelRequest, cmd, &rq);
    static_cast<apple80211req *>(req)->req_val = rq.req_val; static_cast<apple80211req *>(req)->req_len = rq.req_len;
    return e;
  };
  bool attached = false;
  for (unsigned waited = 0; !(attached = sheng_ethernet_wifi_attach(ethernet_output, request, kernelRequest)) && waited < 30000; waited += 100) IOSleep(100);
  if (!attached) { log(3, "wifi-net: no Ethernet controller (ethernet=1) to carry the module's frames"); return; }
  gIf = sheng_ethernet_ifnet();
  nw_wifi_set_events(&gEvents);
  { uint32_t aj = 0; PE_parse_boot_argn("wifi-aj", &aj, sizeof aj);
    thread_t t = nullptr; if (aj && kernel_thread_start(autoJoin, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t);
    t = nullptr; if (kernel_thread_start(trafficLog, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t); }
  log(6, "wifi-net: carried by en0 (ShengEthernet), hardware address %02x:%02x:%02x:%02x:%02x:%02x, ifnet %s", mac[0], mac[1], mac[2], mac[3],
      mac[4], mac[5], gIf ? "attached" : "not yet named");
#else
  struct ifnet_init_eparams p; memset(&p, 0, sizeof p);
  p.ver = IFNET_INIT_CURRENT_VERSION; p.len = sizeof p; p.flags = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO; p.name = "en"; p.unit = 0; p.family = IFNET_FAMILY_ETHERNET; p.subfamily = IFNET_SUBFAMILY_WIFI; p.type = IFT_ETHER;
  p.output = if_output; p.demux = ether_demux; p.add_proto = ether_add_proto; p.del_proto = ether_del_proto; p.check_multi = ether_check_multi; p.framer = ether_frameout;
  p.ioctl = if_ioctl; p.event = if_event_stub; static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff }; p.broadcast_addr = bcast; p.broadcast_len = 6;
  // Without NX_NOAUTO the stack puts a compatibility nexus in front of a Wi-Fi "en" interface, and its input no longer goes through the
  // interface's own input thread.
  ifnet_t ifp = nullptr; errno_t e = ifnet_allocate_extended(&p, &ifp);
  if (e || !ifp) { log(3, "wifi-net: ifnet allocation failed: %d", e); return; }
  ifnet_set_mtu(ifp, 1500); ifnet_set_flags(ifp, IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST, 0xffff); ifnet_set_baudrate(ifp, 54000000ULL);
  ifnet_set_hdrlen(ifp, 14); ifnet_set_addrlen(ifp, 6); ifnet_set_eflags(ifp, IFEF_ENQUEUE_MULTI, IFEF_ENQUEUE_MULTI);
  e = ifnet_attach(ifp, nullptr);
  if (e) { log(3, "wifi-net: ifnet attach failed: %d", e); ifnet_release(ifp); return; }
  ifnet_set_lladdr(ifp, mac, 6);
  // A driver of its own interface attaches the packet filter itself: the DHCP client sends through it while the interface has no address.
  e = bpf_attach(ifp, DLT_EN10MB, 14, nullptr, nullptr); if (e) log(3, "wifi-net: packet filter attach failed: %d", e);
  gIf = ifp; ifnet_set_flags(ifp, IFF_UP, IFF_UP);
  nw_wifi_set_events(&gEvents);
  publish_registry("en0");
  // Unattended test credentials are used only with an explicit opt-in.
  { uint32_t aj = 0; PE_parse_boot_argn("wifi-aj", &aj, sizeof aj);
    thread_t t = nullptr; if (aj && kernel_thread_start(autoJoin, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t);
    t = nullptr; if (kernel_thread_start(trafficLog, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t); }
  log(6, "wifi-net: en0 is up, hardware address %02x:%02x:%02x:%02x:%02x:%02x, capabilities 0x%x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
      ifnet_capabilities_enabled(ifp));
#endif
}
#endif
