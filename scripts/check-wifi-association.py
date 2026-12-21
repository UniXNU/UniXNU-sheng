#!/usr/bin/env python3
"""Exercise WifiNet's association, scan and link paths against fixed wire fixtures."""
from pathlib import Path
import hashlib
import json
import subprocess

root = Path(__file__).resolve().parents[1]
out = root / 'build/wifi-association'
out.mkdir(parents=True, exist_ok=True)
(out / 'report.json').unlink(missing_ok=True)
source = (root / 'package/WifiNet.cpp').read_text()


def section(start, end):
    return source.split(start, 1)[1].split(end, 1)[0]


types = 'struct assoc_parameters {' + section('struct assoc_parameters {', 'struct link_event')
assertions = 'static_assert(sizeof(assoc_parameters)' + section(
    'static_assert(sizeof(assoc_parameters)', 'static_assert(sizeof(channels_list)')
decoder = 'int copy_in(' + section('int copy_in(', 'void country(')
join = 'int associate(apple80211req &rq) {' + section('case kAssociate: {', 'case kDisassociate:')
events = section('// events\n', 'using channel')
link_type = 'struct link_event {' + section('struct link_event {', 'static_assert(sizeof(scan_result)')
notifications = 'struct ScanGuard {' + section('struct ScanGuard {', '// ---- what the module tells us ----')
callbacks = section('// ---- what the module tells us ----', '// What the address configuration exchanges')
checksum = 'constexpr bool kDefaultHwCsum' + section('constexpr bool kDefaultHwCsum', 'struct { uint64_t alloc')
checksum += 'void configure_checksum() { uint32_t hwCsum' + section('{ uint32_t hwCsum', '#if SHENG_WIFI_ETHERNET')
power = 'int power(apple80211req &rq) {' + section('case kPower: {', 'case kScanReq:')
power_get = 'int power_get(apple80211req &rq) { nw_wifi_status st; visible_status(st); uint32_t w[6]{}; w[0]' + section('case kPower: w[0]', 'case kState:') + '}\n'
scan = 'int scan(apple80211req &rq, uint32_t type = kScanReq) { struct Out { uint8_t raw[5120]; } out{}; nw_wifi_status st; visible_status(st);' + section('case kScanReq: case kScanReqMultiple: {', 'case kAssociate:')
auth = 'int auth(apple80211req &rq) { uint32_t w[4]{}; w[0]' + section('case kAuthType: w[0]', 'case kPowerSave:') + '}\n'
ps_helper = 'uint32_t effective_power_save()' + section('uint32_t effective_power_save()', 'int map_state(')
ps_set = 'int powersave_set(apple80211req &rq) {' + section('case kPowerSave: {', 'case kScanCacheClear:') + '\n'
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
static sheng_wifi_air gAir;
static uint64_t gLinkUpMs;
static uint64_t continuous_ms() { return mock_now_ms; }
static constexpr uint32_t kScanReq = 10, kScanTypeCached = SHENG_WIFI_SCAN_TYPE_CACHED;
static bool gPower = true, gLinkSuppressed, gAssocModern, gJoinPending;
static uint32_t gConnectionId, gLastCleanedConnectionId;
static uint32_t gVirtualIfState[5];
static int gAssocResult, calls, connect_error;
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
static bool lock_held, allocation_fails;
static int lock_storage, *gLock = &lock_storage;
static void lck_mtx_lock(int *lock) { assert(lock == gLock && !lock_held); lock_held = true; }
static void lck_mtx_unlock(int *lock) { assert(lock == gLock && lock_held); lock_held = false; }
static int csum_override = -1;
static void PE_parse_boot_argn(const char *key, uint32_t *value, size_t size) {
    assert(!strcmp(key, "wifi-hw-csum") && size == sizeof(*value));
    if (csum_override >= 0) *value = static_cast<uint32_t>(csum_override);
}
static unsigned last_delay_ms, delayed_calls;
static constexpr int kMillisecondScale = 1;
using thread_call_param_t = void *;
using thread_call_t = void (*)(void *, void *);
struct Timer {
    thread_call_t fn;
    void *generation;
    void fire() const { assert(fn && !lock_held); fn(nullptr, generation); assert(!lock_held); }
};
static Timer pending;
static thread_call_t thread_call_allocate(thread_call_t fn, void *) { return allocation_fails ? nullptr : fn; }
static void clock_interval_to_deadline(unsigned ms, int, uint64_t *value) { *value = ms; }
static void thread_call_enter1_delayed(thread_call_t fn, void *generation, uint64_t ms) {
    assert(fn && lock_held == SHENG_WIFI_IPADOS27);
    pending = {fn, generation}; ++delayed_calls; last_delay_ms = static_cast<unsigned>(ms);
}
#if SHENG_WIFI_IPADOS27
static unsigned cancel_calls;
static void thread_call_cancel(thread_call_t fn) {
    assert(lock_held && pending.fn == fn); ++cancel_calls; pending = {};
}
#else
static void thread_call_enter_delayed(thread_call_t fn, uint64_t ms) { thread_call_enter1_delayed(fn, nullptr, ms); }
#endif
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
#if !SHENG_WIFI_ETHERNET
static int gIf = 1;
#endif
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
#if !SHENG_WIFI_ETHERNET
static int ifnet_set_flags(int, unsigned flags, unsigned mask) {
    if_flags = (if_flags & ~mask) | (flags & mask); return 0;
}
#endif
static int sheng_kev_post(kev_msg *msg) {
    assert(!lock_held);
    Event event{msg->kev_class, msg->event_code, {}};
    for (auto &v : msg->dv) {
      if (!v.data_length) break;
      auto p = static_cast<uint8_t *>(v.data_ptr); event.data.insert(event.data.end(), p, p + v.data_length);
    }
    sent.push_back(event); return 0;
}
#if SHENG_WIFI_ETHERNET
static void sheng_ethernet_wifi_link(bool up) {
    if_flags = up ? (if_flags | IFF_RUNNING) : (if_flags & ~IFF_RUNNING);
    struct { struct net_event_data data; } payload{};
    payload.data.if_family = IFNET_FAMILY_ETHERNET; payload.data.if_unit = 0; memcpy(payload.data.if_name, "en", 3);
    kev_msg msg{}; msg.vendor_code = KEV_VENDOR_APPLE; msg.kev_class = KEV_NETWORK_CLASS;
    msg.kev_subclass = KEV_DL_SUBCLASS; msg.event_code = up ? KEV_DL_LINK_ON : KEV_DL_LINK_OFF;
    msg.dv[0].data_length = sizeof payload; msg.dv[0].data_ptr = &payload;
    (void)sheng_kev_post(&msg);
}
static void sheng_ethernet_wifi_speed(uint64_t) {}
#endif
static uint8_t seen_ssid[32], seen_bssid[6];
static char seen_key[64];
static size_t seen_ssid_length, seen_key_length;
static void log(int, const char *, ...) {}
static int copyin(user_addr_t src, void *dst, size_t size) {
    assert(!lock_held);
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
    assert(gHwCsum == !SHENG_WIFI_IPADOS27);
    configure_checksum(); assert(gHwCsum == !SHENG_WIFI_IPADOS27);
    csum_override = 1; configure_checksum(); assert(gHwCsum);
    csum_override = 0; configure_checksum(); assert(!gHwCsum);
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
        for (unsigned n : {1u, 7u, 65u}) {
            rq = fixture(length, n, 10); assert(associate(rq) == EINVAL && calls == 0);
        }
        // A 64-byte cipher-10 value can be a literal SAE password on 24A446, never a PMK.
        rq = fixture(length, 64, 10); memset(wire + 0x48 + shift, 'a', 64);
        wire[0x48 + shift] = 'F'; wire[0x49 + shift] = '9';
        assert(associate(rq) == EINVAL && calls == 0);
        wire[0x48 + shift + 63] = 'z';
#if SHENG_WIFI_IPADOS27
        assert(associate(rq) == 0 && calls == 1 && seen_key_length == 64 && !memcmp(seen_key, wire + 0x48 + shift, 64));
#else
        assert(associate(rq) == EINVAL && calls == 0);
#endif
        rq = fixture(length, 64, 10); memset(wire + 0x48 + shift, 'p', 64); wire[0x48 + shift + 63] = 0;
        assert(associate(rq) == EINVAL && calls == 0);
        rq = fixture(length, 64, 6); assert(associate(rq) == EINVAL && calls == 0);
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
    auto legacy = fixture(592, 32, 6);
    assert(associate(legacy) == 0); physical.state = NW_STA_UP; on_connect_done(NW_RES_OK);
    assert(sent.size() == 5 && sent[1].code == 9 && sent[1].data.size() == 16 && gAssocResult == 1);
    auto rq = fixture(656, 32, 6);
    assert(associate(rq) == 0);
    physical.state = NW_STA_UP; physical.ssid_len = 8;
    memcpy(physical.ssid, "test-net", 8);
    memcpy(physical.bssid, "\x02\x11\x22\x33\x44\x55", 6);
    on_connect_done(NW_RES_OK);
    assert(gAssocResult == 1 && (if_flags & IFF_RUNNING));
    assert(sent.size() == 5 && sent[1].cls == 6 && sent[1].code == 9);
    constexpr size_t result_bytes = 16 + (SHENG_WIFI_IPADOS27 ? 540 : 548);
    assert(sent[1].data.size() == result_bytes && !memcmp(sent[1].data.data(), "en0\0", 4));
    assert(!memcmp(sent[1].data.data() + 16, physical.bssid, 6));
    // APPLE80211_M_BSSID_CHANGED (code 3) carries the 28-byte payload with reason = 3 (LINK_UP_JOIN) at offset 0x18.
    assert(sent[3].cls == 6 && sent[3].code == 3 && sent[3].data.size() == 16 + 28);
    uint32_t bssid_reason = 0;
    memcpy(&bssid_reason, sent[3].data.data() + 16 + 0x18, 4);
    assert(bssid_reason == 3);
    // Offsets and result mapping match 24A446 (540 B) and 26C5035r (548 B) consumers.
    uint32_t actual, valid;
    memcpy(&actual, sent[1].data.data() + 16 + 0x214, 4);
    memcpy(&valid, sent[1].data.data() + 16 + 0x218, 4);
    assert(actual == 1 && valid == 1);
#if !SHENG_WIFI_IPADOS27
    assert(!memcmp(sent[1].data.data() + 16 + 0x21c, "\x02\x11\x22\x33\x44\x55", 6));
#endif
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
    on_scan_done(); assert(!gScanning && sent.back().code == 10);
    gPower = true; gLinkSuppressed = false; gAssocModern = true; physical.state = NW_STA_IDLE;
    sent.clear(); on_connect_done(NW_RES_OK);
    assert(sent.empty()); // A callback cannot manufacture authorization from an idle snapshot.
    gJoinPending = true; on_connect_done(NW_RES_BAD_KEY);
    assert(!(if_flags & IFF_RUNNING) && gAssocResult == 21 && sent.size() == 2);
    assert(sent[1].code == 9 && sent[1].data.size() == result_bytes);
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
        gPower = true; gLinkSuppressed = false; physical.state = NW_STA_UP; assert(!gScanning);
        mock_bss_count = 3; mock_now_ms = 200000; gLinkUpMs = 100000; gLastPsScanMs = 175000;
        sheng_power_mode = SHENG_PM_LOW_POWER;
        const unsigned sc0 = scan_calls;
        assert(scan(sr) == 0 && scan_calls == sc0);   // 25 s < 60 s -> throttled to cache
        assert(last_delay_ms == 2000); pending.fire(); assert(!gScanning);
        sheng_power_mode = SHENG_PM_AUTO; gPowerSaveMode = 7;
        memset(&gAir, 0, sizeof gAir);
        assert(scan(sr) == 0 && scan_calls == sc0 + 1); // mode 7 (max throughput) scans on air and updates gLastPsScanMs = 200000
        on_scan_done();
        mock_now_ms = 240000; gPowerSaveMode = 0; sheng_power_mode = SHENG_PM_LOW_POWER;
        memset(&gAir, 0, sizeof gAir);
        assert(scan(sr) == 0 && scan_calls == sc0 + 1); // 40 s < 60 s under LPM -> throttled to cache
        pending.fire(); assert(!gScanning);
        mock_now_ms = 265000;
        memset(&gAir, 0, sizeof gAir);
        assert(scan(sr) == 0 && scan_calls == sc0 + 2); // 65 s >= 60 s -> on-air scan allowed
        on_scan_done();
        mock_bss_count = 0; sheng_power_mode = SHENG_PM_AUTO;
    }
    // Type 3 with an empty cache still goes to the radio. A hit issues no radio request.
    {
        physical.state = NW_STA_IDLE; gPower = true; gLinkSuppressed = false;
        assert(gScanning == kScanIdle); mock_bss_count = 0; delayed_calls = 0;
        pending = {}; gCachedScan = nullptr;
        reset_scan_history();
        uint8_t cached_wire[128]{};
        memcpy(cached_wire + 0x34, &kScanTypeCached, 4);
        apple80211req cached = {sizeof cached_wire, reinterpret_cast<user_addr_t>(cached_wire)};
        const unsigned before = scan_calls;
        assert(scan(cached) == 0 && scan_calls == before + 1 && !delayed_calls);
        on_scan_done(); assert(!gScanning);
        mock_bss_count = 9; sent.clear(); gScanCursor = 3;
#if SHENG_WIFI_IPADOS27
        allocation_fails = true;
        assert(scan(cached) == ENOMEM && !gScanning && !delayed_calls && sent.empty() && gScanCursor == 3);
        allocation_fails = false;
        assert(scan(cached) == 0 && !gScanCursor && gScanning == kScanCachedOnly && last_delay_ms == 20);
        uint8_t multiple_wire[SHENG_WIFI_SCAN_MULTIPLE_CHANNELS]{};
        memcpy(multiple_wire + SHENG_WIFI_SCAN_TYPE, &kScanTypeCached, 4);
        apple80211req multiple = {sizeof multiple_wire, reinterpret_cast<user_addr_t>(multiple_wire)};
        assert(scan(multiple, 86) == 0 && delayed_calls == 1 && sent.empty() && scan_calls == before + 1);
        pending.fire(); pending.fire();
        assert(gScanning == kScanIdle && sent.size() == 1 && sent[0].cls == 6 && sent[0].code == 10);
        assert(sent[0].data.size() == 16 && !memcmp(sent[0].data.data(), "en0\0", 4));

        // A radio refusal preserves the timer. An accepted scan takes it over and marks the air history.
        sent.clear(); assert(scan(cached) == 0 && delayed_calls == 2);
        const Timer old = pending; scan_error = -1;
        assert(scan(sr) == ENETDOWN && !cancel_calls && gScanning == kScanCachedOnly);
        assert(pending.generation == old.generation && sent.empty());
        scan_error = 0; mock_now_ms = 300000;
        assert(scan(sr) == 0 && gScanning == kScanReal && cancel_calls == 1 && gAir.every_ms == 300000);
        old.fire();
        assert(scan(cached) == 0 && gScanning == kScanReal && delayed_calls == 2 && sent.empty());
        mock_now_ms += 10;
        assert(scan(sr) == 0 && gAir.every_ms == 300000); // Merged scan does not refresh channel history.
        on_scan_done(); assert(!gScanning && sent.size() == 1 && sent[0].code == 10);

        // Reusing the same thread call must not let an already-running old callback complete a new request.
        sent.clear(); assert(scan(cached) == 0 && delayed_calls == 3);
        const Timer short_delay = pending;
        old.fire(); on_scan_done(); assert(gScanning == kScanCachedOnly && sent.empty());
        physical.state = NW_STA_AUTH;
        assert(scan(sr) == 0 && gScanning == kScanThrottle && delayed_calls == 4 && last_delay_ms == 2000);
        short_delay.fire();
        assert(scan(cached) == 0 && scan(sr) == 0 && delayed_calls == 4 && sent.empty());
        assert(gScanning == kScanThrottle && last_delay_ms == 2000);
        pending.fire(); assert(gScanning == kScanIdle && sent.size() == 1 && sent[0].code == 10);

        // A throttle can also lose the race to the radio. Its stale callback must be harmless.
        sent.clear(); assert(scan(sr) == 0 && gScanning == kScanThrottle);
        const Timer throttle = pending; physical.state = NW_STA_IDLE;
        assert(scan(sr) == 0 && gScanning == kScanReal && cancel_calls == 2);
        throttle.fire(); assert(gScanning == kScanReal && sent.empty());
        on_scan_done(); assert(sent.size() == 1 && sent[0].code == 10);
#else
        assert(scan(cached) == 0 && !gScanCursor && !gScanning && !delayed_calls);
        assert(scan_calls == before + 1 && sent.empty());
#endif
        assert(!lock_held);
    }
    puts("PASS: association ABI and credentials, link/power transitions, scan completions and status IOCTLs");
}
'''
unit = (prefix + '#include <initializer_list>\n' + events + types + link_type + assertions + decoder +
        ps_helper + checksum + notifications + callbacks + power + power_get + scan + auth + ps_set + ps_get +
        vif_set + cleanup_set + channels_info_get + dhcp_allow_get + conn_id_get + join + fixtures)
(out / 'test.cpp').write_text(unit)
modes = {'ipados27': (0, 1), 'macos27': (1, 0), 'legacy': (0, 0)}
for name, (ethernet, ipados27) in modes.items():
    print(f'{name}:', flush=True)
    subprocess.run(['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    f'-DSHENG_WIFI_ETHERNET={ethernet}', f'-DSHENG_WIFI_IPADOS27={ipados27}',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-I', str(root / 'drivers/Ath12kWifi/include'), '-I', str(root / 'package'),
                    str(out / 'test.cpp'), '-o', str(out / name)], check=True)
    subprocess.run([str(out / name)], check=True)
(out / 'report.json').write_text(json.dumps({
    'passed': True, 'source_sha256': hashlib.sha256(source.encode()).hexdigest(),
    'copyin_and_station_substituted': True, 'timer_simulated': True, 'modes': list(modes),
    'hardware_verified': False,
}, indent=2) + '\n')
