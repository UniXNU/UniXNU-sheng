// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS software AWDL (awdl0) kernel glue: attaches to ShengEthernet's awdl0
// controller, bridges Apple80211 AWDL IOCTLs & BSD mbuf TX/RX to Ath12kWifi's
// nw_wifi_awdl_* ABI, propagates ch 6 BT coexistence to QcaBluetooth, and
// guarantees synchronous (<50 ms) sleep quiesce on kIOMessageSystemWillSleep
// and kPower(0).
#include "WifiAwdl.h"

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOService.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/kern_event.h>
#include <sys/kpi_mbuf.h>
#include <sys/systm.h>
#include <net/kpi_interface.h>
#include <net/if_dl.h>
#include <net/if_types.h>
extern "C" {
#include <net/bpf.h>
}
#include <stdarg.h>
#include <stdint.h>
#include <string.h>

#include "nw_abi.h"
#include "WifiAwdlCore.h"

#define SHENG_AWDL_SIOCSA80211 0x802869c8UL
#define SHENG_AWDL_SIOCGA80211 0xc02869c9UL

extern "C" bool sheng_ethernet_awdl_attach(int (*output)(mbuf_t), int (*request)(unsigned long, void *),
                                           int (*kernelRequest)(unsigned long, void *, void *, uint32_t));
extern "C" void sheng_ethernet_awdl_link(bool up);
extern "C" ifnet_t sheng_ethernet_awdl_ifnet(void);
extern "C" bool sheng_ethernet_awdl_mac(uint8_t out[6]);
extern "C" void sheng_ethernet_awdl_post_event(uint32_t code, const void *payload, size_t length);
extern "C" void native_wifi_logf(int level, const char *fmt, ...);
extern "C" void sheng_wifi_wake(void);
extern "C" int sheng_awdl_kev_post(struct kev_msg *) __asm__("_kev_post_msg");
extern "C" void sheng_bt_set_awdl_coex(int active) __attribute__((weak_import));
// KERNEL_PRIVATE in <net/kpi_interface.h>; signatures as in bsd/net/kpi_interface.c.
extern "C" errno_t ifnet_notice_node_presence(ifnet_t ifp, struct sockaddr *sa, int32_t rssi, int lqm, int npm,
                                              u_int8_t srvinfo[48]);
extern "C" errno_t ifnet_notice_node_absence(ifnet_t ifp, struct sockaddr *sa);

namespace {

struct apple80211req_awdl {
  char req_if_name[16];
  int32_t req_type;
  int32_t req_val;
  uint32_t req_len;
  uint32_t req_kernel;
  user_addr_t req_data;
};
static_assert(sizeof(apple80211req_awdl) == 40 && __builtin_offsetof(apple80211req_awdl, req_data) == 32,
              "apple80211req layout");

IOLock *gAwdlLock;
bool gAwdlStarted;
sheng_awdl_ioctl_state *gAwdlState;
// IPv6 neighbours on awdl0 (see struct sheng_awdl_nodes). gAwdlNodeLock may be taken while gAwdlLock is held
// (POST_PRESENCE_DONE), never the other way round, and no driver call or KPI runs under it.
IOLock *gAwdlNodeLock;
sheng_awdl_nodes *gAwdlNodes;
uint32_t gAwdlNodeLogCount;
constexpr uint32_t kAwdlDiagLogLimit = 64u;
uint32_t gAwdlLogged[1024 / 32];
uint32_t gAwdlCtrlLogCount;
uint32_t gAwdlStateLogCount;
uint32_t gAwdlTxCount, gAwdlTxDrop, gAwdlRxCount, gAwdlRxDrop;
uint32_t gAwdlAfRxCount, gAwdlAfRxDrop;

bool isKeyAwdlCtrlType(int32_t type) {
  switch (type) {
  case SHENG_A80211_AWDL_SYNC_ENABLED:   // 117
  case SHENG_A80211_AWDL_SERVICE_PARAMS: // 119
  case SHENG_A80211_AWDL_PEER_SVC_REQ:   // 120
  case SHENG_A80211_AWDL_OOB_REQ:        // 149
  case SHENG_A80211_AWDL_SERVICES:       // 162
  case SHENG_A80211_AWDL_PEER_TRAFFIC:   // 164
  case SHENG_A80211_AWDL_OPER_MODE:      // 217
  case SHENG_A80211_AWDL_OOB_AUTO_REQ:   // 225
  case SHENG_A80211_AWDL_TX_ACTION:      // 229 (AWDL_ADVERTISERS)
    return true;
  default:
    return false;
  }
}

void awdlLog(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void awdlLog(int level, const char *fmt, ...) {
  char line[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  native_wifi_logf(level, "%s", line);
}

void postAwdlEvent(void *, uint32_t code, const void *payload, size_t length) {
  if (code != SHENG_A80211_EV_AWDL_AF_RX) {
    char name[16] = "awdl0";
    struct kev_msg msg;
    memset(&msg, 0, sizeof msg);
    msg.vendor_code = KEV_VENDOR_APPLE;
    msg.kev_class = 6;
    msg.kev_subclass = 1;
    msg.event_code = code;
    msg.dv[0].data_length = sizeof name;
    msg.dv[0].data_ptr = name;
    if (payload && length > 0) {
      msg.dv[1].data_length = static_cast<uint32_t>(length);
      msg.dv[1].data_ptr = const_cast<void *>(payload);
    }
    const int error = sheng_awdl_kev_post(&msg);
    if (error) awdlLog(4, "wifi-awdl: event %u bytes %u -> %d", code, static_cast<unsigned>(length), error);
  }
  sheng_ethernet_awdl_post_event(code, payload, length);
}

int opsConfigure(void *, int enable, uint32_t oper_mode, const uint8_t *mac) {
  return nw_wifi_awdl_configure(enable, oper_mode, mac);
}
int opsSetChanseq(void *, const uint16_t *freqs, size_t count) {
  return nw_wifi_awdl_set_chanseq(freqs, count);
}
void opsStatusGet(void *, struct nw_wifi_awdl_status *out) {
  nw_wifi_awdl_status_get(out);
}
void opsCountryGet(void *, char cc[3]) {
  // Match WifiNet.cpp country(): inspect cached AP beacons' 802.11d Country IE (id 7)
  // first so CN social channels (ch 6 + ch 149) take effect immediately on boot even
  // before firmware regulatory convergence, falling back to nw_wifi_country_get().
  cc[0] = 'X';
  cc[1] = 'X';
  cc[2] = '\0';
  int best = -200;
  nw_bss_info b;
  for (int i = 0, n = nw_wifi_bss_count(); i < n; ++i) {
    if (nw_wifi_bss_get(i, &b) || b.signal_dbm <= best) continue;
    for (unsigned o = 0; o + 2u <= b.ie_len && o + 2u + b.ie[o + 1] <= b.ie_len; o += 2u + b.ie[o + 1]) {
      if (b.ie[o] == 7u && b.ie[o + 1] >= 2u &&
          b.ie[o + 2] >= 'A' && b.ie[o + 2] <= 'Z' &&
          b.ie[o + 3] >= 'A' && b.ie[o + 3] <= 'Z') {
        cc[0] = static_cast<char>(b.ie[o + 2]);
        cc[1] = static_cast<char>(b.ie[o + 3]);
        best = b.signal_dbm;
        break;
      }
    }
  }
  if (best == -200) {
    char fw[3] = { 'X', 'X', '\0' };
    nw_wifi_country_get(fw);
    if (fw[0] >= 'A' && fw[0] <= 'Z' && fw[1] >= 'A' && fw[1] <= 'Z') {
      cc[0] = fw[0];
      cc[1] = fw[1];
    }
  }
}
void opsSleepQuiesce(void *) {
  nw_wifi_awdl_sleep_quiesce();
}
void opsSetLink(void *, int up) {
  sheng_ethernet_awdl_link(up != 0);
}
void opsWakeWorker(void *) {
  sheng_wifi_wake();
}
int opsTxAction(void *, const uint8_t *dst_mac, uint32_t freq_mhz, const uint8_t *action_body, size_t len) {
  return nw_wifi_awdl_tx_action(dst_mac, freq_mhz, action_body, len);
}
int opsSetServiceTlvs(void *, const uint8_t *tlvs, size_t len) {
  return nw_wifi_awdl_set_service_tlvs(tlvs, len);
}

void opsPresenceDone(void *, const uint8_t mac[6]) {
  if (!gAwdlNodeLock || !gAwdlNodes || !mac) return;
  IOLockLock(gAwdlNodeLock);
  sheng_awdl_nodes_ppp_done(gAwdlNodes, mac);
  IOLockUnlock(gAwdlNodeLock);
}

// Hands queued neighbour events to the IPv6 stack. Call without gAwdlLock or gAwdlNodeLock held.
void drainAwdlNodes() {
  if (!gAwdlNodeLock || !gAwdlNodes) return;
  sheng_awdl_node_event evs[SHENG_AWDL_MAX_NODE_EVENTS];
  IOLockLock(gAwdlNodeLock);
  const uint32_t n = sheng_awdl_nodes_take_events(gAwdlNodes, evs, SHENG_AWDL_MAX_NODE_EVENTS);
  const uint32_t drops = gAwdlNodes->event_drops;
  IOLockUnlock(gAwdlNodeLock);
  if (n == 0u) return;
  ifnet_t ifp = sheng_ethernet_awdl_ifnet();
  for (uint32_t i = 0; i < n; i++) {
    errno_t rc = ENXIO;
    if (ifp) {
      struct sockaddr_dl sdl;
      memset(&sdl, 0, sizeof sdl);
      sdl.sdl_len = sizeof sdl;
      sdl.sdl_family = AF_LINK;
      sdl.sdl_index = static_cast<u_short>(ifnet_index(ifp));
      sdl.sdl_type = IFT_ETHER;
      sdl.sdl_alen = 6;
      memcpy(LLADDR(&sdl), evs[i].mac, 6);
      if (evs[i].kind == SHENG_AWDL_NODE_PRESENT) {
        u_int8_t srvinfo[48];
        memset(srvinfo, 0, sizeof srvinfo);
        rc = ifnet_notice_node_presence(ifp, reinterpret_cast<struct sockaddr *>(&sdl), evs[i].rssi, 100, 100, srvinfo);
      } else {
        rc = ifnet_notice_node_absence(ifp, reinterpret_cast<struct sockaddr *>(&sdl));
      }
    }
    uint32_t cur = __atomic_load_n(&gAwdlNodeLogCount, __ATOMIC_RELAXED);
    if (cur < kAwdlDiagLogLimit &&
        __atomic_compare_exchange_n(&gAwdlNodeLogCount, &cur, cur + 1u, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
      awdlLog(6, "wifi-awdl: node %s %02x:%02x:%02x:%02x:%02x:%02x rssi %d rc %d drops %u",
              evs[i].kind == SHENG_AWDL_NODE_PRESENT ? "presence" : "absence",
              evs[i].mac[0], evs[i].mac[1], evs[i].mac[2], evs[i].mac[3], evs[i].mac[4], evs[i].mac[5],
              static_cast<int>(evs[i].rssi), static_cast<int>(rc), static_cast<unsigned>(drops));
    }
  }
}

const sheng_awdl_ops kAwdlOps = {
  nullptr,
  opsConfigure,
  opsSetChanseq,
  opsStatusGet,
  opsCountryGet,
  opsSleepQuiesce,
  postAwdlEvent,
  opsSetLink,
  opsWakeWorker,
  opsTxAction,
  opsSetServiceTlvs,
  opsPresenceDone,
};

const sheng_awdl_errnos kAwdlErrnos = { EINVAL, EOPNOTSUPP };

void onAwdlRx(const uint8_t *eth, size_t len) {
  if (!eth || len < 14 || len > 1514) { gAwdlRxDrop++; return; }
  ifnet_t ifp = sheng_ethernet_awdl_ifnet();
  if (!ifp) { gAwdlRxDrop++; return; }

  constexpr size_t kAlign = 2;
  // Request a single contiguous cluster (maxchunks=1): passing nullptr lets XNU return
  // a 2-mbuf chain for medium Ethernet frames (~292-576 B), which previously dropped
  // multi-chunk packets and black-holed AirDrop pairing/prepair RPCs.
  unsigned int maxchunks = 1;
  mbuf_t m = nullptr;
  if (mbuf_allocpacket(MBUF_DONTWAIT, len + kAlign, &maxchunks, &m) != 0 || !m) {
    if (mbuf_allocpacket(MBUF_DONTWAIT, len + kAlign, nullptr, &m) != 0 || !m) {
      gAwdlRxDrop++;
      return;
    }
  }
  size_t done = 0;
  bool first = true;
  for (mbuf_t n = m; n; n = mbuf_next(n)) {
    size_t room = mbuf_maxlen(n) - mbuf_leadingspace(n);
    if (first) {
      if (room < kAlign + 14) { done = 0; break; }
      mbuf_setdata(n, static_cast<uint8_t *>(mbuf_datastart(n)) + mbuf_leadingspace(n) + kAlign, 0);
      room -= kAlign;
      first = false;
    }
    const size_t take = (len - done) < room ? (len - done) : room;
    if (take > 0) memcpy(mbuf_data(n), eth + done, take);
    mbuf_setlen(n, take);
    done += take;
  }
  if (done != len) {
    mbuf_freem(m);
    gAwdlRxDrop++;
    return;
  }
  mbuf_pkthdr_setlen(m, len);
  mbuf_pkthdr_setrcvif(m, ifp);
  bpf_tap_in(ifp, DLT_EN10MB, m, nullptr, 0);
  mbuf_pkthdr_setheader(m, mbuf_data(m));
  mbuf_adj(m, 14);
  if (ifnet_input(ifp, m, nullptr) != 0) {
    gAwdlRxDrop++;
    return;
  }
  // IOEthernetInterface attaches a host-only Skywalk compat nexus where dlil_input_sync
  // skips stats sync; increment RX counters explicitly like WifiNet.cpp flush_rx().
  ifnet_stat_increment_in(ifp, 1, static_cast<uint32_t>(len), 0);
  gAwdlRxCount++;
}

void onAwdlStateChanged(const struct nw_wifi_awdl_status *status) {
  if (!status) return;
  uint32_t cur = __atomic_load_n(&gAwdlStateLogCount, __ATOMIC_RELAXED);
  if (cur < kAwdlDiagLogLimit &&
      __atomic_compare_exchange_n(&gAwdlStateLogCount, &cur, cur + 1u, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    awdlLog(6, "wifi-awdl: state enabled=%u is_master=%u peers=%u tx_psf=%u rx_psf=%u tx_mif=%u rx_mif=%u tx_data=%u rx_data=%u",
            static_cast<unsigned>(status->enabled),
            static_cast<unsigned>(status->is_master),
            static_cast<unsigned>(status->peer_count),
            static_cast<unsigned>(status->tx_psf),
            static_cast<unsigned>(status->rx_psf),
            static_cast<unsigned>(status->tx_mif),
            static_cast<unsigned>(status->rx_mif),
            static_cast<unsigned>(status->tx_data),
            static_cast<unsigned>(status->rx_data));
  }
  uint32_t ev = status->enabled ? (status->is_master ? 2u : 1u) : 0u;
  postAwdlEvent(nullptr, SHENG_A80211_EV_AWDL_SYNC_STATE, &ev, sizeof ev);
  if (gAwdlNodeLock && gAwdlNodes) {
    IOLockLock(gAwdlNodeLock);
    sheng_awdl_nodes_update(gAwdlNodes, status);
    IOLockUnlock(gAwdlNodeLock);
    drainAwdlNodes();
  }
}

void onAwdlBtCoexChanged(int ch6_active) {
  if (sheng_bt_set_awdl_coex) sheng_bt_set_awdl_coex(ch6_active);
}

void onAwdlActionRx(const struct nw_wifi_awdl_action_meta *meta,
                    const uint8_t *action_body, size_t len) {
  if (!meta || !action_body || len < 16u || len > SHENG_AWDL_AF_RX_MAX_BODY) {
    gAwdlAfRxDrop++;
    return;
  }
  const size_t total = SHENG_AWDL_ACT_FRM_HDR_BYTES + len;
  uint8_t *ev = static_cast<uint8_t *>(IOMallocData(total));
  if (!ev) {
    gAwdlAfRxDrop++;
    return;
  }
  size_t outLen = 0u;
  if (sheng_awdl_build_af_rx_event(meta, action_body, len, ev, total, &outLen)) {
    postAwdlEvent(nullptr, SHENG_A80211_EV_AWDL_AF_RX, ev, outLen);
    gAwdlAfRxCount++;
  } else {
    gAwdlAfRxDrop++;
  }
  IOFreeData(ev, total);
}

const struct nw_wifi_awdl_events kAwdlDriverEvents = {
  onAwdlRx,
  onAwdlStateChanged,
  onAwdlBtCoexChanged,
  onAwdlActionRx,
};

int awdlOutput(mbuf_t m) {
  if (!m) return EINVAL;
  const size_t len = mbuf_pkthdr_len(m);
  ifnet_t ifp = sheng_ethernet_awdl_ifnet();
  int err = EINVAL;
  // Note: IONetworkInterface::dequeueOutputPackets already calls feedPacketOutputTap
  // before ShengEthernet::outputPacket(), so outbound frames are tapped without a
  // duplicate bpf_tap_out() here (same invariant as WifiNet.cpp SHENG_WIFI_ETHERNET).
  if (len >= 14 && len <= 1514) {
    uint8_t *flat = static_cast<uint8_t *>(IOMallocData(len));
    if (!flat) {
      err = ENOMEM;
    } else {
      if (mbuf_copydata(m, 0, len, flat) == 0) {
        int rc = nw_wifi_awdl_tx(flat, len);
        if (rc == 0) {
          gAwdlTxCount++;
          if (ifp) ifnet_stat_increment_out(ifp, 1, static_cast<uint32_t>(len), 0);
          sheng_wifi_wake();
          err = 0;
        } else {
          err = (rc == -22) ? EINVAL : ENOBUFS;
        }
      }
      IOFreeData(flat, len);
    }
  }
  mbuf_freem(m);
  if (err != 0) {
    gAwdlTxDrop++;
    if (ifp) ifnet_stat_increment_out(ifp, 0, 0, 1);
  }
  return err;
}

int dispatchAwdlRequest(unsigned long cmd, apple80211req_awdl *rq, void *kernelBuf, uint32_t kernelLen) {
  if (!gAwdlLock || !gAwdlState) return ENXIO;
  if (!rq || (cmd != SHENG_AWDL_SIOCSA80211 && cmd != SHENG_AWDL_SIOCGA80211)) return EINVAL;
  const bool isSet = (cmd == SHENG_AWDL_SIOCSA80211);
  constexpr uint32_t kMaxBuf = 0x3c00;

  uint8_t *scratch = nullptr;
  uint8_t *buf = nullptr;
  uint32_t cap = 0;
  uint32_t reqLen = kernelBuf ? kernelLen : rq->req_len;
  if (reqLen > kMaxBuf) reqLen = kMaxBuf;

  if (kernelBuf) {
    buf = static_cast<uint8_t *>(kernelBuf);
    cap = reqLen;
  } else if (rq->req_data && reqLen > 0) {
    scratch = static_cast<uint8_t *>(IOMallocData(reqLen));
    if (!scratch) return ENOMEM;
    if (isSet) {
      if (copyin(rq->req_data, scratch, reqLen) != 0) {
        IOFreeData(scratch, reqLen);
        return EFAULT;
      }
    } else {
      memset(scratch, 0, reqLen);
    }
    buf = scratch;
    cap = reqLen;
  }

  const bool isKeyCtrlSet = isSet && isKeyAwdlCtrlType(rq->req_type);
  bool hasWord4 = false;
  uint32_t word4 = 0u;
  if (isKeyCtrlSet &&
      (rq->req_type == SHENG_A80211_AWDL_SYNC_ENABLED ||
       rq->req_type == SHENG_A80211_AWDL_OPER_MODE) &&
      buf && reqLen >= 8u && cap >= 8u) {
    memcpy(&word4, buf + 4, sizeof word4);
    hasWord4 = true;
  }

  int32_t reqVal = rq->req_val;
  uint32_t outLen = reqLen;
  int rc = 0;
  bool logCtrlSet = false;

  IOLockLock(gAwdlLock);
  rc = sheng_awdl_handle_ioctl(gAwdlState, &kAwdlOps, &kAwdlErrnos,
                               isSet ? 1 : 0, rq->req_type, &reqVal, &outLen, buf, cap);
  if (isKeyCtrlSet && gAwdlCtrlLogCount < kAwdlDiagLogLimit) {
    gAwdlCtrlLogCount++;
    logCtrlSet = true;
  }
  IOLockUnlock(gAwdlLock);
  if (isSet && rq->req_type == SHENG_A80211_AWDL_PEER_PRESENCE) drainAwdlNodes();

  if (rc == 0 && !isSet) {
    rq->req_val = reqVal;
    rq->req_len = outLen;
    if (scratch && rq->req_data && outLen > 0) {
      uint32_t n = outLen < cap ? outLen : cap;
      if (copyout(scratch, rq->req_data, n) != 0) rc = EFAULT;
    }
  }

  if (scratch) IOFreeData(scratch, cap);

  const int type = rq->req_type;
  const bool first = type >= 0 && type < 1024 && !(gAwdlLogged[type / 32] & (1u << (type % 32)));
  if (type >= 0 && type < 1024) gAwdlLogged[type / 32] |= 1u << (type % 32);
  if (logCtrlSet) {
    if (hasWord4) {
      awdlLog(6, "wifi-awdl: %s ctrl-set type %d len %u rc %d req_val %d w4 %u",
              kernelBuf ? "uc" : "ioctl", type, static_cast<unsigned>(reqLen), rc,
              static_cast<int>(rq->req_val), static_cast<unsigned>(word4));
    } else {
      awdlLog(6, "wifi-awdl: %s ctrl-set type %d len %u rc %d req_val %d",
              kernelBuf ? "uc" : "ioctl", type, static_cast<unsigned>(reqLen), rc,
              static_cast<int>(rq->req_val));
    }
  } else if (first || (rc != 0 && rc != EOPNOTSUPP)) {
    awdlLog(6, "wifi-awdl: %s type %d %s len %u -> %d (out %u val %d)",
            kernelBuf ? "uc" : "ioctl", type, isSet ? "set" : "get", reqLen, rc, rq->req_len, rq->req_val);
  }
  return rc;
}

int awdlIoctlRequest(unsigned long cmd, void *data) {
  return dispatchAwdlRequest(cmd, static_cast<apple80211req_awdl *>(data), nullptr, 0);
}

int awdlKernelRequest(unsigned long cmd, void *rq, void *data, uint32_t length) {
  return dispatchAwdlRequest(cmd, static_cast<apple80211req_awdl *>(rq), data, length);
}

IOReturn awdlSleepInterest(void *, void *, natural_t message, IOService *, void *, vm_size_t) {
  if (!gAwdlStarted || !gAwdlLock || !gAwdlState) return kIOReturnSuccess;
  if (message == kIOMessageSystemWillSleep) {
    sheng_wifi_awdl_sleep_quiesce();
  } else if (message == kIOMessageSystemHasPoweredOn || message == kIOMessageSystemWillNotSleep) {
    IOLockLock(gAwdlLock);
    sheng_awdl_handle_wake(gAwdlState, &kAwdlOps);
    IOLockUnlock(gAwdlLock);
  }
  return kIOReturnSuccess;
}

}  // namespace

extern "C" void sheng_wifi_awdl_sleep_quiesce(void) {
  if (!gAwdlStarted || !gAwdlLock || !gAwdlState) return;
  IOLockLock(gAwdlLock);
  sheng_awdl_handle_sleep(gAwdlState, &kAwdlOps);
  IOLockUnlock(gAwdlLock);
  if (gAwdlNodeLock && gAwdlNodes) {
    IOLockLock(gAwdlNodeLock);
    sheng_awdl_nodes_clear(gAwdlNodes);
    IOLockUnlock(gAwdlNodeLock);
    drainAwdlNodes();
  }
  awdlLog(6, "wifi-awdl: synchronous sleep quiesce complete");
}

extern "C" void sheng_wifi_awdl_radio_power(int on) {
  if (!gAwdlStarted || !gAwdlLock || !gAwdlState) return;
  IOLockLock(gAwdlLock);
  sheng_awdl_handle_radio_power(gAwdlState, &kAwdlOps, on);
  IOLockUnlock(gAwdlLock);
  if (!on && gAwdlNodeLock && gAwdlNodes) {
    IOLockLock(gAwdlNodeLock);
    sheng_awdl_nodes_clear(gAwdlNodes);
    IOLockUnlock(gAwdlNodeLock);
    drainAwdlNodes();
  }
}

extern "C" void sheng_wifi_awdl_panel_power(int on) {
  sheng_wifi_awdl_radio_power(on);
}

extern "C" void sheng_wifi_awdl_start(const uint8_t primary_mac[6]) {
  unsigned enabled = 0;
  if (!PE_parse_boot_argn("awdl", &enabled, sizeof enabled) || enabled != 1) return;
  if (gAwdlStarted || !primary_mac) return;

  gAwdlLock = IOLockAlloc();
  if (!gAwdlLock) {
    awdlLog(3, "wifi-awdl: lock allocation failed");
    return;
  }
  gAwdlState = static_cast<sheng_awdl_ioctl_state *>(IOMallocData(sizeof(*gAwdlState)));
  if (!gAwdlState) {
    IOLockFree(gAwdlLock);
    gAwdlLock = nullptr;
    awdlLog(3, "wifi-awdl: state allocation failed");
    return;
  }
  sheng_awdl_state_init(gAwdlState, primary_mac);
  gAwdlNodeLock = IOLockAlloc();
  gAwdlNodes = static_cast<sheng_awdl_nodes *>(IOMallocData(sizeof(*gAwdlNodes)));
  if (gAwdlNodes) sheng_awdl_nodes_init(gAwdlNodes);
  if (!gAwdlNodeLock || !gAwdlNodes) {
    // awdl0 still works without neighbour posting; say so once.
    if (gAwdlNodes) IOFreeData(gAwdlNodes, sizeof(*gAwdlNodes));
    if (gAwdlNodeLock) IOLockFree(gAwdlNodeLock);
    gAwdlNodes = nullptr;
    gAwdlNodeLock = nullptr;
    awdlLog(3, "wifi-awdl: neighbour table allocation failed");
  }
  uint8_t ethMac[6];
  if (sheng_ethernet_awdl_mac(ethMac)) {
    memcpy(gAwdlState->mac, ethMac, 6);
  }

  nw_wifi_awdl_set_events(&kAwdlDriverEvents);
  if (!sheng_ethernet_awdl_attach(awdlOutput, awdlIoctlRequest, awdlKernelRequest)) {
    if (gAwdlNodes) IOFreeData(gAwdlNodes, sizeof(*gAwdlNodes));
    if (gAwdlNodeLock) IOLockFree(gAwdlNodeLock);
    gAwdlNodes = nullptr;
    gAwdlNodeLock = nullptr;
    IOFreeData(gAwdlState, sizeof(*gAwdlState));
    gAwdlState = nullptr;
    IOLockFree(gAwdlLock);
    gAwdlLock = nullptr;
    awdlLog(4, "wifi-awdl: awdl0 ShengEthernet controller not ready");
    return;
  }
  gAwdlStarted = true;
  if (IOService::getPMRootDomain()) {
    (void)registerSleepWakeInterest(awdlSleepInterest, nullptr, nullptr);
  }
  uint32_t avail = 1u;
  postAwdlEvent(nullptr, SHENG_A80211_EV_DRIVER_AVAILABLE, &avail, sizeof avail);
  awdlLog(6, "wifi-awdl: started awdl0 mac=%02x:%02x:%02x:%02x:%02x:%02x",
          gAwdlState->mac[0], gAwdlState->mac[1], gAwdlState->mac[2],
          gAwdlState->mac[3], gAwdlState->mac[4], gAwdlState->mac[5]);
}

#else

extern "C" void sheng_wifi_awdl_start(const uint8_t *) {}
extern "C" void sheng_wifi_awdl_sleep_quiesce(void) {}
extern "C" void sheng_wifi_awdl_radio_power(int) {}
extern "C" void sheng_wifi_awdl_panel_power(int) {}

#endif
