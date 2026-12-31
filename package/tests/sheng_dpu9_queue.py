# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build a separate queue fixture using the board ABI and the staged GOP methods."""
import json
import os
from pathlib import Path
import subprocess

TESTS = Path(__file__).resolve().parent
SCRIPTS = TESTS.parents[1] / 'scripts'


def section(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


def family_abi():
    # Use the exact family takeover method generated for 26C5035r. The host
    # supplies the original family's insertion, cancellation and completion.
    builder = (SCRIPTS / 'build-gop-legacy-display-27.py').read_text()
    abi = json.loads((SCRIPTS / 'legacy-display-26C5035r.json').read_text())
    queue = section(builder, ' const OriginalLegacySwapRequest *pendingSwapRequest()', ' void free() override;')
    for prefix, fields in [('D', abi['display']), ('R', abi['request'])]:
        for key, value in fields.items():
            queue = queue.replace("{%s['%s']}" % (prefix, key), str(value))
    return queue.replace('{{', '{').replace('}}', '}')


def run_queue(repo, harness, methods, extract):
    # Retain the public hardware, descriptor and timer doubles, without its
    # single-pointer queue, dummy producer, kick, retirement or scan-return.
    prelude = harness[:harness.index('struct Display {')]
    prelude = prelude.replace('kRequestSwapInfoA = 1200', 'kRequestSwapInfoA = 1072')
    prelude = prelude.replace('static uint64_t mach_continuous_time() { return 0; }',
                              'static uint64_t mach_absolute_time();\n'
                              'static uint64_t mach_continuous_time() { return mach_absolute_time(); }')
    (repo / 'family.inc').write_text(family_abi())
    harness = harness.replace('backendActive = true, hasBackendLayout = false, ', '')
    harness = harness.replace('timedKickDeferred = false, stagedReady = false, ', '')
    harness = harness.replace('traceNextRequest = 0, ', '')
    (repo / 'mocks.inc').write_text('\n'.join([
        section(harness, '    static constexpr uint32_t kBootIova', '    bool armWakePoll()'),
        section(harness, '    bool latchSuspended', '    uint32_t unconfirmedSlotMask'),
        section(harness, '    WakeStatus waitDisplayAwake()', '    const OriginalLegacySwapRequest *pendingReq'),
        section(harness, '    const OriginalLegacySwapRequest *latchRequest', '    const OriginalLegacySwapRequest *fenceFor'),
        section(harness, '    Timer latchTimerObj;', '    uint64_t fenceSince'),
        section(harness, '    struct DirectSlot {', '    unsigned finishCalls'),
        section(harness, '    void getDisplayDimensions(', '    const OriginalLegacySwapRequest *pendingSwapRequest()'),
        section(harness, '    void stat(unsigned i)', '    void noteScanTaken('),
        section(harness, '    void flip(uint32_t iova', '    bool gpuWroteLayers('),
    ]))
    (repo / 'queue-methods.inc').write_text('\n'.join([
        methods,
        extract('    const OriginalLegacySwapRequest *validated[8]', '    static uint64_t nowUs()'),
        extract('    unsigned validatedCount()', '    void stat('),
        extract('    struct Taken {', '    IOTimerEventSource *fenceTimer='),
        extract('    bool presentNotDue(', '\n    }') + '\n    }',
        extract('    bool gpuWroteLayers(', '    // A provider'),
        extract('    void fenceTick(', '    void flipStagedNow('),
        extract('    void wakePollTick()', '    // Single off-gate'),
        extract('    bool kicking=false,rekick=false;', '    // Multi-layer direct scanout execution path.'),
        # All exits in this suite must be taken by the real multi-layer
        # dispatch. The public scaled-swap test exercises copy fallback.
        extract('    void kickOnce() {', '        if(gpuBypassNext)') + '        std::abort();\n    }',
        extract('    uint64_t pendingSwapTime;', '#if defined(NATIVE_LEGACY_CANCEL_SWAPS)'),
        extract('    bool are_timings_enabled()', '\n#endif'),
        '    void finishSnapshot() { auto *d=this;\n' +
        extract('            const auto rel=d->snapshotPin.end();', '            return kIOReturnSuccess;') + '    }',
        '    void stopQueue() { auto *d=this;\n' +
        extract('            d->disarmFenceWatch();', '                IOLock *nlock=standbyNotifyLock();') +
        '            }\n' + extract('            // Never invoke backend MMIO',
                                     '            return kIOReturnSuccess;') + '    }',
    ]))
    main = section(harness, 'static OriginalLegacySwapRequest makeMlReq(', '    /* 1. directToBoot')
    main = main.replace('Display d;', 'Display d{};')
    code = prelude + extract('struct NativeAdrenoSurfaceFenceInfo {', 'extern "C" bool native_adreno_both_rings_fences')
    code += '#include "sheng_dpu9_queue_family.inc"\n' + main + '#include "sheng_dpu9_queue_host.inc"\n}\n'
    cpp = repo / 'queue.cpp'
    cpp.write_text(code)
    exe = repo / 'sheng-queue-test'
    subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                    '-DNATIVE_LEGACY_MACOS=1', '-DSHENG_DPU9_QUEUE_HOST_TEST=1', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-I', TESTS, '-I', repo, cpp, '-o', exe], check=True)
    subprocess.run([exe], check=True)
