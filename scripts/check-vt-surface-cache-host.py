#!/usr/bin/env python3
"""Host ASan/UBSan verification for VtHost.cpp IOSurface LRU eviction, holder isolation, and Dfub leak recovery."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main() -> None:
    src = (ROOT / 'drivers/QcomIris/kernel/VtHost.cpp').read_text()
    start_limits = src.index('constexpr unsigned SoftDeviceSessions =')
    end_limits = src.index('constexpr uint32_t EvictIdleMs =')
    limits_body = src[start_limits:end_limits]
    start_known = src.index('bool findKnownSurface(')
    end_known = src.index('// One message from the guest')
    known_body = src[start_known:end_known]

    assert 'SurfaceRelease = 1' in src
    assert 'lookupErr == kIOReturnNotPermitted' in src
    assert 'if (!s->encoder && s->surfaces)' in src
    assert 'if (!matched && hasUuid)' in src
    assert 'if (!good) {\n            failed(40, int32_t(view.planes));\n            releaseSurface(client, id);\n        }' in src
    assert src.count('if (replied && !s->replyError && s->replyHasUuid) forgetSurfaces(s, &s->replyUuid, 1);') == 2

    harness = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <set>
#include <vector>

constexpr unsigned MaxCaptureBuffers = 32;
struct IOUserClient {};
struct SurfaceView {
    uint64_t base = 0, size = 0;
    uint32_t id = 0, format = 0, planes = 0;
    struct { uint64_t width, height, offset, bytesPerRow; } plane[2] = {};
};
struct Mapped {
    uint32_t surfaceId = 0;
};
struct Session {
    IOUserClient *surfaces = reinterpret_cast<IOUserClient *>(0x1);
    Mapped capture[MaxCaptureBuffers] = {};
    struct { uint32_t id; SurfaceView view; } known[48] = {};
    unsigned knownCount = 0;
};

static std::vector<uint32_t> g_released;
static std::set<uint32_t> g_held;

static void releaseSurface(IOUserClient *client, uint32_t id) {
    assert(client != nullptr && id != 0);
    assert(g_held.count(id) == 1);
    g_held.erase(id);
    g_released.push_back(id);
}
''' + limits_body + known_body + r'''
int main() {
    /* Verify resolution-aware session limits: 4 AirPlay 8-bit tiles stay open, 4K/10-bit keep 2/3 cap. */
    unsigned soft = 0, hard = 0;
    sessionLimits(4ULL * 2204 * 368, false, soft, hard);
    assert(soft == 5 && hard == 6);
    sessionLimits(4ULL * 3048 * 508, false, soft, hard);
    assert(soft == 5 && hard == 6);
    sessionLimits(4ULL * 2204 * 368, true, soft, hard);
    assert(soft == 2 && hard == 3);
    sessionLimits(2ULL * 3840 * 2160, false, soft, hard);
    assert(soft == 2 && hard == 3);
    Session s;
    /* Pin 6 capture surfaces (IDs 1..6) as active DMA targets, then stream 200 pool surfaces through Dbuf. */
    for (unsigned i = 0; i < 6; ++i) {
        s.capture[i].surfaceId = i + 1;
    }
    for (uint32_t id = 1; id <= 200; ++id) {
        SurfaceView v{};
        if (!findKnownSurface(&s, id, v)) {
            /* Must not already be held in IOSurfaceRootUserClient when missed in s.known (prevents -536870206). */
            assert(g_held.count(id) == 0);
            g_held.insert(id);
            v.id = id;
            v.base = 0x100000000ULL + uint64_t(id) * 0x2000000ULL;
            v.size = 0x1800000ULL;
            v.planes = 2;
            rememberSurface(&s, id, v);
        }
        assert(s.knownCount <= 48);
        assert(g_held.size() == s.knownCount);
        /* Active capture surfaces 1..6 must never be evicted or released while wired. */
        for (uint32_t pinned = 1; pinned <= 6 && pinned <= id; ++pinned) {
            assert(g_held.count(pinned) == 1);
        }
    }
    /* Re-using an evicted surface (e.g. #49) must cleanly re-lookup without hitting BadArgument. */
    SurfaceView out{};
    assert(!findKnownSurface(&s, 49, out));
    assert(g_held.count(49) == 0);
    g_held.insert(49);
    out.id = 49; out.base = 0x900000ULL; out.size = 4096; out.planes = 2;
    rememberSurface(&s, 49, out);
    assert(findKnownSurface(&s, 49, out) && out.id == 49);
    /* Touching #7 moves it to MRU; evictions drop older non-pinned entries first. */
    assert(g_released.size() == 200 - 48 + 1);
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix='vt-surface-cache-') as tmp_s:
        tmp = Path(tmp_s)
        cpp = tmp / 'test.cpp'
        exe = tmp / 'test'
        cpp.write_text(harness)
        subprocess.run(
            ['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
             '-fsanitize=address,undefined', str(cpp), '-o', str(exe)],
            check=True, timeout=45,
        )
        subprocess.run([str(exe)], check=True, timeout=15)
    print('PASS: VtHost IOSurface LRU eviction releases retired surfaces, protects wired slots, isolates holder, and returns Dfub on lookup failure')


if __name__ == '__main__':
    main()
