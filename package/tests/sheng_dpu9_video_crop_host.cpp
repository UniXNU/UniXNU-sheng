// SPDX-License-Identifier: BSD-2-Clause-Patent
// An odd 4:2:0 crop must become one the driver accepts without showing pixels outside the request.
#include <assert.h>
#include <stdio.h>
#include <array>
#include <random>
#include "NativeDpuBackend.h"
#include "ShengDpu9VideoCrop.h"
using namespace native_dpu;

static bool accepted(const Geometry &g) {
    const VideoPlane p[2] = {{0, 4096, 4096, 2048, 1, 4096 * 2048}, {4096 * 2048, 4096, 2048, 1024, 2, 4096 * 1024}};
    VideoInfo out{};
    return validateVideo(kFmtNv12Video, g, p, 4096 * 3072, 709, out);
}

int main() {
    // A crop that a tablet refused during playback.
    Geometry g = {0, 0, 1385, 858, 100, 200, 1884, 1170};
    assert(!accepted(g));
    assert(sheng_video_crop::trim(g));
    assert((g == Geometry{0, 0, 1384, 858, 100, 200, 1884, 1170}) && accepted(g));
    assert(!sheng_video_crop::trim(g));

    auto keeps = [](Geometry c) {
        const Geometry before = c;
        return !sheng_video_crop::trim(c) && c == before;
    };
    assert(keeps({0, 0, 1, 2, 0, 0, 1, 2}));          // nothing left
    assert(keeps({1, 0, 2, 2, 0, 0, 2, 2}));          // straddles two blocks, covers neither
    assert(keeps({0, 0, 3, 100, 0, 0, 12, 100}));     // 4x would become 6x
    assert(keeps({0, 1, 101, 3, 0, 0, 101, 12}));     // one axis fits, the other does not
    assert(keeps({1, 0, 0, 2, 0, 0, 1, 1}) && keeps({0, 1, 2, 0, 0, 0, 1, 1})); // empty to begin with
    Geometry edge = {0, 0, 3, 100, 0, 0, 8, 100};     // exactly 4x afterwards
    assert(sheng_video_crop::trim(edge) && edge.sw == 2);

    std::mt19937 rng(47);
    auto upTo = [&](uint32_t n) { return uint32_t(rng() % n); };
    unsigned trimmed = 0, refused = 0, even = 0;
    for (unsigned n = 0; n < 400000; ++n) {
        const bool tiny = !(rng() % 4);
        Geometry c = {upTo(tiny ? 8 : 2000), upTo(tiny ? 8 : 1000), 1 + upTo(tiny ? 8 : 2000), 1 + upTo(tiny ? 8 : 1000), upTo(100), upTo(100), 0, 0};
        c.dw = (c.sw + 3) / 4 + upTo(c.sw * 4 - (c.sw + 3) / 4 + 1);
        c.dh = (c.sh + 3) / 4 + upTo(c.sh * 4 - (c.sh + 3) / 4 + 1);
        const Geometry was = c;
        const bool odd = (c.sx | c.sy | c.sw | c.sh) & 1;
        const bool changed = sheng_video_crop::trim(c);
        assert(c.dx == was.dx && c.dy == was.dy && c.dw == was.dw && c.dh == was.dh);
        assert(changed == !(c == was));
        if (!odd) {
            assert(!changed && accepted(c));
            ++even;
        } else if (changed) {
            assert(accepted(c));
            for (auto [a, b, x, y] : {std::array{was.sx, was.sw, c.sx, c.sw}, std::array{was.sy, was.sh, c.sy, c.sh}})
                assert(x >= a && x - a <= 1 && x + y <= a + b && a + b - (x + y) <= 1);
            assert(c.dw <= c.sw * 4 && c.sw <= c.dw * 4 && c.dh <= c.sh * 4 && c.sh <= c.dh * 4);
            ++trimmed;
        } else {
            // Left alone only for a reason: an axis without a whole block, or past 4x.
            auto fits = [](uint32_t s, uint32_t n, uint32_t out) {
                const uint32_t blocks = (s + n) / 2 - (s + 1) / 2;
                return (s + n) / 2 > (s + 1) / 2 && out <= blocks * 8;
            };
            assert(!accepted(c) && (!fits(c.sx, c.sw, c.dw) || !fits(c.sy, c.sh, c.dh)));
            ++refused;
        }
    }
    assert(trimmed > 100000 && refused > 1000 && even > 10000);
    printf("PASS sheng odd video crops: %u trimmed, %u left to the driver, %u already even\n", trimmed, refused, even);
}
