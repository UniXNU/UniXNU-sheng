/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Clean-room Apple80211 AWDL IOCTL dispatcher, MAC derivation, CN/global social
 * channel policy, infra-only peer traffic gating, Action Frame RX/TX & Service
 * TLV bridge, and synchronous sleep-quiesce logic for macOS 27 awdl0.
 * Plain C/C++ types only so both the kernel (WifiAwdl.cpp) and host ASan/UBSan
 * tests compile and exercise the exact same code. */
#ifndef SHENG_WIFI_AWDL_CORE_H
#define SHENG_WIFI_AWDL_CORE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "nw_abi.h"
#include "WifiScan.h"
#include "WifiScanResult.h"
#include "WifiAwdlIoucRing.h"

/* Self-contained Apple80211 channel/PHY bit definitions used by AWDL (compatible with WifiLink.h). */
#ifndef SHENG_WIFI_LINK_H
#define SHENG_APPLE80211_MODE_AUTO 0x01u
#define SHENG_APPLE80211_MODE_11A  0x02u
#define SHENG_APPLE80211_MODE_11B  0x04u
#define SHENG_APPLE80211_MODE_11G  0x08u
#define SHENG_APPLE80211_MODE_11N  0x10u
#define SHENG_APPLE80211_MODE_11AC 0x80u
#define SHENG_APPLE80211_MODE_11AX 0x100u
#define SHENG_APPLE80211_MODE_11BE 0x200u
#define SHENG_APPLE80211_SUPPORTED_MODES (SHENG_APPLE80211_MODE_AUTO | SHENG_APPLE80211_MODE_11A | \
    SHENG_APPLE80211_MODE_11B | SHENG_APPLE80211_MODE_11G | SHENG_APPLE80211_MODE_11N | \
    SHENG_APPLE80211_MODE_11AC | SHENG_APPLE80211_MODE_11AX | SHENG_APPLE80211_MODE_11BE)
#define SHENG_APPLE80211_C_FLAG_20MHZ  0x0002u
#define SHENG_APPLE80211_C_FLAG_2GHZ   0x0008u
#define SHENG_APPLE80211_C_FLAG_5GHZ   0x0010u
#define SHENG_APPLE80211_C_FLAG_ACTIVE 0x0080u
#define SHENG_APPLE80211_C_FLAG_6GHZ   0x2000u
#define NW_BW_20 1u
static inline uint32_t sheng_wifi_channel_number(uint32_t mhz) {
  if (mhz >= 5955u && mhz <= 7115u) return (mhz - 5950u) / 5u;
  if (mhz == 5935u) return 2u;
  if (mhz >= 4900u) return (mhz - 5000u) / 5u;
  if (mhz == 2484u) return 14u;
  if (mhz >= 2412u && mhz <= 2472u) return (mhz - 2407u) / 5u;
  return 0u;
}
static inline uint32_t sheng_wifi_channel_flags(uint32_t mhz, uint8_t bw_code) {
  (void)bw_code;
  uint32_t band = mhz >= 5925u ? SHENG_APPLE80211_C_FLAG_6GHZ
                : mhz >= 4900u ? SHENG_APPLE80211_C_FLAG_5GHZ
                : SHENG_APPLE80211_C_FLAG_2GHZ;
  return band | SHENG_APPLE80211_C_FLAG_20MHZ;
}
#endif

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__APPLE__)
#define SHENG_AWDL_DC __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_AWDL_DC
#endif

#if defined(__clang__)
#define SHENG_AWDL_NOINLINE __attribute__((noinline, minsize))
#elif defined(__GNUC__)
#define SHENG_AWDL_NOINLINE __attribute__((noinline))
#else
#define SHENG_AWDL_NOINLINE
#endif

/* Fixed Apple AWDL BSSID: 00:25:00:FF:94:73 */
static const uint8_t kShengAwdlBssid[6] SHENG_AWDL_DC = { 0x00u, 0x25u, 0x00u, 0xffu, 0x94u, 0x73u };

/* macOS 27 (26C5035r IO80211Family + wifip2pd) wire sizes & offsets. */
#define SHENG_AWDL_CAPS_BYTES               23u
#define SHENG_AWDL_CAP_AWDL_BIT             32u /* byte 4 bit 0: APPLE80211_CAP_AWDL */
#define SHENG_AWDL_CAP_NAN_BIT              72u /* byte 9 bit 0: APPLE80211_CAP_NAN (kept 0) */
#define SHENG_AWDL_VIRT_ROLE_AWDL           6u  /* APPLE80211_VIF_AWDL */
#define SHENG_AWDL_CHANSEQ_WIRE_BYTES       400u /* 0x190: apple80211_awdl_sync_channel_sequence */
#define SHENG_AWDL_ELECTION_PARAMS_BYTES    56u  /* 0x38 */
#define SHENG_AWDL_SERVICE_PARAMS_BYTES     44u  /* 0x2c: apple80211_awdl_service_params */
#define SHENG_AWDL_ADVERTISER_BYTES         44u  /* 0x2c: awdl_peer_advert_add */
#define SHENG_AWDL_PEER_SVC_REQ_HDR_BYTES   20u  /* 0x14: apple80211_peer_service_request header */
#define SHENG_AWDL_PPP_DONE_BYTES           12u  /* apple80211_awdl_ppp_done: u32, peer ether_addr at +4, 2 B pad */
#define SHENG_AWDL_ACT_FRM_HDR_BYTES        0x48u /* 72 B: apple80211_act_frm_hdr (event 0x30) */
#define SHENG_AWDL_AF_RX_MAX_BODY           (SHENG_AWDL_IOUC_MAX_PAYLOAD - SHENG_AWDL_ACT_FRM_HDR_BYTES)
#define SHENG_AWDL_PEER_TRAFFIC_BYTES       184u /* 0xb8: apple80211_awdl_peer_traffic_registration */
#define SHENG_AWDL_PEER_TRAFFIC_ADDR_OFF    0x04u /* ether_addr address (6 B) */
#define SHENG_AWDL_PEER_TRAFFIC_UID_LEN_OFF 0x0cu /* uint32_t unique_id_length */
#define SHENG_AWDL_PEER_TRAFFIC_UID_OFF     0x10u /* char unique_id[128] */
#define SHENG_AWDL_PEER_TRAFFIC_LATENCY_OFF 0x90u /* uint32_t desired_latency */
#define SHENG_AWDL_PEER_TRAFFIC_IFNAME_OFF  0x98u /* char ifname[16] */
#define SHENG_AWDL_PEER_TRAFFIC_ACTIVE_OFF  0xa8u /* uint32_t active (offset 168, verified 26C5035r) */
#define SHENG_AWDL_STATISTICS_MAX_BYTES     3752u /* 0xea8 */
#define SHENG_AWDL_PEER_DB_MAX_BYTES        11872u /* 0x2e60 */
#define SHENG_AWDL_VIRTUAL_IF_STATE_BYTES   20u   /* 0x14: apple80211_virtual_if_state */

#define SHENG_AWDL_TRAFFIC_SLOTS            16u
#define SHENG_AWDL_TRAFFIC_NAME_MAX         48u
#define SHENG_AWDL_SERVICE_TLVS_MAX         2048u
#define SHENG_AWDL_SVC_EXPAND_MAX           0x1ffu /* name/rdata expansion cap (putAsNameD2Dv1, compressAwdl) */
#define SHENG_AWDL_SYNC_TEMPLATE_MAX        512u
#define SHENG_AWDL_ADVERTISERS_MAX          8u

/* Shared & AWDL Apple80211 request codes verified against 26C5035r IO80211Family
 * (gAppleIoucIndexToString) and /usr/libexec/wifip2pd. */
enum {
  SHENG_A80211_SSID                      = 1,
  SHENG_A80211_CHANNEL                   = 4,
  SHENG_A80211_BSSID                     = 9,
  SHENG_A80211_CARD_CAPS                 = 12,
  SHENG_A80211_STATE                     = 13,
  SHENG_A80211_PHY_MODE                  = 14,
  SHENG_A80211_OP_MODE                   = 15,
  SHENG_A80211_RSSI                      = 16,
  SHENG_A80211_POWER                     = 19,
  SHENG_A80211_SUPPORTED_CHANNELS        = 27,
  SHENG_A80211_DRIVER_VERSION            = 43,
  SHENG_A80211_HARDWARE_VERSION          = 44,
  SHENG_A80211_COUNTRY_CODE              = 51,
  SHENG_A80211_PEER_DATA_STATS           = 79,
  SHENG_A80211_VIRTUAL_IF_CREATE         = 94,
  SHENG_A80211_VIRTUAL_IF_DELETE         = 95,
  SHENG_A80211_VIRTUAL_IF_ROLE           = 96,
  SHENG_A80211_VIRTUAL_IF_PARENT         = 97,

  SHENG_A80211_AWDL_SYNC_PARAMS          = 116, /* 0x74 (24 B) */
  SHENG_A80211_AWDL_SYNC_ENABLED         = 117, /* 0x75 (12 B, enabled at +8) */
  SHENG_A80211_AWDL_EXT_SM_PARAMS        = 118, /* 0x76 (20 B) */
  SHENG_A80211_AWDL_SERVICE_PARAMS       = 119, /* 0x77 (44 B) APPLE80211_IOC_AWDL_SERVICE_PARAMS */
  SHENG_A80211_AWDL_PEER_SVC_REQ         = 120, /* 0x78 (20 B + TLVs) APPLE80211_IOC_AWDL_PEER_SERVICE_REQUEST */
  SHENG_A80211_AWDL_CONT_ELECTION        = 121, /* 0x79 (8 B) */
  SHENG_A80211_AWDL_ELECTION_ID          = 122, /* 0x7a (8 B) */
  SHENG_A80211_AWDL_GUARD_TIME           = 124, /* 0x7c (8 B) */
  SHENG_A80211_AWDL_BSSID                = 125, /* 0x7d (12 B) */
  SHENG_A80211_AWDL_ELECTION_METRIC      = 126, /* 0x7e (12 B) */
  SHENG_A80211_AWDL_AW_AP_ALIGN          = 127, /* 0x7f (16 B) */
  SHENG_A80211_AWDL_SYNC_CHANSEQ         = 129, /* 0x81 (400 B) */
  SHENG_A80211_AWDL_MASTER_CHAN          = 132, /* 0x84 (8 B) */
  SHENG_A80211_AWDL_SYNC_STATE           = 134, /* 0x86 (24 B) */
  SHENG_A80211_AWDL_ELECTION_RSSI_THRESH = 135, /* 0x87 (20 B) */
  SHENG_A80211_AWDL_PRESENCE_MODE        = 136, /* 0x88 (8 B) */
  SHENG_A80211_AWDL_STRATEGY             = 148, /* 0x94 (24 B) */
  SHENG_A80211_AWDL_OOB_REQ              = 149, /* 0x95 (var) APPLE80211_IOC_AWDL_OOB_REQUEST */
  SHENG_A80211_AWDL_SYNC_TEMPLATE        = 151, /* 0x97 (var) APPLE80211_IOC_AWDL_SYNC_FRAME_TEMPLATE */
  SHENG_A80211_AWDL_ELECTION_PARAMS      = 155, /* 0x9b (56 B) */
  SHENG_A80211_GET_DEBUG_INFO            = 157, /* 0x9d APPLE80211_IOC_GET_DEBUG_INFO */
  SHENG_A80211_AWDL_SERVICES             = 162, /* 0xa2 APPLE80211_IOC_AWDL_CTL */
  SHENG_A80211_AWDL_SOCIAL_SLOTS         = 163, /* 0xa3 (8 B) */
  SHENG_A80211_AWDL_PEER_TRAFFIC         = 164, /* 0xa4 (184 B) APPLE80211_IOC_AWDL_PEER_TRAFFIC_REGISTRATION */
  SHENG_A80211_AWDL_BTLE_STATE           = 202, /* 0xca (28 B) */
  SHENG_A80211_AWDL_PEER_DB              = 203, /* 0xcb (up to 11872 B) */
  SHENG_A80211_AWDL_SEC_MASTER_CHAN      = 205, /* 0xcd (8 B) */
  SHENG_A80211_CHANNELS_INFO             = 207, /* 0xcf (10016 B) */
  SHENG_A80211_AWDL_AF_TX_MODE           = 208, /* 0xd0 (8 B) */
  SHENG_A80211_AWDL_OPER_MODE            = 217, /* 0xd9 (8 B) */
  SHENG_A80211_AWDL_ENCRYPTION_TYPE      = 220, /* 0xdc (8 B) */
  SHENG_A80211_AWDL_STATISTICS           = 223, /* 0xdf (up to 3752 B) */
  SHENG_A80211_AWDL_OOB_AUTO_REQ         = 225, /* 0xe1 (var) APPLE80211_IOC_AWDL_OOB_AUTO_REQUEST */
  SHENG_A80211_AWDL_ADVERTISERS          = 229, /* 0xe5 (44 B) APPLE80211_IOC_AWDL_AWDL_ADVERTISERS */
  SHENG_A80211_AWDL_TX_ACTION            = 229, /* compat alias for 229 */
  SHENG_A80211_RESET_CHIP                = 239, /* 0xef APPLE80211_IOC_RESET_CHIP */
  SHENG_A80211_AWDL_PREF_CHANNELS        = 244, /* 0xf4 (12 B) */
  SHENG_A80211_HW_SUPPORTED_CHANS        = 254, /* 0xfe */

  SHENG_A80211_LLW_IF_CREATE             = 293, /* 0x125 (llw0 - unsupported, stays on awdl0) */
  SHENG_A80211_AWDL_OOB_SEC_PAYLOAD      = 342, /* 0x156 APPLE80211_IOC_AWDL_OOB_SEC_PAYLOAD_REQUEST */
  SHENG_A80211_AWDL_LOW_LATENCY_STATS    = 343, /* 0x157 APPLE80211_IOC_AWDL_LOW_LATENCY_STATISTICS */
  SHENG_A80211_LOW_LATENCY_STATS         = 364, /* 0x16c APPLE80211_IOC_LOWLATENCY_STATISTICS */
  SHENG_A80211_DISPLAY_STATE             = 365, /* 0x16d APPLE80211_IOC_DISPLAY_STATE */
  SHENG_A80211_USERSPACE_P2P_OPTIONS     = 389, /* 0x185 (16 B) APPLE80211_IOC_USERSPACE_P2P_OPTIONS */
  SHENG_A80211_AWDL_UPDATE_SVC_COUNT     = 395, /* 0x18b APPLE80211_IOC_AWDL_UPDATE_SERVICE_COUNT */
  SHENG_A80211_P2P_COEX_PROTECTION       = 414, /* 0x19e APPLE80211_IOC_P2P_COEX_PROTECTION */
  SHENG_A80211_AWDL_PEER_PRESENCE        = 415, /* 0x19f APPLE80211_IOC_POST_PRESENCE_DONE */
  SHENG_A80211_AWDL_MI_BITMAP            = 416, /* 0x1a0 (8 B) APPLE80211_IOC_AWDL_MI_BITMAP */
  SHENG_A80211_AWDL_PEER_SVC_NOTIFY      = 417, /* 0x1a1 APPLE80211_IOC_AWDL_UMI_TX_PEER */
  SHENG_A80211_AWDL_PEER_PARAMS          = 419, /* 0x1a3 APPLE80211_IOC_LTE_RESTRICTED_CHANNELS */
  SHENG_A80211_AWDL_CONFIG               = 432, /* 0x1b0 APPLE80211_IOC_AWDL_CONFIG */
  SHENG_A80211_AWDL_GATEWAY_MAC          = 450, /* 0x1c2 APPLE80211_IOC_GATEWAY_ADDRESS */
  SHENG_A80211_AWDL_CHAN_MAP             = 466, /* 0x1d2 APPLE80211_IOC_ACTIVE_SOCKETS */
  SHENG_A80211_AWDL_MAC_IN_USE           = 495, /* 0x1ef APPLE80211_IOC_AWDL_MAC_ADDRESS_IN_USE */
  SHENG_A80211_WOW_LPAS_CONFIG           = 496, /* 0x1f0 APPLE80211_IOC_WOW_LPAS_CONFIG */
  SHENG_A80211_VIRTUAL_IF_STATE          = 503, /* 0x1f7 (20 B) APPLE80211_IOC_VIRTUAL_IF_STATE */
  SHENG_A80211_AWDL_DYNAMIC_SDB          = 558, /* 0x22e APPLE80211_IOC_SDB_ENABLE */
  SHENG_A80211_HAS_BATTERY               = 566, /* 0x236 APPLE80211_IOC_HAS_BATTERY */
  SHENG_A80211_AWDL_VHT_CAP              = 570, /* 0x23a APPLE80211_IOC_HE_CAPABILITY */
  SHENG_A80211_P2P_DEVICE_CAP            = 573, /* 0x23d APPLE80211_IOC_P2P_DEVICE_CAPABILITY */
  SHENG_A80211_POWER_STATUS              = 598, /* 0x256 APPLE80211_IOC_POWER_STATUS */
  SHENG_A80211_P2P_STATE                 = 605, /* 0x25d APPLE80211_IOC_P2P_STATE */
};

/* Apple80211 APPLE80211_IOC_AWDL_OPER_MODE (217) enum values verified against
 * macOS 27.3 IO80211AWDLPeerManager::setAwdlOperatingMode (awdlOperModeDesc)
 * and /usr/libexec/wifip2pd (suspend -> 2, resume -> 0). */
enum {
  SHENG_AWDL_OPER_MODE_AUTO      = 0u,
  SHENG_AWDL_OPER_MODE_MANUAL    = 1u,
  SHENG_AWDL_OPER_MODE_SUSPENDED = 2u,
};

/* Apple80211 event codes posted for "awdl0". */
enum {
  SHENG_A80211_EV_POWER_CHANGED    = 1,
  SHENG_A80211_EV_LINK_CHANGED     = 4,
  SHENG_A80211_EV_COUNTRY_CODE     = 11,
  SHENG_A80211_EV_AWDL_SYNC_STATE  = 46, /* 0x2e */
  SHENG_A80211_EV_AWDL_AF_RX       = 48, /* 0x30: postAFToP2pd (0x48-byte hdr + AF body) */
  SHENG_A80211_EV_DRIVER_AVAILABLE = 55, /* 0x37 */
  SHENG_A80211_EV_MAC_CHANGED      = 59,
  SHENG_A80211_EV_AWDL_CHAN_SEQ    = 195,
};

/* Traffic registration classification for PEER_TRAFFIC_REGISTRATION (164). */
enum {
  SHENG_AWDL_TRAFFIC_OPPORTUNISTIC  = 0u, /* e.g. Fast AWDL Discovery, Assisted Discovery */
  SHENG_AWDL_TRAFFIC_EXPLICIT_AWDL  = 1u, /* e.g. AirDrop, Sidecar, Rapport, Remote Camera */
  SHENG_AWDL_TRAFFIC_INFRA_SUPPRESS = 2u, /* e.g. Active AirPlay over Infrastructure, Media Playing */
};

/* Exact 0x48-byte struct apple80211_act_frm_hdr verified against 26C5035r
 * IO80211AWDLPeerManager::postAFToP2pd / updateAFStats / addAWDLPeer and
 * /usr/libexec/wifip2pd AWDLActionFrame.Header.init(raw:). */
struct sheng_awdl_act_frm_hdr {
  uint8_t  mac_address[6];      /* +0x00: peer source MAC */
  uint8_t  bssid[6];            /* +0x06: AWDL BSSID (00:25:00:ff:94:73) */
  uint32_t channel_version;     /* +0x0c: apple80211_channel.version = 1 */
  uint32_t channel;             /* +0x10: channel number (6, 44, 149, ...) */
  uint32_t channel_flags;       /* +0x14: apple80211_channel.flags (2GHZ/5GHZ | 20MHZ) */
  uint32_t flags;               /* +0x18: header flags */
  uint32_t dwell_time;          /* +0x1c: dwell time */
  uint32_t lifetime;            /* +0x20: lifetime */
  uint32_t token;               /* +0x24: token */
  uint32_t rate;                /* +0x28: PHY rate (kbps, e.g. 6000) */
  int32_t  rssi;                /* +0x2c: signed dBm RSSI (non-zero) */
  uint32_t mactime;             /* +0x30: low 32 bits of rx_ts_us */
  uint32_t pad0;                /* +0x34: alignment pad */
  uint64_t tsf;                 /* +0x38: 64-bit TSF / rx_ts_us */
  int32_t  chain_rssi_present;  /* +0x40: >= 0 required by wifip2pd (0 = absent) */
  int32_t  chain_rssi;          /* +0x44: per-chain RSSI (0 when absent) */
};

/* Bounded membership check on small __DATA_CONST tables (avoids sparse jump tables in __TEXT). */
static inline SHENG_AWDL_NOINLINE int sheng_awdl_in_u16_list(int32_t v, const uint16_t *arr, size_t n) {
  if (v < 0 || v > 65535) return 0;
  for (size_t i = 0u; i < n; i++) {
    if ((int32_t)arr[i] == v) return 1;
  }
  return 0;
}

/* Genuine NAN (Wi-Fi Aware) IOCTLs on 26C5035r (verified from gAppleIoucIndexToString).
 * Notably excludes 293 (LLW_IF_CREATE), 364/365 (LOWLATENCY/DISPLAY_STATE),
 * 389 (USERSPACE_P2P_OPTIONS), and 395 (AWDL_UPDATE_SERVICE_COUNT). */
static inline SHENG_AWDL_NOINLINE int sheng_awdl_is_nan_ioctl(int32_t req_type) {
  static const uint16_t kNanExtra[] SHENG_AWDL_DC = {
    355u, 366u, 367u,
    385u, 398u, 400u, 401u,
    412u, 413u, 420u,
    553u, 554u, 555u, 556u, 559u,
    567u, 569u, 577u, 579u, 580u,
    581u, 583u, 594u, 595u, 597u,
  };
  if (req_type == SHENG_A80211_LLW_IF_CREATE) return 0;
  if (req_type >= 268 && req_type <= 335) return 1;
  return sheng_awdl_in_u16_list(req_type, kNanExtra, sizeof(kNanExtra) / sizeof(kNanExtra[0]));
}

/* Identical derivation rule to Ath12kWifi nw_p2p_derive_mac(primary_mac, 1, out_mac):
 * guarantees a valid locally-administered unicast MAC distinct from primary en0. */
static inline void sheng_awdl_derive_mac(const uint8_t primary_mac[6], uint8_t out_mac[6]) {
  memcpy(out_mac, primary_mac, 6u);
  out_mac[0] = (uint8_t)(((primary_mac[0] ^ 0x04u) & 0xfcu) | 0x02u);
}

static inline SHENG_AWDL_NOINLINE uint16_t sheng_awdl_chan_to_freq_mhz(uint8_t ch) {
  if (ch >= 1u && ch <= 13u) return (uint16_t)(2407u + (uint16_t)ch * 5u);
  if (ch == 36u || ch == 40u || ch == 44u || ch == 48u ||
      ch == 149u || ch == 153u || ch == 157u || ch == 161u || ch == 165u) {
    return (uint16_t)(5000u + (uint16_t)ch * 5u);
  }
  return 0u;
}

static inline int sheng_awdl_cc_is_alpha2(const char cc[3]) {
  return cc &&
         cc[0] >= 'A' && cc[0] <= 'Z' &&
         cc[1] >= 'A' && cc[1] <= 'Z';
}

static inline SHENG_AWDL_NOINLINE int sheng_awdl_cc_is_eu_jp(const char cc[3]) {
  static const char kEuJp[][3] SHENG_AWDL_DC = {
    "AT", "BE", "CH", "CZ", "DE", "DK", "ES", "EU", "FI", "FR",
    "GB", "GR", "HU", "IE", "IT", "JP", "KR", "NL", "NO", "PL",
    "PT", "RO", "SE",
  };
  if (!sheng_awdl_cc_is_alpha2(cc)) return 0;
  for (size_t i = 0; i < sizeof(kEuJp) / sizeof(kEuJp[0]); i++) {
    if (cc[0] == kEuJp[i][0] && cc[1] == kEuJp[i][1]) return 1;
  }
  return 0;
}

static inline char sheng_awdl_tolower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

/* Bounded case-insensitive substring search (no libc dependency, no __TEXT literals). */
static inline SHENG_AWDL_NOINLINE int sheng_awdl_contains_ci(const char *hay, size_t hay_len, const char *needle) {
  if (!hay || !needle || needle[0] == '\0') return 0;
  size_t nlen = 0u;
  while (needle[nlen] != '\0') nlen++;
  if (nlen > hay_len) return 0;
  for (size_t i = 0; i + nlen <= hay_len; i++) {
    size_t j = 0u;
    while (j < nlen && sheng_awdl_tolower(hay[i + j]) == sheng_awdl_tolower(needle[j])) j++;
    if (j == nlen) return 1;
  }
  return 0;
}

/* Classify PEER_TRAFFIC_REGISTRATION (164) unique_id strings:
 * - INFRA_SUPPRESS: infra-only AirPlay/Media/CarPlay/FaceTime/WiFiCall/CATS
 *   transactions that must NEVER wake awdl0 and suppress opportunistic AWDL.
 * - EXPLICIT_AWDL: AirDrop, Sidecar, Rapport, Remote Camera/Screen, RTMode, etc.
 * - OPPORTUNISTIC: Fast AWDL Discovery, Assisted Discovery, etc. */
static inline SHENG_AWDL_NOINLINE uint8_t sheng_awdl_classify_traffic(const char *uid, size_t uid_len) {
  static const char kInfraTags[][36] SHENG_AWDL_DC = {
    "active airplay over infrastructure",
    "airplay over infrastructure",
    "airplay sink mode",
    "media playing",
    "active wifi call",
    "disable awdl",
    "carplay",
    "facetime",
    "catspolicy",
    "airplay",
    "media",
  };
  static const char kExplicitTags[][28] SHENG_AWDL_DC = {
    "airdrop",
    "sidecar",
    "rapport",
    "rtmode",
    "remote camera",
    "remote screen",
    "universalcontrol",
    "devicetodevicemigration",
    "macvirtualdisplay",
    "continuity",
    "timesync",
    "avconference",
    "edgekit",
  };
  for (size_t i = 0; i < sizeof(kInfraTags) / sizeof(kInfraTags[0]); i++) {
    if (sheng_awdl_contains_ci(uid, uid_len, kInfraTags[i])) {
      return (uint8_t)SHENG_AWDL_TRAFFIC_INFRA_SUPPRESS;
    }
  }
  for (size_t i = 0; i < sizeof(kExplicitTags) / sizeof(kExplicitTags[0]); i++) {
    if (sheng_awdl_contains_ci(uid, uid_len, kExplicitTags[i])) {
      return (uint8_t)SHENG_AWDL_TRAFFIC_EXPLICIT_AWDL;
    }
  }
  return (uint8_t)SHENG_AWDL_TRAFFIC_OPPORTUNISTIC;
}

/* Build the exact 0x48-byte apple80211_act_frm_hdr + raw action_body payload for
 * event 0x30 (48, postAFToP2pd). Returns 1 on success, 0 on invalid/oversized input. */
static inline int sheng_awdl_build_af_rx_event(const struct nw_wifi_awdl_action_meta *meta,
                                               const uint8_t *action_body,
                                               size_t len,
                                               uint8_t *out_buf,
                                               size_t out_cap,
                                               size_t *out_len) {
  if (!meta || !action_body || !out_buf || !out_len) return 0;
  if (len < 16u || len > SHENG_AWDL_AF_RX_MAX_BODY) return 0;
  if (SHENG_AWDL_ACT_FRM_HDR_BYTES + len > out_cap) return 0;
  /* Match IO80211AWDLPeerManager::actionFrameHasCorrectOUI (0x7f 00 17 f2 08 ver!=0). */
  if (action_body[0] != 0x7fu || action_body[1] != 0x00u ||
      action_body[2] != 0x17u || action_body[3] != 0xf2u ||
      action_body[4] != 0x08u || action_body[5] == 0x00u) {
    return 0;
  }

  struct sheng_awdl_act_frm_hdr hdr;
  memset(&hdr, 0, sizeof(hdr));
  memcpy(hdr.mac_address, meta->src_mac, 6u);
  uint8_t bssid_or = (uint8_t)(meta->bssid[0] | meta->bssid[1] | meta->bssid[2] |
                               meta->bssid[3] | meta->bssid[4] | meta->bssid[5]);
  memcpy(hdr.bssid, bssid_or ? meta->bssid : kShengAwdlBssid, 6u);

  uint32_t freq = meta->freq_mhz;
  uint32_t ch = freq ? sheng_wifi_channel_number(freq) : 0u;
  uint32_t ch_flags = freq ? sheng_wifi_channel_flags(freq, NW_BW_20) : 0u;
  if (ch == 0u || (ch_flags & (SHENG_APPLE80211_C_FLAG_2GHZ | SHENG_APPLE80211_C_FLAG_5GHZ)) == 0u) {
    freq = 2437u;
    ch = 6u;
    ch_flags = SHENG_APPLE80211_C_FLAG_2GHZ | SHENG_APPLE80211_C_FLAG_20MHZ;
  }
  hdr.channel_version = 1u;
  hdr.channel = ch;
  hdr.channel_flags = ch_flags;
  hdr.flags = 0u;
  hdr.dwell_time = 0u;
  hdr.lifetime = 0u;
  hdr.token = 0u;
  hdr.rate = 6000u;
  hdr.rssi = (meta->rssi_dbm != 0) ? (int32_t)meta->rssi_dbm : -50;
  hdr.mactime = (uint32_t)(meta->rx_ts_us & 0xffffffffu);
  hdr.pad0 = 0u;
  hdr.tsf = meta->rx_ts_us;
  hdr.chain_rssi_present = 0;
  hdr.chain_rssi = 0;

  memcpy(out_buf, &hdr, SHENG_AWDL_ACT_FRM_HDR_BYTES);
  memcpy(out_buf + SHENG_AWDL_ACT_FRM_HDR_BYTES, action_body, len);
  *out_len = SHENG_AWDL_ACT_FRM_HDR_BYTES + len;
  return 1;
}

/* Country-aware social channel schedule matching Ath12kWifi nw_awdl_proto.c:
 * - CN: ch 6 + ch 149 (master 149, secondary 6)
 * - EU/JP: ch 6 + ch 44 (master 44, secondary 6)
 * - US/CA: ch 6 + ch 44 + ch 149 (master 44, secondary 149)
 * - XX / World default: ch 6 + ch 149 + ch 44 (master 149, secondary 6) */
static inline SHENG_AWDL_NOINLINE void sheng_awdl_country_defaults(const char cc[3],
                                               uint32_t *master_ch,
                                               uint32_t *sec_ch,
                                               uint8_t chanseq[16],
                                               uint16_t freqs_mhz[16]) {
  uint8_t seq[16];
  memset(seq, 0, sizeof(seq));
  uint32_t m = 149u;
  uint32_t s = 6u;
  if (sheng_awdl_cc_is_alpha2(cc) && cc[0] == 'C' && cc[1] == 'N') {
    m = 149u;
    s = 6u;
    seq[0] = 149u;
    seq[2] = 149u;
    seq[8] = 6u;
    seq[10] = 149u;
  } else if (sheng_awdl_cc_is_eu_jp(cc)) {
    m = 44u;
    s = 6u;
    seq[0] = 44u;
    seq[2] = 44u;
    seq[8] = 6u;
    seq[10] = 44u;
  } else if (sheng_awdl_cc_is_alpha2(cc) &&
             ((cc[0] == 'U' && cc[1] == 'S') || (cc[0] == 'C' && cc[1] == 'A'))) {
    m = 44u;
    s = 149u;
    seq[0] = 44u;
    seq[2] = 149u;
    seq[8] = 6u;
    seq[10] = 149u;
  } else {
    m = 149u;
    s = 6u;
    seq[0] = 149u;
    seq[2] = 44u;
    seq[8] = 6u;
    seq[10] = 149u;
  }
  if (master_ch) *master_ch = m;
  if (sec_ch) *sec_ch = s;
  if (chanseq) memcpy(chanseq, seq, sizeof(seq));
  if (freqs_mhz) {
    for (size_t i = 0; i < 16u; i++) freqs_mhz[i] = sheng_awdl_chan_to_freq_mhz(seq[i]);
  }
}

struct sheng_awdl_traffic_entry {
  uint8_t in_use;
  uint8_t kind; /* SHENG_AWDL_TRAFFIC_* */
  uint8_t peer_mac[6];
  char    name[SHENG_AWDL_TRAFFIC_NAME_MAX];
};

struct sheng_awdl_ioctl_state {
  uint8_t mac[6];
  char country_code[3];
  uint8_t country_explicit;
  uint8_t power_on;
  uint8_t power_before_sleep;
  uint8_t sleeping;
  uint8_t sync_enabled;
  uint8_t sync_requested;
  uint8_t btle_state;
  uint8_t custom_chanseq;
  uint8_t custom_master_chan;
  uint8_t mac_in_use;
  uint8_t chanseq[16];
  uint32_t oper_mode;
  uint32_t election_id;
  uint32_t election_metric;
  uint32_t guard_time;
  uint32_t presence_mode;
  uint32_t strategy;
  uint32_t master_chan;
  uint32_t sec_master_chan;
  uint32_t social_slots;
  uint32_t af_tx_mode;
  uint32_t encryption_type;
  uint32_t peer_traffic_active;     /* active AWDL-requiring (explicit + opportunistic) */
  uint32_t explicit_awdl_active;    /* active explicit AWDL transfers (AirDrop/Sidecar/Rapport) */
  uint32_t infra_airplay_active;    /* active infra-only transactions (AirPlay/Media Playing) */
  uint32_t active_service_count;    /* active local service TLVs from IOCTL 120 */
  uint32_t active_advertiser_count; /* active peer advertisers from IOCTL 229 */
  uint32_t userspace_service_count; /* count from IOCTL 395 */
  uint32_t mi_bitmap;
  uint64_t p2p_options_flags;
  uint32_t sleep_acks;
  uint32_t nan_rejects;
  uint32_t unknown_ioctls;
  uint16_t sync_template_len;
  uint8_t sync_template[SHENG_AWDL_SYNC_TEMPLATE_MAX];
  uint16_t service_tlvs_len;
  uint8_t service_tlvs[SHENG_AWDL_SERVICE_TLVS_MAX];
  uint8_t service_tlvs_scratch[SHENG_AWDL_SERVICE_TLVS_MAX];
  uint16_t service_params_len;
  uint8_t service_params[SHENG_AWDL_SERVICE_PARAMS_BYTES];
  uint16_t service_sui;  /* 0x06 SUI: IOCTL 119 sets it, each local 0x02 IOCTL 120 adds one (updateLocalRequests) */
  uint8_t svc_name[SHENG_AWDL_SVC_EXPAND_MAX];   /* expanded record name (on-air encoding scratch) */
  uint8_t svc_value[SHENG_AWDL_SVC_EXPAND_MAX];  /* expanded PTR/SRV target (on-air encoding scratch) */
  uint8_t advertisers[SHENG_AWDL_ADVERTISERS_MAX][6];
  uint8_t advertiser_used[SHENG_AWDL_ADVERTISERS_MAX];
  uint16_t peer_traffic_len;
  uint8_t peer_traffic_blob[SHENG_AWDL_PEER_TRAFFIC_BYTES];
  struct sheng_awdl_traffic_entry traffic[SHENG_AWDL_TRAFFIC_SLOTS];
};

struct sheng_awdl_ops {
  void *ctx;
  int (*configure)(void *ctx, int enable, uint32_t oper_mode, const uint8_t *mac);
  int (*set_chanseq)(void *ctx, const uint16_t *freqs_mhz, size_t count);
  void (*status_get)(void *ctx, struct nw_wifi_awdl_status *out);
  void (*country_get)(void *ctx, char cc[3]);
  void (*sleep_quiesce)(void *ctx);
  void (*post_event)(void *ctx, uint32_t code, const void *payload, size_t len);
  void (*set_link)(void *ctx, int up);
  void (*wake_worker)(void *ctx);
  int (*tx_action)(void *ctx, const uint8_t *dst_mac, uint32_t freq_mhz,
                   const uint8_t *action_body, size_t len);
  int (*set_service_tlvs)(void *ctx, const uint8_t *tlvs, size_t len);
  /* APPLE80211_IOC_POST_PRESENCE_DONE: wifip2pd has posted this peer (see struct sheng_awdl_nodes). */
  void (*presence_done)(void *ctx, const uint8_t mac[6]);
};

/* ---- IPv6 neighbours on awdl0 ----
 * awdl0 carries IFEF_IPV6_ND6ALT, so XNU sends no neighbour solicitation and drops advertisements there
 * (bsd/netinet6/nd6_nbr.c): a peer's fe80:: address only becomes reachable once the driver calls
 * ifnet_notice_node_presence, and packets to it wait in the neighbour entry until then.
 * wifip2pd reports every peer it has posted with APPLE80211_IOC_POST_PRESENCE_DONE (415). Such a peer is announced
 * to the stack, withdrawn while the driver's peer table no longer lists it (only after the table has listed it once),
 * announced again when it comes back, and forgotten when AWDL goes down or the system sleeps.
 * Pure state: the caller takes the events and calls the KPIs outside its locks. */
#define SHENG_AWDL_MAX_NODES       16u
#define SHENG_AWDL_MAX_NODE_EVENTS 32u
enum { SHENG_AWDL_NODE_PRESENT = 1, SHENG_AWDL_NODE_ABSENT = 2 };

struct sheng_awdl_node_event {
  uint8_t kind; /* SHENG_AWDL_NODE_* */
  uint8_t mac[6];
  int8_t rssi;
};

struct sheng_awdl_node {
  uint8_t in_use;
  uint8_t announced; /* presence currently given to the stack */
  uint8_t seen;      /* listed by the driver since wifip2pd posted it */
  int8_t rssi;
  uint8_t mac[6];
  uint32_t serial;   /* posting order: the oldest entry is replaced when the table is full */
};

struct sheng_awdl_nodes {
  struct sheng_awdl_node node[SHENG_AWDL_MAX_NODES];
  struct sheng_awdl_node_event events[SHENG_AWDL_MAX_NODE_EVENTS];
  uint32_t event_count;
  uint32_t event_drops;
  uint32_t serial;
};

static inline void sheng_awdl_nodes_init(struct sheng_awdl_nodes *n) {
  if (n) memset(n, 0, sizeof(*n));
}

static inline void sheng_awdl_nodes_push(struct sheng_awdl_nodes *n, uint8_t kind, const uint8_t mac[6], int8_t rssi) {
  if (n->event_count >= SHENG_AWDL_MAX_NODE_EVENTS) {
    n->event_drops++;
    return;
  }
  struct sheng_awdl_node_event *e = &n->events[n->event_count++];
  e->kind = kind;
  memcpy(e->mac, mac, 6);
  e->rssi = rssi;
}

static inline void sheng_awdl_nodes_clear(struct sheng_awdl_nodes *n) {
  if (!n) return;
  for (size_t i = 0; i < SHENG_AWDL_MAX_NODES; i++) {
    struct sheng_awdl_node *e = &n->node[i];
    if (e->in_use && e->announced) sheng_awdl_nodes_push(n, SHENG_AWDL_NODE_ABSENT, e->mac, e->rssi);
    memset(e, 0, sizeof(*e));
  }
}

static inline void sheng_awdl_nodes_ppp_done(struct sheng_awdl_nodes *n, const uint8_t mac[6]) {
  if (!n || !mac) return;
  struct sheng_awdl_node *e = NULL;
  for (size_t i = 0; i < SHENG_AWDL_MAX_NODES && !e; i++) {
    if (n->node[i].in_use && memcmp(n->node[i].mac, mac, 6) == 0) e = &n->node[i];
  }
  if (!e) {
    for (size_t i = 0; i < SHENG_AWDL_MAX_NODES && !e; i++) {
      if (!n->node[i].in_use) e = &n->node[i];
    }
    if (!e) {
      e = &n->node[0];
      for (size_t i = 1; i < SHENG_AWDL_MAX_NODES; i++) {
        if (n->node[i].serial < e->serial) e = &n->node[i];
      }
      if (e->announced) sheng_awdl_nodes_push(n, SHENG_AWDL_NODE_ABSENT, e->mac, e->rssi);
    }
    memset(e, 0, sizeof(*e));
    e->in_use = 1u;
    memcpy(e->mac, mac, 6);
    e->serial = ++n->serial;
  }
  if (!e->announced) {
    e->announced = 1u;
    sheng_awdl_nodes_push(n, SHENG_AWDL_NODE_PRESENT, e->mac, e->rssi);
  }
}

static inline void sheng_awdl_nodes_update(struct sheng_awdl_nodes *n, const struct nw_wifi_awdl_status *s) {
  if (!n) return;
  if (!s || !s->enabled) {
    sheng_awdl_nodes_clear(n);
    return;
  }
  const size_t count = s->peer_count < NW_WIFI_AWDL_MAX_PEERS ? s->peer_count : NW_WIFI_AWDL_MAX_PEERS;
  for (size_t i = 0; i < SHENG_AWDL_MAX_NODES; i++) {
    struct sheng_awdl_node *e = &n->node[i];
    if (!e->in_use) continue;
    const struct nw_wifi_awdl_peer_info *listed = NULL;
    for (size_t j = 0; j < count && !listed; j++) {
      if (memcmp(s->peers[j].mac, e->mac, 6) == 0) listed = &s->peers[j];
    }
    if (listed) {
      e->rssi = listed->rssi_dbm;
      e->seen = 1u;
      if (!e->announced) {
        e->announced = 1u;
        sheng_awdl_nodes_push(n, SHENG_AWDL_NODE_PRESENT, e->mac, e->rssi);
      }
    } else if (e->seen && e->announced) {
      e->announced = 0u;
      sheng_awdl_nodes_push(n, SHENG_AWDL_NODE_ABSENT, e->mac, e->rssi);
    }
  }
}

static inline uint32_t sheng_awdl_nodes_take_events(struct sheng_awdl_nodes *n, struct sheng_awdl_node_event *out,
                                                    uint32_t cap) {
  if (!n || !out || cap == 0u) return 0u;
  const uint32_t take = n->event_count < cap ? n->event_count : cap;
  memcpy(out, n->events, take * sizeof(*out));
  memmove(n->events, n->events + take, (n->event_count - take) * sizeof(*out));
  n->event_count -= take;
  return take;
}

/* Error numbers passed by caller so host (Darwin/Linux) and XNU stay ABI-exact. */
struct sheng_awdl_errnos {
  int err_inval;
  int err_opnotsupp;
};

static inline void sheng_awdl_state_init(struct sheng_awdl_ioctl_state *st, const uint8_t primary_mac[6]) {
  memset(st, 0, sizeof(*st));
  sheng_awdl_derive_mac(primary_mac, st->mac);
  st->country_code[0] = 'X';
  st->country_code[1] = 'X';
  st->country_code[2] = '\0';
  st->power_on = 1u;
  st->power_before_sleep = 1u;
  st->sleeping = 0u;
  st->sync_enabled = 0u;
  st->sync_requested = 0u;
  st->oper_mode = SHENG_AWDL_OPER_MODE_AUTO;
  st->election_id = 0u;
  st->election_metric = 60u;
  st->presence_mode = 4u;
  st->social_slots = 1u;
  sheng_awdl_country_defaults(st->country_code, &st->master_chan, &st->sec_master_chan, st->chanseq, NULL);
}

static inline void sheng_awdl_recount_traffic(struct sheng_awdl_ioctl_state *st) {
  uint32_t awdl = 0u, expl = 0u, infra = 0u;
  for (size_t i = 0; i < SHENG_AWDL_TRAFFIC_SLOTS; i++) {
    if (!st->traffic[i].in_use) continue;
    if (st->traffic[i].kind == SHENG_AWDL_TRAFFIC_INFRA_SUPPRESS) {
      infra++;
    } else {
      awdl++;
      if (st->traffic[i].kind == SHENG_AWDL_TRAFFIC_EXPLICIT_AWDL) expl++;
    }
  }
  st->peer_traffic_active = awdl;
  st->explicit_awdl_active = expl;
  st->infra_airplay_active = infra;
}

static inline SHENG_AWDL_NOINLINE void sheng_awdl_clear_traffic_and_services(struct sheng_awdl_ioctl_state *st,
                                                         const struct sheng_awdl_ops *ops,
                                                         int clear_services,
                                                         int preserve_infra) {
  if (preserve_infra) {
    for (size_t i = 0; i < SHENG_AWDL_TRAFFIC_SLOTS; i++) {
      if (st->traffic[i].in_use && st->traffic[i].kind != SHENG_AWDL_TRAFFIC_INFRA_SUPPRESS) {
        memset(&st->traffic[i], 0, sizeof(st->traffic[i]));
      }
    }
    sheng_awdl_recount_traffic(st);
  } else {
    memset(st->traffic, 0, sizeof(st->traffic));
    st->peer_traffic_active = 0u;
    st->explicit_awdl_active = 0u;
    st->infra_airplay_active = 0u;
  }
  memset(st->advertisers, 0, sizeof(st->advertisers));
  memset(st->advertiser_used, 0, sizeof(st->advertiser_used));
  st->active_advertiser_count = 0u;
  st->userspace_service_count = 0u;
  if (clear_services) {
    st->service_tlvs_len = 0u;
    st->active_service_count = 0u;
    st->service_params_len = 0u;
    st->service_sui = 0u;
    if (ops && ops->set_service_tlvs) (void)ops->set_service_tlvs(ops->ctx, NULL, 0u);
  }
}

static inline int sheng_awdl_is_zero_mac(const uint8_t mac[6]) {
  return (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) == 0u;
}

static inline SHENG_AWDL_NOINLINE void sheng_awdl_traffic_update(struct sheng_awdl_ioctl_state *st,
                                             const char *uid, size_t uid_len,
                                             const uint8_t peer_mac[6],
                                             int active) {
  char norm[SHENG_AWDL_TRAFFIC_NAME_MAX];
  memset(norm, 0, sizeof(norm));
  size_t copy = uid_len < (sizeof(norm) - 1u) ? uid_len : (sizeof(norm) - 1u);
  for (size_t i = 0; i < copy && uid[i] != '\0'; i++) {
    norm[i] = sheng_awdl_tolower(uid[i]);
  }
  const int zero_mac = sheng_awdl_is_zero_mac(peer_mac);
  const uint8_t kind = sheng_awdl_classify_traffic(uid, uid_len);

  /* Search for existing slot matching (name, peer_mac). */
  int found = -1;
  int free_slot = -1;
  for (size_t i = 0; i < SHENG_AWDL_TRAFFIC_SLOTS; i++) {
    if (!st->traffic[i].in_use) {
      if (free_slot < 0) free_slot = (int)i;
      continue;
    }
    if (strcmp(st->traffic[i].name, norm) == 0 &&
        (memcmp(st->traffic[i].peer_mac, peer_mac, 6u) == 0 ||
         (!active && zero_mac))) {
      found = (int)i;
      if (active) break;
      st->traffic[i].in_use = 0u;
    }
  }

  if (active) {
    int slot = (found >= 0) ? found : free_slot;
    if (slot < 0) slot = 0; /* bounded overwrite of oldest slot if saturated */
    st->traffic[slot].in_use = 1u;
    st->traffic[slot].kind = kind;
    memcpy(st->traffic[slot].peer_mac, peer_mac, 6u);
    memcpy(st->traffic[slot].name, norm, sizeof(norm));
  }
  sheng_awdl_recount_traffic(st);
}

/* Count valid AWDL TLVs ([u8 type, u16le len, val[len]]) inside a packed buffer. */
static inline uint32_t sheng_awdl_count_tlvs(const uint8_t *buf, size_t len) {
  uint32_t count = 0u;
  size_t off = 0u;
  while (off + 3u <= len) {
    uint16_t tlen = (uint16_t)((uint16_t)buf[off + 1u] | ((uint16_t)buf[off + 2u] << 8));
    if (off + 3u + tlen > len) break;
    count++;
    off += 3u + tlen;
  }
  return count;
}

/* ---- On-air service records (26C5035r IO80211ServiceRequestDescriptor / IO80211AWDLPeerManager) ----
 * wifip2pd hands IOCTL 120 0x02 records as keyLen u16 | key | valLen u16 | fragOff u16 (0) | value, where
 * key = name | 00 | rrtype | 01 and names use the D2D two-byte codes (_v1_labels). The kernel never sends that:
 * initWithUserAddress expands the codes (putAsNameD2Dv1), compressAwdl re-compresses with the AWDL dictionary
 * (_awdl_labels: first match in table order, stop at the first 00) and copyData writes
 *   02 | len | nameLen u16 (n + 1) | name (n, no terminator) | rrtype | rdlen u16 | 00 00 | rdata.
 * PTR rdata and SRV targets (after priority/weight/port) are re-compressed the same way; other rdata is copied.
 * buildServiceResponseTlvs sends PTRs, then SRVs, then TXTs, only for names containing airplay/raop/airdrop
 * (validRecordForBonjourOffload); an ip6.arpa PTR is kept apart and sent as the ARPA TLV (0x10: 03 | rdata);
 * 0x01 records never go on air. buildServiceParamTlv sends the SUI and the SSTH bitmap that updateSSTH builds
 * from the CRC-8 (poly 0x07, init 0) of every queued 0x02 record's expanded name. The Mac's wifip2pd rejects a
 * whole frame whose 0x02 is in any other layout. */
struct sheng_awdl_svc_label {
  uint16_t code;
  uint8_t len;
  const uint8_t *bytes;
};

static const uint8_t kShengAwdlLblAirplayTcp[] SHENG_AWDL_DC = {8, '_', 'a', 'i', 'r', 'p', 'l', 'a', 'y', 4, '_', 't', 'c', 'p', 5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kShengAwdlLblAirplayUdp[] SHENG_AWDL_DC = {8, '_', 'a', 'i', 'r', 'p', 'l', 'a', 'y', 4, '_', 'u', 'd', 'p', 5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kShengAwdlLblRaopTcp[] SHENG_AWDL_DC = {5, '_', 'r', 'a', 'o', 'p', 4, '_', 't', 'c', 'p', 5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kShengAwdlLblRaopUdp[] SHENG_AWDL_DC = {5, '_', 'r', 'a', 'o', 'p', 4, '_', 'u', 'd', 'p', 5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kShengAwdlLblAirdropTcp[] SHENG_AWDL_DC = {8, '_', 'a', 'i', 'r', 'd', 'r', 'o', 'p', 4, '_', 't', 'c', 'p', 5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kShengAwdlLblAirdropUdp[] SHENG_AWDL_DC = {8, '_', 'a', 'i', 'r', 'd', 'r', 'o', 'p', 4, '_', 'u', 'd', 'p', 5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kShengAwdlLblTcpLocal[] SHENG_AWDL_DC = {4, '_', 't', 'c', 'p', 5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kShengAwdlLblUdpLocal[] SHENG_AWDL_DC = {4, '_', 'u', 'd', 'p', 5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kShengAwdlLblLocal[] SHENG_AWDL_DC = {5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kShengAwdlLblIp6Arpa[] SHENG_AWDL_DC = {3, 'i', 'p', '6', 4, 'a', 'r', 'p', 'a'};
static const uint8_t kShengAwdlLblIp4Arpa[] SHENG_AWDL_DC = {3, 'i', 'p', '4', 4, 'a', 'r', 'p', 'a'};

/* _awdl_labels: the 14 on-air dictionary entries, in table order (the first match wins). */
static const struct sheng_awdl_svc_label kShengAwdlAirLabels[] SHENG_AWDL_DC = {
  {0xc001u, 20u, kShengAwdlLblAirplayTcp}, {0xc002u, 20u, kShengAwdlLblAirplayUdp}, {0xc003u, 9u, kShengAwdlLblAirplayTcp},
  {0xc004u, 17u, kShengAwdlLblRaopTcp},    {0xc005u, 17u, kShengAwdlLblRaopUdp},    {0xc006u, 6u, kShengAwdlLblRaopTcp},
  {0xc007u, 20u, kShengAwdlLblAirdropTcp}, {0xc008u, 20u, kShengAwdlLblAirdropUdp}, {0xc009u, 9u, kShengAwdlLblAirdropTcp},
  {0xc00au, 11u, kShengAwdlLblTcpLocal},   {0xc00bu, 11u, kShengAwdlLblUdpLocal},   {0xc00cu, 6u, kShengAwdlLblLocal},
  {0xc00du, 9u, kShengAwdlLblIp6Arpa},     {0xc00eu, 9u, kShengAwdlLblIp4Arpa},
};
/* _v1_labels: wifip2pd's D2D codes. 0xc027 points back at the record name and expands to nothing. */
static const struct sheng_awdl_svc_label kShengAwdlD2dLabels[] SHENG_AWDL_DC = {
  {0xc027u, 0u, kShengAwdlLblLocal}, {0xc00cu, 11u, kShengAwdlLblTcpLocal},
  {0xc01cu, 11u, kShengAwdlLblUdpLocal}, {0xc011u, 6u, kShengAwdlLblLocal},
};

#define SHENG_AWDL_RR_PTR 0x0cu
#define SHENG_AWDL_RR_TXT 0x10u
#define SHENG_AWDL_RR_SRV 0x21u

struct sheng_awdl_svc_rec {
  const uint8_t *name; /* key without rrtype | 01: the name and its 00 */
  size_t name_len;
  const uint8_t *value;
  size_t value_len;
  uint8_t rr;
};

/* initWithUserAddress checks on one IOCTL 120 0x02 TLV value. Returns 0 if usable. */
static inline int sheng_awdl_svc_parse(const uint8_t *v, size_t len, struct sheng_awdl_svc_rec *r) {
  if (len < 3u) return -1;
  const size_t kl = (size_t)v[0] | ((size_t)v[1] << 8);
  if (kl <= 2u || kl > 0x200u || kl + 6u >= len) return -1;
  const size_t vl = (size_t)v[2u + kl] | ((size_t)v[3u + kl] << 8);
  const size_t frag = (size_t)v[4u + kl] | ((size_t)v[5u + kl] << 8);
  if (frag != 0u || vl == 0u || kl + vl + 6u > len) return -1;
  r->name = v + 2u;
  r->name_len = kl - 2u;
  r->rr = v[2u + kl - 2u];
  r->value = v + 6u + kl;
  r->value_len = vl;
  if (r->rr == SHENG_AWDL_RR_PTR && vl >= 0x1f5u) return -1;
  if (r->rr == SHENG_AWDL_RR_SRV && (vl <= 5u || vl >= 0x1f5u)) return -1;
  return 0;
}

/* putAsNameD2Dv1: substitute the D2D codes and end with a 00. Returns the length, 0 on overflow or empty. */
static inline size_t sheng_awdl_svc_expand(const uint8_t *in, size_t n, uint8_t *out) {
  size_t o = 0u;
  for (size_t i = 0u; i < n;) {
    const struct sheng_awdl_svc_label *hit = NULL;
    if (in[i] == 0xc0u && i + 1u < n) {
      for (size_t k = 0u; k < sizeof(kShengAwdlD2dLabels) / sizeof(kShengAwdlD2dLabels[0]); k++) {
        if (in[i + 1u] == (uint8_t)(kShengAwdlD2dLabels[k].code & 0xffu)) {
          hit = &kShengAwdlD2dLabels[k];
          break;
        }
      }
    }
    if (hit) {
      if (o + hit->len >= SHENG_AWDL_SVC_EXPAND_MAX) return 0u;
      memcpy(out + o, hit->bytes, hit->len);
      o += hit->len;
      i += 2u;
    } else {
      if (o + 1u >= SHENG_AWDL_SVC_EXPAND_MAX) return 0u;
      out[o++] = in[i++];
    }
  }
  if (o > 0u && out[o - 1u] != 0u) out[o++] = 0u;
  return o;
}

/* compressAwdl, minus its whole-name match (which writes 0xc000, fatal to wifip2pd; D2D input never hits it).
 * Returns the length written to out (at most cap), 0 if nothing or it does not fit. */
static inline size_t sheng_awdl_svc_compress(const uint8_t *in, size_t n, uint8_t *out, size_t cap) {
  size_t o = 0u;
  for (size_t i = 0u; i < n && in[i] != 0u;) {
    const struct sheng_awdl_svc_label *hit = NULL;
    for (size_t k = 0u; k < sizeof(kShengAwdlAirLabels) / sizeof(kShengAwdlAirLabels[0]); k++) {
      const struct sheng_awdl_svc_label *e = &kShengAwdlAirLabels[k];
      if (e->len <= n - i && memcmp(in + i, e->bytes, e->len) == 0) {
        hit = e;
        break;
      }
    }
    if (hit) {
      if (o + 2u > cap) return 0u;
      out[o++] = (uint8_t)(hit->code >> 8);
      out[o++] = (uint8_t)(hit->code & 0xffu);
      i += hit->len;
    } else {
      if (o + 1u > cap) return 0u;
      out[o++] = in[i++];
    }
    if (o > SHENG_AWDL_SVC_EXPAND_MAX) return 0u;
  }
  return o;
}

/* IO80211ServiceRequestDescriptor::hasString: the needle at any offset before the name's last byte. */
static inline int sheng_awdl_svc_has(const uint8_t *s, size_t n, const char *needle, size_t k) {
  for (size_t i = 0u; i + k < n; i++) {
    if (memcmp(s + i, needle, k) == 0) return 1;
  }
  return 0;
}

static inline uint8_t sheng_awdl_svc_crc8(const uint8_t *p, size_t n) {
  uint8_t c = 0u;
  for (size_t i = 0u; i < n; i++) {
    c ^= p[i];
    for (int b = 0; b < 8; b++) c = (uint8_t)((c & 0x80u) ? ((c << 1) ^ 0x07u) : (c << 1));
  }
  return c;
}

enum { SHENG_AWDL_SVC_SKIP = 0, SHENG_AWDL_SVC_ARPA = 1, SHENG_AWDL_SVC_QUEUED = 2 };

/* Expand a stored TLV's name into st->svc_name and classify it: not a usable 0x02 record, the ip6.arpa PTR, or
 * a queued record (counted in the SSTH). */
static inline int sheng_awdl_svc_classify(struct sheng_awdl_ioctl_state *st, const uint8_t *tlv,
                                          struct sheng_awdl_svc_rec *r, size_t *name_len) {
  const size_t vl = (size_t)tlv[1] | ((size_t)tlv[2] << 8);
  if (tlv[0] != 0x02u || sheng_awdl_svc_parse(tlv + 3u, vl, r) != 0) return SHENG_AWDL_SVC_SKIP;
  *name_len = sheng_awdl_svc_expand(r->name, r->name_len, st->svc_name);
  if (*name_len == 0u) return SHENG_AWDL_SVC_SKIP;
  if (r->rr == SHENG_AWDL_RR_PTR && sheng_awdl_svc_has(st->svc_name, *name_len, "ip6", 3u) &&
      sheng_awdl_svc_has(st->svc_name, *name_len, "arpa", 4u)) {
    return SHENG_AWDL_SVC_ARPA;
  }
  return SHENG_AWDL_SVC_QUEUED;
}

/* Write a PTR target or SRV target (D2D-coded) re-compressed at out. Returns the length, 0 on failure. */
static inline size_t sheng_awdl_svc_target(struct sheng_awdl_ioctl_state *st, const uint8_t *in, size_t n,
                                           uint8_t *out, size_t cap) {
  const size_t el = sheng_awdl_svc_expand(in, n, st->svc_value);
  return el ? sheng_awdl_svc_compress(st->svc_value, el, out, cap) : 0u;
}

/* copyData: one on-air 0x02 record at out (st->svc_name already holds the expanded name). Returns the TLV
 * length, 0 if it does not fit (buildServiceResponseTlvs skips such a record). */
static inline size_t sheng_awdl_svc_emit(struct sheng_awdl_ioctl_state *st, const struct sheng_awdl_svc_rec *r,
                                         size_t name_len, uint8_t *out, size_t cap) {
  if (cap < 10u) return 0u;
  const size_t n = sheng_awdl_svc_compress(st->svc_name, name_len, out + 5u, cap - 10u);
  if (n == 0u) return 0u;
  uint8_t *rd = out + 10u + n;
  const size_t rd_cap = cap - 10u - n;
  size_t v = 0u;
  if (r->rr == SHENG_AWDL_RR_PTR) {
    v = sheng_awdl_svc_target(st, r->value, r->value_len, rd, rd_cap);
  } else if (r->rr == SHENG_AWDL_RR_SRV) {
    if (rd_cap < 6u) return 0u;
    memcpy(rd, r->value, 6u); /* priority, weight, port: unchanged */
    const size_t t = sheng_awdl_svc_target(st, r->value + 6u, r->value_len - 6u, rd + 6u, rd_cap - 6u);
    v = t ? 6u + t : 0u;
  } else if (r->value_len <= rd_cap) {
    memcpy(rd, r->value, r->value_len);
    v = r->value_len;
  }
  if (v == 0u) return 0u;
  const size_t tl = n + v + 7u;
  out[0] = 0x02u;
  out[1] = (uint8_t)(tl & 0xffu);
  out[2] = (uint8_t)(tl >> 8);
  out[3] = (uint8_t)((n + 1u) & 0xffu);
  out[4] = (uint8_t)((n + 1u) >> 8);
  out[5u + n] = r->rr;
  out[6u + n] = (uint8_t)(v & 0xffu);
  out[7u + n] = (uint8_t)(v >> 8);
  out[8u + n] = 0u;
  out[9u + n] = 0u;
  return 3u + tl;
}

/* Service names allowed in on-air 0x02 ServiceResponse TLVs (stored in __DATA_CONST to preserve __TEXT
 * headroom). Includes AirDrop/AirPlay/RAOP plus macOS 27 Rapport pairing services (_appsvcprepair and
 * _applicationservicepairing) so peers discover our pairing endpoints directly in MIF frames. */
static inline SHENG_AWDL_NOINLINE int sheng_awdl_svc_allowed(const uint8_t *name, size_t name_len) {
  static const char kAllow[][28] SHENG_AWDL_DC = {
    "airplay",
    "raop",
    "airdrop",
    "appsvcprepair",
    "applicationservicepairing",
  };
  if (!name || name_len <= 1u) return 0;
  for (size_t i = 0u; i < sizeof(kAllow) / sizeof(kAllow[0]); i++) {
    if (sheng_awdl_contains_ci((const char *)name, name_len - 1u, kAllow[i])) return 1;
  }
  return 0;
}

/* Build what goes on air from the stored IOCTL 119/120 state, in st->service_tlvs_scratch (no kernel stack
 * buffers), and push it to Ath12kWifi: 0x06, then 0x10 (if an ip6.arpa PTR is stored), then the 0x02 records.
 * The driver takes the 0x10 host for its own ARPA TLV. */
static inline SHENG_AWDL_NOINLINE void sheng_awdl_push_service_tlvs(
    struct sheng_awdl_ioctl_state *st, const struct sheng_awdl_ops *ops) {
  if (!st || !ops || !ops->set_service_tlvs) return;
  uint8_t *out = st->service_tlvs_scratch;
  const size_t cap = sizeof(st->service_tlvs_scratch);
  struct sheng_awdl_svc_rec r;
  size_t name_len = 0u;

  /* Pass 1: SSTH bitmap of the queued records, and the last ip6.arpa PTR. */
  uint8_t ssth[32];
  memset(ssth, 0, sizeof(ssth));
  int queued = 0;
  size_t arpa_off = (size_t)-1;
  for (size_t cur = 0u; cur + 3u <= st->service_tlvs_len;) {
    const size_t rl = 3u + ((size_t)st->service_tlvs[cur + 1u] | ((size_t)st->service_tlvs[cur + 2u] << 8));
    if (cur + rl > st->service_tlvs_len) break;
    const int kind = sheng_awdl_svc_classify(st, st->service_tlvs + cur, &r, &name_len);
    if (kind == SHENG_AWDL_SVC_ARPA) {
      arpa_off = cur;
    } else if (kind == SHENG_AWDL_SVC_QUEUED) {
      const uint8_t h = sheng_awdl_svc_crc8(st->svc_name, name_len);
      ssth[h >> 3] = (uint8_t)(ssth[h >> 3] | (1u << (h & 7u)));
      queued = 1;
    }
    cur += rl;
  }

  /* 0x06: 06 | len | flags 00 | 00 00 | SUI | byte map u32 | the non-zero SSTH bytes. Without queued records
   * the bitmap is IOCTL 119's. */
  uint32_t map = 0u;
  const uint8_t *vals = ssth;
  if (!queued && st->service_params_len >= 12u) {
    memcpy(&map, st->service_params + 8u, 4u);
    vals = st->service_params + 12u;
  } else {
    for (unsigned i = 0u; i < 32u; i++) {
      if (ssth[i]) map |= 1u << i;
    }
  }
  size_t total = 0u;
  if (queued || arpa_off != (size_t)-1 || map != 0u) {
    size_t nv = 0u;
    for (unsigned i = 0u; i < 32u; i++) {
      if ((map >> i) & 1u) {
        const size_t avail = queued ? 32u : (st->service_params_len > 12u ? st->service_params_len - 12u : 0u);
        out[12u + nv++] = i < avail ? vals[i] : 0u;
      }
    }
    out[0] = 0x06u;
    out[1] = (uint8_t)(9u + nv);
    out[2] = 0u;
    out[3] = 0u;
    out[4] = 0u;
    out[5] = 0u;
    out[6] = (uint8_t)(st->service_sui & 0xffu);
    out[7] = (uint8_t)(st->service_sui >> 8);
    out[8] = (uint8_t)(map & 0xffu);
    out[9] = (uint8_t)((map >> 8) & 0xffu);
    out[10] = (uint8_t)((map >> 16) & 0xffu);
    out[11] = (uint8_t)(map >> 24);
    total = 12u + nv;
  }

  /* 0x10: 03 | the ip6.arpa PTR's target, re-compressed. */
  if (arpa_off != (size_t)-1 &&
      sheng_awdl_svc_classify(st, st->service_tlvs + arpa_off, &r, &name_len) == SHENG_AWDL_SVC_ARPA &&
      total + 4u < cap) {
    const size_t t = sheng_awdl_svc_target(st, r.value, r.value_len, out + total + 4u, cap - total - 4u);
    if (t > 0u) {
      out[total] = 0x10u;
      out[total + 1u] = (uint8_t)((t + 1u) & 0xffu);
      out[total + 2u] = (uint8_t)((t + 1u) >> 8);
      out[total + 3u] = 0x03u;
      total += 4u + t;
    }
  }

  /* 0x02: PTRs, then SRVs, then TXTs, allowed AirDrop/AirPlay/RAOP and Rapport pairing services only. */
  static const uint8_t kPasses[3] SHENG_AWDL_DC = {SHENG_AWDL_RR_PTR, SHENG_AWDL_RR_SRV, SHENG_AWDL_RR_TXT};
  for (unsigned p = 0u; p < 3u; p++) {
    for (size_t cur = 0u; cur + 3u <= st->service_tlvs_len;) {
      const size_t rl = 3u + ((size_t)st->service_tlvs[cur + 1u] | ((size_t)st->service_tlvs[cur + 2u] << 8));
      if (cur + rl > st->service_tlvs_len) break;
      if (sheng_awdl_svc_classify(st, st->service_tlvs + cur, &r, &name_len) == SHENG_AWDL_SVC_QUEUED &&
          r.rr == kPasses[p] &&
          sheng_awdl_svc_allowed(st->svc_name, name_len)) {
        total += sheng_awdl_svc_emit(st, &r, name_len, out + total, cap - total);
      }
      cur += rl;
    }
  }
  (void)ops->set_service_tlvs(ops->ctx, total ? out : NULL, total);
}

/* Add or remove raw [u8 type, u16le len, val[len]] service TLVs in st->service_tlvs
 * with exact deduplication so repeated AirDrop advertise/browse refreshes never overflow. */
static inline SHENG_AWDL_NOINLINE void sheng_awdl_service_tlvs_apply(struct sheng_awdl_ioctl_state *st,
                                                 const uint8_t *data, size_t data_len,
                                                 int is_delete) {
  if (is_delete && data_len == 0u) {
    st->service_tlvs_len = 0u;
    st->active_service_count = 0u;
    return;
  }
  size_t off = 0u;
  while (off + 3u <= data_len) {
    uint8_t ttype = data[off];
    uint16_t tlen = (uint16_t)((uint16_t)data[off + 1u] | ((uint16_t)data[off + 2u] << 8));
    size_t rec_len = 3u + (size_t)tlen;
    if (off + rec_len > data_len) break;
    const uint8_t *rec = data + off;

    /* Rebuild into st->service_tlvs_scratch (zero stack usage), dropping duplicates of `rec`. */
    uint8_t *next = st->service_tlvs_scratch;
    size_t next_cap = sizeof(st->service_tlvs_scratch);
    size_t next_len = 0u;
    size_t cur = 0u;
    while (cur + 3u <= st->service_tlvs_len) {
      uint16_t clen = (uint16_t)((uint16_t)st->service_tlvs[cur + 1u] |
                                 ((uint16_t)st->service_tlvs[cur + 2u] << 8));
      size_t crec_len = 3u + (size_t)clen;
      if (cur + crec_len > st->service_tlvs_len) break;
      int same = (crec_len == rec_len && memcmp(st->service_tlvs + cur, rec, rec_len) == 0);
      if (!same && next_len + crec_len <= next_cap) {
        memcpy(next + next_len, st->service_tlvs + cur, crec_len);
        next_len += crec_len;
      }
      cur += crec_len;
    }

    if (!is_delete && (ttype == 0x01u || ttype == 0x02u || ttype == 0x06u)) {
      if (next_len + rec_len <= next_cap) {
        memcpy(next + next_len, rec, rec_len);
        next_len += rec_len;
      }
    }
    memcpy(st->service_tlvs, next, next_len);
    st->service_tlvs_len = (uint16_t)next_len;
    off += rec_len;
  }
  st->active_service_count = sheng_awdl_count_tlvs(st->service_tlvs, st->service_tlvs_len);
}

/* Refresh non-explicit country code from live beacons/firmware and update default social channels. */
static inline SHENG_AWDL_NOINLINE void sheng_awdl_refresh_country(struct sheng_awdl_ioctl_state *st,
                                              const struct sheng_awdl_ops *ops,
                                              char out_cc[3]) {
  char cc[3] = { st->country_code[0], st->country_code[1], '\0' };
  if (!st->country_explicit && ops && ops->country_get) {
    char live[3] = { 'X', 'X', '\0' };
    ops->country_get(ops->ctx, live);
    if (sheng_awdl_cc_is_alpha2(live) && (live[0] != cc[0] || live[1] != cc[1])) {
      st->country_code[0] = live[0];
      st->country_code[1] = live[1];
      st->country_code[2] = '\0';
      cc[0] = live[0];
      cc[1] = live[1];
      uint32_t m = st->master_chan, s = st->sec_master_chan;
      uint8_t seq[16];
      sheng_awdl_country_defaults(cc, &m, &s, seq, NULL);
      if (!st->custom_master_chan) {
        st->master_chan = m;
        st->sec_master_chan = s;
      }
      if (!st->custom_chanseq) memcpy(st->chanseq, seq, sizeof(seq));
    }
  }
  if (!sheng_awdl_cc_is_alpha2(cc)) {
    cc[0] = 'X';
    cc[1] = 'X';
    cc[2] = '\0';
  }
  if (out_cc) {
    out_cc[0] = cc[0];
    out_cc[1] = cc[1];
    out_cc[2] = '\0';
  }
}

/* Immediate synchronous sleep quiesce (< 1 ms): tears down AWDL schedule/ROC,
 * clears traffic/service/advertiser state, drops link, and posts
 * kEvPowerChanged + APPLE80211_M_DRIVER_AVAILABLE. */
static inline SHENG_AWDL_NOINLINE void sheng_awdl_handle_sleep(struct sheng_awdl_ioctl_state *st,
                                           const struct sheng_awdl_ops *ops) {
  if (!st || !ops) return;
  if (!st->sleeping) {
    st->power_before_sleep = st->power_on;
  }
  st->sleeping = 1u;
  st->power_on = 0u;
  st->sync_enabled = 0u;
  st->sync_requested = 0u;
  st->oper_mode = SHENG_AWDL_OPER_MODE_AUTO;
  sheng_awdl_clear_traffic_and_services(st, ops, 1, 0);
  st->sleep_acks++;
  if (ops->sleep_quiesce) ops->sleep_quiesce(ops->ctx);
  if (ops->wake_worker) ops->wake_worker(ops->ctx);
  if (ops->set_link) ops->set_link(ops->ctx, 0);
  if (ops->post_event) {
    uint32_t avail = 0u;
    ops->post_event(ops->ctx, SHENG_A80211_EV_POWER_CHANGED, NULL, 0u);
    ops->post_event(ops->ctx, SHENG_A80211_EV_DRIVER_AVAILABLE, &avail, sizeof(avail));
  }
}

static inline int sheng_awdl_want_active(const struct sheng_awdl_ioctl_state *st) {
  if (!st->power_on || st->sleeping || st->oper_mode == SHENG_AWDL_OPER_MODE_SUSPENDED) {
    return 0;
  }
  /* Explicit AWDL transfer/service demand always activates awdl0. */
  if (st->sync_requested ||
      st->explicit_awdl_active > 0u ||
      st->active_service_count > 0u ||
      st->userspace_service_count > 0u) {
    return 1;
  }
  /* Infrastructure AirPlay / Media Playing suppresses opportunistic AWDL & BLE hints. */
  if (st->infra_airplay_active > 0u) {
    return 0;
  }
  return (st->peer_traffic_active > 0u || st->active_advertiser_count > 0u) ? 1 : 0;
}

static inline SHENG_AWDL_NOINLINE void sheng_awdl_sync_hardware(struct sheng_awdl_ioctl_state *st,
                                            const struct sheng_awdl_ops *ops) {
  int want = sheng_awdl_want_active(st);
  if ((uint8_t)want == st->sync_enabled) {
    if (want && ops->wake_worker) ops->wake_worker(ops->ctx);
    return;
  }
  st->sync_enabled = (uint8_t)want;
  /* Ath12kWifi nw_awdl_proto_set_enabled treats driver oper_mode 0 as OFF and
   * non-zero (NW_AWDL_OPER_MODE_AUTO = 1) as ON; keep Apple80211's wire enum
   * (0=AUTO, 1=MANUAL, 2=SUSPENDED) separate from the driver enable flag. */
  uint32_t drv_mode = want ? 1u : 0u;
  if (ops->configure) ops->configure(ops->ctx, want, drv_mode, st->mac);
  if (want && (st->service_tlvs_len > 0u || st->service_params_len >= 12u)) {
    sheng_awdl_push_service_tlvs(st, ops);
  }
  if (ops->wake_worker) ops->wake_worker(ops->ctx);
  if (ops->set_link) ops->set_link(ops->ctx, want);
  if (ops->post_event) {
    uint32_t ev = want ? 2u : 0u;
    ops->post_event(ops->ctx, SHENG_A80211_EV_AWDL_SYNC_STATE, &ev, sizeof(ev));
  }
}

static inline void sheng_awdl_handle_wake(struct sheng_awdl_ioctl_state *st,
                                          const struct sheng_awdl_ops *ops) {
  if (!st || !ops) return;
  st->sleeping = 0u;
  if (st->power_before_sleep) {
    st->power_on = 1u;
  }
  if (ops->post_event) {
    uint32_t avail = 1u;
    ops->post_event(ops->ctx, SHENG_A80211_EV_DRIVER_AVAILABLE, &avail, sizeof(avail));
  }
  sheng_awdl_sync_hardware(st, ops);
}

static inline void sheng_awdl_handle_radio_power(struct sheng_awdl_ioctl_state *st,
                                                 const struct sheng_awdl_ops *ops,
                                                 int on) {
  if (!st || !ops) return;
  if (!on) {
    sheng_awdl_handle_sleep(st, ops);
    st->power_before_sleep = 0u;
    return;
  }
  st->sleeping = 0u;
  st->power_on = 1u;
  st->power_before_sleep = 1u;
  if (ops->post_event) {
    uint32_t avail = 1u;
    ops->post_event(ops->ctx, SHENG_A80211_EV_POWER_CHANGED, NULL, 0u);
    ops->post_event(ops->ctx, SHENG_A80211_EV_DRIVER_AVAILABLE, &avail, sizeof(avail));
  }
  sheng_awdl_sync_hardware(st, ops);
}

static inline uint32_t sheng_awdl_default_tx_freq(const struct sheng_awdl_ioctl_state *st) {
  uint32_t f = sheng_awdl_chan_to_freq_mhz((uint8_t)st->master_chan);
  if (!f) f = sheng_awdl_chan_to_freq_mhz((uint8_t)st->sec_master_chan);
  return f ? f : 2437u;
}

/* Forward an outbound AWDL Action Frame found inside an OOB/CTL IOCTL buffer.
 * Supports raw action body starting with 0x7f 00 17 f2 08 OR prefixed with an
 * OOB request header (dst_mac at +4, channel u16 at +20). Returns 1 if sent. */
static inline SHENG_AWDL_NOINLINE int sheng_awdl_try_tx_oob_payload(const struct sheng_awdl_ioctl_state *st,
                                                const struct sheng_awdl_ops *ops,
                                                const uint8_t *buf, size_t len) {
  static const uint8_t kBcast[6] SHENG_AWDL_DC = { 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu };
  if (!buf || len < 16u || !ops || !ops->tx_action) return 0;
  size_t scan_limit = len > 16u ? (len - 16u) : 0u;
  if (scan_limit > 64u) scan_limit = 64u;
  for (size_t pos = 0u; pos <= scan_limit; pos++) {
    if (buf[pos] == 0x7fu && buf[pos + 1u] == 0x00u &&
        buf[pos + 2u] == 0x17u && buf[pos + 3u] == 0xf2u &&
        buf[pos + 4u] == 0x08u && buf[pos + 5u] != 0x00u) {
      const uint8_t *dst = kBcast;
      uint32_t freq = sheng_awdl_default_tx_freq(st);
      if (pos >= 10u && !sheng_awdl_is_zero_mac(buf + 4u)) {
        dst = buf + 4u;
      }
      if (pos >= 22u) {
        uint16_t ch = (uint16_t)((uint16_t)buf[20u] | ((uint16_t)buf[21u] << 8));
        if (ch <= 255u) {
          uint16_t f = sheng_awdl_chan_to_freq_mhz((uint8_t)ch);
          if (f) freq = f;
        }
      }
      (void)ops->tx_action(ops->ctx, dst, freq, buf + pos, len - pos);
      return 1;
    }
  }
  return 0;
}

/* Kernel-buffer Apple80211 AWDL request handler.
 * Caller copies user buffers in/out around this pure function. */
static inline SHENG_AWDL_NOINLINE int sheng_awdl_handle_ioctl(struct sheng_awdl_ioctl_state *st,
                                          const struct sheng_awdl_ops *ops,
                                          const struct sheng_awdl_errnos *err,
                                          int is_set, int32_t req_type,
                                          int32_t *req_val, uint32_t *req_len,
                                          uint8_t *buf, uint32_t buf_cap) {
  if (!st || !ops || !err || !req_val || !req_len) return 22;

  /* Cleanly decline genuine NAN queries (not advertised on WCN7850) so wifip2pd
   * stays on pure software AWDL without retry storms. */
  if (sheng_awdl_is_nan_ioctl(req_type)) {
    st->nan_rejects++;
    return err->err_opnotsupp;
  }
  if (req_type == SHENG_A80211_LLW_IF_CREATE) {
    return err->err_opnotsupp;
  }

  struct nw_wifi_awdl_status hw;
  memset(&hw, 0, sizeof(hw));
  if (ops->status_get) ops->status_get(ops->ctx, &hw);

  uint32_t len = *req_len;
  if (len > buf_cap) len = buf_cap;

  if (is_set) {
    if (req_type >= 300) {
      static const uint16_t kSetHighNoop[] SHENG_AWDL_DC = {
        SHENG_A80211_DISPLAY_STATE, SHENG_A80211_P2P_COEX_PROTECTION,
        SHENG_A80211_AWDL_PEER_SVC_NOTIFY,
        SHENG_A80211_AWDL_PEER_PARAMS, SHENG_A80211_AWDL_CONFIG,
        SHENG_A80211_AWDL_GATEWAY_MAC, SHENG_A80211_WOW_LPAS_CONFIG,
        SHENG_A80211_AWDL_DYNAMIC_SDB, SHENG_A80211_HAS_BATTERY,
        SHENG_A80211_POWER_STATUS, SHENG_A80211_P2P_STATE,
      };
      if (req_type == SHENG_A80211_AWDL_PEER_PRESENCE) {
        /* 26C5035r setPOST_PRESENCE_DONE: exactly 12 B, else EINVAL; the peer address is at +4. */
        if (!buf || len != SHENG_AWDL_PPP_DONE_BYTES) return err->err_inval;
        if (ops->presence_done) ops->presence_done(ops->ctx, buf + 4u);
        return 0;
      }
      if (req_type == SHENG_A80211_AWDL_OOB_SEC_PAYLOAD) {
        if (buf && len > 0u) (void)sheng_awdl_try_tx_oob_payload(st, ops, buf, len);
        if (ops->wake_worker) ops->wake_worker(ops->ctx);
        return 0;
      }
      if (req_type == SHENG_A80211_USERSPACE_P2P_OPTIONS) {
        if (!buf || len < 16u) return err->err_inval;
        memcpy(&st->p2p_options_flags, buf + 8u, 8u);
        return 0;
      }
      if (req_type == SHENG_A80211_AWDL_UPDATE_SVC_COUNT) {
        uint32_t cnt = (uint32_t)(*req_val);
        if (buf && len >= 8u) memcpy(&cnt, buf + 4u, 4u);
        else if (buf && len >= 4u) memcpy(&cnt, buf, 4u);
        st->userspace_service_count = cnt;
        sheng_awdl_sync_hardware(st, ops);
        return 0;
      }
      if (req_type == SHENG_A80211_AWDL_MI_BITMAP) {
        if (!buf || len < 8u) return err->err_inval;
        memcpy(&st->mi_bitmap, buf + 4u, 4u);
        return 0;
      }
      if (req_type == SHENG_A80211_AWDL_MAC_IN_USE) {
        uint32_t v = (*req_val != 0) ? 1u : 0u;
        if (buf && len >= 8u) memcpy(&v, buf + 4u, 4u);
        else if (buf && len >= 4u) memcpy(&v, buf, 4u);
        st->mac_in_use = (uint8_t)(v != 0u);
        return 0;
      }
      if (req_type == SHENG_A80211_VIRTUAL_IF_STATE) {
        if (!buf || len != SHENG_AWDL_VIRTUAL_IF_STATE_BYTES) return err->err_inval;
        return 0;
      }
      if (sheng_awdl_in_u16_list(req_type, kSetHighNoop, sizeof(kSetHighNoop) / sizeof(kSetHighNoop[0]))) {
        return 0;
      }
      st->unknown_ioctls++;
      return err->err_opnotsupp;
    }
    switch (req_type) {
    case SHENG_A80211_POWER: {
      uint32_t on = (*req_val != 0) ? 1u : 0u;
      if (buf && len >= 12u) {
        uint32_t w2 = 0;
        memcpy(&w2, buf + 8, 4);
        on = (w2 != 0) ? 1u : 0u;
      }
      sheng_awdl_handle_radio_power(st, ops, (int)on);
      return 0;
    }
    case SHENG_A80211_COUNTRY_CODE: {
      if (!buf || len < 2u) return err->err_inval;
      char c0 = (char)buf[0], c1 = (char)buf[1];
      if (c0 >= 'a' && c0 <= 'z') c0 = (char)(c0 - ('a' - 'A'));
      if (c1 >= 'a' && c1 <= 'z') c1 = (char)(c1 - ('a' - 'A'));
      char cc[3] = { c0, c1, '\0' };
      if (!sheng_awdl_cc_is_alpha2(cc)) return err->err_inval;
      st->country_code[0] = cc[0];
      st->country_code[1] = cc[1];
      st->country_code[2] = '\0';
      st->country_explicit = 1u;
      uint16_t freqs[16];
      uint32_t m = st->master_chan, s = st->sec_master_chan;
      uint8_t seq[16];
      sheng_awdl_country_defaults(cc, &m, &s, seq, freqs);
      if (!st->custom_master_chan) {
        st->master_chan = m;
        st->sec_master_chan = s;
      }
      if (!st->custom_chanseq) {
        memcpy(st->chanseq, seq, sizeof(seq));
        if (ops->set_chanseq) (void)ops->set_chanseq(ops->ctx, freqs, 16u);
        if (ops->wake_worker) ops->wake_worker(ops->ctx);
      }
      if (ops->post_event) ops->post_event(ops->ctx, SHENG_A80211_EV_COUNTRY_CODE, cc, 3u);
      return 0;
    }
    case SHENG_A80211_VIRTUAL_IF_CREATE: {
      uint32_t role = (uint32_t)(*req_val);
      if (buf && len >= 16u) memcpy(&role, buf + 12, 4);
      return (role == SHENG_AWDL_VIRT_ROLE_AWDL) ? 0 : err->err_opnotsupp;
    }
    case SHENG_A80211_VIRTUAL_IF_DELETE:
      return 0;
    case SHENG_A80211_AWDL_OPER_MODE: {
      uint32_t mode = (uint32_t)(*req_val);
      if (buf && len >= 8u) {
        memcpy(&mode, buf + 4, 4);
      } else if (buf && len >= 4u) {
        memcpy(&mode, buf, 4);
      }
      if (mode > SHENG_AWDL_OPER_MODE_SUSPENDED) return err->err_inval;
      st->oper_mode = mode;
      sheng_awdl_sync_hardware(st, ops);
      return 0;
    }
    case SHENG_A80211_AWDL_SYNC_ENABLED: {
      /* macOS 27 apple80211_awdl_sync_enabled is 12 bytes with enabled at +8
       * (verified against IO80211AWDLPeerManager::setAwdlSyncEnabled and wifip2pd). */
      uint32_t en = (*req_val != 0) ? 1u : 0u;
      if (buf && len >= 12u) memcpy(&en, buf + 8, 4);
      else if (buf && len >= 8u) memcpy(&en, buf + 4, 4);
      else if (buf && len >= 4u) memcpy(&en, buf, 4);
      if (en != 0u) {
        st->sync_requested = 1u;
      } else {
        st->sync_requested = 0u;
        sheng_awdl_clear_traffic_and_services(st, ops, 1, 1);
      }
      sheng_awdl_sync_hardware(st, ops);
      return 0;
    }
    case SHENG_A80211_AWDL_SYNC_CHANSEQ: {
      if (!buf || len < 4u) return err->err_inval;
      uint16_t freqs[16];
      uint8_t chans[16];
      memset(freqs, 0, sizeof(freqs));
      memset(chans, 0, sizeof(chans));
      size_t count = 0;
      uint32_t ver = 0;
      memcpy(&ver, buf, 4);
      if (len >= 24u && ver == 1u && buf[5] >= 1u && buf[5] <= 32u &&
          (12u + (uint32_t)buf[5] * 12u) <= len) {
        size_t c = buf[5];
        if (c > 16u) c = 16u;
        for (size_t i = 0; i < c; i++) {
          uint32_t ch = 0, flags = 0;
          memcpy(&ch, buf + 12u + i * 12u + 4u, 4);
          memcpy(&flags, buf + 12u + i * 12u + 8u, 4);
          uint16_t f = 0u;
          if (flags != 0u) f = (uint16_t)sheng_wifi_channel_mhz(ch, flags);
          if (!f && ch <= 255u) f = sheng_awdl_chan_to_freq_mhz((uint8_t)ch);
          freqs[i] = f;
          chans[i] = f ? (uint8_t)sheng_wifi_channel_number(f) : 0u;
        }
        count = c;
      } else if (len >= 16u && len < 24u) {
        for (size_t i = 0; i < 16u; i++) {
          freqs[i] = sheng_awdl_chan_to_freq_mhz(buf[i]);
          chans[i] = freqs[i] ? buf[i] : 0u;
        }
        count = 16u;
      } else if (len >= 24u) {
        uint32_t c = 0;
        memcpy(&c, buf + 4, 4);
        if (c == 0u || c > 16u) c = 16u;
        for (size_t i = 0; i < c && (8u + i) < len; i++) {
          freqs[i] = sheng_awdl_chan_to_freq_mhz(buf[8u + i]);
          chans[i] = freqs[i] ? buf[8u + i] : 0u;
        }
        count = c;
      } else {
        for (size_t i = 0; i < len; i++) {
          freqs[i] = sheng_awdl_chan_to_freq_mhz(buf[i]);
          chans[i] = freqs[i] ? buf[i] : 0u;
        }
        count = len;
      }
      int has_any = 0;
      for (size_t i = 0; i < count; i++) {
        if (freqs[i] != 0u) { has_any = 1; break; }
      }
      if (count > 0u && has_any) {
        memcpy(st->chanseq, chans, sizeof(st->chanseq));
        st->custom_chanseq = 1u;
        if (ops->set_chanseq) {
          int rc = ops->set_chanseq(ops->ctx, freqs, count);
          if (rc < 0) return err->err_inval;
          if (ops->wake_worker) ops->wake_worker(ops->ctx);
        }
        if (ops->post_event) ops->post_event(ops->ctx, SHENG_A80211_EV_AWDL_CHAN_SEQ, NULL, 0u);
      }
      return 0;
    }
    case SHENG_A80211_AWDL_PEER_TRAFFIC: {
      /* Verified 26C5035r apple80211_awdl_peer_traffic_registration (184 B):
       * +0x00 version, +0x04 address[6], +0x0c unique_id_length, +0x10 unique_id[128],
       * +0x90 desired_latency, +0x94 desired_bandwidth, +0x98 ifname[16], +0xa8 active. */
      if (!buf || len < SHENG_AWDL_PEER_TRAFFIC_ACTIVE_OFF + 4u) return err->err_inval;
      size_t take = len < sizeof(st->peer_traffic_blob) ? len : sizeof(st->peer_traffic_blob);
      memcpy(st->peer_traffic_blob, buf, take);
      st->peer_traffic_len = (uint16_t)take;

      uint32_t uid_len = 0u, active = 0u;
      uint8_t peer_mac[6];
      memcpy(peer_mac, buf + SHENG_AWDL_PEER_TRAFFIC_ADDR_OFF, 6u);
      memcpy(&uid_len, buf + SHENG_AWDL_PEER_TRAFFIC_UID_LEN_OFF, 4u);
      memcpy(&active, buf + SHENG_AWDL_PEER_TRAFFIC_ACTIVE_OFF, 4u);
      if (uid_len > 128u) return err->err_inval;
      const char *uid = (const char *)(buf + SHENG_AWDL_PEER_TRAFFIC_UID_OFF);
      if (uid_len == 0u) {
        while (uid_len < 128u && uid[uid_len] != '\0') uid_len++;
      }
      sheng_awdl_traffic_update(st, uid, uid_len, peer_mac, active != 0u ? 1 : 0);
      sheng_awdl_sync_hardware(st, ops);
      return 0;
    }
    case SHENG_A80211_AWDL_SERVICE_PARAMS: {
      if (!buf || len < 4u) return err->err_inval;
      size_t take = len < sizeof(st->service_params) ? len : sizeof(st->service_params);
      memcpy(st->service_params, buf, take);
      st->service_params_len = (uint16_t)take;
      if (take >= 6u) st->service_sui = (uint16_t)((uint16_t)buf[4] | ((uint16_t)buf[5] << 8));
      sheng_awdl_push_service_tlvs(st, ops);
      if (ops->wake_worker) ops->wake_worker(ops->ctx);
      return 0;
    }
    case SHENG_A80211_AWDL_PEER_SVC_REQ: {
      /* Verified 26C5035r apple80211_peer_service_request (IOCTL 120):
       * +0x00 ver, +0x04 peer[6], +0x0a delete_request, +0x0b aw_offset,
       * +0x0c token, +0x10 data_len (u16), +0x12 expect_frag (u16), +0x14 data[data_len]. */
      if (!buf || len < SHENG_AWDL_PEER_SVC_REQ_HDR_BYTES) return err->err_inval;
      uint16_t data_len = 0u;
      memcpy(&data_len, buf + 16u, 2u);
      if ((uint32_t)SHENG_AWDL_PEER_SVC_REQ_HDR_BYTES + (uint32_t)data_len > len) {
        return err->err_inval;
      }
      const uint8_t *peer = buf + 4u;
      const int is_delete = (buf[10u] != 0u);
      const uint8_t *tlv_data = buf + SHENG_AWDL_PEER_SVC_REQ_HDR_BYTES;
      const int is_local = sheng_awdl_is_zero_mac(peer);

      if (is_local || is_delete) {
        sheng_awdl_service_tlvs_apply(st, tlv_data, data_len, is_delete);
        /* updateLocalRequests: the SUI goes up for every 0x02 add or delete (and a flush). */
        int has_response = (is_delete && data_len == 0u);
        for (size_t o = 0u; o + 3u <= data_len;) {
          if (tlv_data[o] == 0x02u) has_response = 1;
          o += 3u + ((size_t)tlv_data[o + 1u] | ((size_t)tlv_data[o + 2u] << 8));
        }
        if (has_response) st->service_sui++;
        sheng_awdl_push_service_tlvs(st, ops);
      }
      sheng_awdl_sync_hardware(st, ops);

      /* Forward unicast peer service requests immediately (freq=0u -> next active social ROC)
       * using st->service_tlvs_scratch (zero stack usage); local service records are broadcast
       * with full Sync/Election/DataPathState/ServiceParams headers on scheduled PSF/MIF frames. */
      if (!is_delete && !is_local && data_len >= 3u &&
          (size_t)data_len <= sizeof(st->service_tlvs_scratch) - 16u && ops->tx_action) {
        uint8_t *af = st->service_tlvs_scratch;
        memset(af, 0, 16u);
        af[0] = 0x7fu; af[1] = 0x00u; af[2] = 0x17u; af[3] = 0xf2u;
        af[4] = 0x08u; af[5] = 0x10u; af[6] = 0x03u; af[7] = 0x00u;
        memcpy(af + 16u, tlv_data, data_len);
        (void)ops->tx_action(ops->ctx, peer, 0u, af, 16u + (size_t)data_len);
        if (ops->wake_worker) ops->wake_worker(ops->ctx);
      }
      return 0;
    }
    case SHENG_A80211_AWDL_ADVERTISERS: {
      /* Verified 26C5035r awdl_peer_advert_add (IOCTL 229, 44 B):
       * +0x20 top_master[6], +0x26 addr[6]. */
      if (!buf || len != SHENG_AWDL_ADVERTISER_BYTES) return err->err_inval;
      const uint8_t *addr = buf + 38u;
      if (sheng_awdl_is_zero_mac(addr)) {
        memset(st->advertisers, 0, sizeof(st->advertisers));
        memset(st->advertiser_used, 0, sizeof(st->advertiser_used));
        st->active_advertiser_count = 0u;
      } else {
        int found = -1, free_slot = -1;
        for (size_t i = 0; i < SHENG_AWDL_ADVERTISERS_MAX; i++) {
          if (st->advertiser_used[i] && memcmp(st->advertisers[i], addr, 6u) == 0) {
            found = (int)i;
            break;
          }
          if (!st->advertiser_used[i] && free_slot < 0) free_slot = (int)i;
        }
        int slot = (found >= 0) ? found : (free_slot >= 0 ? free_slot : 0);
        memcpy(st->advertisers[slot], addr, 6u);
        st->advertiser_used[slot] = 1u;
        uint32_t cnt = 0u;
        for (size_t i = 0; i < SHENG_AWDL_ADVERTISERS_MAX; i++) {
          if (st->advertiser_used[i]) cnt++;
        }
        st->active_advertiser_count = cnt;
      }
      sheng_awdl_sync_hardware(st, ops);
      return 0;
    }
    case SHENG_A80211_AWDL_OOB_REQ:
    case SHENG_A80211_AWDL_OOB_AUTO_REQ: {
      if (buf && len > 0u) {
        (void)sheng_awdl_try_tx_oob_payload(st, ops, buf, len);
      }
      if (ops->wake_worker) ops->wake_worker(ops->ctx);
      return 0;
    }
    case SHENG_A80211_AWDL_SYNC_TEMPLATE: {
      if (buf && len > 0u) {
        size_t take = len < sizeof(st->sync_template) ? len : sizeof(st->sync_template);
        memcpy(st->sync_template, buf, take);
        st->sync_template_len = (uint16_t)take;
        /* If template contains embedded service TLVs (0x01/0x02/0x06) and no explicit
         * IOCTL 120 service list is active, extract & push them to Ath12kWifi. */
        if (st->active_service_count == 0u && ops->set_service_tlvs) {
          uint8_t *extracted = st->service_tlvs_scratch;
          size_t ext_cap = sizeof(st->service_tlvs_scratch);
          size_t ext_len = 0u;
          size_t off = 0u;
          if (take >= 16u && buf[0] == 0x7fu && buf[1] == 0x00u &&
              buf[2] == 0x17u && buf[3] == 0xf2u && buf[4] == 0x08u) {
            off = 16u;
          }
          while (off + 3u <= take) {
            uint8_t tt = buf[off];
            uint16_t tl = (uint16_t)((uint16_t)buf[off + 1u] | ((uint16_t)buf[off + 2u] << 8));
            size_t rl = 3u + (size_t)tl;
            if (off + rl > take) break;
            if ((tt == 0x01u || tt == 0x02u || tt == 0x06u) && ext_len + rl <= ext_cap) {
              memcpy(extracted + ext_len, buf + off, rl);
              ext_len += rl;
            }
            off += rl;
          }
          if (ext_len > 0u) {
            (void)ops->set_service_tlvs(ops->ctx, extracted, ext_len);
          }
        }
      }
      if (ops->wake_worker) ops->wake_worker(ops->ctx);
      return 0;
    }
    case SHENG_A80211_AWDL_SERVICES: {
      if (buf && len >= 16u && len <= 1500u) {
        (void)sheng_awdl_try_tx_oob_payload(st, ops, buf, len);
      }
      if (ops->wake_worker) ops->wake_worker(ops->ctx);
      return 0;
    }
    case SHENG_A80211_AWDL_ELECTION_ID:
      st->election_id = (uint32_t)(*req_val);
      if (buf && len >= 8u) memcpy(&st->election_id, buf + 4, 4);
      return 0;
    case SHENG_A80211_AWDL_ELECTION_METRIC:
      st->election_metric = (uint32_t)(*req_val);
      if (buf && len >= 8u) memcpy(&st->election_metric, buf + 4, 4);
      return 0;
    case SHENG_A80211_AWDL_GUARD_TIME:
      st->guard_time = (uint32_t)(*req_val);
      if (buf && len >= 8u) memcpy(&st->guard_time, buf + 4, 4);
      return 0;
    case SHENG_A80211_AWDL_PRESENCE_MODE:
      st->presence_mode = (uint32_t)(*req_val);
      if (buf && len >= 8u) memcpy(&st->presence_mode, buf + 4, 4);
      return 0;
    case SHENG_A80211_AWDL_STRATEGY:
      st->strategy = (uint32_t)(*req_val);
      if (buf && len >= 8u) memcpy(&st->strategy, buf + 4, 4);
      return 0;
    case SHENG_A80211_AWDL_MASTER_CHAN:
      st->master_chan = (uint32_t)(*req_val);
      if (buf && len >= 8u) memcpy(&st->master_chan, buf + 4, 4);
      st->custom_master_chan = 1u;
      return 0;
    case SHENG_A80211_AWDL_SEC_MASTER_CHAN:
      st->sec_master_chan = (uint32_t)(*req_val);
      if (buf && len >= 8u) memcpy(&st->sec_master_chan, buf + 4, 4);
      st->custom_master_chan = 1u;
      return 0;
    case SHENG_A80211_AWDL_PREF_CHANNELS:
      if (buf && len >= 12u) {
        memcpy(&st->master_chan, buf + 4, 4);
        memcpy(&st->sec_master_chan, buf + 8, 4);
        st->custom_master_chan = 1u;
      }
      return 0;
    case SHENG_A80211_AWDL_SOCIAL_SLOTS:
      st->social_slots = (uint32_t)(*req_val) & 0xffu;
      if (buf && len >= 5u) st->social_slots = buf[4];
      return 0;
    case SHENG_A80211_AWDL_BTLE_STATE:
      st->btle_state = (uint8_t)((*req_val != 0) ? 1u : 0u);
      if (buf && len >= 8u) { uint32_t v = 0; memcpy(&v, buf + 4, 4); st->btle_state = (uint8_t)(v != 0); }
      return 0;
    case SHENG_A80211_AWDL_AF_TX_MODE:
      st->af_tx_mode = (uint32_t)(*req_val);
      if (buf && len >= 8u) memcpy(&st->af_tx_mode, buf + 4, 4);
      return 0;
    case SHENG_A80211_AWDL_ENCRYPTION_TYPE:
      st->encryption_type = (uint32_t)(*req_val);
      if (buf && len >= 8u) memcpy(&st->encryption_type, buf + 4, 4);
      return 0;
    default: {
      static const uint16_t kSetLowNoop[] SHENG_AWDL_DC = {
        SHENG_A80211_CHANNEL, SHENG_A80211_AWDL_SYNC_PARAMS,
        SHENG_A80211_AWDL_EXT_SM_PARAMS, SHENG_A80211_AWDL_CONT_ELECTION,
        SHENG_A80211_AWDL_BSSID, SHENG_A80211_AWDL_AW_AP_ALIGN,
        SHENG_A80211_AWDL_ELECTION_RSSI_THRESH, SHENG_A80211_AWDL_ELECTION_PARAMS,
        SHENG_A80211_GET_DEBUG_INFO, SHENG_A80211_RESET_CHIP,
      };
      if (sheng_awdl_in_u16_list(req_type, kSetLowNoop, sizeof(kSetLowNoop) / sizeof(kSetLowNoop[0]))) {
        return 0;
      }
      st->unknown_ioctls++;
      return err->err_opnotsupp;
    }
    }
  }

  /* ---- GET requests ---- */
  if (req_type >= 300) {
    static const uint16_t kGetHighStub[] SHENG_AWDL_DC = {
      SHENG_A80211_AWDL_LOW_LATENCY_STATS, SHENG_A80211_LOW_LATENCY_STATS,
      SHENG_A80211_AWDL_PEER_PRESENCE, SHENG_A80211_AWDL_CONFIG,
      SHENG_A80211_AWDL_GATEWAY_MAC, SHENG_A80211_AWDL_CHAN_MAP,
      SHENG_A80211_WOW_LPAS_CONFIG, SHENG_A80211_AWDL_DYNAMIC_SDB,
      SHENG_A80211_P2P_DEVICE_CAP, SHENG_A80211_P2P_STATE,
    };
    if (req_type == SHENG_A80211_USERSPACE_P2P_OPTIONS) {
      if (!buf || len < 16u) return err->err_inval;
      uint32_t ver = 1u, pad = 0u;
      memcpy(buf, &ver, 4u);
      memcpy(buf + 4u, &pad, 4u);
      memcpy(buf + 8u, &st->p2p_options_flags, 8u);
      *req_len = 16u;
      return 0;
    }
    if (req_type == SHENG_A80211_AWDL_MI_BITMAP) {
      if (!buf || len < 8u) return err->err_inval;
      uint32_t w[2] = { 1u, st->mi_bitmap };
      memcpy(buf, w, sizeof(w));
      *req_len = 8u;
      return 0;
    }
    if (req_type == SHENG_A80211_AWDL_UPDATE_SVC_COUNT || req_type == SHENG_A80211_AWDL_MAC_IN_USE) {
      uint32_t v = (req_type == SHENG_A80211_AWDL_UPDATE_SVC_COUNT) ? st->userspace_service_count : st->mac_in_use;
      if (!buf || len == 0u) { *req_val = (int32_t)v; return 0; }
      uint32_t w[2] = { 1u, v };
      uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
      memcpy(buf, w, n);
      *req_len = n;
      return 0;
    }
    if (req_type == SHENG_A80211_AWDL_VHT_CAP) {
      if (!buf || len < 8u) return err->err_inval;
      uint32_t n = len < 40u ? len : 40u;
      memset(buf, 0, n);
      uint32_t w[2] = { 1u, 0x038001b2u };
      memcpy(buf, w, sizeof(w));
      *req_len = n;
      return 0;
    }
    if (sheng_awdl_in_u16_list(req_type, kGetHighStub, sizeof(kGetHighStub) / sizeof(kGetHighStub[0]))) {
      if (!buf || len == 0u) { *req_val = 0; return 0; }
      memset(buf, 0, len);
      if (len >= 4u) { uint32_t ver = 1u; memcpy(buf, &ver, 4); }
      *req_len = len;
      return 0;
    }
    st->unknown_ioctls++;
    return err->err_opnotsupp;
  }
  switch (req_type) {
  case SHENG_A80211_SSID:
    *req_len = 0u;
    return 0;
  case SHENG_A80211_POWER: {
    uint32_t w[6] = { 1u, 1u, (uint32_t)(st->power_on && !st->sleeping ? 1u : 0u), 0u, 0u, 0u };
    if (!buf || len == 0u) { *req_val = (int32_t)w[2]; return 0; }
    uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case SHENG_A80211_STATE: {
    uint32_t v = (st->power_on && !st->sleeping &&
                  st->oper_mode != SHENG_AWDL_OPER_MODE_SUSPENDED &&
                  (st->sync_enabled || hw.enabled)) ? 4u : 0u;
    if (!buf || len == 0u) { *req_val = (int32_t)v; return 0; }
    uint32_t w[2] = { 1u, v };
    uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case SHENG_A80211_OP_MODE: {
    /* 0x80 = APPLE80211_M_AWDL */
    uint32_t v = 0x80u;
    if (!buf || len == 0u) { *req_val = (int32_t)v; return 0; }
    uint32_t w[2] = { 1u, v };
    uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case SHENG_A80211_PHY_MODE: {
    uint32_t w[3] = { 1u, SHENG_APPLE80211_SUPPORTED_MODES, SHENG_APPLE80211_MODE_11AC };
    if (!buf || len == 0u) { *req_val = (int32_t)w[2]; return 0; }
    uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case SHENG_A80211_RSSI: {
    uint32_t w[13];
    w[0] = 1u;
    w[1] = 1u;
    w[2] = 0u;
    uint32_t rssi = (uint32_t)(int32_t)(hw.peer_count > 0u ? hw.peers[0].rssi_dbm : -50);
    for (size_t i = 3u; i < 13u; i++) w[i] = rssi;
    if (!buf || len == 0u) { *req_val = (int32_t)rssi; return 0; }
    uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case SHENG_A80211_CARD_CAPS: {
    /* Verified macOS 27 layout: 23-byte raw capability bitmap (no version header).
     * Bit 32 = APPLE80211_CAP_AWDL (set); bit 72 = APPLE80211_CAP_NAN (clear). */
    if (!buf || len == 0u) return err->err_inval;
    uint8_t caps[SHENG_AWDL_CAPS_BYTES];
    memset(caps, 0, sizeof(caps));
    sheng_wifi_caps_fill(caps);
    caps[SHENG_AWDL_CAP_AWDL_BIT / 8u] |= (uint8_t)(1u << (SHENG_AWDL_CAP_AWDL_BIT % 8u));
    caps[SHENG_AWDL_CAP_NAN_BIT / 8u] &= (uint8_t)~(1u << (SHENG_AWDL_CAP_NAN_BIT % 8u));
    uint32_t n = len < SHENG_AWDL_CAPS_BYTES ? len : SHENG_AWDL_CAPS_BYTES;
    memcpy(buf, caps, n);
    *req_len = SHENG_AWDL_CAPS_BYTES;
    return 0;
  }
  case SHENG_A80211_VIRTUAL_IF_ROLE: {
    *req_val = (int32_t)SHENG_AWDL_VIRT_ROLE_AWDL;
    if (buf && len >= 4u) {
      uint32_t role = SHENG_AWDL_VIRT_ROLE_AWDL;
      memcpy(buf, &role, 4u);
      *req_len = 4u;
    }
    return 0;
  }
  case SHENG_A80211_VIRTUAL_IF_PARENT: {
    static const char kParent[] SHENG_AWDL_DC = "en0";
    if (!buf || len < 4u) return err->err_inval;
    uint32_t n = len < 16u ? len : 16u;
    memset(buf, 0, n);
    memcpy(buf, kParent, 4u);
    *req_len = n;
    return 0;
  }
  case SHENG_A80211_CHANNEL: {
    if (!buf || len < 16u) return err->err_inval;
    sheng_awdl_refresh_country(st, ops, NULL);
    uint32_t freq = hw.current_freq_mhz ? hw.current_freq_mhz : sheng_awdl_chan_to_freq_mhz((uint8_t)st->master_chan);
    if (!freq) freq = 5745u;
    uint32_t ver = 1u;
    struct sheng_wifi_channel ch;
    ch.version = 1u;
    ch.channel = sheng_wifi_channel_number(freq);
    ch.flags = sheng_wifi_channel_flags(freq, NW_BW_20);
    memcpy(buf, &ver, 4);
    memcpy(buf + 4, &ch, sizeof(ch));
    *req_len = 16u;
    return 0;
  }
  case SHENG_A80211_SUPPORTED_CHANNELS:
  case SHENG_A80211_HW_SUPPORTED_CHANS: {
    if (!buf || len < 8u) return err->err_inval;
    static const uint16_t kAwdlFreqs[] SHENG_AWDL_DC = {
      2437u, 5180u, 5200u, 5220u, 5240u, 5745u, 5765u, 5785u, 5805u, 5825u
    };
    uint32_t max_entries = (len - 8u) / (uint32_t)sizeof(struct sheng_wifi_channel);
    uint32_t count = (uint32_t)(sizeof(kAwdlFreqs) / sizeof(kAwdlFreqs[0]));
    if (count > max_entries) count = max_entries;
    uint32_t hdr[2] = { 1u, count };
    memcpy(buf, hdr, 8);
    for (uint32_t i = 0; i < count; i++) {
      struct sheng_wifi_channel ch;
      ch.version = 1u;
      ch.channel = sheng_wifi_channel_number(kAwdlFreqs[i]);
      ch.flags = sheng_wifi_channel_flags(kAwdlFreqs[i], NW_BW_20) | SHENG_APPLE80211_C_FLAG_ACTIVE;
      memcpy(buf + 8u + i * sizeof(ch), &ch, sizeof(ch));
    }
    *req_len = 8u + count * (uint32_t)sizeof(struct sheng_wifi_channel);
    return 0;
  }
  case SHENG_A80211_CHANNELS_INFO: {
    if (!buf || len < 16u) return err->err_inval;
    uint32_t hdr[4] = { 1u, 0u, 0u, 0u };
    memcpy(buf, hdr, sizeof(hdr));
    *req_len = sizeof(hdr);
    return 0;
  }
  case SHENG_A80211_DRIVER_VERSION:
  case SHENG_A80211_HARDWARE_VERSION: {
    static const char kDrvVer[] SHENG_AWDL_DC = "nativewifi-awdl 1";
    static const char kHwVer[] SHENG_AWDL_DC = "WCN7850";
    if (!buf || len == 0u) return err->err_inval;
    const char *s = (req_type == SHENG_A80211_DRIVER_VERSION) ? kDrvVer : kHwVer;
    size_t slen = strlen(s) + 1u;
    memset(buf, 0, len);
    size_t copy = slen < len ? slen : len - 1u;
    memcpy(buf, s, copy);
    *req_len = (uint32_t)slen;
    return 0;
  }
  case SHENG_A80211_COUNTRY_CODE: {
    if (!buf || len < 2u) return err->err_inval;
    char cc[3];
    sheng_awdl_refresh_country(st, ops, cc);
    uint32_t n = len < 3u ? len : 3u;
    memcpy(buf, cc, n);
    *req_len = 3u;
    return 0;
  }
  case SHENG_A80211_BSSID: {
    if (!buf || len < 6u) return err->err_inval;
    memcpy(buf, kShengAwdlBssid, 6u);
    *req_len = 6u;
    return 0;
  }
  case SHENG_A80211_AWDL_BSSID: {
    if (!buf || len < 10u) return err->err_inval;
    uint32_t ver = 1u;
    uint32_t n = len < 12u ? len : 12u;
    memset(buf, 0, n);
    memcpy(buf, &ver, 4u);
    memcpy(buf + 4u, kShengAwdlBssid, 6u);
    *req_len = n;
    return 0;
  }
  case SHENG_A80211_AWDL_OPER_MODE: {
    uint32_t v = st->oper_mode;
    if (!buf || len == 0u) { *req_val = (int32_t)v; return 0; }
    uint32_t w[2] = { 1u, v };
    uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case SHENG_A80211_AWDL_SYNC_ENABLED: {
    uint32_t v = (st->oper_mode != SHENG_AWDL_OPER_MODE_SUSPENDED &&
                  (st->sync_enabled || hw.enabled)) ? 1u : 0u;
    if (!buf || len == 0u) { *req_val = (int32_t)v; return 0; }
    /* macOS 27 apple80211_awdl_sync_enabled is 12 bytes with enabled at +8. */
    uint32_t w[3] = { 1u, 0u, v };
    uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case SHENG_A80211_AWDL_SYNC_STATE: {
    uint32_t v = 0u;
    if (st->oper_mode != SHENG_AWDL_OPER_MODE_SUSPENDED) {
      if (st->sync_enabled) v = (hw.enabled && !hw.is_master) ? 1u : 2u;
      else if (hw.enabled) v = hw.is_master ? 2u : 1u;
    }
    if (!buf || len == 0u) { *req_val = (int32_t)v; return 0; }
    uint32_t w[6] = { 1u, v, 0u, 0u, 0u, 0u };
    uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case SHENG_A80211_AWDL_ELECTION_ID:
  case SHENG_A80211_AWDL_ELECTION_METRIC:
  case SHENG_A80211_AWDL_GUARD_TIME:
  case SHENG_A80211_AWDL_PRESENCE_MODE:
  case SHENG_A80211_AWDL_CONT_ELECTION:
  case SHENG_A80211_AWDL_STRATEGY:
  case SHENG_A80211_AWDL_MASTER_CHAN:
  case SHENG_A80211_AWDL_SEC_MASTER_CHAN:
  case SHENG_A80211_AWDL_SOCIAL_SLOTS:
  case SHENG_A80211_AWDL_BTLE_STATE:
  case SHENG_A80211_AWDL_AF_TX_MODE:
  case SHENG_A80211_AWDL_ENCRYPTION_TYPE: {
    sheng_awdl_refresh_country(st, ops, NULL);
    uint32_t v = 0u;
    uint32_t max_bytes = 8u;
    if (req_type == SHENG_A80211_AWDL_ELECTION_ID) v = st->election_id;
    else if (req_type == SHENG_A80211_AWDL_ELECTION_METRIC) {
      v = hw.self_metric ? hw.self_metric : st->election_metric;
      max_bytes = 12u;
    } else if (req_type == SHENG_A80211_AWDL_GUARD_TIME) v = st->guard_time;
    else if (req_type == SHENG_A80211_AWDL_PRESENCE_MODE) v = st->presence_mode ? st->presence_mode : 4u;
    else if (req_type == SHENG_A80211_AWDL_CONT_ELECTION) v = 1u;
    else if (req_type == SHENG_A80211_AWDL_STRATEGY) { v = st->strategy; max_bytes = 24u; }
    else if (req_type == SHENG_A80211_AWDL_MASTER_CHAN) v = st->master_chan;
    else if (req_type == SHENG_A80211_AWDL_SEC_MASTER_CHAN) v = st->sec_master_chan;
    else if (req_type == SHENG_A80211_AWDL_SOCIAL_SLOTS) v = st->social_slots & 0xffu;
    else if (req_type == SHENG_A80211_AWDL_BTLE_STATE) { v = st->btle_state; max_bytes = 28u; }
    else if (req_type == SHENG_A80211_AWDL_AF_TX_MODE) v = st->af_tx_mode;
    else if (req_type == SHENG_A80211_AWDL_ENCRYPTION_TYPE) v = st->encryption_type;
    if (!buf || len == 0u) { *req_val = (int32_t)v; return 0; }
    uint32_t n = len < max_bytes ? len : max_bytes;
    memset(buf, 0, n);
    uint32_t w[2] = { 1u, v };
    memcpy(buf, w, n < sizeof(w) ? n : sizeof(w));
    *req_len = n;
    return 0;
  }
  case SHENG_A80211_AWDL_SYNC_CHANSEQ: {
    if (!buf || len < 24u) return err->err_inval;
    sheng_awdl_refresh_country(st, ops, NULL);
    uint8_t seq[16];
    int hw_has = 0;
    for (size_t i = 0; i < 16u; i++) {
      if (hw.chanseq[i] != 0u) { hw_has = 1; break; }
    }
    memcpy(seq, hw_has ? hw.chanseq : st->chanseq, 16u);
    if (len >= SHENG_AWDL_CHANSEQ_WIRE_BYTES) {
      memset(buf, 0, SHENG_AWDL_CHANSEQ_WIRE_BYTES);
      uint32_t ver = 1u;
      memcpy(buf, &ver, 4);
      buf[4] = 3u;  /* step_count = 3 (16 TU steps) */
      buf[5] = 16u; /* count = 16 slots */
      buf[6] = 1u;  /* encoding = 1 (simple channel) */
      buf[7] = 0u;  /* duplicate_count = 0 */
      for (uint32_t i = 0; i < 16u; i++) {
        uint16_t freq = sheng_awdl_chan_to_freq_mhz(seq[i]);
        if (!freq) continue;
        struct sheng_wifi_channel ch;
        ch.version = 1u;
        ch.channel = seq[i];
        ch.flags = sheng_wifi_channel_flags(freq, NW_BW_20);
        memcpy(buf + 12u + i * sizeof(ch), &ch, sizeof(ch));
      }
      *req_len = SHENG_AWDL_CHANSEQ_WIRE_BYTES;
      return 0;
    }
    uint32_t hdr[2] = { 1u, 16u };
    memcpy(buf, hdr, 8);
    memcpy(buf + 8, seq, 16);
    *req_len = 24u;
    return 0;
  }
  case SHENG_A80211_AWDL_ELECTION_PARAMS: {
    if (!buf || len < 32u) return err->err_inval;
    uint32_t n = len < SHENG_AWDL_ELECTION_PARAMS_BYTES ? len : SHENG_AWDL_ELECTION_PARAMS_BYTES;
    memset(buf, 0, n);
    uint32_t w[6] = {
      1u, (uint32_t)hw.dist_to_master, hw.master_counter,
      hw.self_metric ? hw.self_metric : st->election_metric,
      hw.master_metric ? hw.master_metric : st->election_metric,
      (uint32_t)hw.is_master,
    };
    memcpy(buf, w, sizeof(w));
    memcpy(buf + 24, hw.enabled ? hw.master_mac : st->mac, 6);
    *req_len = n;
    return 0;
  }
  case SHENG_A80211_AWDL_SYNC_PARAMS: {
    if (!buf || len < 20u) return err->err_inval;
    sheng_awdl_refresh_country(st, ops, NULL);
    uint32_t w[6] = {
      1u, 16u /* AW period TU */, st->presence_mode ? st->presence_mode : 4u,
      st->master_chan, st->sec_master_chan, 0u,
    };
    uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case SHENG_A80211_AWDL_STATISTICS: {
    if (!buf || len < 32u) return err->err_inval;
    uint32_t n = len < SHENG_AWDL_STATISTICS_MAX_BYTES ? len : SHENG_AWDL_STATISTICS_MAX_BYTES;
    memset(buf, 0, n);
    uint32_t w[8] = { 1u, hw.tx_psf, hw.tx_mif, hw.rx_psf, hw.rx_mif, hw.tx_data, hw.rx_data, hw.rx_dropped };
    memcpy(buf, w, sizeof(w));
    *req_len = n;
    return 0;
  }
  case SHENG_A80211_AWDL_PEER_DB: {
    if (!buf || len < 8u) return err->err_inval;
    uint32_t cap = len < SHENG_AWDL_PEER_DB_MAX_BYTES ? len : SHENG_AWDL_PEER_DB_MAX_BYTES;
    uint32_t hdr[2] = { 1u, hw.peer_count };
    memcpy(buf, hdr, 8);
    uint32_t avail = (cap - 8u) / 16u;
    uint32_t n = hw.peer_count < avail ? hw.peer_count : avail;
    for (uint32_t i = 0; i < n; i++) {
      uint8_t *dst = buf + 8u + i * 16u;
      memset(dst, 0, 16u);
      memcpy(dst, hw.peers[i].mac, 6);
      dst[6] = (uint8_t)hw.peers[i].rssi_dbm;
      dst[7] = hw.peers[i].version;
      uint32_t freq = hw.peers[i].last_freq_mhz;
      uint32_t age = hw.peers[i].age_ms;
      memcpy(dst + 8, &freq, 4);
      memcpy(dst + 12, &age, 4);
    }
    *req_len = 8u + n * 16u;
    return 0;
  }
  case SHENG_A80211_AWDL_PREF_CHANNELS: {
    if (!buf || len < 12u) return err->err_inval;
    sheng_awdl_refresh_country(st, ops, NULL);
    uint32_t w[3] = { 1u, st->master_chan, st->sec_master_chan };
    memcpy(buf, w, sizeof(w));
    *req_len = sizeof(w);
    return 0;
  }
  case SHENG_A80211_AWDL_PEER_TRAFFIC: {
    if (!buf || len < 4u) return err->err_inval;
    uint32_t n = len < SHENG_AWDL_PEER_TRAFFIC_BYTES ? len : SHENG_AWDL_PEER_TRAFFIC_BYTES;
    memset(buf, 0, n);
    if (st->peer_traffic_len > 0u) {
      uint32_t copy = st->peer_traffic_len < n ? st->peer_traffic_len : n;
      memcpy(buf, st->peer_traffic_blob, copy);
    } else {
      uint32_t ver = 1u;
      memcpy(buf, &ver, 4);
    }
    *req_len = n;
    return 0;
  }
  case SHENG_A80211_AWDL_SYNC_TEMPLATE: {
    if (!buf || len == 0u) return err->err_inval;
    uint32_t n = st->sync_template_len < len ? st->sync_template_len : len;
    if (n > 0u) memcpy(buf, st->sync_template, n);
    *req_len = st->sync_template_len;
    return 0;
  }
  case SHENG_A80211_AWDL_SERVICE_PARAMS: {
    if (!buf || len < 4u) return err->err_inval;
    uint32_t n = len < SHENG_AWDL_SERVICE_PARAMS_BYTES ? len : SHENG_AWDL_SERVICE_PARAMS_BYTES;
    memset(buf, 0, n);
    if (st->service_params_len > 0u) {
      uint32_t copy = st->service_params_len < n ? st->service_params_len : n;
      memcpy(buf, st->service_params, copy);
    } else {
      uint32_t ver = 1u;
      memcpy(buf, &ver, 4u);
    }
    *req_len = n;
    return 0;
  }
  default: {
    static const uint16_t kGetLowStub[] SHENG_AWDL_DC = {
      SHENG_A80211_PEER_DATA_STATS, SHENG_A80211_AWDL_EXT_SM_PARAMS,
      SHENG_A80211_AWDL_PEER_SVC_REQ, SHENG_A80211_AWDL_AW_AP_ALIGN,
      SHENG_A80211_AWDL_ELECTION_RSSI_THRESH, SHENG_A80211_AWDL_SERVICES,
    };
    if (sheng_awdl_in_u16_list(req_type, kGetLowStub, sizeof(kGetLowStub) / sizeof(kGetLowStub[0]))) {
      if (!buf || len == 0u) { *req_val = 0; return 0; }
      memset(buf, 0, len);
      if (len >= 4u) { uint32_t ver = 1u; memcpy(buf, &ver, 4); }
      *req_len = len;
      return 0;
    }
    st->unknown_ioctls++;
    return err->err_opnotsupp;
  }
  }
}

#ifdef __cplusplus
}
#endif

#endif /* SHENG_WIFI_AWDL_CORE_H */
