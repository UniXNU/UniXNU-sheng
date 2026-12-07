#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

struct Packet {
    size_t length;
    int *releases;
    uint32_t csum_req;
    uint8_t data[2001];
};
using mbuf_t = Packet *;
using ifnet_t = int *;
using errno_t = int;
using UInt32 = unsigned;
using mbuf_csum_request_flags_t = uint32_t;
enum {
    MBUF_CSUM_REQ_TCP     = 0x0002,
    MBUF_CSUM_REQ_UDP     = 0x0004,
    MBUF_CSUM_REQ_TCPIPV6 = 0x0020,
    MBUF_CSUM_REQ_UDPIPV6 = 0x0040,
};
enum {
    NW_CSUM_RX_VALID = 1u << 0,
    NW_CSUM_TX_TCP4  = 1u << 1,
    NW_CSUM_TX_UDP4  = 1u << 2,
    NW_CSUM_TX_TCP6  = 1u << 3,
    NW_CSUM_TX_UDP6  = 1u << 4,
};

static unsigned packets, bytes, errors, wakes, submissions, bpf_out_taps;
static int tx_result;
static int next_wake_needed = 1;
static uint32_t last_tx_csum_flags;
static bool gHwCsum = true;
static mbuf_t queued;
static void (*queued_release)(void *);
static uint32_t gTxRefused;
static int interface_value;
static ifnet_t gIf = &interface_value;
enum { DLT_EN10MB = 1 };

static size_t mbuf_pkthdr_len(mbuf_t packet) { return packet->length; }
static size_t mbuf_len(mbuf_t packet) { return packet->length; }
static void *mbuf_data(mbuf_t packet) { return packet->data; }
static errno_t mbuf_get_csum_requested(mbuf_t packet, mbuf_csum_request_flags_t *request, uint32_t *value) {
    if (request) *request = packet->csum_req;
    if (value) *value = 0;
    return 0;
}
static int mbuf_copydata(mbuf_t packet, size_t offset, size_t length, void *destination) {
    memcpy(destination, packet->data + offset, length);
    return 0;
}
static void mbuf_freem(mbuf_t packet) { ++*packet->releases; delete packet; }
static void note_frame(const uint8_t *, size_t, bool) {}
static void note_packet(mbuf_t, size_t, int (*)(void *, size_t, void *, size_t), bool) {}
static void log(int, const char *) {}
static void sheng_wifi_wake() { ++wakes; }
[[maybe_unused]] static void bpf_tap_out(ifnet_t interface, uint32_t dlt, mbuf_t packet, void *hdr, size_t hlen) {
    CHECK(interface != nullptr && dlt == DLT_EN10MB && packet != nullptr && hdr == nullptr && hlen == 0);
    CHECK(packet->length >= 14 && packet->length <= 2000);
    ++bpf_out_taps;
}
static void ifnet_stat_increment_out(ifnet_t interface, uint32_t count, uint32_t length, uint32_t failures) {
    CHECK(interface != nullptr);
    packets += count;
    bytes += length;
    errors += failures;
}
static int nw_wifi_tx_packet_ex(void *context, size_t, int (*)(void *, size_t, void *, size_t), void (*release)(void *),
                                uint32_t csum_flags, int *wake_needed) {
    ++submissions;
    last_tx_csum_flags = csum_flags;
    if (wake_needed) *wake_needed = tx_result ? 0 : next_wake_needed;
    if (tx_result) return tx_result;
    queued = static_cast<mbuf_t>(context);
    queued_release = release;
    return 0;
}

// Simulate Darwin/XNU errno numbers (ENOBUFS is 55 on Darwin vs 105 on Linux) to prove Linux->Darwin mapping.
#undef ENOMEM
#undef EINVAL
#undef ENOBUFS
#define ENOMEM 12
#define EINVAL 22
#define ENOBUFS 55

#define SHENG_WIFI_TX_HOST_TEST
#include "../WifiNet.cpp"

static int ethernet_output(mbuf_t packet) { return if_output(gIf, packet); }
static int (*volatile gWifiOutput)(mbuf_t);
static constexpr UInt32 kIOReturnOutputSuccess = 0;
static constexpr UInt32 kIOReturnOutputDropped = 1;
struct Controller {
    virtual ~Controller() = default;
    virtual UInt32 outputPacket(mbuf_t, void *) = 0;
};
struct ShengEthernet : Controller {
    void freePacket(mbuf_t packet) { mbuf_freem(packet); }
#include "../ShengEthernet.cpp"
};

static mbuf_t make_packet(size_t length, int *releases, uint32_t csum_req = 0) {
    return new Packet{length, releases, csum_req, {}};
}

int main() {
    ShengEthernet controller;
    gWifiOutput = ethernet_output;
    int releases = 0;
    UInt32 out = controller.outputPacket(make_packet(60, &releases), nullptr);
    CHECK(out == kIOReturnOutputSuccess);
    CHECK(releases == 0 && queued && packets == 1 && bytes == 60 && wakes == 1);
    queued_release(queued);
    queued = nullptr;
    CHECK(releases == 1);

    // Linux -ENOBUFS (-105) must map to Darwin ENOBUFS (55) on BOTH if_output and ShengEthernet::outputPacket
    // (never kIOReturnOutputDropped == 1 == Darwin EPERM, which breaks TCP/TLS sockets under ring pressure).
    tx_result = -105;
    releases = 0;
    errno_t rc = if_output(gIf, make_packet(60, &releases));
    CHECK(rc == ENOBUFS && releases == 1 && errors == 1 && wakes == 1);
    releases = 0;
    out = controller.outputPacket(make_packet(60, &releases), nullptr);
    CHECK(out == ENOBUFS && out != kIOReturnOutputDropped && releases == 1 && errors == 2 && wakes == 1);

    for (size_t length : {size_t(13), size_t(2001)}) {
        releases = 0;
        rc = if_output(gIf, make_packet(length, &releases));
        CHECK(rc == EINVAL && releases == 1);
        releases = 0;
        out = controller.outputPacket(make_packet(length, &releases), nullptr);
        CHECK(out == EINVAL && out != kIOReturnOutputDropped && releases == 1);
    }
    CHECK(errors == 6 && submissions == 3);

    // Linux -EINVAL (-22), -ENOMEM (-12), positive error (1), and INT_MIN (no signed overflow UB).
    tx_result = -22;
    releases = 0;
    rc = if_output(gIf, make_packet(60, &releases));
    CHECK(rc == EINVAL && releases == 1);
    releases = 0;
    out = controller.outputPacket(make_packet(60, &releases), nullptr);
    CHECK(out == EINVAL && out != kIOReturnOutputDropped && releases == 1);

    tx_result = -12;
    releases = 0;
    rc = if_output(nullptr, make_packet(60, &releases));
    CHECK(rc == ENOMEM && releases == 1);
    releases = 0;
    out = controller.outputPacket(make_packet(60, &releases), nullptr);
    CHECK(out == ENOMEM && out != kIOReturnOutputDropped && releases == 1);

    tx_result = 1;
    releases = 0;
    rc = if_output(gIf, make_packet(60, &releases));
    CHECK(rc == ENOBUFS && releases == 1);

    tx_result = INT_MIN;
    releases = 0;
    rc = if_output(gIf, make_packet(60, &releases));
    CHECK(rc == ENOBUFS && releases == 1);

    tx_result = 0;
    next_wake_needed = 0;
    releases = 0;
    const unsigned wakes_before_edge = wakes;
    rc = if_output(nullptr, make_packet(60, &releases, MBUF_CSUM_REQ_TCP | MBUF_CSUM_REQ_UDPIPV6));
    CHECK(rc == 0 && releases == 0 && wakes == wakes_before_edge);
    CHECK(last_tx_csum_flags == (NW_CSUM_TX_TCP4 | NW_CSUM_TX_UDP6));
    queued_release(queued);
    queued = nullptr;
    CHECK(releases == 1);

    gHwCsum = false;
    next_wake_needed = 1;
    releases = 0;
    rc = if_output(nullptr, make_packet(60, &releases, MBUF_CSUM_REQ_TCP));
    CHECK(rc == 0 && releases == 0 && last_tx_csum_flags == 0u && wakes == wakes_before_edge + 1);
    queued_release(queued);
    queued = nullptr;
    CHECK(releases == 1);
    gHwCsum = true;

    gWifiOutput = nullptr;
    releases = 0;
    out = controller.outputPacket(make_packet(60, &releases), nullptr);
    CHECK(out == ENOBUFS && out != kIOReturnOutputDropped && releases == 1);
#if defined(SHENG_WIFI_ETHERNET) && SHENG_WIFI_ETHERNET
    // On macOS, IONetworkInterface already taps TX via feedPacketOutputTap before ShengEthernet::outputPacket().
    CHECK(bpf_out_taps == 0);
    printf("wifi tx (macOS SHENG_WIFI_ETHERNET=1): no duplicate bpf_tap_out, Darwin errno propagation passed\n");
#else
    // On raw ifnet builds (iPadOS), every valid TX with non-null ifp (8 calls above) taps bpf_tap_out once.
    CHECK(bpf_out_taps == 8);
    printf("wifi tx (raw ifnet SHENG_WIFI_ETHERNET=0): bpf_tap_out=%u, Darwin errno propagation passed\n", bpf_out_taps);
#endif
}
