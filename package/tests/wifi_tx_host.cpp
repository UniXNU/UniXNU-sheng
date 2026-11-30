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
    uint8_t data[2001];
};
using mbuf_t = Packet *;
using ifnet_t = int *;
using errno_t = int;
using UInt32 = unsigned;

static unsigned packets, bytes, errors, wakes, submissions;
static int tx_result;
static mbuf_t queued;
static void (*queued_release)(void *);
static uint32_t gTxRefused;
static int interface_value;
static ifnet_t gIf = &interface_value;

static size_t mbuf_pkthdr_len(mbuf_t packet) { return packet->length; }
static size_t mbuf_len(mbuf_t packet) { return packet->length; }
static void *mbuf_data(mbuf_t packet) { return packet->data; }
static int mbuf_copydata(mbuf_t packet, size_t offset, size_t length, void *destination) {
    memcpy(destination, packet->data + offset, length);
    return 0;
}
static void mbuf_freem(mbuf_t packet) { ++*packet->releases; delete packet; }
static void note_frame(const uint8_t *, size_t, bool) {}
static void note_packet(mbuf_t, size_t, int (*)(void *, size_t, void *, size_t), bool) {}
static void log(int, const char *) {}
static void sheng_wifi_wake() { ++wakes; }
static void ifnet_stat_increment_out(ifnet_t interface, uint32_t count, uint32_t length, uint32_t failures) {
    CHECK(interface != nullptr);
    packets += count;
    bytes += length;
    errors += failures;
}
static int nw_wifi_tx_packet(void *context, size_t, int (*)(void *, size_t, void *, size_t), void (*release)(void *)) {
    ++submissions;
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

static mbuf_t make_packet(size_t length, int *releases) {
    return new Packet{length, releases, {}};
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

    // Linux -ENOBUFS (-105) must map to Darwin ENOBUFS (55) on direct if_output and Dropped on ShengEthernet.
    tx_result = -105;
    releases = 0;
    errno_t rc = if_output(gIf, make_packet(60, &releases));
    CHECK(rc == 55 && releases == 1 && errors == 1 && wakes == 1);
    releases = 0;
    out = controller.outputPacket(make_packet(60, &releases), nullptr);
    CHECK(out == kIOReturnOutputDropped && releases == 1 && errors == 2 && wakes == 1);

    for (size_t length : {size_t(13), size_t(2001)}) {
        releases = 0;
        rc = if_output(gIf, make_packet(length, &releases));
        CHECK(rc == EINVAL && releases == 1);
        releases = 0;
        out = controller.outputPacket(make_packet(length, &releases), nullptr);
        CHECK(out == kIOReturnOutputDropped && releases == 1);
    }
    CHECK(errors == 6 && submissions == 3);

    // Linux -EINVAL (-22), -ENOMEM (-12), positive error (1), and INT_MIN (no signed overflow UB).
    tx_result = -22;
    releases = 0;
    rc = if_output(gIf, make_packet(60, &releases));
    CHECK(rc == EINVAL && releases == 1);

    tx_result = -12;
    releases = 0;
    rc = if_output(nullptr, make_packet(60, &releases));
    CHECK(rc == ENOMEM && releases == 1);

    tx_result = 1;
    releases = 0;
    rc = if_output(gIf, make_packet(60, &releases));
    CHECK(rc == ENOBUFS && releases == 1);

    tx_result = INT_MIN;
    releases = 0;
    rc = if_output(gIf, make_packet(60, &releases));
    CHECK(rc == ENOBUFS && releases == 1);

    tx_result = 0;
    releases = 0;
    rc = if_output(nullptr, make_packet(60, &releases));
    CHECK(rc == 0 && releases == 0);
    queued_release(queued);
    queued = nullptr;
    CHECK(releases == 1);

    gWifiOutput = nullptr;
    releases = 0;
    out = controller.outputPacket(make_packet(60, &releases), nullptr);
    CHECK(out == kIOReturnOutputDropped && releases == 1);
    printf("wifi tx: success, refusal, bounds, darwin errno mapping, and ownership passed\n");
}
