// SPDX-License-Identifier: BSD-2-Clause-Patent
// The reject reason must name a failure exactly when the driver's own check refuses the frame.
#include <assert.h>
#include <stdio.h>
#include <random>
#include "NativeDpuBackend.h"
#include "ShengDpu9VideoWhy.h"
using namespace native_dpu;
namespace why = sheng_video_why;

int main() {
    const VideoPlane good[2] = {{0, 1920, 1920, 1080, 1, 1920 * 1080}, {1920 * 1080, 1920, 960, 540, 2, 1920 * 540}};
    const uint64_t bytes = 1920 * 1080 * 3 / 2;
    const Geometry full = {0, 0, 1920, 1080, 0, 0, 1280, 720};
    auto reason = [](uint32_t format, const Geometry &g, const VideoPlane (&p)[2], uint64_t n, unsigned matrix) {
        uint32_t bits = 0;
        const unsigned r = why::shape(format, g, p, n, matrix, bits);
        VideoInfo out{};
        assert((r == why::None) == validateVideo(format, g, p, n, matrix, out));
        assert((r == why::Layout) == (bits != 0));
        return r;
    };
    assert(reason(kFmtNv12Video, full, good, bytes, 709) == why::None);
    for (unsigned field = 0; field < 4; ++field) {
        Geometry odd = {2, 2, 1280, 720, 0, 0, 1280, 720};
        (field == 0 ? odd.sx : field == 1 ? odd.sy : field == 2 ? odd.sw : odd.sh) += 1;
        assert(reason(kFmtNv12Video, odd, good, bytes, 709) == why::Crop);
    }
    assert(reason(kFmtNv12Video, full, good, bytes, 0) == why::Matrix);
    assert(reason(kFmtNv12Video, full, good, 0, 709) == why::Memory);
    assert(reason(kFmtP010Video, full, good, bytes, 709) == why::Layout);
    VideoPlane bad[2] = {good[0], good[1]};
    bad[1].row = 1928;
    assert(reason(kFmtNv12Video, full, bad, bytes, 709) == why::Layout);

    std::mt19937 rng(45);
    auto pick = [&](std::initializer_list<uint64_t> v) { return *(v.begin() + rng() % v.size()); };
    unsigned accepted = 0, seen[why::Reasons] = {};
    for (unsigned n = 0; n < 400000; ++n) {
        const uint32_t format = uint32_t(pick({kFmtNv12Video, kFmtNv12Full, kFmtP010Video, kFmtP010Full}));
        const unsigned s = (format == kFmtP010Video || format == kFmtP010Full) ? 2 : 1;
        const uint32_t w = uint32_t(pick({640, 1280, 1920})), h = uint32_t(pick({360, 720, 1080}));
        VideoPlane p[2] = {{0, uint64_t(w) * s, w, h, s, uint64_t(w) * s * h},
                           {uint64_t(w) * s * h, uint64_t(w) * s, w / 2, h / 2, s * 2, uint64_t(w) * s * h / 2}};
        uint64_t total = p[1].offset + p[1].size;
        Geometry g = {0, 0, w, h, 0, 0, w, h};
        for (unsigned change = rng() % 3; change; --change) {
            VideoPlane &q = p[rng() % 2];
            switch (rng() % 10) {
            case 0: q.offset += pick({1, 32, 64, 4096}); break;
            case 1: q.row = pick({0, 8, 16, 65536, w - 16, q.row + 64}); break;
            case 2: q.width = pick({0, 16, w, 4096}); break;
            case 3: q.height = pick({0, 16, h, 4096}); break;
            case 4: q.element = pick({1, 2, 4, 8}); break;
            case 5: q.size = pick({0, 4096, q.size - 1, q.size * 4}); break;
            case 6: total = pick({0, 4096, total - 1, 65ull << 20}); break;
            case 7: g.sx = uint32_t(pick({1, 2, 16})); g.sw = uint32_t(pick({0, 2, 15, w - 16})); break;
            case 8: g.sy = uint32_t(pick({1, 2, 16})); g.sh = uint32_t(pick({0, 2, 15, h - 16})); break;
            default: break;
            }
        }
        const unsigned r = reason(format, g, p, total, unsigned(pick({601, 709, 709, 709, 2020, 0})));
        if (r == why::None) ++accepted; else ++seen[r];
    }
    assert(accepted > 1000 && seen[why::Memory] > 1000 && seen[why::Crop] > 1000 && seen[why::Matrix] > 1000 && seen[why::Layout] > 1000);
    puts("PASS sheng video reject reasons match the driver check on 400000 frames");
}
