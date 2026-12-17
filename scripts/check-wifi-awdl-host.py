#!/usr/bin/env python3
"""Host ASan/UBSan test for macOS 27 software AWDL IOCTLs, MAC derivation,
CN/global social channels, wifip2pd/CoreWiFi struct alignment, NAN disable,
synchronous sleep-ack (<50 ms), and ShengEthernet/WifiAwdl invariants."""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r"""
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "WifiAwdlCore.h"

static int g_checks = 0;
#define CHECK(cond)                                                               \
  do {                                                                            \
    g_checks++;                                                                   \
    if (!(cond)) {                                                                \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
      exit(1);                                                                    \
    }                                                                             \
  } while (0)

struct MockDriver {
  struct nw_wifi_awdl_status st{};
  char country[3] = { 'X', 'X', 0 };
  int configure_calls = 0;
  int last_enable = -1;
  uint32_t last_mode = 0;
  int chanseq_calls = 0;
  int sleep_quiesce_calls = 0;
  int wake_calls = 0;
  int link_up = 0;
  int tx_action_calls = 0;
  uint8_t last_tx_dst[6] = {};
  uint32_t last_tx_freq = 0;
  std::vector<uint8_t> last_tx_body;
  int set_service_tlvs_calls = 0;
  std::vector<uint8_t> last_service_tlvs;
  std::vector<uint32_t> events;
  int presence_done_calls = 0;
  uint8_t last_presence_mac[6] = {};
};

static int m_configure(void *ctx, int enable, uint32_t mode, const uint8_t *mac) {
  auto *d = static_cast<MockDriver *>(ctx);
  d->configure_calls++;
  d->last_enable = enable;
  d->last_mode = mode;
  d->st.enabled = enable ? 1u : 0u;
  d->st.sync_enabled = enable ? 1u : 0u;
  d->st.oper_mode = enable ? mode : 0u;
  d->st.is_master = enable ? 1u : 0u;
  if (mac) memcpy(d->st.self_mac, mac, 6);
  if (mac) memcpy(d->st.master_mac, mac, 6);
  d->st.current_freq_mhz = enable ? 5745u : 0u;
  return 0;
}

static int m_set_chanseq(void *ctx, const uint16_t *freqs, size_t count) {
  auto *d = static_cast<MockDriver *>(ctx);
  d->chanseq_calls++;
  memset(d->st.chanseq, 0, sizeof(d->st.chanseq));
  for (size_t i = 0; i < count && i < 16u; i++) {
    if (freqs[i] == 2437u) d->st.chanseq[i] = 6u;
    else if (freqs[i] == 5220u) d->st.chanseq[i] = 44u;
    else if (freqs[i] == 5745u) d->st.chanseq[i] = 149u;
  }
  return 0;
}

static void m_status_get(void *ctx, struct nw_wifi_awdl_status *out) {
  auto *d = static_cast<MockDriver *>(ctx);
  *out = d->st;
}

static void m_country_get(void *ctx, char cc[3]) {
  auto *d = static_cast<MockDriver *>(ctx);
  memcpy(cc, d->country, 3);
}

static void m_sleep_quiesce(void *ctx) {
  auto *d = static_cast<MockDriver *>(ctx);
  d->sleep_quiesce_calls++;
  d->st.enabled = 0u;
  d->st.sync_enabled = 0u;
  d->st.oper_mode = 0u;
}

static void m_post_event(void *ctx, uint32_t code, const void *, size_t) {
  auto *d = static_cast<MockDriver *>(ctx);
  d->events.push_back(code);
}

static void m_set_link(void *ctx, int up) {
  auto *d = static_cast<MockDriver *>(ctx);
  d->link_up = up;
}

static void m_wake(void *ctx) {
  auto *d = static_cast<MockDriver *>(ctx);
  d->wake_calls++;
}
static void m_presence_done(void *ctx, const uint8_t mac[6]) {
  auto *d = static_cast<MockDriver *>(ctx);
  d->presence_done_calls++;
  memcpy(d->last_presence_mac, mac, 6);
}

static int m_tx_action(void *ctx, const uint8_t *dst_mac, uint32_t freq_mhz,
                       const uint8_t *action_body, size_t len) {
  auto *d = static_cast<MockDriver *>(ctx);
  d->tx_action_calls++;
  if (dst_mac) memcpy(d->last_tx_dst, dst_mac, 6);
  else memset(d->last_tx_dst, 0, 6);
  d->last_tx_freq = freq_mhz;
  d->last_tx_body.assign(action_body, action_body + len);
  return 0;
}

static int m_set_service_tlvs(void *ctx, const uint8_t *tlvs, size_t len) {
  auto *d = static_cast<MockDriver *>(ctx);
  d->set_service_tlvs_calls++;
  if (tlvs && len > 0u) d->last_service_tlvs.assign(tlvs, tlvs + len);
  else d->last_service_tlvs.clear();
  return 0;
}

static void build_peer_traffic(uint8_t *buf, const char *uid, const uint8_t peer_mac[6],
                               uint32_t active, uint32_t latency = 0u) {
  memset(buf, 0, SHENG_AWDL_PEER_TRAFFIC_BYTES);
  uint32_t ver1 = 1u;
  uint32_t ulen = uid ? static_cast<uint32_t>(strlen(uid)) : 0u;
  memcpy(buf, &ver1, 4u);
  if (peer_mac) memcpy(buf + SHENG_AWDL_PEER_TRAFFIC_ADDR_OFF, peer_mac, 6u);
  memcpy(buf + SHENG_AWDL_PEER_TRAFFIC_UID_LEN_OFF, &ulen, 4u);
  if (uid && ulen > 0u) memcpy(buf + SHENG_AWDL_PEER_TRAFFIC_UID_OFF, uid, ulen < 128u ? ulen : 128u);
  memcpy(buf + SHENG_AWDL_PEER_TRAFFIC_LATENCY_OFF, &latency, 4u);
  memcpy(buf + SHENG_AWDL_PEER_TRAFFIC_ACTIVE_OFF, &active, 4u);
}

int main() {
  // 1. Derived LAA MAC must be valid unicast LAA and distinct from primary en0 MAC.
  const uint8_t en0_mac[6] = { 0x02, 0x44, 0x55, 0x66, 0x77, 0x88 };
  uint8_t awdl_mac[6] = {};
  sheng_awdl_derive_mac(en0_mac, awdl_mac);
  CHECK((awdl_mac[0] & 0x03u) == 0x02u);
  CHECK(memcmp(en0_mac, awdl_mac, 6) != 0);

  const uint8_t ga_mac[6] = { 0x3c, 0x22, 0xfb, 0x01, 0x02, 0x03 };
  sheng_awdl_derive_mac(ga_mac, awdl_mac);
  CHECK((awdl_mac[0] & 0x03u) == 0x02u);
  CHECK(memcmp(ga_mac, awdl_mac, 6) != 0);

  MockDriver drv;
  struct sheng_awdl_ioctl_state st;
  sheng_awdl_state_init(&st, en0_mac);
  const struct sheng_awdl_ops ops = {
    &drv, m_configure, m_set_chanseq, m_status_get, m_country_get,
    m_sleep_quiesce, m_post_event, m_set_link, m_wake, m_tx_action, m_set_service_tlvs, m_presence_done
  };
  const struct sheng_awdl_errnos err = { EINVAL, EOPNOTSUPP };

  // 2. CoreWiFi / airportd virtual interface identity & caps (macOS 27).
  uint8_t buf[4096];
  int32_t val = 0;
  uint32_t len = 0;

  // VIRTUAL_IF_ROLE (96): both len=0 (user client 4 B) and len=4 (ioctl) return 6 (AWDL).
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_VIRTUAL_IF_ROLE, &val, &len, nullptr, 0) == 0);
  CHECK(val == 6);
  len = 4; val = 0;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_VIRTUAL_IF_ROLE, &val, &len, buf, sizeof(buf)) == 0);
  uint32_t role_out = 0;
  memcpy(&role_out, buf, 4);
  CHECK(len == 4 && role_out == 6u);

  // VIRTUAL_IF_PARENT (97): returns "en0".
  len = 16;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_VIRTUAL_IF_PARENT, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(len == 16 && strcmp(reinterpret_cast<char *>(buf), "en0") == 0);

  // BSSID (9): returns fixed Apple AWDL BSSID 00:25:00:FF:94:73.
  len = 6;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_BSSID, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(len == 6 && memcmp(buf, kShengAwdlBssid, 6) == 0);

  // CARD_CAPS (12): 23-byte raw bitmap, bit 32 (AWDL) SET, bit 72 (NAN) CLEAR.
  len = SHENG_AWDL_CAPS_BYTES;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_CARD_CAPS, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(len == 23u);
  CHECK((buf[32u / 8u] & (1u << (32u % 8u))) != 0);
  CHECK((buf[72u / 8u] & (1u << (72u % 8u))) == 0);

  len = 0; val = 0;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_OP_MODE, &val, &len, nullptr, 0) == 0);
  CHECK(val == 0x80);

  // 3. Country-code auto-refresh & explicit CN social channel update (ch 6 + ch 149).
  drv.country[0] = 'C'; drv.country[1] = 'N'; drv.country[2] = 0;
  len = 3;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_COUNTRY_CODE, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(buf[0] == 'C' && buf[1] == 'N' && buf[2] == 0);
  CHECK(st.master_chan == 149u && st.sec_master_chan == 6u);

  // GET PREF_CHANNELS (244, 12 B) must succeed (NOT blocked as NAN!) and report CN (149, 6).
  len = 12;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_PREF_CHANNELS, &val, &len, buf, sizeof(buf)) == 0);
  uint32_t pref[3] = {};
  memcpy(pref, buf, sizeof(pref));
  CHECK(len == 12u && pref[0] == 1u && pref[1] == 149u && pref[2] == 6u);

  // SET COUNTRY_CODE "CN" pushes Apple-aligned CN chanseq (slots 0/2/10 = ch 149, slot 8 = ch 6) and posts EV_COUNTRY_CODE (11).
  drv.events.clear();
  buf[0] = 'c'; buf[1] = 'n'; buf[2] = 0;
  len = 3;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_COUNTRY_CODE, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(drv.chanseq_calls == 1 && drv.st.chanseq[0] == 149u && drv.st.chanseq[2] == 149u &&
        drv.st.chanseq[8] == 6u && drv.st.chanseq[10] == 149u && drv.st.chanseq[4] == 0u);
  CHECK(drv.events.size() == 1u && drv.events[0] == SHENG_A80211_EV_COUNTRY_CODE);

  // 4a. Idle SUSPEND/RESUME (airportd SUSPEND AWDL during en0 join -> wifip2pd OPER_MODE=2,
  //     then RESUME -> OPER_MODE=0) must NOT activate AWDL or flap link_on/link_off when idle.
  {
    uint32_t mode_out[2] = { 99u, 99u };
    len = sizeof(mode_out);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_OPER_MODE, &val, &len, buf, sizeof(buf)) == 0);
    memcpy(mode_out, buf, sizeof(mode_out));
    CHECK(len == 8u && mode_out[1] == SHENG_AWDL_OPER_MODE_AUTO);

    drv.events.clear();
    uint32_t suspend_req[2] = { 0u, SHENG_AWDL_OPER_MODE_SUSPENDED };
    memcpy(buf, suspend_req, sizeof(suspend_req));
    len = sizeof(suspend_req); val = 0;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_OPER_MODE, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(drv.configure_calls == 0 && drv.link_up == 0 && drv.events.empty());
    CHECK(st.oper_mode == SHENG_AWDL_OPER_MODE_SUSPENDED && st.sync_enabled == 0u);

    len = sizeof(mode_out);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_OPER_MODE, &val, &len, buf, sizeof(buf)) == 0);
    memcpy(mode_out, buf, sizeof(mode_out));
    CHECK(len == 8u && mode_out[1] == SHENG_AWDL_OPER_MODE_SUSPENDED);

    // Invalid OPER_MODE (>= 3) must return EINVAL without changing state.
    uint32_t bad_mode_req[2] = { 0u, 3u };
    memcpy(buf, bad_mode_req, sizeof(bad_mode_req));
    len = sizeof(bad_mode_req); val = 0;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_OPER_MODE, &val, &len, buf, sizeof(buf)) == EINVAL);
    CHECK(st.oper_mode == SHENG_AWDL_OPER_MODE_SUSPENDED);

    // RESUME (OPER_MODE = 0 AUTO) while idle must keep AWDL OFF (no spurious link_on/link_off).
    uint32_t auto_req[2] = { 0u, SHENG_AWDL_OPER_MODE_AUTO };
    memcpy(buf, auto_req, sizeof(auto_req));
    len = sizeof(auto_req); val = 0;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_OPER_MODE, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(drv.configure_calls == 0 && drv.link_up == 0 && drv.events.empty());
    CHECK(st.oper_mode == SHENG_AWDL_OPER_MODE_AUTO && st.sync_enabled == 0u);

    // MANUAL (OPER_MODE = 1) while idle stays OFF and reports MANUAL on GET.
    uint32_t manual_req[2] = { 0u, SHENG_AWDL_OPER_MODE_MANUAL };
    memcpy(buf, manual_req, sizeof(manual_req));
    len = sizeof(manual_req); val = 0;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_OPER_MODE, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(drv.configure_calls == 0 && drv.link_up == 0 && st.oper_mode == SHENG_AWDL_OPER_MODE_MANUAL);
    len = sizeof(mode_out);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_OPER_MODE, &val, &len, buf, sizeof(buf)) == 0);
    memcpy(mode_out, buf, sizeof(mode_out));
    CHECK(len == 8u && mode_out[1] == SHENG_AWDL_OPER_MODE_MANUAL);

    // Back to AUTO (0) before active tests.
    memcpy(buf, auto_req, sizeof(auto_req));
    len = sizeof(auto_req); val = 0;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_OPER_MODE, &val, &len, buf, sizeof(buf)) == 0);
  }

  // 4b. Infra-only AirPlay / Media Playing must NEVER wake awdl0 and must suppress
  //     opportunistic AWDL; active is at offset 0xa8 (NOT 0x90 desired_latency!).
  const uint8_t peer_a[6] = { 0x02, 0x10, 0x20, 0x30, 0x40, 0x50 };
  const uint8_t peer_zero[6] = {};
  {
    drv.events.clear();
    // Regression: non-zero desired_latency at +0x90 with active=0 at +0xa8 must NOT wake awdl0.
    build_peer_traffic(buf, "airdrop", peer_a, 0u, 25u);
    len = SHENG_AWDL_PEER_TRAFFIC_BYTES;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_TRAFFIC, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(drv.configure_calls == 0 && drv.link_up == 0 && st.peer_traffic_active == 0u && st.explicit_awdl_active == 0u);

    // Infra AirPlay / Media Playing / AirPlay Sink Mode must NOT wake awdl0.
    build_peer_traffic(buf, "Active AirPlay over Infrastructure", peer_zero, 1u, 10u);
    len = SHENG_AWDL_PEER_TRAFFIC_BYTES;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_TRAFFIC, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(drv.configure_calls == 0 && drv.link_up == 0 && st.sync_enabled == 0u);
    CHECK(st.infra_airplay_active == 1u && st.peer_traffic_active == 0u);

    build_peer_traffic(buf, "Media Playing", peer_zero, 1u);
    len = SHENG_AWDL_PEER_TRAFFIC_BYTES;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_TRAFFIC, &val, &len, buf, sizeof(buf)) == 0);
    build_peer_traffic(buf, "AirPlay Sink Mode", peer_zero, 1u);
    len = SHENG_AWDL_PEER_TRAFFIC_BYTES;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_TRAFFIC, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.infra_airplay_active == 3u && drv.configure_calls == 0 && drv.link_up == 0);

    // Duplicate infra registration deduplicates (still 3, not 4).
    build_peer_traffic(buf, "Active AirPlay over Infrastructure", peer_zero, 1u);
    len = SHENG_AWDL_PEER_TRAFFIC_BYTES;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_TRAFFIC, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.infra_airplay_active == 3u);

    // While infra AirPlay is active, opportunistic discovery stays suppressed.
    build_peer_traffic(buf, "Fast AWDL Discovery", peer_zero, 1u);
    len = SHENG_AWDL_PEER_TRAFFIC_BYTES;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_TRAFFIC, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.peer_traffic_active == 1u && st.explicit_awdl_active == 0u);
    CHECK(drv.configure_calls == 0 && drv.link_up == 0 && st.sync_enabled == 0u);

    // Clear opportunistic + infra registrations back to idle.
    for (const char *tag : { "Fast AWDL Discovery", "Active AirPlay over Infrastructure", "Media Playing", "AirPlay Sink Mode" }) {
      build_peer_traffic(buf, tag, peer_zero, 0u);
      len = SHENG_AWDL_PEER_TRAFFIC_BYTES;
      CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_TRAFFIC, &val, &len, buf, sizeof(buf)) == 0);
    }
    CHECK(st.infra_airplay_active == 0u && st.peer_traffic_active == 0u && drv.configure_calls == 0 && drv.link_up == 0);
  }

  // 4c. SET PEER_TRAFFIC_REGISTRATION (164, 184 B, active=1 at offset 0xa8) for AirDrop
  //     activates AWDL & link, and deduplicates repeat registrations.
  drv.events.clear();
  uint32_t ver1 = 1u;
  build_peer_traffic(buf, "airdrop", peer_a, 1u);
  len = SHENG_AWDL_PEER_TRAFFIC_BYTES;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_TRAFFIC, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(drv.configure_calls == 1 && drv.last_enable == 1 && drv.last_mode == 1u && drv.link_up == 1);
  CHECK(st.peer_traffic_active == 1u && st.explicit_awdl_active == 1u && st.sync_enabled == 1u && st.oper_mode == SHENG_AWDL_OPER_MODE_AUTO);
  CHECK(drv.events.size() == 1u && drv.events[0] == SHENG_A80211_EV_AWDL_SYNC_STATE);
  CHECK(SHENG_A80211_EV_AWDL_SYNC_STATE == 46);
  // Duplicate registration must NOT leak refcount.
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_TRAFFIC, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(st.peer_traffic_active == 1u && st.explicit_awdl_active == 1u && drv.configure_calls == 1);

  // GET OPER_MODE (217) must stay AUTO (0), NOT leak driver internal mode (1).
  {
    uint32_t mode_out[2] = { 99u, 99u };
    len = sizeof(mode_out);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_OPER_MODE, &val, &len, buf, sizeof(buf)) == 0);
    memcpy(mode_out, buf, sizeof(mode_out));
    CHECK(len == 8u && mode_out[1] == SHENG_AWDL_OPER_MODE_AUTO);

    // GET SYNC_ENABLED (117, 12 B) reports enabled=1 at offset +8 (w[2]), matching wifip2pd.
    uint32_t sync_en[3] = {};
    len = sizeof(sync_en);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_SYNC_ENABLED, &val, &len, buf, sizeof(buf)) == 0);
    memcpy(sync_en, buf, sizeof(sync_en));
    CHECK(len == 12u && sync_en[0] == 1u && sync_en[2] == 1u);
  }

  // 5a. Active AWDL -> SUSPEND (OPER_MODE = 2) quiesces radio & drops link;
  //     RESUME (OPER_MODE = 0 AUTO) re-activates because peer_traffic_active > 0.
  {
    drv.events.clear();
    uint32_t suspend_req[2] = { 0u, SHENG_AWDL_OPER_MODE_SUSPENDED };
    memcpy(buf, suspend_req, sizeof(suspend_req));
    len = sizeof(suspend_req); val = 0;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_OPER_MODE, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(drv.configure_calls == 2 && drv.last_enable == 0 && drv.last_mode == 0u && drv.link_up == 0);
    CHECK(st.oper_mode == SHENG_AWDL_OPER_MODE_SUSPENDED && st.sync_enabled == 0u && st.peer_traffic_active == 1u);
    CHECK(drv.events.size() == 1u && drv.events[0] == SHENG_A80211_EV_AWDL_SYNC_STATE);

    len = 24;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_SYNC_STATE, &val, &len, buf, sizeof(buf)) == 0);
    uint32_t sync_st[2] = {};
    memcpy(sync_st, buf, sizeof(sync_st));
    CHECK(len == 24u && sync_st[0] == 1u && sync_st[1] == 0u);

    uint32_t sync_en[3] = {};
    len = sizeof(sync_en);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_SYNC_ENABLED, &val, &len, buf, sizeof(buf)) == 0);
    memcpy(sync_en, buf, sizeof(sync_en));
    CHECK(len == 12u && sync_en[2] == 0u);

    // RESUME (OPER_MODE = 0 AUTO) restores active AWDL & MASTER state.
    drv.events.clear();
    uint32_t auto_req[2] = { 0u, SHENG_AWDL_OPER_MODE_AUTO };
    memcpy(buf, auto_req, sizeof(auto_req));
    len = sizeof(auto_req); val = 0;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_OPER_MODE, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(drv.configure_calls == 3 && drv.last_enable == 1 && drv.last_mode == 1u && drv.link_up == 1);
    CHECK(st.oper_mode == SHENG_AWDL_OPER_MODE_AUTO && st.sync_enabled == 1u);
    CHECK(drv.events.size() == 1u && drv.events[0] == SHENG_A80211_EV_AWDL_SYNC_STATE);

    len = 24;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_SYNC_STATE, &val, &len, buf, sizeof(buf)) == 0);
    memcpy(sync_st, buf, sizeof(sync_st));
    CHECK(len == 24u && sync_st[0] == 1u && sync_st[1] == 2u);
  }

  // 5b. Unregistering PEER_TRAFFIC (active=0 at +0xa8, even with non-zero latency at +0x90) turns AWDL OFF;
  //     demand arriving while SUSPENDED stays suppressed until RESUME (AUTO); SYNC_ENABLED (117) respects SUSPEND.
  {
    build_peer_traffic(buf, "airdrop", peer_a, 0u, 99u);
    len = SHENG_AWDL_PEER_TRAFFIC_BYTES;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_TRAFFIC, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.peer_traffic_active == 0u && st.explicit_awdl_active == 0u && st.sync_enabled == 0u && drv.last_enable == 0 && drv.link_up == 0);

    // Suspend while OFF, then send PEER_TRAFFIC(active=1) + SYNC_ENABLED(1): must stay OFF.
    uint32_t suspend_req[2] = { 0u, SHENG_AWDL_OPER_MODE_SUSPENDED };
    memcpy(buf, suspend_req, sizeof(suspend_req));
    len = sizeof(suspend_req);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_OPER_MODE, &val, &len, buf, sizeof(buf)) == 0);
    int cfg_before = drv.configure_calls;

    build_peer_traffic(buf, "airdrop", peer_a, 1u);
    len = SHENG_AWDL_PEER_TRAFFIC_BYTES;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_TRAFFIC, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.peer_traffic_active == 1u && st.sync_enabled == 0u && drv.configure_calls == cfg_before && drv.link_up == 0);

    uint32_t sync_set_on[3] = { 1u, 0u, 1u };
    memcpy(buf, sync_set_on, sizeof(sync_set_on));
    len = sizeof(sync_set_on);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_SYNC_ENABLED, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.sync_requested == 1u && st.sync_enabled == 0u && drv.configure_calls == cfg_before && drv.link_up == 0);

    // Resume (OPER_MODE = 0 AUTO) activates deferred demand.
    uint32_t auto_req[2] = { 0u, SHENG_AWDL_OPER_MODE_AUTO };
    memcpy(buf, auto_req, sizeof(auto_req));
    len = sizeof(auto_req);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_OPER_MODE, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(drv.last_enable == 1 && drv.link_up == 1 && st.sync_enabled == 1u);

    // Explicit SET SYNC_ENABLED = 0 turns AWDL OFF.
    uint32_t sync_set_off[3] = { 1u, 0u, 0u };
    memcpy(buf, sync_set_off, sizeof(sync_set_off));
    len = sizeof(sync_set_off);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_SYNC_ENABLED, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(drv.last_enable == 0 && drv.link_up == 0 && st.sync_enabled == 0u && st.sync_requested == 0u && st.peer_traffic_active == 0u);

    // Regression: SYNC_ENABLED(1) -> SYNC_ENABLED(0) during live AirPlay Receiver must preserve
    // Active AirPlay over Infrastructure (infra_airplay_active > 0) so subsequent BLE
    // AWDL_ADVERTISERS (229) and opportunistic Fast AWDL Discovery stay suppressed until
    // AirPlay unregisters (active=0).
    build_peer_traffic(buf, "Active AirPlay over Infrastructure", peer_zero, 1u);
    len = SHENG_AWDL_PEER_TRAFFIC_BYTES;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_TRAFFIC, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.infra_airplay_active == 1u && st.sync_enabled == 0u && drv.link_up == 0);

    memcpy(buf, sync_set_on, sizeof(sync_set_on));
    len = sizeof(sync_set_on);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_SYNC_ENABLED, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.sync_enabled == 1u && drv.link_up == 1 && st.infra_airplay_active == 1u);

    memcpy(buf, sync_set_off, sizeof(sync_set_off));
    len = sizeof(sync_set_off);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_SYNC_ENABLED, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.sync_enabled == 0u && drv.link_up == 0 && st.infra_airplay_active == 1u);

    int cfg_suppressed = drv.configure_calls;
    memset(buf, 0, 44);
    const uint8_t ble_peer[6] = { 0x02, 0x81, 0x82, 0x83, 0x84, 0x85 };
    memcpy(buf + 38, ble_peer, 6);
    len = 44;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_ADVERTISERS, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.active_advertiser_count == 1u && st.sync_enabled == 0u && drv.link_up == 0 && drv.configure_calls == cfg_suppressed);

    build_peer_traffic(buf, "Fast AWDL Discovery", peer_zero, 1u);
    len = SHENG_AWDL_PEER_TRAFFIC_BYTES;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_TRAFFIC, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.peer_traffic_active == 1u && st.sync_enabled == 0u && drv.link_up == 0 && drv.configure_calls == cfg_suppressed);

    // Once AirPlay ends (active=0), infra_airplay_active drops to 0 and pending discovery activates awdl0.
    build_peer_traffic(buf, "Active AirPlay over Infrastructure", peer_zero, 0u);
    len = SHENG_AWDL_PEER_TRAFFIC_BYTES;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_TRAFFIC, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.infra_airplay_active == 0u && st.sync_enabled == 1u && drv.link_up == 1);

    // Cleanly clear discovery & BLE advertiser via SYNC_ENABLED(0).
    memcpy(buf, sync_set_off, sizeof(sync_set_off));
    len = sizeof(sync_set_off);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_SYNC_ENABLED, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.sync_enabled == 0u && drv.link_up == 0 && st.peer_traffic_active == 0u && st.active_advertiser_count == 0u);

    // Re-activate via PEER_TRAFFIC(active=1) for downstream chanseq/sleep tests.
    build_peer_traffic(buf, "airdrop", peer_a, 1u);
    len = SHENG_AWDL_PEER_TRAFFIC_BYTES;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_TRAFFIC, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(drv.last_enable == 1 && drv.link_up == 1 && st.peer_traffic_active == 1u);
  }

  // 6. macOS 27 400-byte SYNC_CHANSEQ (129) GET & SET round-trip.
  len = SHENG_AWDL_CHANSEQ_WIRE_BYTES;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_SYNC_CHANSEQ, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(len == 400u);
  CHECK(buf[4] == 3u && buf[5] == 16u && buf[6] == 1u);
  struct sheng_wifi_channel ch0{}, ch8{};
  memcpy(&ch0, buf + 12u + 0u * 12u, sizeof(ch0));
  memcpy(&ch8, buf + 12u + 8u * 12u, sizeof(ch8));
  CHECK(ch0.channel == 149u && (ch0.flags & SHENG_APPLE80211_C_FLAG_5GHZ) != 0);
  CHECK(ch8.channel == 6u && (ch8.flags & SHENG_APPLE80211_C_FLAG_2GHZ) != 0);

  // Modify slot 4 to ch 44 in the 400-byte wire struct and SET back.
  struct sheng_wifi_channel ch4 = { 1u, 44u, SHENG_APPLE80211_C_FLAG_5GHZ | SHENG_APPLE80211_C_FLAG_20MHZ };
  memcpy(buf + 12u + 4u * 12u, &ch4, sizeof(ch4));
  len = 400u;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_SYNC_CHANSEQ, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(drv.st.chanseq[0] == 149u && drv.st.chanseq[4] == 44u && drv.st.chanseq[8] == 6u);

  // 7. Corrected 26C5035r IOCTLs: SERVICE_PARAMS (119, 44 B -> encoded 0x06 TLV), PEER_SVC_REQ (120),
  //    OOB_REQ (149) / OOB_AUTO_REQ (225) / OOB_SEC_PAYLOAD (342), SYNC_TEMPLATE (151),
  //    AWDL_ADVERTISERS (229, 44 B), USERSPACE_P2P_OPTIONS (389), UPDATE_SVC_COUNT (395),
  //    MI_BITMAP (416), CONFIG (432), MAC_IN_USE (495), WOW_LPAS (496), VIRTUAL_IF_STATE (503).
  memset(buf, 0, 44);
  memcpy(buf, &ver1, 4);
  uint16_t sp_sui = 0x1255u;
  uint32_t sp_mask = 0x00000005u; /* bits 0 and 2 -> 2 value bytes -> 14 B 0x06 TLV */
  memcpy(buf + 4, &sp_sui, 2);
  memcpy(buf + 8, &sp_mask, 4);
  buf[12] = 0xa1u;
  buf[14] = 0xc3u;
  len = 44;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_SERVICE_PARAMS, &val, &len, buf, sizeof(buf)) == 0);
  /* Verify IOCTL 119 immediately encodes & forwards exact 26C5035r 0x06 ServiceParams TLV! */
  CHECK(drv.last_service_tlvs.size() == 14u);
  CHECK(drv.last_service_tlvs[0] == 0x06u && drv.last_service_tlvs[1] == 11u && drv.last_service_tlvs[2] == 0u);
  CHECK(drv.last_service_tlvs[6] == 0x55u && drv.last_service_tlvs[7] == 0x12u);
  CHECK(drv.last_service_tlvs[8] == 0x05u && drv.last_service_tlvs[12] == 0xa1u && drv.last_service_tlvs[13] == 0xc3u);
  memset(buf, 0, 44);
  len = 44;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_SERVICE_PARAMS, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(len == 44u && buf[4] == 0x55u && buf[5] == 0x12u);

  // PEER_SVC_REQ (120): local 0x01 Service Request + 0x02 Service Response -> combined 0x06 + 0x01/0x02 set_service_tlvs,
  // 2048 B multi-daemon non-truncation (mDNS + rapportd + _airdrop._tcp = 858 B > old 512 B cap!),
  // unicast peer tx_action (freq=0u), dedup & delete.
  {
    const uint8_t tlv1[] = { 0x01u, 0x04u, 0x00u, 0xdeu, 0xadu, 0xbeu, 0xefu };
    const uint8_t tlv2[] = { 0x02u, 0x03u, 0x00u, 0x11u, 0x22u, 0x33u };
    memset(buf, 0, 64);
    memcpy(buf, &ver1, 4);
    uint16_t dlen = sizeof(tlv1) + sizeof(tlv2);
    memcpy(buf + 16, &dlen, 2);
    memcpy(buf + 20, tlv1, sizeof(tlv1));
    memcpy(buf + 20 + sizeof(tlv1), tlv2, sizeof(tlv2));
    len = 20u + dlen;
    int tx0 = drv.tx_action_calls, svc0 = drv.set_service_tlvs_calls;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_SVC_REQ, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.active_service_count == 2u && st.service_tlvs_len == dlen);
    /* The records are stored as given, but only valid 0x02 records reach the air (re-encoded, see the on-air
     * records block): the 0x01 never does, and this 0x02 does not parse. The 0x06 keeps IOCTL 119's bitmap and
     * its SUI goes up by one for the 0x02 IOCTL. */
    CHECK(drv.set_service_tlvs_calls == svc0 + 1 && drv.last_service_tlvs.size() == 14u);
    CHECK(drv.last_service_tlvs[0] == 0x06u && drv.last_service_tlvs[6] == 0x56u && drv.last_service_tlvs[7] == 0x12u);
    /* Local records are carried on scheduled PSF/MIF (no bare ch-44-pinned tx_action). */
    CHECK(drv.tx_action_calls == tx0);

    // Duplicate add must deduplicate without growing service_tlvs_len.
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_SVC_REQ, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.active_service_count == 2u && st.service_tlvs_len == dlen);

    // Unicast service request to specific peer sends via tx_action with freq=0u (any active social ROC).
    const uint8_t unicast_peer[6] = { 0x02, 0xaa, 0xbb, 0xcc, 0xdd, 0xee };
    memcpy(buf + 4, unicast_peer, 6);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_SVC_REQ, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(drv.tx_action_calls == tx0 + 1 && drv.last_tx_body.size() == 16u + dlen);
    CHECK(drv.last_tx_body[0] == 0x7fu && drv.last_tx_body[1] == 0x00u && drv.last_tx_body[2] == 0x17u &&
          drv.last_tx_body[3] == 0xf2u && drv.last_tx_body[4] == 0x08u && drv.last_tx_body[5] == 0x10u);
    CHECK(memcmp(drv.last_tx_dst, unicast_peer, 6) == 0 && drv.last_tx_freq == 0u && st.active_service_count == 2u);

    // cd88n regression: push 478 B of rapportd/mDNS TLVs followed by 293 B of _airdrop._tcp TLVs -> ZERO truncation!
    const uint16_t rec_lens[] = { 38u, 37u, 81u, 49u, 43u, 144u, 86u, 55u, 140u, 98u };
    size_t expected_extra = 0u;
    for (size_t idx = 0; idx < sizeof(rec_lens) / sizeof(rec_lens[0]); idx++) {
      uint16_t rlen = rec_lens[idx];
      uint16_t vlen = (uint16_t)(rlen - 3u);
      memset(buf, 0, 20u + rlen);
      memcpy(buf, &ver1, 4);
      memcpy(buf + 16, &rlen, 2);
      buf[20] = 0x02u;
      memcpy(buf + 21, &vlen, 2);
      buf[23] = (uint8_t)(0x80u + idx);
      memset(buf + 24, (uint8_t)(0x30u + idx), (size_t)vlen - 1u);
      len = 20u + rlen;
      CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_SVC_REQ, &val, &len, buf, sizeof(buf)) == 0);
      expected_extra += rlen;
    }
    CHECK(st.active_service_count == 12u && st.service_tlvs_len == dlen + expected_extra);
    CHECK(drv.last_service_tlvs.size() == 14u); /* stored in full; none of these parse, so only the 0x06 is sent */

    // Clear all local services (delete_request=1, data_len=0) & clear SERVICE_PARAMS bitmask.
    memset(buf, 0, 64);
    memcpy(buf, &ver1, 4);
    buf[10] = 1u;
    uint16_t d0 = 0u;
    memcpy(buf + 16, &d0, 2);
    len = 20u;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_SVC_REQ, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.active_service_count == 0u && st.service_tlvs_len == 0u);
    memset(buf, 0, 44);
    memcpy(buf, &ver1, 4);
    len = 44u;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_SERVICE_PARAMS, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(drv.last_service_tlvs.empty());
  }

  // OOB_REQ (149) / OOB_AUTO_REQ (225) / OOB_SEC_PAYLOAD (342): routes embedded AWDL Action Frame via tx_action.
  {
    const uint8_t dst_oob[6] = { 0x02, 0x33, 0x44, 0x55, 0x66, 0x77 };
    memset(buf, 0, 64);
    memcpy(buf, &ver1, 4);
    memcpy(buf + 4, dst_oob, 6);
    uint16_t ch44 = 44u;
    memcpy(buf + 20, &ch44, 2);
    const uint8_t af_oob[20] = {
      0x7f, 0x00, 0x17, 0xf2, 0x08, 0x10, 0x03, 0x00,
      0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
      0x01, 0x01, 0x00, 0x42
    };
    memcpy(buf + 24, af_oob, sizeof(af_oob));
    len = 24u + sizeof(af_oob);
    int tx0 = drv.tx_action_calls;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_OOB_REQ, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(drv.tx_action_calls == tx0 + 1 && drv.last_tx_freq == 5220u);
    CHECK(memcmp(drv.last_tx_dst, dst_oob, 6) == 0 && drv.last_tx_body.size() == sizeof(af_oob));
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_OOB_AUTO_REQ, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(drv.tx_action_calls == tx0 + 2);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_OOB_SEC_PAYLOAD, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(drv.tx_action_calls == tx0 + 3);
  }

  // SYNC_FRAME_TEMPLATE (151): stores template & extracts embedded service TLVs after 16-byte AF header.
  {
    const uint8_t tmpl[22] = {
      0x7f, 0x00, 0x17, 0xf2, 0x08, 0x10, 0x03, 0x00,
      0, 0, 0, 0, 0, 0, 0, 0,
      0x02, 0x03, 0x00, 0xaa, 0xbb, 0xcc
    };
    memcpy(buf, tmpl, sizeof(tmpl));
    len = sizeof(tmpl);
    int svc0 = drv.set_service_tlvs_calls;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_SYNC_TEMPLATE, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(drv.set_service_tlvs_calls == svc0 + 1 && drv.last_service_tlvs.size() == 6u && drv.last_service_tlvs[0] == 0x02u);
    memset(buf, 0, 32);
    len = 32;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_SYNC_TEMPLATE, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(len == sizeof(tmpl) && memcmp(buf, tmpl, sizeof(tmpl)) == 0);
  }

  // AWDL_ADVERTISERS (229, 44 B): valid 44 B deduplicates & wrong len fails with EINVAL.
  {
    memset(buf, 0, 44);
    const uint8_t adv_mac[6] = { 0x02, 0x71, 0x72, 0x73, 0x74, 0x75 };
    memcpy(buf + 38, adv_mac, 6);
    len = 40;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_ADVERTISERS, &val, &len, buf, sizeof(buf)) == EINVAL);
    len = 44;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_ADVERTISERS, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.active_advertiser_count == 1u);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_ADVERTISERS, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.active_advertiser_count == 1u);
    memset(buf + 38, 0, 6);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_ADVERTISERS, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.active_advertiser_count == 0u);
  }

  // USERSPACE_P2P_OPTIONS (389), AWDL_UPDATE_SVC_COUNT (395), MI_BITMAP (416), CONFIG (432),
  // AWDL_MAC_IN_USE (495), WOW_LPAS_CONFIG (496), VIRTUAL_IF_STATE (503) — NONE blocked as NAN!
  {
    uint64_t p2p_flags = 0x123456789abcdef0ULL;
    memset(buf, 0, 16);
    memcpy(buf, &ver1, 4);
    memcpy(buf + 8, &p2p_flags, 8);
    len = 16;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_USERSPACE_P2P_OPTIONS, &val, &len, buf, sizeof(buf)) == 0);
    memset(buf, 0, 16);
    len = 16;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_USERSPACE_P2P_OPTIONS, &val, &len, buf, sizeof(buf)) == 0);
    uint64_t got_flags = 0;
    memcpy(&got_flags, buf + 8, 8);
    CHECK(len == 16u && got_flags == p2p_flags);

    uint32_t svc_cnt[2] = { 1u, 3u };
    memcpy(buf, svc_cnt, sizeof(svc_cnt));
    len = 8;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_UPDATE_SVC_COUNT, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.userspace_service_count == 3u);
    svc_cnt[1] = 0u;
    memcpy(buf, svc_cnt, sizeof(svc_cnt));
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_UPDATE_SVC_COUNT, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.userspace_service_count == 0u);

    uint32_t mi[2] = { 1u, 0x5a5au };
    memcpy(buf, mi, sizeof(mi));
    len = 8;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_MI_BITMAP, &val, &len, buf, sizeof(buf)) == 0);
    memset(buf, 0, 8);
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_MI_BITMAP, &val, &len, buf, sizeof(buf)) == 0);
    uint32_t mi_out[2] = {};
    memcpy(mi_out, buf, sizeof(mi_out));
    CHECK(mi_out[1] == 0x5a5au);

    len = 16;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_CONFIG, &val, &len, buf, sizeof(buf)) == 0);
    uint32_t mac_use[2] = { 1u, 1u };
    memcpy(buf, mac_use, sizeof(mac_use));
    len = 8;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_MAC_IN_USE, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.mac_in_use == 1u);
    len = 8;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_WOW_LPAS_CONFIG, &val, &len, buf, sizeof(buf)) == 0);
    len = 16;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_VIRTUAL_IF_STATE, &val, &len, buf, sizeof(buf)) == EINVAL);
    len = 20;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_VIRTUAL_IF_STATE, &val, &len, buf, sizeof(buf)) == 0);
    CHECK(st.nan_rejects == 0u);
  }

  len = 56;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_ELECTION_PARAMS, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(len == 56u);

  len = 3752;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_STATISTICS, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(len == 3752u);

  len = 24;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_SYNC_PARAMS, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(len == 24u);

  memset(buf, 0, 8);
  memcpy(buf, &ver1, 4);
  buf[4] = 3u;
  len = 8;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_SOCIAL_SLOTS, &val, &len, buf, sizeof(buf)) == 0);
  len = 8;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_SOCIAL_SLOTS, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(len == 8u && buf[4] == 3u);

  drv.st.peer_count = 1u;
  const uint8_t peer_mac[6] = { 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff };
  memcpy(drv.st.peers[0].mac, peer_mac, 6);
  drv.st.peers[0].rssi_dbm = -48;
  drv.st.peers[0].version = 0x10u;
  drv.st.peers[0].last_freq_mhz = 5745u;
  drv.st.peers[0].age_ms = 250u;
  len = 64;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_AWDL_PEER_DB, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(len == 24u && memcmp(buf + 8, peer_mac, 6) == 0);

  // 8. Real NAN IOCTL (268 = NAN_ENABLED) must return EOPNOTSUPP and increment nan_rejects;
  //    llw0 create (293) returns EOPNOTSUPP without counting as NAN.
  len = 16;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, 268, &val, &len, buf, sizeof(buf)) == EOPNOTSUPP);
  CHECK(st.nan_rejects == 1u);
  len = 24;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_LLW_IF_CREATE, &val, &len, buf, sizeof(buf)) == EOPNOTSUPP);
  CHECK(st.nan_rejects == 1u);

  // 9. Synchronous sleep-ack on kPower(0) must complete well under 50 ms and post
  //    kEvPowerChanged (1) + APPLE80211_M_DRIVER_AVAILABLE (55).
  drv.events.clear();
  uint32_t pwr_off[3] = { 1u, 1u, 0u };
  memcpy(buf, pwr_off, sizeof(pwr_off));
  len = sizeof(pwr_off);
  auto t0 = std::chrono::steady_clock::now();
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_POWER, &val, &len, buf, sizeof(buf)) == 0);
  auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - t0).count();
  CHECK(elapsed_ms < 50);
  CHECK(drv.sleep_quiesce_calls == 1);
  CHECK(drv.link_up == 0);
  CHECK(st.sleep_acks == 1u && st.power_on == 0u && st.sleeping == 1u &&
        st.peer_traffic_active == 0u && st.explicit_awdl_active == 0u &&
        st.infra_airplay_active == 0u && st.active_service_count == 0u &&
        st.active_advertiser_count == 0u && drv.last_service_tlvs.empty());
  CHECK(drv.events.size() == 2u);
  CHECK(drv.events[0] == SHENG_A80211_EV_POWER_CHANGED);
  CHECK(drv.events[1] == SHENG_A80211_EV_DRIVER_AVAILABLE);
  CHECK(SHENG_A80211_EV_DRIVER_AVAILABLE == 55);

  // 10. Wake notification posts APPLE80211_M_DRIVER_AVAILABLE (55) again.
  //     After explicit kPower(0) above, wake keeps power_on == 0 until radio power is turned back on.
  drv.events.clear();
  sheng_awdl_handle_wake(&st, &ops);
  CHECK(st.sleeping == 0u && st.power_on == 0u);
  CHECK(drv.events.size() == 1u && drv.events[0] == SHENG_A80211_EV_DRIVER_AVAILABLE);

  // 10b. System sleep/wake regression (cd88an): when Wi-Fi radio is ON, even back-to-back
  //      sleep quiesce calls (ShengSleep + PMRootDomain) followed by system wake MUST restore
  //      power_on == 1 so subsequent AirDrop/SYNC_ENABLED reactivates awdl0 without reboot!
  sheng_awdl_handle_radio_power(&st, &ops, 1);
  CHECK(st.power_on == 1u && st.sleeping == 0u);
  sheng_awdl_handle_sleep(&st, &ops);
  sheng_awdl_handle_sleep(&st, &ops);
  CHECK(st.sleeping == 1u && st.power_on == 0u && drv.link_up == 0);
  sheng_awdl_handle_wake(&st, &ops);
  CHECK(st.sleeping == 0u && st.power_on == 1u);
  uint32_t sync_on[3] = { 1u, 0u, 1u };
  memcpy(buf, sync_on, sizeof(sync_on));
  len = sizeof(sync_on); val = 1;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_SYNC_ENABLED, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(st.sync_enabled == 1u && drv.link_up == 1);
  // Explicit radio off stays off across wake until radio is turned back on.
  sheng_awdl_handle_radio_power(&st, &ops, 0);
  CHECK(st.power_on == 0u && drv.link_up == 0);
  sheng_awdl_handle_wake(&st, &ops);
  CHECK(st.sleeping == 0u && st.power_on == 0u);
  sheng_awdl_handle_radio_power(&st, &ops, 1);
  CHECK(st.power_on == 1u && st.sleeping == 0u);

  // 11. IO80211 IOUC event pipe ring layout, wraparound 'P' padding, consumer roundtrip, and bounds hardening.
  static_assert(sizeof(sheng_awdl_iouc_event_meta) == 0x30u, "IOUC event metadata must be 48 bytes");
  static_assert(offsetof(sheng_awdl_iouc_event_meta, state) == 0x00u, "state offset");
  static_assert(offsetof(sheng_awdl_iouc_event_meta, flags) == 0x04u, "flags offset");
  static_assert(offsetof(sheng_awdl_iouc_event_meta, sequence) == 0x06u, "sequence offset");
  static_assert(offsetof(sheng_awdl_iouc_event_meta, timestamp_sec) == 0x08u, "timestamp_sec offset");
  static_assert(offsetof(sheng_awdl_iouc_event_meta, timestamp_usec) == 0x10u, "timestamp_usec offset");
  static_assert(offsetof(sheng_awdl_iouc_event_meta, payload_length) == 0x18u, "payload_length offset");
  static_assert(offsetof(sheng_awdl_iouc_event_meta, padding) == 0x1au, "padding offset");
  static_assert(offsetof(sheng_awdl_iouc_event_meta, event_code) == 0x1cu, "event_code offset");
  static_assert(offsetof(sheng_awdl_iouc_event_meta, ifname) == 0x20u, "ifname offset");
  {
    constexpr uint32_t kTestRing = 4096u;
    uint8_t ring[kTestRing];
    memset(ring, 0xaa, sizeof(ring));
    volatile sheng_awdl_iouc_ring_state rstate = { 0u, 0u };
    uint16_t seq = 0u;

    auto consume_one = [&](uint32_t &out_code, uint16_t &out_seq, std::vector<uint8_t> &out_payload) -> bool {
      uint32_t r = rstate.read_offset;
      const uint32_t w = rstate.write_offset;
      while (r != w) {
        uint32_t word = 0u;
        memcpy(&word, ring + r, 4u);
        if (word == SHENG_AWDL_IOUC_STATE_PAD || (kTestRing - r) < sizeof(sheng_awdl_iouc_event_meta)) {
          r = (r + 4u) % kTestRing;
          rstate.read_offset = r;
          continue;
        }
        sheng_awdl_iouc_event_meta m{};
        memcpy(&m, ring + r, sizeof(m));
        CHECK(m.state == SHENG_AWDL_IOUC_STATE_VALID);
        CHECK(strcmp(m.ifname, "awdl0") == 0);
        CHECK(((m.payload_length + m.padding) & 3u) == 0u);
        CHECK(r + sizeof(m) + m.payload_length + m.padding <= kTestRing);
        out_code = m.event_code;
        out_seq = m.sequence;
        out_payload.assign(ring + r + sizeof(m), ring + r + sizeof(m) + m.payload_length);
        for (uint16_t p = 0; p < m.padding; ++p) {
          CHECK(ring[r + sizeof(m) + m.payload_length + p] == 0u);
        }
        r = (r + static_cast<uint32_t>(sizeof(m)) + m.payload_length + m.padding) % kTestRing;
        rstate.read_offset = r;
        return true;
      }
      return false;
    };

    // Stream 120 variable-sized events across multiple wraparounds (exercises 'P' tail padding & exact-end wrap).
    const size_t lens[] = { 0u, 1u, 2u, 3u, 4u, 7u, 19u, 64u, 113u };
    for (int i = 0; i < 120; ++i) {
      const size_t plen = lens[i % (sizeof(lens) / sizeof(lens[0]))];
      std::vector<uint8_t> p(plen);
      for (size_t j = 0; j < plen; ++j) p[j] = static_cast<uint8_t>((i * 13 + j) & 0xff);
      CHECK(sheng_awdl_iouc_ring_write(ring, kTestRing, &rstate, &seq,
                                       static_cast<uint32_t>(40 + (i % 16)), "awdl0",
                                       plen ? p.data() : nullptr, plen,
                                       1700000000ULL + static_cast<uint64_t>(i), 123456ULL) == 1);
      uint32_t got_code = 0u;
      uint16_t got_seq = 0u;
      std::vector<uint8_t> got_p;
      CHECK(consume_one(got_code, got_seq, got_p));
      CHECK(got_code == static_cast<uint32_t>(40 + (i % 16)));
      CHECK(got_seq == static_cast<uint16_t>(i + 1));
      CHECK(got_p == p);
    }
    CHECK(rstate.read_offset == rstate.write_offset);

    // Full-ring rejection must not corrupt unread entries or advance write_offset onto read_offset.
    rstate.read_offset = 0u;
    rstate.write_offset = 0u;
    int queued = 0;
    uint8_t chunk[200];
    memset(chunk, 0x5a, sizeof(chunk));
    while (sheng_awdl_iouc_ring_write(ring, kTestRing, &rstate, &seq, 46u, "awdl0", chunk, sizeof(chunk), 1ULL, 2ULL) == 1) {
      queued++;
      CHECK(queued <= 32);
    }
    CHECK(queued >= 15);
    CHECK(rstate.write_offset != rstate.read_offset);
    int drained = 0;
    uint32_t dc = 0u; uint16_t ds = 0u; std::vector<uint8_t> dp;
    while (consume_one(dc, ds, dp)) {
      CHECK(dc == 46u && dp.size() == sizeof(chunk));
      drained++;
    }
    CHECK(drained == queued);

    // Untrusted userspace corruption / oversized payload rejection.
    rstate.read_offset = kTestRing + 4u;
    CHECK(sheng_awdl_iouc_ring_write(ring, kTestRing, &rstate, &seq, 1u, "awdl0", nullptr, 0u, 0ULL, 0ULL) == 0);
    rstate.read_offset = 3u;
    CHECK(sheng_awdl_iouc_ring_write(ring, kTestRing, &rstate, &seq, 1u, "awdl0", nullptr, 0u, 0ULL, 0ULL) == 0);
    rstate.read_offset = 0u; rstate.write_offset = 0u;
    CHECK(sheng_awdl_iouc_ring_write(ring, kTestRing, &rstate, &seq, 1u, "awdl0", chunk, SHENG_AWDL_IOUC_MAX_PAYLOAD + 1u, 0ULL, 0ULL) == 0);

    // 12. Event 0x30 (48) apple80211_act_frm_hdr (0x48 B) exact ABI layout + IOUC ring delivery.
    static_assert(sizeof(sheng_awdl_act_frm_hdr) == 0x48u, "apple80211_act_frm_hdr must be 72 bytes");
    static_assert(offsetof(sheng_awdl_act_frm_hdr, mac_address) == 0x00u, "mac_address offset");
    static_assert(offsetof(sheng_awdl_act_frm_hdr, bssid) == 0x06u, "bssid offset");
    static_assert(offsetof(sheng_awdl_act_frm_hdr, channel_version) == 0x0cu, "channel_version offset");
    static_assert(offsetof(sheng_awdl_act_frm_hdr, channel) == 0x10u, "channel offset");
    static_assert(offsetof(sheng_awdl_act_frm_hdr, channel_flags) == 0x14u, "channel_flags offset");
    static_assert(offsetof(sheng_awdl_act_frm_hdr, flags) == 0x18u, "flags offset");
    static_assert(offsetof(sheng_awdl_act_frm_hdr, dwell_time) == 0x1cu, "dwell_time offset");
    static_assert(offsetof(sheng_awdl_act_frm_hdr, lifetime) == 0x20u, "lifetime offset");
    static_assert(offsetof(sheng_awdl_act_frm_hdr, token) == 0x24u, "token offset");
    static_assert(offsetof(sheng_awdl_act_frm_hdr, rate) == 0x28u, "rate offset");
    static_assert(offsetof(sheng_awdl_act_frm_hdr, rssi) == 0x2cu, "rssi offset");
    static_assert(offsetof(sheng_awdl_act_frm_hdr, mactime) == 0x30u, "mactime offset");
    static_assert(offsetof(sheng_awdl_act_frm_hdr, tsf) == 0x38u, "tsf offset");
    static_assert(offsetof(sheng_awdl_act_frm_hdr, chain_rssi_present) == 0x40u, "chain_rssi_present offset");
    static_assert(offsetof(sheng_awdl_act_frm_hdr, chain_rssi) == 0x44u, "chain_rssi offset");
    CHECK(SHENG_A80211_EV_AWDL_AF_RX == 0x30u);

    struct nw_wifi_awdl_action_meta meta{};
    const uint8_t src_peer[6] = { 0x02, 0xde, 0xad, 0xbe, 0xef, 0x01 };
    memcpy(meta.src_mac, src_peer, 6);
    memcpy(meta.bssid, kShengAwdlBssid, 6);
    meta.rssi_dbm = -47;
    meta.subtype = 0x03u;
    meta.freq_mhz = 5745u;
    meta.rx_ts_us = 0x0000000123456789ULL;
    const uint8_t af_body[22] = {
      0x7f, 0x00, 0x17, 0xf2, 0x08, 0x10, 0x03, 0x00,
      0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80,
      0x02, 0x03, 0x00, 0x41, 0x42, 0x43
    };
    uint8_t ev_buf[256];
    size_t ev_len = 0;
    CHECK(sheng_awdl_build_af_rx_event(&meta, af_body, sizeof(af_body), ev_buf, sizeof(ev_buf), &ev_len) == 1);
    CHECK(ev_len == 0x48u + sizeof(af_body));
    sheng_awdl_act_frm_hdr hdr{};
    memcpy(&hdr, ev_buf, sizeof(hdr));
    CHECK(memcmp(hdr.mac_address, src_peer, 6) == 0);
    CHECK(memcmp(hdr.bssid, kShengAwdlBssid, 6) == 0);
    CHECK(hdr.channel_version == 1u && hdr.channel == 149u);
    CHECK((hdr.channel_flags & SHENG_APPLE80211_C_FLAG_5GHZ) != 0 &&
          (hdr.channel_flags & SHENG_APPLE80211_C_FLAG_20MHZ) != 0);
    CHECK(hdr.rate == 6000u && hdr.rssi == -47);
    CHECK(hdr.mactime == 0x23456789u && hdr.tsf == 0x0000000123456789ULL);
    CHECK(hdr.chain_rssi_present == 0 && hdr.chain_rssi == 0);
    CHECK(memcmp(ev_buf + 0x48u, af_body, sizeof(af_body)) == 0);

    // Push event 0x30 through the IOUC event ring and verify consumer receives exact bytes.
    CHECK(sheng_awdl_iouc_ring_write(ring, kTestRing, &rstate, &seq,
                                     SHENG_A80211_EV_AWDL_AF_RX, "awdl0",
                                     ev_buf, ev_len, 1700000001ULL, 555ULL) == 1);
    uint32_t af_code = 0; uint16_t af_seq = 0; std::vector<uint8_t> af_out;
    CHECK(consume_one(af_code, af_seq, af_out));
    CHECK(af_code == 0x30u && af_out.size() == ev_len && memcmp(af_out.data(), ev_buf, ev_len) == 0);

    // Fallback defaults: zero bssid -> AWDL BSSID, zero rssi -> -50, zero freq -> ch 6 2GHz.
    struct nw_wifi_awdl_action_meta meta_def{};
    memcpy(meta_def.src_mac, src_peer, 6);
    CHECK(sheng_awdl_build_af_rx_event(&meta_def, af_body, sizeof(af_body), ev_buf, sizeof(ev_buf), &ev_len) == 1);
    memcpy(&hdr, ev_buf, sizeof(hdr));
    CHECK(memcmp(hdr.bssid, kShengAwdlBssid, 6) == 0 && hdr.rssi == -50 && hdr.channel == 6u &&
          (hdr.channel_flags & SHENG_APPLE80211_C_FLAG_2GHZ) != 0);

    // Bad OUI, version 0, truncated, and too-small output buffer must be rejected cleanly.
    uint8_t bad_af[22];
    memcpy(bad_af, af_body, sizeof(bad_af));
    bad_af[4] = 0x09u;
    CHECK(sheng_awdl_build_af_rx_event(&meta, bad_af, sizeof(bad_af), ev_buf, sizeof(ev_buf), &ev_len) == 0);
    bad_af[4] = 0x08u; bad_af[5] = 0x00u;
    CHECK(sheng_awdl_build_af_rx_event(&meta, bad_af, sizeof(bad_af), ev_buf, sizeof(ev_buf), &ev_len) == 0);
    CHECK(sheng_awdl_build_af_rx_event(&meta, af_body, 15u, ev_buf, sizeof(ev_buf), &ev_len) == 0);
    CHECK(sheng_awdl_build_af_rx_event(&meta, af_body, sizeof(af_body), ev_buf, 0x48u + 4u, &ev_len) == 0);
  }

  // POST_PRESENCE_DONE (415): wifip2pd reports a peer it posted; 26C5035r setPOST_PRESENCE_DONE takes exactly
  // 12 B (apple80211_awdl_ppp_done) with the peer address at +4 and hands it to the peer manager.
  {
    uint8_t ppp[12] = {};
    const uint8_t peer_a[6] = { 0x3a, 0x0a, 0xb5, 0x01, 0x02, 0x03 };
    memcpy(ppp + 4, peer_a, 6);
    int32_t pv = 0;
    uint32_t plen = sizeof(ppp);
    const int before = drv.presence_done_calls;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_PRESENCE, &pv, &plen, ppp, sizeof(ppp)) == 0);
    CHECK(drv.presence_done_calls == before + 1 && memcmp(drv.last_presence_mac, peer_a, 6) == 0);
    plen = 8u;
    CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_PEER_PRESENCE, &pv, &plen, ppp, sizeof(ppp)) == EINVAL);
    CHECK(drv.presence_done_calls == before + 1);
  }

  // Neighbour tracking for the IPv6 stack (awdl0 is IFEF_IPV6_ND6ALT: no NS/NA, so the driver must post node presence).
  {
    struct sheng_awdl_nodes nodes;
    sheng_awdl_nodes_init(&nodes);
    struct sheng_awdl_node_event evs[SHENG_AWDL_MAX_NODE_EVENTS];
    const uint8_t a[6] = { 0x3a, 0x0a, 0xb5, 0x00, 0x00, 0x0a };
    const uint8_t b[6] = { 0x46, 0x34, 0xad, 0x00, 0x00, 0x0b };
    struct nw_wifi_awdl_status s{};
    s.enabled = 1u;

    // wifip2pd posts A: one presence; a repeat post adds nothing.
    sheng_awdl_nodes_ppp_done(&nodes, a);
    CHECK(sheng_awdl_nodes_take_events(&nodes, evs, SHENG_AWDL_MAX_NODE_EVENTS) == 1u);
    CHECK(evs[0].kind == SHENG_AWDL_NODE_PRESENT && memcmp(evs[0].mac, a, 6) == 0);
    sheng_awdl_nodes_ppp_done(&nodes, a);
    CHECK(sheng_awdl_nodes_take_events(&nodes, evs, SHENG_AWDL_MAX_NODE_EVENTS) == 0u);

    // The driver lists A (with its RSSI): nothing new. A drops out of the driver's table: absence.
    s.peer_count = 1u;
    memcpy(s.peers[0].mac, a, 6);
    s.peers[0].rssi_dbm = -40;
    sheng_awdl_nodes_update(&nodes, &s);
    CHECK(sheng_awdl_nodes_take_events(&nodes, evs, SHENG_AWDL_MAX_NODE_EVENTS) == 0u);
    s.peer_count = 0u;
    sheng_awdl_nodes_update(&nodes, &s);
    CHECK(sheng_awdl_nodes_take_events(&nodes, evs, SHENG_AWDL_MAX_NODE_EVENTS) == 1u);
    CHECK(evs[0].kind == SHENG_AWDL_NODE_ABSENT && memcmp(evs[0].mac, a, 6) == 0);
    // A comes back: posted again without waiting for wifip2pd, with the driver's RSSI.
    s.peer_count = 1u;
    s.peers[0].rssi_dbm = -45;
    sheng_awdl_nodes_update(&nodes, &s);
    CHECK(sheng_awdl_nodes_take_events(&nodes, evs, SHENG_AWDL_MAX_NODE_EVENTS) == 1u);
    CHECK(evs[0].kind == SHENG_AWDL_NODE_PRESENT && memcmp(evs[0].mac, a, 6) == 0 && evs[0].rssi == -45);

    // B was posted but never listed by the driver: no absence for it.
    sheng_awdl_nodes_ppp_done(&nodes, b);
    CHECK(sheng_awdl_nodes_take_events(&nodes, evs, SHENG_AWDL_MAX_NODE_EVENTS) == 1u);
    sheng_awdl_nodes_update(&nodes, &s);
    CHECK(sheng_awdl_nodes_take_events(&nodes, evs, SHENG_AWDL_MAX_NODE_EVENTS) == 0u);

    // A peer the driver lists but wifip2pd never posted is left alone.
    struct nw_wifi_awdl_status s2 = s;
    s2.peer_count = 2u;
    const uint8_t c[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x0c };
    memcpy(s2.peers[1].mac, c, 6);
    sheng_awdl_nodes_update(&nodes, &s2);
    CHECK(sheng_awdl_nodes_take_events(&nodes, evs, SHENG_AWDL_MAX_NODE_EVENTS) == 0u);

    // AWDL disabled: absence for everything posted, and the approvals are forgotten.
    struct nw_wifi_awdl_status off{};
    sheng_awdl_nodes_update(&nodes, &off);
    CHECK(sheng_awdl_nodes_take_events(&nodes, evs, SHENG_AWDL_MAX_NODE_EVENTS) == 2u);
    CHECK(evs[0].kind == SHENG_AWDL_NODE_ABSENT && evs[1].kind == SHENG_AWDL_NODE_ABSENT);
    sheng_awdl_nodes_update(&nodes, &s);
    CHECK(sheng_awdl_nodes_take_events(&nodes, evs, SHENG_AWDL_MAX_NODE_EVENTS) == 0u);

    // sheng_awdl_nodes_clear (sleep) does the same.
    sheng_awdl_nodes_ppp_done(&nodes, a);
    (void)sheng_awdl_nodes_take_events(&nodes, evs, SHENG_AWDL_MAX_NODE_EVENTS);
    sheng_awdl_nodes_clear(&nodes);
    CHECK(sheng_awdl_nodes_take_events(&nodes, evs, SHENG_AWDL_MAX_NODE_EVENTS) == 1u && evs[0].kind == SHENG_AWDL_NODE_ABSENT);

    // Table full: the oldest entry the driver does not list is replaced, and its presence withdrawn first.
    for (unsigned i = 0; i < SHENG_AWDL_MAX_NODES + 1u; i++) {
      uint8_t m[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, (uint8_t)i };
      sheng_awdl_nodes_ppp_done(&nodes, m);
    }
    const uint32_t n_full = sheng_awdl_nodes_take_events(&nodes, evs, SHENG_AWDL_MAX_NODE_EVENTS);
    CHECK(n_full == SHENG_AWDL_MAX_NODES + 2u);
    CHECK(evs[SHENG_AWDL_MAX_NODES].kind == SHENG_AWDL_NODE_ABSENT && evs[SHENG_AWDL_MAX_NODES].mac[5] == 0u);
    CHECK(evs[SHENG_AWDL_MAX_NODES + 1u].kind == SHENG_AWDL_NODE_PRESENT &&
          evs[SHENG_AWDL_MAX_NODES + 1u].mac[5] == SHENG_AWDL_MAX_NODES);

    // Event queue overflow is counted, never written past the end.
    sheng_awdl_nodes_init(&nodes);
    for (unsigned i = 0; i < 3u * SHENG_AWDL_MAX_NODE_EVENTS; i++) {
      uint8_t m[6] = { 0x02, 0x99, 0x00, 0x00, (uint8_t)(i >> 8), (uint8_t)i };
      sheng_awdl_nodes_ppp_done(&nodes, m);
    }
    CHECK(nodes.event_drops > 0u);
    CHECK(sheng_awdl_nodes_take_events(&nodes, evs, SHENG_AWDL_MAX_NODE_EVENTS) == SHENG_AWDL_MAX_NODE_EVENTS);
  }

  // 26C5035r on-air service records. wifip2pd hands IOCTL 120 0x02 records with D2D-coded names
  // (keyLen | name 00 rrtype 01 | valLen | 00 00 | value); the kernel re-encodes them before they go on air
  // (IO80211ServiceRequestDescriptor: putAsNameD2Dv1, compressAwdl, copyData; buildServiceResponseTlvs):
  // 02 | len | nameLen (n + 1) | AWDL-compressed name | rrtype | rdlen | 00 00 | rdata. The Mac's wifip2pd
  // rejects the whole frame on any other layout. Allowed services (airplay/raop/airdrop + macOS 27 Rapport
  // pairing services appsvcprepair/applicationservicepairing) go on air, PTR then SRV then TXT;
  // the ip6.arpa PTR becomes the ARPA (0x10) host; 0x01 never goes on air; 0x06 carries the SUI (+1 per 0x02
  // IOCTL) and the SSTH bitmap (CRC-8 of each expanded record name).
  {
    MockDriver d2;
    static struct sheng_awdl_ioctl_state s2;
    sheng_awdl_state_init(&s2, en0_mac);
    const struct sheng_awdl_ops o2 = {
      &d2, m_configure, m_set_chanseq, m_status_get, m_country_get,
      m_sleep_quiesce, m_post_event, m_set_link, m_wake, m_tx_action, m_set_service_tlvs, m_presence_done
    };
    typedef std::vector<uint8_t> B;
    auto lbl = [](B &v, const char *t) { v.push_back((uint8_t)strlen(t)); v.insert(v.end(), t, t + strlen(t)); };
    auto cat = [](B a, const B &b) { a.insert(a.end(), b.begin(), b.end()); return a; };
    auto rec = [](const B &name, uint8_t rr, const B &value) {
      B key = name; key.push_back(0); key.push_back(rr); key.push_back(1);
      const size_t vl = 2u + key.size() + 4u + value.size();
      B t = { 0x02, (uint8_t)vl, (uint8_t)(vl >> 8), (uint8_t)key.size(), (uint8_t)(key.size() >> 8) };
      t.insert(t.end(), key.begin(), key.end());
      t.push_back((uint8_t)value.size()); t.push_back((uint8_t)(value.size() >> 8)); t.push_back(0); t.push_back(0);
      t.insert(t.end(), value.begin(), value.end());
      return t;
    };
    auto svc = [&](const B &tlvs, int del) {
      B b(20u + tlvs.size(), 0);
      const uint32_t v1 = 1u;
      memcpy(b.data(), &v1, 4);
      b[10] = (uint8_t)(del ? 1 : 0);
      const uint16_t dl = (uint16_t)tlvs.size();
      memcpy(b.data() + 16, &dl, 2);
      if (!tlvs.empty()) memcpy(b.data() + 20, tlvs.data(), tlvs.size());
      uint32_t l = (uint32_t)b.size();
      int32_t v = 0;
      return sheng_awdl_handle_ioctl(&s2, &o2, &err, 1, SHENG_A80211_AWDL_PEER_SVC_REQ, &v, &l, b.data(), (uint32_t)b.size());
    };
    const char *inst = "123456789abc";
    const char *host = "0123abcd-0000-4000-8000-0123456789ab";
    const B tcp_d2d = { 0xc0, 0x0c }, local_d2d = { 0xc0, 0x11 }, self_d2d = { 0xc0, 0x27 };
    B n_svc; lbl(n_svc, "_airdrop"); n_svc = cat(n_svc, tcp_d2d);
    B n_inst; lbl(n_inst, inst); n_inst = cat(n_inst, n_svc);
    B n_app; lbl(n_app, "_appsvcprepair"); n_app = cat(n_app, tcp_d2d);
    B n_arpa; lbl(n_arpa, "b"); lbl(n_arpa, "a"); lbl(n_arpa, "9"); lbl(n_arpa, "8"); lbl(n_arpa, "ip6"); lbl(n_arpa, "arpa");
    B v_inst; lbl(v_inst, inst); v_inst = cat(v_inst, self_d2d);
    B v_host; lbl(v_host, host); v_host = cat(v_host, local_d2d);
    B v_srv = { 0x00, 0x00, 0x00, 0x00, 0x22, 0x42 }; v_srv = cat(v_srv, v_host);
    B v_txt; lbl(v_txt, "flags=111611");
    B v_app; lbl(v_app, "Tablet"); v_app = cat(v_app, self_d2d);
    const B r_arpa = rec(n_arpa, 0x0c, v_host), r_app = rec(n_app, 0x0c, v_app), r_ptr = rec(n_svc, 0x0c, v_inst);
    const B r_txt = rec(n_inst, 0x10, v_txt), r_srv = rec(n_inst, 0x21, v_srv);
    B r_browse = { 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }; r_browse = cat(r_browse, n_svc);
    r_browse.push_back(0); r_browse.push_back(0x0c); r_browse.push_back(1);
    r_browse[1] = (uint8_t)(r_browse.size() - 3u);
    CHECK(svc(r_arpa, 0) == 0 && svc(r_app, 0) == 0 && svc(r_browse, 0) == 0 && svc(r_ptr, 0) == 0);
    CHECK(svc(r_txt, 0) == 0 && svc(r_srv, 0) == 0);
    CHECK(s2.active_service_count == 6u); /* stored as given */

    // Expected on air: 0x06 (SUI 5: five 0x02 IOCTLs; SSTH of _airdrop._tcp, <inst>._airdrop._tcp and
    // _appsvcprepair._tcp: CRC-8 0x9e, 0x18, 0x2d -> byte map 0x00080028, bytes 01 20 40), 0x10,
    // PTR (_appsvcprepair + _airdrop), SRV (_airdrop), TXT (_airdrop).
    B want = { 0x06, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x28, 0x00, 0x08, 0x00, 0x01, 0x20, 0x40 };
    B arpa_v = { 0x03 }; lbl(arpa_v, host); arpa_v.push_back(0xc0); arpa_v.push_back(0x0c);
    want.push_back(0x10); want.push_back((uint8_t)arpa_v.size()); want.push_back(0); want = cat(want, arpa_v);
    B on_inst; lbl(on_inst, inst); on_inst.push_back(0xc0); on_inst.push_back(0x07);
    B on_app; lbl(on_app, "_appsvcprepair"); on_app.push_back(0xc0); on_app.push_back(0x0a);
    auto air = [&](const B &name, uint8_t rr, const B &rdata) {
      const size_t vl = name.size() + rdata.size() + 7u;
      B t = { 0x02, (uint8_t)vl, (uint8_t)(vl >> 8), (uint8_t)(name.size() + 1u), (uint8_t)((name.size() + 1u) >> 8) };
      t = cat(t, name); t.push_back(rr);
      t.push_back((uint8_t)rdata.size()); t.push_back((uint8_t)(rdata.size() >> 8)); t.push_back(0); t.push_back(0);
      return cat(t, rdata);
    };
    B app_rd; lbl(app_rd, "Tablet");
    B ptr_rd; lbl(ptr_rd, inst);
    B srv_rd = { 0x00, 0x00, 0x00, 0x00, 0x22, 0x42 }; lbl(srv_rd, host); srv_rd.push_back(0xc0); srv_rd.push_back(0x0c);
    const B a_app = air(on_app, 0x0c, app_rd);
    const B a_ptr = air(B{ 0xc0, 0x07 }, 0x0c, ptr_rd), a_srv = air(on_inst, 0x21, srv_rd), a_txt = air(on_inst, 0x10, v_txt);
    want = cat(cat(cat(cat(want, a_app), a_ptr), a_srv), a_txt);
    CHECK(a_app.size() == 34u && a_ptr.size() == 25u && a_ptr[1] == 0x16u && a_srv[1] == 0x43u && a_txt[1] == 0x23u);
    CHECK(d2.last_service_tlvs == want);

    // A malformed record (fragment offset set) is stored but never sent; the others are unaffected.
    B r_bad = r_ptr; r_bad[5u + 14u + 2u] = 1u; /* fragment offset low byte */
    CHECK(svc(r_bad, 0) == 0);
    CHECK(d2.last_service_tlvs.size() == want.size() && memcmp(d2.last_service_tlvs.data() + 15, want.data() + 15, want.size() - 15u) == 0);
    CHECK(d2.last_service_tlvs[6] == 0x06u); /* SUI 6 */
    CHECK(svc(r_bad, 1) == 0);

    // Delete the TXT record: it leaves the air, SUI goes up.
    CHECK(svc(r_txt, 1) == 0);
    CHECK(d2.last_service_tlvs.size() == want.size() - a_txt.size() && d2.last_service_tlvs[6] == 0x08u);
    CHECK(memcmp(d2.last_service_tlvs.data() + d2.last_service_tlvs.size() - a_srv.size(), a_srv.data(), a_srv.size()) == 0);

    // IOCTL 119 sets the SUI; the next 0x02 IOCTL adds one; the SSTH still comes from the records.
    uint8_t p119[44] = {};
    const uint32_t v1 = 1u; const uint16_t sui = 0x1255u; const uint32_t mask = 0x5u;
    memcpy(p119, &v1, 4); memcpy(p119 + 4, &sui, 2); memcpy(p119 + 8, &mask, 4);
    uint32_t l119 = 44u; int32_t v119 = 0;
    CHECK(sheng_awdl_handle_ioctl(&s2, &o2, &err, 1, SHENG_A80211_AWDL_SERVICE_PARAMS, &v119, &l119, p119, 44u) == 0);
    CHECK(d2.last_service_tlvs[6] == 0x55u && d2.last_service_tlvs[7] == 0x12u);
    CHECK(svc(r_txt, 0) == 0);
    CHECK(d2.last_service_tlvs[6] == 0x56u && d2.last_service_tlvs[7] == 0x12u);
    CHECK(d2.last_service_tlvs[8] == 0x28u && d2.last_service_tlvs[10] == 0x08u && d2.last_service_tlvs[12] == 0x01u);

    // cd88ar regression: macOS 27 Rapport pairing services (_appsvcprepair & _applicationServicePairing,
    // including mixed-case names and full PTR+SRV+TXT sets) MUST be emitted in 0x02 ServiceResponse TLVs,
    // while unrelated services (e.g. _other._tcp) remain hashed in 0x06 SSTH only and omitted from 0x02.
    CHECK(svc(B(), 1) == 0);
    B n_pair; lbl(n_pair, "_applicationServicePairing"); n_pair = cat(n_pair, tcp_d2d);
    B n_pair_inst; lbl(n_pair_inst, "MacBook Pro"); n_pair_inst = cat(n_pair_inst, n_pair);
    B n_pre_inst; lbl(n_pre_inst, "macbook pro"); n_pre_inst = cat(n_pre_inst, n_app);
    B n_other; lbl(n_other, "_other"); n_other = cat(n_other, tcp_d2d);
    B v_pair_ptr; lbl(v_pair_ptr, "MacBook Pro"); v_pair_ptr = cat(v_pair_ptr, self_d2d);
    B v_pair_srv = { 0x00, 0x00, 0x00, 0x00, 0xdf, 0xa8 }; v_pair_srv = cat(v_pair_srv, v_host);
    B v_pre_srv = { 0x00, 0x00, 0x00, 0x00, 0xdf, 0xa7 }; v_pre_srv = cat(v_pre_srv, v_host);
    B v_pair_txt; lbl(v_pair_txt, "rpVr=715.2");
    B v_other; lbl(v_other, "IgnoreMe"); v_other = cat(v_other, self_d2d);
    CHECK(svc(rec(n_other, 0x0c, v_other), 0) == 0);
    // Only 0x06 SSTH emitted when only an unrelated service is queued (no 0x02 TLV).
    CHECK(!d2.last_service_tlvs.empty() && d2.last_service_tlvs[0] == 0x06u);
    CHECK((size_t)(3u + (d2.last_service_tlvs[1] | (d2.last_service_tlvs[2] << 8))) == d2.last_service_tlvs.size());
    // Now add full _applicationServicePairing + _appsvcprepair PTR/SRV/TXT (mixed-case + lowercase).
    CHECK(svc(rec(n_pair, 0x0c, v_pair_ptr), 0) == 0);
    CHECK(svc(rec(n_pair_inst, 0x10, v_pair_txt), 0) == 0);
    CHECK(svc(rec(n_pair_inst, 0x21, v_pair_srv), 0) == 0);
    CHECK(svc(rec(n_app, 0x0c, v_pair_ptr), 0) == 0);
    CHECK(svc(rec(n_pre_inst, 0x21, v_pre_srv), 0) == 0);
    CHECK(svc(rec(n_pre_inst, 0x10, v_pair_txt), 0) == 0);
    // Verify emitted TLV stream: 0x06 followed by 6 0x02 TLVs in strict PTR, PTR, SRV, SRV, TXT, TXT order,
    // and ZERO occurrences of "_other".
    {
      const B &buf_out = d2.last_service_tlvs;
      size_t off = 0u;
      CHECK(off + 3u <= buf_out.size() && buf_out[off] == 0x06u);
      off += 3u + (size_t)(buf_out[off + 1u] | (buf_out[off + 2u] << 8));
      std::vector<uint8_t> rrs;
      int saw_pre = 0, saw_pair = 0, saw_other = 0;
      while (off + 3u <= buf_out.size()) {
        const uint8_t t = buf_out[off];
        const size_t tl = (size_t)(buf_out[off + 1u] | (buf_out[off + 2u] << 8));
        CHECK(t == 0x02u && off + 3u + tl <= buf_out.size());
        const size_t nlen = (size_t)(buf_out[off + 3u] | (buf_out[off + 4u] << 8));
        CHECK(nlen >= 3u && 2u + nlen <= tl);
        const uint8_t *nm = buf_out.data() + off + 5u;
        const size_t raw_nm_len = nlen - 1u;
        // _tcp.local compressed to 0xc00a at end of name.
        CHECK(nm[raw_nm_len - 2u] == 0xc0u && nm[raw_nm_len - 1u] == 0x0au);
        rrs.push_back(buf_out[off + 5u + raw_nm_len]);
        if (sheng_awdl_contains_ci((const char *)nm, raw_nm_len, "appsvcprepair")) saw_pre++;
        if (sheng_awdl_contains_ci((const char *)nm, raw_nm_len, "applicationservicepairing")) saw_pair++;
        if (sheng_awdl_contains_ci((const char *)nm, raw_nm_len, "_other")) saw_other++;
        off += 3u + tl;
      }
      CHECK(off == buf_out.size());
      CHECK(rrs.size() == 6u && rrs[0] == 0x0cu && rrs[1] == 0x0cu &&
            rrs[2] == 0x21u && rrs[3] == 0x21u && rrs[4] == 0x10u && rrs[5] == 0x10u);
      CHECK(saw_pre == 3 && saw_pair == 3 && saw_other == 0);
    }

    // Flush everything (delete with no data) and clear IOCTL 119: nothing is sent.
    CHECK(svc(B(), 1) == 0);
    CHECK(s2.active_service_count == 0u);
    memset(p119 + 4, 0, 40);
    CHECK(sheng_awdl_handle_ioctl(&s2, &o2, &err, 1, SHENG_A80211_AWDL_SERVICE_PARAMS, &v119, &l119, p119, 44u) == 0);
    CHECK(d2.last_service_tlvs.empty());
  }

  printf("PASS: check-wifi-awdl-host (%d checks, sleep-ack=%lld ms)\n", g_checks, (long long)elapsed_ms);
  return 0;
}
"""


def main():
    compiler = shutil.which("clang++") or "c++"
    with tempfile.TemporaryDirectory(prefix="sheng-awdl-test-") as td:
        td_path = Path(td)
        src = td_path / "awdl_host_test.cpp"
        exe = td_path / "awdl_host_test"
        src.write_text(HARNESS)
        cmd = [
            compiler, "-std=c++17", "-O1", "-g",
            "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            "-I", str(ROOT / "package"),
            "-I", str(ROOT / "drivers/Ath12kWifi/include"),
            str(src), str(ROOT / "package/WifiAwdl.cpp"), "-o", str(exe),
        ]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write(r.stderr)
            raise SystemExit("FAIL: awdl_host_test compile failed")
        run = subprocess.run(
            [str(exe)],
            capture_output=True, text=True, timeout=30,
            env={**os.environ, "UBSAN_OPTIONS": "halt_on_error=1", "ASAN_OPTIONS": "detect_leaks=0"},
        )
        sys.stderr.write(run.stderr)
        if run.returncode != 0:
            raise SystemExit(f"FAIL: awdl_host_test exited with {run.returncode}")
        print(run.stdout, end="")

    awdl_core_src = (ROOT / "package/WifiAwdlCore.h").read_text()
    for enum_name, enum_val in (
        ("SHENG_AWDL_OPER_MODE_AUTO", "0u"),
        ("SHENG_AWDL_OPER_MODE_MANUAL", "1u"),
        ("SHENG_AWDL_OPER_MODE_SUSPENDED", "2u"),
    ):
        if not re.search(rf"\b{enum_name}\s*=\s*{enum_val}\b", awdl_core_src):
            raise SystemExit(f"FAIL: WifiAwdlCore.h must define {enum_name} = {enum_val}")
    if "mode != 0u" in awdl_core_src:
        raise SystemExit("FAIL: WifiAwdlCore.h must not treat non-zero AWDL_OPER_MODE (2=SUSPENDED) as active")

    awdl_src = (ROOT / "package/WifiAwdl.cpp").read_text()
    rx_match = re.search(r"void onAwdlRx\([^)]*\)\s*\{.*?\n\}", awdl_src, re.S)
    if not rx_match:
        raise SystemExit("FAIL: WifiAwdl.cpp missing onAwdlRx()")
    rx_code = re.sub(r"//.*", "", rx_match.group(0))
    if not re.search(r"unsigned\s+(?:int\s+)?maxchunks\s*=\s*1u?\s*;", rx_code) or \
            "mbuf_allocpacket(MBUF_DONTWAIT, len + kAlign, &maxchunks, &m)" not in rx_code:
        raise SystemExit("FAIL: WifiAwdl.cpp onAwdlRx must pass &maxchunks (initialized to 1) to mbuf_allocpacket")
    if "mbuf_next(m) != nullptr" in rx_code:
        raise SystemExit("FAIL: WifiAwdl.cpp onAwdlRx must not drop multi-chunk mbuf chains (292-576 B RX black hole)")
    if "for (mbuf_t n = m; n; n = mbuf_next(n))" not in rx_code:
        raise SystemExit("FAIL: WifiAwdl.cpp onAwdlRx must copy safely across multi-chunk mbuf chains")
    tap_pos = awdl_src.find("bpf_tap_in(ifp, DLT_EN10MB, m, nullptr, 0);")
    adj_pos = awdl_src.find("mbuf_adj(m, 14);")
    if "#include <net/bpf.h>" not in awdl_src or tap_pos < 0 or adj_pos < 0 or tap_pos >= adj_pos:
        raise SystemExit("FAIL: WifiAwdl.cpp must include <net/bpf.h> and call bpf_tap_in before mbuf_adj(m, 14)")
    if "ifnet_stat_increment_in(ifp, 1," not in awdl_src:
        raise SystemExit("FAIL: WifiAwdl.cpp must increment RX ifnet stats on successful ifnet_input")
    if "nw_wifi_bss_count()" not in awdl_src:
        raise SystemExit("FAIL: WifiAwdl.cpp opsCountryGet must inspect 802.11d Country IEs from cached BSSes")
    if "sheng_ethernet_awdl_post_event(code, payload, length);" not in awdl_src:
        raise SystemExit("FAIL: WifiAwdl.cpp postAwdlEvent must push events to the awdl0 IOUC event pipe")
    for bridge_sym in ("onAwdlActionRx", "nw_wifi_awdl_tx_action", "nw_wifi_awdl_set_service_tlvs", "SHENG_A80211_EV_AWDL_AF_RX"):
        if bridge_sym not in awdl_src:
            raise SystemExit(f"FAIL: WifiAwdl.cpp must wire {bridge_sym}")
    net_src = (ROOT / "package/WifiNet.cpp").read_text()
    if "kVirtualIfState = 503" not in net_src or "sizeof(assoc_event27) == 548" not in net_src:
        raise SystemExit("FAIL: WifiNet.cpp must handle kVirtualIfState = 503 and 548-byte assoc_event27")
    for ctrl_const in (
        "SHENG_A80211_AWDL_SYNC_ENABLED",
        "SHENG_A80211_AWDL_SERVICES",
        "SHENG_A80211_AWDL_OPER_MODE",
        "SHENG_A80211_AWDL_TX_ACTION",
        "SHENG_A80211_AWDL_SERVICE_PARAMS",
    ):
        if ctrl_const not in awdl_src:
            raise SystemExit(f"FAIL: WifiAwdl.cpp must log key AWDL control SET {ctrl_const}")
    state_match = re.search(r"void onAwdlStateChanged\([^)]*\)\s*\{.*?\n\}", awdl_src, re.S)
    if not state_match:
        raise SystemExit("FAIL: WifiAwdl.cpp missing onAwdlStateChanged()")
    state_body = state_match.group(0)
    for field in ("enabled", "is_master", "peers", "tx_psf", "rx_psf", "tx_mif", "rx_mif", "tx_data", "rx_data"):
        if f"{field}=%u" not in state_body:
            raise SystemExit(f"FAIL: WifiAwdl.cpp onAwdlStateChanged must log {field}")
    for forbidden_mac in ("self_mac", "master_mac", "sync_mac", "peers["):
        if forbidden_mac in state_body:
            raise SystemExit(f"FAIL: WifiAwdl.cpp onAwdlStateChanged must not log MAC field {forbidden_mac}")

    eth_src = (ROOT / "package/ShengEthernet.cpp").read_text()
    if "#include <net/kpi_interface.h>" not in eth_src:
        raise SystemExit("FAIL: ShengEthernet.cpp must include <net/kpi_interface.h>")
    expected_eflags = {
        "kShengIfefLocalnetPrivate": "0x00020000u",
        "kShengIfefIpv6Nd6Alt": "0x00040000u",
        "kShengIfefRestrictedRecv": "0x00080000u",
        "kShengIfefAwdl": "0x00100000u",
        "kShengIfefNoAckPri": "0x00200000u",
    }
    for const_name, const_val in expected_eflags.items():
        if not re.search(rf"\b{const_name}\s*=\s*{re.escape(const_val)}\b", eth_src):
            raise SystemExit(f"FAIL: ShengEthernet.cpp must define {const_name} = {const_val}")
    if "IFEF_SKYWALK_NATIVE" in eth_src or "IFEF_TXSTART" in eth_src:
        raise SystemExit("FAIL: ShengEthernet.cpp must not set IFEF_SKYWALK_NATIVE or IFEF_TXSTART")
    attach_match = re.search(
        r"IOReturn attachToDataLinkLayer\([^)]*\)\s*override\s*\{.*?\n    \}",
        eth_src,
        re.S,
    )
    if not attach_match:
        raise SystemExit("FAIL: ShengEthernet.cpp missing ShengWifiInterface::attachToDataLinkLayer()")
    attach_body = attach_match.group(0)
    if "if (isAwdl)" not in attach_body or "getIfnet()" not in attach_body or "ifnet_set_eflags(" not in attach_body:
        raise SystemExit("FAIL: attachToDataLinkLayer must call ifnet_set_eflags(getIfnet(), ...) when isAwdl")
    for const_name in expected_eflags:
        if const_name not in attach_body:
            raise SystemExit(f"FAIL: attachToDataLinkLayer must include {const_name} in AWDL eflags")
    if re.search(r"0x0*4000000|0x0*80\b", attach_body):
        raise SystemExit("FAIL: attachToDataLinkLayer must not set IFEF_SKYWALK_NATIVE or IFEF_TXSTART bits")
    if '"IO80211VirtualInterfaceRole", "AirLink"' not in eth_src:
        raise SystemExit('FAIL: ShengEthernet.cpp must set IO80211VirtualInterfaceRole = "AirLink" on awdl0')
    if '"IO80211InterfaceRole", "AWDL"' in eth_src:
        raise SystemExit('FAIL: ShengEthernet.cpp must not set IO80211InterfaceRole on awdl0')
    if "!isAwdl && gAwdlEnabled" not in eth_src:
        raise SystemExit("FAIL: ShengEthernet.cpp must gate en0 AWDL caps/VIF hooks strictly on gAwdlEnabled (awdl=1)")
    if "setSelectedMedium(medium)" not in eth_src:
        raise SystemExit("FAIL: ShengEthernet.cpp must call setSelectedMedium(medium) so SIOCGIFMEDIA reports IFM_IEEE80211")
    if "case 5: return answerByte(args, isAwdl ? 1 : 0);" not in eth_src:
        raise SystemExit("FAIL: ShengEthernet.cpp selector 5 must enable IOUC event pipe on awdl0 only")
    if "clientMemoryForType(" not in eth_src or "sheng_ethernet_awdl_post_event(" not in eth_src:
        raise SystemExit("FAIL: ShengEthernet.cpp must implement clientMemoryForType and sheng_ethernet_awdl_post_event")
    if "SHENG_A80211_IOC_GATEWAY_ADDRESS" not in eth_src:
        raise SystemExit("FAIL: ShengEthernet.cpp must accept APPLE80211_IOC_GATEWAY_ADDRESS (450) SET on en0 when awdl=1")
    if "else if (sent) length = sent < room ? sent : room;" not in eth_src:
        raise SystemExit("FAIL: ShengEthernet.cpp must preserve sent length for <=4 B buffer GETs (COUNTRY_CODE=3, CONNECTION_ID=4)")
    if re.search(r"\bvirtual\b", eth_src):
        raise SystemExit("FAIL: ShengEthernet.cpp must not declare new virtual methods (vtable ABI lock)")
    print("PASS: WifiAwdl.cpp & ShengEthernet.cpp static invariants check")


if __name__ == "__main__":
    main()
