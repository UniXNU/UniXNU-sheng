#!/usr/bin/env python3
"""Exercise WifiNet's production association decoder with fixed wire fixtures."""
from pathlib import Path
import hashlib
import json
import subprocess

root = Path(__file__).resolve().parents[1]
out = root / 'build/wifi-association'
out.mkdir(parents=True, exist_ok=True)
source = (root / 'package/WifiNet.cpp').read_text()


def section(start, end):
    return source.split(start, 1)[1].split(end, 1)[0]


types = 'struct assoc_parameters {' + section('struct assoc_parameters {', 'struct link_event')
assertions = 'static_assert(sizeof(assoc_parameters)' + section(
    'static_assert(sizeof(assoc_parameters)', 'static_assert(sizeof(channels_list)')
decoder = 'int copy_in(' + section('int copy_in(', 'unsigned gResultsShown;')
join = 'int associate(apple80211req &rq) {' + section('case kAssociate: {', 'case kDisassociate:')
events = section('// events\n', 'using channel')
link_type = 'struct link_event {' + section('struct link_event {', 'static_assert(sizeof(scan_result)')
notifications = 'void post_event(' + section('void post_event(', '// ---- what the module tells us ----')
callbacks = 'void on_connect_done(' + section('void on_connect_done(', '// What the address configuration exchanges')
power = 'int power(apple80211req &rq) {' + section('case kPower: {', 'case kScanReq:')
power_get = 'int power_get(apple80211req &rq) { nw_wifi_status st; visible_status(st); uint32_t w[6]{}; w[0]' + section('case kPower: w[0]', 'case kState:') + '}\n'
scan = 'int scan(apple80211req &rq, uint32_t type = kScanReq) { struct Out { uint8_t raw[5120]; } out{}; nw_wifi_status st; visible_status(st);' + section('case kScanReq: case kScanReqMultiple: {', 'case kAssociate:')
auth = 'int auth(apple80211req &rq) { uint32_t w[4]{}; w[0]' + section('case kAuthType: w[0]', 'case kPowerSave:') + '}\n'
ps_helper = 'uint32_t effective_power_save()' + section('uint32_t effective_power_save()', 'int map_state(')
ps_set = 'int powersave_set(apple80211req &rq) {' + section('case kPowerSave: {', 'case kScanCacheClear:') + '\n'
cipher_key_set = 'int cipher_key_set(apple80211req &rq) {' + section('case kCipherKey: {', 'case kLocale:') + '\n'
ps_get = 'int powersave_get(apple80211req &rq) { return answer_value(' + section('case kPowerSave: return answer_value(', 'case kCardCaps:') + '}\n'
vif_set = 'int virtual_if_state_set(apple80211req &rq) {' + section('case kVirtualIfState: {', 'case kProtocolCleanupComplete:') + '\n'
cleanup_set = 'int protocol_cleanup_set(apple80211req &rq) {' + section('case kProtocolCleanupComplete: {', 'default: return EOPNOTSUPP;') + '\n'
channels_info_get = 'int channels_info_get(apple80211req &rq) {' + section('case kChannelsInfo: {', 'case kDeviceTypeInDhcpAllow:') + '\n'
dhcp_allow_get = 'int dhcp_allow_get(apple80211req &rq) {' + section('case kDeviceTypeInDhcpAllow: {', 'case kConnectionId:') + '\n'
conn_id_get = 'int connection_id_get(apple80211req &rq) { nw_wifi_status st; visible_status(st);' + section('case kConnectionId: {', 'default: return EOPNOTSUPP;\n  }\n}') + '\n'

prefix = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <cerrno>
#include <cstdio>
#include <vector>
#include "nw_abi.h"
#include "WifiScan.h"
#include "WifiScanPolicy.h"
#define SHENG_POWER_POLICY_IMPL 1
#include "ShengPowerPolicy.h"
volatile uint32_t sheng_power_mode = SHENG_PM_AUTO;
static volatile uint32_t gPowerSaveMode;
static uint64_t gLastPsScanMs;
static uint64_t mock_now_ms = 100000;
static int mock_bss_count, pool_trims;
static void nw_wifi_buffer_pool_trim_mock() { ++pool_trims; }
#define nw_wifi_buffer_pool_trim nw_wifi_buffer_pool_trim_mock
using test_user_addr_t = uintptr_t;
#define user_addr_t test_user_addr_t
struct apple80211req { uint32_t req_len; user_addr_t req_data; uint32_t req_kernel = 0; int32_t req_val = 0; };
static bool copy_fault, gUserJoin, gKeyed, gKeepJoin, had_bssid, had_key;
static uint32_t gAuthUpper;
static bool gExternalEap;
static int ent_calls, pmk_calls;
static uint8_t last_pmk[32];
static int nw_wifi_bss_get_mock(int, nw_bss_info *) { return -1; }
#define nw_wifi_bss_get nw_wifi_bss_get_mock
static sheng_wifi_air gAir;
static uint64_t gLinkUpMs;
static uint64_t continuous_ms() { return mock_now_ms; }
static constexpr uint32_t kScanReq = 10, kScanTypeCached = 3;
static bool gPower = true, gLinkSuppressed, gAssocModern, gJoinPending;
static uint32_t gConnectionId, gLastCleanedConnectionId;
static uint32_t gVirtualIfState[5];
static int gAssocResult, calls, connect_error;
extern "C" int nw_wifi_connect_enterprise(const uint8_t *, size_t, const uint8_t *) { ent_calls++; return connect_error; }
extern "C" int nw_wifi_set_pmk(const uint8_t *pmk, size_t len) {
    pmk_calls++;
    if (pmk && len >= 32) memcpy(last_pmk, pmk, 32);
    return 0;
}
static int disconnects;
static bool disconnect_queued, hold_disconnect;
static unsigned sleep_ms;
static nw_wifi_status physical;
static void nw_wifi_status_get_mock(nw_wifi_status *st) { *st = physical; }
static void nw_wifi_disconnect_mock() { ++disconnects; disconnect_queued = true; }
static int nw_wifi_teardown_pending_mock() { return disconnect_queued ? 1 : 0; }
static int power_calls, last_power;
static void nw_wifi_power_mock(int enabled) { power_calls++; last_power = enabled; }
static void (*sheng_wifi_awdl_radio_power)(int) = nullptr;
static void sheng_wifi_wake() {}
static unsigned gScanning, gScanCursor, gResultsShown, scan_calls;
static int scan_error;
static void *gCachedScan;
static constexpr int kMillisecondScale = 1;
static void cached_scan_done(void *, void *) {}
static void *thread_call_allocate(void (*)(void *, void *), void *) { return reinterpret_cast<void *>(1); }
static void clock_interval_to_deadline(unsigned, int, uint64_t *value) { *value = 1; }
static void thread_call_enter_delayed(void *, uint64_t) {}
static int nw_wifi_bss_count_mock() { return mock_bss_count; }
static int nw_wifi_scan_mock(const uint8_t *, size_t length) { assert(length <= 32); scan_calls++; return scan_error; }
#define nw_wifi_bss_count nw_wifi_bss_count_mock
static int nw_wifi_scan_frequencies_mock(const uint8_t *ssid, size_t length, const uint32_t *, size_t) {
    return nw_wifi_scan_mock(ssid, length);
}
#define nw_wifi_scan_frequencies nw_wifi_scan_frequencies_mock
static void IOSleep(unsigned ms) {
    sleep_ms += ms;
    if (disconnect_queued && !hold_disconnect) { physical.state = NW_STA_IDLE; disconnect_queued = false; }
}
#define nw_wifi_status_get nw_wifi_status_get_mock
#define nw_wifi_disconnect nw_wifi_disconnect_mock
#define nw_wifi_teardown_pending nw_wifi_teardown_pending_mock
#define nw_wifi_power nw_wifi_power_mock
// Stand-ins for the BSD event sink; production event serialization runs below.
static int gIf = 1;
static constexpr unsigned IFF_RUNNING = 0x40;
static constexpr unsigned KEV_VENDOR_APPLE = 1, KEV_NETWORK_CLASS = 1, KEV_DL_SUBCLASS = 2;
static constexpr unsigned KEV_DL_LINK_ON = 16, KEV_DL_LINK_OFF = 17, IFNET_FAMILY_ETHERNET = 2;
static unsigned if_flags;
struct net_event_data { uint32_t if_family, if_unit; char if_name[16]; };
struct kev_msg {
    uint32_t vendor_code, kev_class, kev_subclass, event_code;
    struct { uint32_t data_length; void *data_ptr; } dv[5];
};
struct Event { uint32_t cls, code; std::vector<uint8_t> data; };
static std::vector<Event> sent;
static int ifnet_set_flags(int, unsigned flags, unsigned mask) {
    if_flags = (if_flags & ~mask) | (flags & mask); return 0;
}
static int sheng_kev_post(kev_msg *msg) {
    Event event{msg->kev_class, msg->event_code, {}};
    for (auto &v : msg->dv) {
      if (!v.data_length) break;
      auto p = static_cast<uint8_t *>(v.data_ptr); event.data.insert(event.data.end(), p, p + v.data_length);
    }
    sent.push_back(event); return 0;
}
static uint8_t seen_ssid[32], seen_bssid[6];
static char seen_key[64];
static size_t seen_ssid_length, seen_key_length;
static void log(int, const char *, ...) {}
static int copyin(user_addr_t src, void *dst, size_t size) {
    if (copy_fault) return EFAULT;
    memcpy(dst, reinterpret_cast<const void *>(src), size); return 0;
}
static int copy_out(const apple80211req &rq, const void *src, size_t size) {
    memcpy(reinterpret_cast<void *>(rq.req_data), src, rq.req_len < size ? rq.req_len : size); return 0;
}
static int answer_value(apple80211req &rq, uint32_t value) {
    if (rq.req_len == 0 || !rq.req_data) { rq.req_val = static_cast<int32_t>(value); return 0; }
    const uint32_t w[2] = { 1, value }; return copy_out(rq, w, sizeof w);
}
static int nw_wifi_connect_mock(const uint8_t *ssid, size_t length, const uint8_t *bssid,
                           const char *key, size_t key_length) {
    ++calls; seen_ssid_length = length; seen_key_length = key_length;
    assert(length <= sizeof seen_ssid && key_length <= sizeof seen_key);
    memcpy(seen_ssid, ssid, length); had_bssid = bssid != nullptr; had_key = key != nullptr;
    if (bssid) memcpy(seen_bssid, bssid, 6);
    if (key) memcpy(seen_key, key, key_length);
    if (!connect_error) physical.state = NW_STA_AUTH;
    return connect_error;
}
#define nw_wifi_connect nw_wifi_connect_mock
'''
fixtures = r'''
static uint8_t wire[656];
static void put32(unsigned offset, uint32_t value) { memcpy(wire + offset, &value, 4); }
static apple80211req fixture(unsigned length, unsigned key_length, unsigned cipher) {
    memset(wire, 0, sizeof wire); calls = 0; copy_fault = false; connect_error = 0;
    gUserJoin = false; gKeyed = false; gPower = true; gLinkSuppressed = false; gJoinPending = false;
    physical = {}; physical.state = NW_STA_IDLE; sent.clear(); disconnects = 0; if_flags = 0;
    disconnect_queued = hold_disconnect = false; sleep_ms = 0;
    // Fixed offsets from the legacy wire contract and 24A446 IO80211 disassembly.
    const bool modern = length == 656;
    put32(0, 1);
    put32(modern ? 0x10 : 0x0c, 8);
    memcpy(wire + (modern ? 0x14 : 0x10), "test-net", 8);
    memcpy(wire + (modern ? 0x34 : 0x30), "\x02\x11\x22\x33\x44\x55", 6);
    put32(modern ? 0x3c : 0x38, 1);
    put32(modern ? 0x40 : 0x3c, key_length);
    put32(modern ? 0x44 : 0x40, cipher);
    for (unsigned i = 0; i < 64; ++i) wire[(modern ? 0x4c : 0x48) + i] = uint8_t(i);
    return {length, reinterpret_cast<user_addr_t>(wire)};
}
int main() {
    for (unsigned length : {592u, 656u}) {
        const unsigned shift = length == 656 ? 4 : 0;
        auto rq = fixture(length, 32, 6);
        assert(associate(rq) == 0 && calls == 1 && gUserJoin && gKeyed);
        assert(seen_ssid_length == 8 && !memcmp(seen_ssid, "test-net", 8));
        assert(had_bssid && !memcmp(seen_bssid, "\x02\x11\x22\x33\x44\x55", 6));
        assert(had_key && seen_key_length == 64);
        assert(!memcmp(seen_key, "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", 64));

        for (unsigned n : {8u, 63u}) {
            rq = fixture(length, n, 10); memset(wire + 0x48 + shift, 'p', n);
            assert(associate(rq) == 0 && calls == 1 && seen_key_length == n);
            assert(!memcmp(seen_key, wire + 0x48 + shift, n));
        }
        rq = fixture(length, 0, 0); memset(wire + 0x30 + shift, 0, 6);
        assert(associate(rq) == 0 && calls == 1 && !had_key && !had_bssid && !gKeyed);
        for (unsigned n : {1u, 7u, 64u, 65u}) {
            rq = fixture(length, n, 10); assert(associate(rq) == EINVAL && calls == 0);
        }
        rq = fixture(length, 31, 6); assert(associate(rq) == EINVAL && calls == 0);
        rq = fixture(length, 32, 32); assert(associate(rq) == EINVAL && calls == 0);
        for (unsigned n : {0u, 33u}) {
            rq = fixture(length, 32, 6); put32(0x0c + shift, n);
            assert(associate(rq) == EINVAL && calls == 0);
        }
        rq = fixture(length, 32, 6); put32(0, 2);
        assert(associate(rq) == EINVAL && calls == 0);
        rq = fixture(length, 32, 6); rq.req_data = 0;
        assert(associate(rq) == EINVAL && calls == 0);
        rq = fixture(length, 32, 6); copy_fault = true;
        assert(associate(rq) == EFAULT && calls == 0);
        rq = fixture(length, 32, 6); connect_error = -1;
        assert(associate(rq) == EINVAL && calls == 1);
    }
    for (unsigned n : {0u, 136u, 591u, 593u, 655u, 657u}) {
        auto rq = fixture(656, 32, 6); rq.req_len = n;
        assert(associate(rq) == EINVAL && calls == 0);
    }
    auto rq = fixture(656, 32, 6);
    assert(associate(rq) == 0);
    physical.state = NW_STA_UP; physical.ssid_len = 8;
    memcpy(physical.ssid, "test-net", 8);
    memcpy(physical.bssid, "\x02\x11\x22\x33\x44\x55", 6);
    on_connect_done(NW_RES_OK);
    assert(gAssocResult == 1 && (if_flags & IFF_RUNNING));
    assert(sent.size() == 5 && sent[1].cls == 6 && sent[1].code == 9);
    assert(sent[1].data.size() == 564 && !memcmp(sent[1].data.data(), "en0\0", 4));
    // APPLE80211_M_BSSID_CHANGED (code 3) carries the 28-byte payload with reason = 3 (LINK_UP_JOIN) at offset 0x18.
    assert(sent[3].cls == 6 && sent[3].code == 3 && sent[3].data.size() == 16 + 28);
    uint32_t bssid_reason = 0;
    memcpy(&bssid_reason, sent[3].data.data() + 16 + 0x18, 4);
    assert(bssid_reason == 3);
    // Offsets and result mapping are from the actual 26C5035r IO80211 / wifip2pd consumer (548 B).
    uint32_t actual, valid;
    memcpy(&actual, sent[1].data.data() + 16 + 0x214, 4);
    memcpy(&valid, sent[1].data.data() + 16 + 0x218, 4);
    assert(actual == 1 && valid == 1);
    assert(!memcmp(sent[1].data.data() + 16 + 0x21c, "\x02\x11\x22\x33\x44\x55", 6));
    int32_t result = -1;
    // Even a same-name request must authenticate; never synthesize success.
    sent.clear(); const int queued = calls;
    assert(associate(rq) == 0 && calls == queued + 1 && gAssocResult == 0);
    for (const auto &event : sent) assert(event.code != 9 || event.cls != 6);
    // Switching targets drains the previous connection before queuing another join.
    wire[0x14] = 'X'; sent.clear();
    assert(associate(rq) == 0 && calls == queued + 2 && disconnects == 2 && sleep_ms == 20);
    assert(physical.state == NW_STA_AUTH && !gLinkSuppressed && seen_ssid[0] == 'X');
    wire[0x14] = 't'; physical.state = NW_STA_UP; wire[0x34] ^= 1; hold_disconnect = true;
    const unsigned before_sleep = sleep_ms;
    assert(associate(rq) == ETIMEDOUT && calls == queued + 2 && sleep_ms - before_sleep == 2000);
    wire[0x34] ^= 1; hold_disconnect = false; disconnect_queued = false;
    gLinkSuppressed = false; calls = queued; sent.clear(); disconnects = 0;
    physical.state = NW_STA_KEYS; gAssocResult = 2;
    assert(associate(rq) == 0 && calls == queued + 1 && gAssocResult == 0);
    for (const auto &event : sent) assert(event.code != 9 || event.cls != 6);
    calls = queued; sent.clear(); disconnects = 0;
    // Power-off publishes a voluntary link-down and hides the asynchronous old snapshot.
    physical.state = NW_STA_UP;
    uint32_t off[6] = {1, 1, 0}; apple80211req pr = {sizeof off, reinterpret_cast<user_addr_t>(off)};
    assert(power(pr) == 0 && disconnects == 1 && !gPower && gLinkSuppressed);
    assert(power_calls == 1 && last_power == 0);
    assert(!(if_flags & IFF_RUNNING) && sent.size() == 6);
    assert(sent[0].cls == 1 && sent[0].code == KEV_DL_LINK_OFF);
    assert(sent[1].cls == 6 && sent[1].code == 4 && sent[1].data.size() == 48);
    assert(sent[1].data[16] == 1 && sent[1].data[32] == 0);
    assert(sent[2].code == 2 && sent[3].code == 3 && sent[4].code == 9 && sent[5].code == 1);
    assert(sent[3].data.size() == 16 + 28);
    memcpy(&bssid_reason, sent[3].data.data() + 16 + 0x18, 4);
    assert(bssid_reason == 2);
    nw_wifi_status visible; visible_status(visible);
    assert(visible.state == NW_STA_IDLE && !visible.ssid_len && !visible.bssid[0]);
    sent.clear(); on_connect_done(NW_RES_OK);
    assert(sent.empty() && !(if_flags & IFF_RUNNING));
    assert(associate(rq) == ENETDOWN && calls == queued);
    off[2] = 1; assert(power(pr) == 0 && gPower);
    assert(power_calls == 2 && last_power == 1);
    visible_status(visible); assert(visible.state == NW_STA_IDLE);
    assert(associate(rq) == 0 && calls == queued + 1 && !gLinkSuppressed); // drain, then rejoin
    physical.state = NW_STA_UP; on_connect_done(NW_RES_OK);
    sent.clear(); disconnect_user(); assert(!(if_flags & IFF_RUNNING) && sent.size() == 4 && gLinkSuppressed);
    // Once asynchronous teardown reaches < NW_STA_AUTH, gLinkSuppressed clears without waiting for kAssociate.
    IOSleep(10); assert(physical.state == NW_STA_IDLE);
    visible_status(visible); assert(visible.state == NW_STA_IDLE && !gLinkSuppressed);
    sent.clear(); on_link_lost(16);
    assert(sent.size() == 4 && sent[1].data[32] == 1 && gAssocResult == 2);
    memcpy(&result, sent[1].data.data() + 36, 4); assert(result == 16);
    uint32_t authentication[4] = {}; apple80211req ar = {sizeof authentication, reinterpret_cast<user_addr_t>(authentication)};
    gKeyed = true; assert(auth(ar) == 0);
    assert(authentication[0] == 1 && authentication[1] == 1 && authentication[2] == 0x10 && authentication[3] == 0);
    ar.req_len = 12; authentication[3] = 123; gKeyed = false;
    assert(auth(ar) == 0 && authentication[2] == 0 && authentication[3] == 123);
    gPower = true; gLinkSuppressed = false; physical.state = NW_STA_OFF;
    uint32_t radio[6]{}; apple80211req rr = {sizeof radio, reinterpret_cast<user_addr_t>(radio)};
    assert(power_get(rr) == 0 && radio[2] == 0);
    physical.state = NW_STA_IDLE; assert(power_get(rr) == 0 && radio[2] == 1);
    uint8_t scan_wire[128]{}; apple80211req sr = {sizeof scan_wire, reinterpret_cast<user_addr_t>(scan_wire)};
    scan_error = -1; assert(scan(sr) == ENETDOWN && scan_calls == 1 && !gScanning);
    scan_error = 0; assert(scan(sr) == 0 && scan_calls == 2 && gScanning);
    gPower = false; assert(scan(sr) == ENETDOWN && scan_calls == 2);
    gPower = true; gLinkSuppressed = false; gAssocModern = true; physical.state = NW_STA_IDLE;
    sent.clear(); on_connect_done(NW_RES_OK);
    assert(sent.empty()); // A callback cannot manufacture authorization from an idle snapshot.
    gJoinPending = true; on_connect_done(NW_RES_BAD_KEY);
    assert(!(if_flags & IFF_RUNNING) && gAssocResult == 21 && sent.size() == 2);
    assert(sent[1].code == 9 && sent[1].data.size() == 564);
    memcpy(&actual, sent[1].data.data() + 16 + 0x214, 4);
    memcpy(&valid, sent[1].data.data() + 16 + 0x218, 4); assert(actual == 21 && valid == 1);
    // Redundant SET POWER ON while already powered and connected must NOT nuke the live association.
    gPower = true; gLinkSuppressed = false; physical.state = NW_STA_UP;
    const int pcalls_before = power_calls, disc_before = disconnects;
    off[2] = 1; assert(power(pr) == 0 && gPower && power_calls == pcalls_before && disconnects == disc_before);
    // SET POWER ON while gPower==true but radio state is NW_STA_OFF still recovers the radio.
    physical.state = NW_STA_OFF;
    assert(power(pr) == 0 && gPower && power_calls == pcalls_before + 1 && last_power == 1);
    // Preceding kDisassociate that synchronously cleared physical.state to IDLE still drains worker teardown before kAssociate.
    rq = fixture(656, 32, 6);
    physical.state = NW_STA_IDLE; disconnect_queued = true; hold_disconnect = false; gLinkSuppressed = true;
    assert(associate(rq) == 0 && calls == 1 && !disconnect_queued && !gLinkSuppressed && sleep_ms == 10);
    // Stalled pending teardown after kDisassociate times out kAssociate instead of overwriting the disconnect slot.
    rq = fixture(656, 32, 6);
    physical.state = NW_STA_IDLE; disconnect_queued = true; hold_disconnect = true; gLinkSuppressed = true;
    assert(associate(rq) == ETIMEDOUT && calls == 0 && sleep_ms == 2000);
    hold_disconnect = false; disconnect_queued = false; gLinkSuppressed = false;
    // Connection ID, protocol cleanup complete, DHCP allow, and channels info IOCTLs.
    gConnectionId = 0; gLastCleanedConnectionId = 0;
    physical.state = NW_STA_UP; gJoinPending = true; on_connect_done(NW_RES_OK);
    assert(gConnectionId == 1);
    uint32_t cid = 0; apple80211req crq = {sizeof cid, reinterpret_cast<user_addr_t>(&cid)};
    assert(connection_id_get(crq) == 0 && cid == 1);
    apple80211req pcrq = {sizeof cid, reinterpret_cast<user_addr_t>(&cid)};
    assert(protocol_cleanup_set(pcrq) == 0 && gLastCleanedConnectionId == 1);
    // kVirtualIfState (503) SET on en0: 20-byte apple80211_virtual_if_state required.
    {
        memset(gVirtualIfState, 0, sizeof gVirtualIfState);
        uint32_t vif[5] = {1u, 6u, 1u, 149u, 0x10u};
        apple80211req vrq = {sizeof vif, reinterpret_cast<user_addr_t>(vif)};
        assert(virtual_if_state_set(vrq) == 0);
        assert(gVirtualIfState[0] == 1u && gVirtualIfState[1] == 6u && gVirtualIfState[3] == 149u);
        vrq.req_len = 16; assert(virtual_if_state_set(vrq) == EINVAL);
        vrq.req_len = 24; assert(virtual_if_state_set(vrq) == EINVAL);
        vrq.req_len = 20; vrq.req_data = 0; assert(virtual_if_state_set(vrq) == EINVAL);
        vrq.req_data = reinterpret_cast<user_addr_t>(vif); copy_fault = true;
        assert(virtual_if_state_set(vrq) == EFAULT);
        copy_fault = false;
    }
    apple80211req drq = {0, 0, 0, 77};
    assert(dhcp_allow_get(drq) == 0 && drq.req_val == 0);
    uint8_t chbuf[32]; memset(chbuf, 0xaa, sizeof chbuf);
    apple80211req chq = {sizeof chbuf, reinterpret_cast<user_addr_t>(chbuf)};
    assert(channels_info_get(chq) == 0);
    uint32_t ch_ver = 0; uint16_t ch_cnt = 0xffff;
    memcpy(&ch_ver, chbuf, 4); memcpy(&ch_cnt, chbuf + 0xc, 2);
    assert(ch_ver == 1 && ch_cnt == 0);
    // kPowerSave SET/GET, SHENG_PM_LOW_POWER policy integration, DMA trim on entry, and PS joined-scan throttle (never drops link/power).
    {
        gPowerSaveMode = 0; sheng_power_mode = SHENG_PM_AUTO; pool_trims = 0;
        const int pcalls0 = power_calls, disc0 = disconnects;
        apple80211req psq = {0, 0, 0, 99};
        assert(powersave_get(psq) == 0 && psq.req_val == 0);
        // Low Power Mode enables effective power save without mutating explicit kPowerSave or dropping link/power.
        sheng_power_mode = SHENG_PM_LOW_POWER;
        assert(powersave_get(psq) == 0 && psq.req_val == 1);
        sheng_power_mode = SHENG_PM_AUTO;
        assert(powersave_get(psq) == 0 && psq.req_val == 0);
        // Explicit SET via req_val, 4B buffer, 8B {version, val} buffer, Apple80211 MAX_THROUGHPUT (7), and invalid >7 rejection.
        apple80211req pss = {0, 0, 0, 1};
        assert(powersave_set(pss) == 0 && pool_trims == 1 && powersave_get(psq) == 0 && psq.req_val == 1);
        uint32_t ps8[2] = {1, 2}; apple80211req pss8 = {sizeof ps8, reinterpret_cast<user_addr_t>(ps8)};
        assert(powersave_set(pss8) == 0 && pool_trims == 1 && powersave_get(psq) == 0 && psq.req_val == 2);
        apple80211req pss7 = {0, 0, 0, 7};
        assert(powersave_set(pss7) == 0 && powersave_get(psq) == 0 && psq.req_val == 7);
        uint32_t ps4 = 8; apple80211req pss4 = {sizeof ps4, reinterpret_cast<user_addr_t>(&ps4)};
        assert(powersave_set(pss4) == EINVAL && powersave_get(psq) == 0 && psq.req_val == 7);
        ps4 = 0; assert(powersave_set(pss4) == 0 && powersave_get(psq) == 0 && psq.req_val == 0);
        assert(power_calls == pcalls0 && disconnects == disc0);
        // Joined background scan is served from cache for 60 s under PS (1/2) or LPM, but NOT throttled to 60 s under MAX_THROUGHPUT (7).
        gPower = true; gLinkSuppressed = false; physical.state = NW_STA_UP; gScanning = 0;
        mock_bss_count = 3; mock_now_ms = 200000; gLinkUpMs = 100000; gLastPsScanMs = 175000;
        sheng_power_mode = SHENG_PM_LOW_POWER;
        const unsigned sc0 = scan_calls;
        assert(scan(sr) == 0 && scan_calls == sc0);   // 25 s < 60 s -> throttled to cache
        sheng_power_mode = SHENG_PM_AUTO; gPowerSaveMode = 7; gScanning = 0;
        memset(&gAir, 0, sizeof gAir);
        assert(scan(sr) == 0 && scan_calls == sc0 + 1); // mode 7 (max throughput) scans on air and updates gLastPsScanMs = 200000
        mock_now_ms = 240000; gScanning = 0; gPowerSaveMode = 0; sheng_power_mode = SHENG_PM_LOW_POWER;
        memset(&gAir, 0, sizeof gAir);
        assert(scan(sr) == 0 && scan_calls == sc0 + 1); // 40 s < 60 s under LPM -> throttled to cache
        mock_now_ms = 265000; gScanning = 0;
        memset(&gAir, 0, sizeof gAir);
        assert(scan(sr) == 0 && scan_calls == sc0 + 2); // 65 s >= 60 s -> on-air scan allowed
        mock_bss_count = 0; sheng_power_mode = SHENG_PM_AUTO;
    }
    // 802.1X Enterprise join, open-network (auth_upper=0x01) non-classification, NW_STA_KEYS callback, and kCipherKey PMK handoff.
    {
        gPower = true; gLinkSuppressed = false; physical.state = NW_STA_IDLE;
        calls = 0; ent_calls = 0; pmk_calls = 0; gAuthUpper = 0; gExternalEap = false;
        // Open network with auth_upper=0x01 (APPLE80211_AUTHTYPE_NONE) must NOT be treated as 802.1X.
        apple80211req orq = fixture(656, 0, 0);
        uint32_t auth_none = 0x01u;
        memcpy(reinterpret_cast<uint8_t *>(orq.req_data) + 12, &auth_none, 4);
        assert(associate(orq) == 0 && calls == 1 && ent_calls == 0 && !gExternalEap);
        // WPA2-Enterprise with auth_upper=0x04 routes to nw_wifi_connect_enterprise and reflects 0x04 in kAuthType.
        calls = 0; ent_calls = 0;
        apple80211req erq = fixture(656, 0, 0);
        uint32_t auth_ent = 0x04u;
        memcpy(reinterpret_cast<uint8_t *>(erq.req_data) + 12, &auth_ent, 4);
        assert(associate(erq) == 0 && calls == 0 && ent_calls == 1 && gExternalEap);
        uint32_t auth_out[4]{};
        apple80211req arq = {sizeof auth_out, reinterpret_cast<user_addr_t>(auth_out)};
        assert(auth(arq) == 0 && auth_out[2] == 0x04u);
        // External EAP accepts on_connect_done(NW_RES_OK) while in NW_STA_KEYS so eapolclient can start EAP.
        physical.state = NW_STA_KEYS; gJoinPending = true;
        on_connect_done(NW_RES_OK);
        assert(gAssocResult == kAssocOk);
        // kCipherKey PMK handoff (cipher 7 / 9) forwards 32-byte PMK to nw_wifi_set_pmk; other ciphers ignored.
        uint8_t kbuf[64]{};
        uint32_t klen = 32u, kcipher = 7u;
        memcpy(kbuf + 4, &klen, 4); memcpy(kbuf + 8, &kcipher, 4);
        for (uint8_t i = 0; i < 32; ++i) kbuf[16 + i] = static_cast<uint8_t>(0xa0u + i);
        apple80211req krq = {sizeof kbuf, reinterpret_cast<user_addr_t>(kbuf)};
        assert(cipher_key_set(krq) == 0 && pmk_calls == 1 && last_pmk[0] == 0xa0u && last_pmk[31] == 0xbfu);
        kcipher = 4u; memcpy(kbuf + 8, &kcipher, 4);
        assert(cipher_key_set(krq) == 0 && pmk_calls == 1);
        gExternalEap = false; gAuthUpper = 0; physical.state = NW_STA_IDLE;
    }
    puts("PASS: wire layouts, credentials, real duplicate/switch joins, pending result, full async success/failure events, unauthorized callback rejection, idempotent power, teardown drain, power save, 802.1X enterprise and Apple80211 status IOCTLs");
}
'''
unit = prefix + '#include <initializer_list>\n' + events + types + link_type + assertions + decoder + ps_helper + notifications + callbacks + power + power_get + scan + auth + ps_set + cipher_key_set + ps_get + vif_set + cleanup_set + channels_info_get + dhcp_allow_get + conn_id_get + join + fixtures
(out / 'test.cpp').write_text(unit)
subprocess.run(['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                '-fsanitize=address,undefined', '-I', str(root / 'drivers/Ath12kWifi/include'), '-I', str(root / 'package'),
                str(out / 'test.cpp'), '-o', str(out / 'test')], check=True)
subprocess.run([str(out / 'test')], check=True)
(out / 'report.json').write_text(json.dumps({
    'passed': True, 'source_sha256': hashlib.sha256(source.encode()).hexdigest(),
    'copyin_and_station_substituted': True, 'hardware_verified': False,
}, indent=2) + '\n')
