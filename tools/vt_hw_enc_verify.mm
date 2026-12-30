// SPDX-License-Identifier: BSD-2-Clause-Patent
// Standalone macOS VideoToolbox hardware encoder verification harness for QcomIris (SM8550).
//
// Exercises normal and low-latency H.264 / HEVC hardware encoding via public VideoToolbox APIs:
//   1. Requires hardware acceleration (kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder)
//      and reads back kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder AFTER
//      PrepareToEncodeFrames and again after CompleteFrames; software fallback is strictly FAIL.
//   2. Verifies >= 120/120 frames at 720p60 (NV12 default, optional --p010 for HEVC Main10 10-bit),
//      explicit VTSessionSetProperty return checking + RealTime readback, non-empty encoded payloads,
//      sync-frame start, hvcC Main10/10-bit verification, CMTIME_IS_NUMERIC + CMTimeCompare monotonic
//      PTS, and full inline decode-back via VTDecompressionSession (verifying decoded pixel format,
//      dimensions, and format-aware NV12/P010 non-constant luma on every frame).
//   3. Supports paced steady-state latency reporting (P50 / P95 / P99 ms), --unpaced burst testing,
//      and --duration-sec (per-case seconds) soak runs with wall-clock pacing, minimum-frame check,
//      per-frame @autoreleasepool, and inline decode verification (zero CMSampleBuffer buildup).
//
// Note: This tool verifies VideoToolbox hardware encoding independently; it does NOT test or
// claim resolution of third-party Computer Use TCC permission loops.
//
// Build on macOS (arm64 / arm64e):
//   clang++ -std=c++17 -O2 -Wall -Wextra -Werror -fobjc-arc \
//     -framework Foundation -framework CoreFoundation -framework CoreMedia \
//     -framework CoreVideo -framework VideoToolbox \
//     tools/vt_hw_enc_verify.mm -o vt_hw_enc_verify

#import <CoreFoundation/CoreFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

namespace {

struct CaseConfig {
    const char *name;
    CMVideoCodecType codec;
    bool lowLatency;
    OSType pixelFormat;
    int width;
    int height;
    int fps;
    int frames;
    int durationSec;
    bool paced;
};

struct DecodeContext {
    int expectedWidth = 0;
    int expectedHeight = 0;
    OSType expectedPixelFormat = 0;
    std::atomic<int> decoded{0};
    std::atomic<int> errors{0};
    std::atomic<int> nonConstantFrames{0};
    CMTime lastPts = kCMTimeInvalid;
    bool hasLastPts = false;
    bool ptsMonotonic = true;
    bool dimsOk = true;
    bool fmtOk = true;
    std::mutex mu;
};

struct EncodeContext {
    const CaseConfig *cfg = nullptr;
    DecodeContext decCtx;
    VTDecompressionSessionRef decSession = nullptr;
    std::mutex mu;
    std::vector<double> latencyMs;
    std::set<std::chrono::steady_clock::time_point *> inFlightTimers;
    int encoded = 0;
    int errors = 0;
    int emptyPayloads = 0;
    CMTime lastPts = kCMTimeInvalid;
    bool hasLastPts = false;
    bool ptsMonotonic = true;
    bool firstSyncOk = false;
    bool p010FormatOk = true;
    bool decInitTried = false;
    bool decInitOk = false;
    uint64_t totalBytes = 0;

    void finishAndRelease() {
        if (decSession) {
            const OSStatus wst = VTDecompressionSessionWaitForAsynchronousFrames(decSession);
            if (wst != noErr) decCtx.errors.fetch_add(1, std::memory_order_relaxed);
            VTDecompressionSessionInvalidate(decSession);
            CFRelease(decSession);
            decSession = nullptr;
        }
        std::lock_guard<std::mutex> lk(mu);
        for (auto *tp : inFlightTimers) delete tp;
        inFlightTimers.clear();
    }
};

bool sampleLumaVaries(CVImageBufferRef imageBuffer, OSType expectedFmt, bool &outFmtMatch) {
    const OSType actualFmt = CVPixelBufferGetPixelFormatType(imageBuffer);
    outFmtMatch = (actualFmt == expectedFmt);
    if (!outFmtMatch) return false;
    if (CVPixelBufferGetPlaneCount(imageBuffer) < 2) return false;
    if (CVPixelBufferLockBaseAddress(imageBuffer, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
        return false;
    }
    bool varies = false;
    const size_t w = CVPixelBufferGetWidthOfPlane(imageBuffer, 0);
    const size_t h = CVPixelBufferGetHeightOfPlane(imageBuffer, 0);
    const size_t stride = CVPixelBufferGetBytesPerRowOfPlane(imageBuffer, 0);
    const auto *base = static_cast<const uint8_t *>(CVPixelBufferGetBaseAddressOfPlane(imageBuffer, 0));
    const bool isP010 = (actualFmt == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange);
    const size_t sampleBytes = isP010 ? 2 : 1;
    if (base && w >= 16 && h >= 16 && stride >= w * sampleBytes) {
        const size_t stepY = std::max<size_t>(1, h / 16);
        const size_t stepX = std::max<size_t>(1, w / 16);
        if (isP010) {
            uint16_t minV = 1023, maxV = 0;
            for (size_t y = 0; y < h; y += stepY) {
                const uint8_t *row = base + y * stride;
                for (size_t x = 0; x < w; x += stepX) {
                    uint16_t word = 0;
                    memcpy(&word, row + x * 2, sizeof(word));
                    const uint16_t code10 = static_cast<uint16_t>(word >> 6);
                    if (code10 < minV) minV = code10;
                    if (code10 > maxV) maxV = code10;
                }
            }
            varies = (maxV >= minV) && ((maxV - minV) >= 16u);
        } else {
            uint8_t minV = 255, maxV = 0;
            for (size_t y = 0; y < h; y += stepY) {
                const uint8_t *row = base + y * stride;
                for (size_t x = 0; x < w; x += stepX) {
                    const uint8_t v = row[x];
                    if (v < minV) minV = v;
                    if (v > maxV) maxV = v;
                }
            }
            varies = (maxV >= minV) && ((maxV - minV) >= 4u);
        }
    }
    CVPixelBufferUnlockBaseAddress(imageBuffer, kCVPixelBufferLock_ReadOnly);
    return varies;
}

void decodeOutputCallback(void *decompressionOutputRefCon,
                          void *,
                          OSStatus status,
                          VTDecodeInfoFlags,
                          CVImageBufferRef imageBuffer,
                          CMTime presentationTimeStamp,
                          CMTime) {
    auto *ctx = static_cast<DecodeContext *>(decompressionOutputRefCon);
    if (status != noErr || !imageBuffer) {
        ctx->errors.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const size_t w = CVPixelBufferGetWidth(imageBuffer);
    const size_t h = CVPixelBufferGetHeight(imageBuffer);
    bool fmtMatch = false;
    const bool varies = sampleLumaVaries(imageBuffer, ctx->expectedPixelFormat, fmtMatch);
    if (varies) ctx->nonConstantFrames.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(ctx->mu);
    if (static_cast<int>(w) != ctx->expectedWidth || static_cast<int>(h) != ctx->expectedHeight) {
        ctx->dimsOk = false;
    }
    if (!fmtMatch) ctx->fmtOk = false;
    if (!CMTIME_IS_NUMERIC(presentationTimeStamp)) {
        ctx->ptsMonotonic = false;
    } else {
        if (ctx->hasLastPts && CMTimeCompare(presentationTimeStamp, ctx->lastPts) <= 0) {
            ctx->ptsMonotonic = false;
        }
        ctx->lastPts = presentationTimeStamp;
        ctx->hasLastPts = true;
    }
    ctx->decoded.fetch_add(1, std::memory_order_relaxed);
}

bool sampleIsSync(CMSampleBufferRef sb) {
    CFArrayRef atts = CMSampleBufferGetSampleAttachmentsArray(sb, false);
    if (!atts || CFArrayGetCount(atts) == 0) return true;
    CFTypeRef elem = CFArrayGetValueAtIndex(atts, 0);
    if (!elem || CFGetTypeID(elem) != CFDictionaryGetTypeID()) return true;
    const auto *dict = static_cast<CFDictionaryRef>(elem);
    CFTypeRef notSync = CFDictionaryGetValue(dict, kCMSampleAttachmentKey_NotSync);
    if (notSync && CFGetTypeID(notSync) == CFBooleanGetTypeID() &&
        CFBooleanGetValue(static_cast<CFBooleanRef>(notSync))) {
        return false;
    }
    return true;
}

bool verifyHvccMain10(CMFormatDescriptionRef fmtDesc) {
    CFTypeRef atomsRaw = CMFormatDescriptionGetExtension(
        fmtDesc, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms);
    if (!atomsRaw || CFGetTypeID(atomsRaw) != CFDictionaryGetTypeID()) return false;
    CFTypeRef hvccRaw = CFDictionaryGetValue(static_cast<CFDictionaryRef>(atomsRaw), CFSTR("hvcC"));
    if (!hvccRaw || CFGetTypeID(hvccRaw) != CFDataGetTypeID()) return false;
    CFDataRef hvcc = static_cast<CFDataRef>(hvccRaw);
    if (CFDataGetLength(hvcc) < 19) return false;
    const uint8_t *b = CFDataGetBytePtr(hvcc);
    if (!b) return false;
    const uint8_t version = b[0];
    const uint8_t profileIdc = b[1] & 0x1fu;
    const uint8_t chromaFmt = b[16] & 0x3u;
    const uint8_t lumaDepthMinus8 = b[17] & 0x7u;
    const uint8_t chromaDepthMinus8 = b[18] & 0x7u;
    return version == 1u && profileIdc == 2u && chromaFmt == 1u &&
           lumaDepthMinus8 == 2u && chromaDepthMinus8 == 2u;
}

void encodeOutputCallback(void *outputCallbackRefCon,
                          void *sourceFrameRefCon,
                          OSStatus status,
                          VTEncodeInfoFlags,
                          CMSampleBufferRef sampleBuffer) {
    auto *ctx = static_cast<EncodeContext *>(outputCallbackRefCon);
    auto *t0 = static_cast<std::chrono::steady_clock::time_point *>(sourceFrameRefCon);
    const auto t1 = std::chrono::steady_clock::now();
    VTDecompressionSessionRef decToUse = nullptr;
    {
        std::lock_guard<std::mutex> lk(ctx->mu);
        double dtMs = 0.0;
        if (t0) {
            dtMs = std::chrono::duration<double, std::milli>(t1 - *t0).count();
            ctx->inFlightTimers.erase(t0);
            delete t0;
        }
        if (status != noErr || !sampleBuffer || !CMSampleBufferDataIsReady(sampleBuffer)) {
            ++ctx->errors;
            return;
        }
        CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sampleBuffer);
        const size_t dataLen = bb ? CMBlockBufferGetDataLength(bb) : 0;
        if (dataLen == 0) {
            ++ctx->emptyPayloads;
            return;
        }
        ctx->totalBytes += dataLen;
        const CMTime pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer);
        if (!CMTIME_IS_NUMERIC(pts)) {
            ctx->ptsMonotonic = false;
        } else {
            if (ctx->hasLastPts && CMTimeCompare(pts, ctx->lastPts) <= 0) {
                ctx->ptsMonotonic = false;
            }
            ctx->lastPts = pts;
            ctx->hasLastPts = true;
        }
        ctx->latencyMs.push_back(dtMs);
        if (ctx->encoded == 0) {
            ctx->firstSyncOk = sampleIsSync(sampleBuffer);
            ctx->decInitTried = true;
            CMFormatDescriptionRef fmtDesc = CMSampleBufferGetFormatDescription(sampleBuffer);
            const bool isP010 = (ctx->cfg->pixelFormat == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange);
            if (!fmtDesc) {
                ctx->decInitOk = false;
                ctx->p010FormatOk = !isP010;
            } else {
                ctx->p010FormatOk = (!isP010) || verifyHvccMain10(fmtDesc);
                CFMutableDictionaryRef dstAttrs = CFDictionaryCreateMutable(
                    kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
                const int32_t dstFmtNum = static_cast<int32_t>(ctx->cfg->pixelFormat);
                CFNumberRef cfDstFmt = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &dstFmtNum);
                CFDictionarySetValue(dstAttrs, kCVPixelBufferPixelFormatTypeKey, cfDstFmt);
                CFRelease(cfDstFmt);
                VTDecompressionOutputCallbackRecord decCb = {decodeOutputCallback, &ctx->decCtx};
                OSStatus decSt = VTDecompressionSessionCreate(
                    kCFAllocatorDefault, fmtDesc, nullptr, dstAttrs, &decCb, &ctx->decSession);
                CFRelease(dstAttrs);
                ctx->decInitOk = (decSt == noErr && ctx->decSession != nullptr);
            }
        }
        ++ctx->encoded;
        decToUse = ctx->decSession;
    }
    // Decode every encoded sample inline (no CMSampleBufferRef retention across long soak runs).
    if (decToUse) {
        const OSStatus ds = VTDecompressionSessionDecodeFrame(decToUse, sampleBuffer, 0, nullptr, nullptr);
        if (ds != noErr) ctx->decCtx.errors.fetch_add(1, std::memory_order_relaxed);
    }
}

bool fillTestFrame(CVPixelBufferRef pb, int frameIndex, const CaseConfig &cfg) {
    if (!pb) return false;
    if (CVPixelBufferGetPixelFormatType(pb) != cfg.pixelFormat) return false;
    if (CVPixelBufferGetPlaneCount(pb) < 2) return false;
    if (CVPixelBufferLockBaseAddress(pb, 0) != kCVReturnSuccess) return false;

    const size_t yW = CVPixelBufferGetWidthOfPlane(pb, 0);
    const size_t yH = CVPixelBufferGetHeightOfPlane(pb, 0);
    const size_t yStride = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
    auto *yBase = static_cast<uint8_t *>(CVPixelBufferGetBaseAddressOfPlane(pb, 0));

    const size_t uvW = CVPixelBufferGetWidthOfPlane(pb, 1);
    const size_t uvH = CVPixelBufferGetHeightOfPlane(pb, 1);
    const size_t uvStride = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
    auto *uvBase = static_cast<uint8_t *>(CVPixelBufferGetBaseAddressOfPlane(pb, 1));

    const bool isP010 = (cfg.pixelFormat == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange);
    const size_t sampleBytes = isP010 ? 2 : 1;
    const size_t reqW = static_cast<size_t>(cfg.width);
    const size_t reqH = static_cast<size_t>(cfg.height);
    const size_t reqUvW = (reqW + 1u) / 2u;
    const size_t reqUvH = (reqH + 1u) / 2u;
    bool ok = (yBase != nullptr && uvBase != nullptr &&
               yW >= reqW && yH >= reqH && uvW >= reqUvW && uvH >= reqUvH &&
               yStride >= yW * sampleBytes && uvStride >= uvW * 2 * sampleBytes);

    if (ok) {
        if (isP010) {
            for (size_t y = 0; y < yH; ++y) {
                uint8_t *row = yBase + y * yStride;
                for (size_t x = 0; x < yW; ++x) {
                    const uint16_t code10 = static_cast<uint16_t>(64u + ((y + x / 8u + static_cast<size_t>(frameIndex) * 5u) % 876u));
                    const uint16_t word = static_cast<uint16_t>(code10 << 6);
                    memcpy(row + x * 2, &word, sizeof(word));
                }
            }
            const uint16_t neutralChroma = static_cast<uint16_t>(512u << 6);
            for (size_t y = 0; y < uvH; ++y) {
                uint8_t *row = uvBase + y * uvStride;
                for (size_t x = 0; x < uvW * 2; ++x) {
                    memcpy(row + x * 2, &neutralChroma, sizeof(neutralChroma));
                }
            }
        } else {
            for (size_t y = 0; y < yH; ++y) {
                uint8_t *row = yBase + y * yStride;
                const uint8_t base = static_cast<uint8_t>(16u + ((y + static_cast<size_t>(frameIndex) * 3u) % 200u));
                for (size_t x = 0; x < yW; ++x) {
                    row[x] = static_cast<uint8_t>(16u + ((base + (x / 8u)) % 219u));
                }
            }
            for (size_t y = 0; y < uvH; ++y) {
                uint8_t *row = uvBase + y * uvStride;
                memset(row, 128, uvW * 2);
            }
        }
    }
    CVPixelBufferUnlockBaseAddress(pb, 0);
    return ok;
}

double percentileSorted(const std::vector<double> &sorted, double p) {
    if (sorted.empty()) return 0.0;
    const double idx = (p / 100.0) * static_cast<double>(sorted.size() - 1);
    const size_t lo = static_cast<size_t>(std::floor(idx));
    const size_t hi = static_cast<size_t>(std::ceil(idx));
    if (lo == hi) return sorted[lo];
    const double frac = idx - static_cast<double>(lo);
    return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}

bool readBoolProperty(VTSessionRef session, CFStringRef key, bool &outVal, OSStatus &outStatus) {
    CFTypeRef raw = nullptr;
    outStatus = VTSessionCopyProperty(session, key, kCFAllocatorDefault, &raw);
    if (outStatus != noErr || !raw) {
        if (raw) CFRelease(raw);
        return false;
    }
    const bool isBool = (CFGetTypeID(raw) == CFBooleanGetTypeID());
    if (isBool) outVal = CFBooleanGetValue(static_cast<CFBooleanRef>(raw));
    CFRelease(raw);
    return isBool;
}

bool parsePositiveInt(const char *s, int minVal, int maxVal, int &out) {
    if (!s || s[0] < '0' || s[0] > '9') return false;
    errno = 0;
    char *end = nullptr;
    const long v = strtol(s, &end, 10);
    if (errno != 0 || !end || *end != '\0' || v < minVal || v > maxVal) return false;
    out = static_cast<int>(v);
    return true;
}

bool runCase(const CaseConfig &cfg) {
    const bool isP010 = (cfg.pixelFormat == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange);

    CFMutableDictionaryRef encSpec = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(encSpec, kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder, kCFBooleanTrue);
    if (cfg.lowLatency) {
        if (@available(macOS 11.3, *)) {
            CFDictionarySetValue(encSpec, kVTVideoEncoderSpecification_EnableLowLatencyRateControl, kCFBooleanTrue);
        } else {
            fprintf(stderr, "[FAIL] %s: macOS 11.3+ required for EnableLowLatencyRateControl\n", cfg.name);
            CFRelease(encSpec);
            return false;
        }
    }

    CFMutableDictionaryRef srcAttrs = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const int32_t fmtNum = static_cast<int32_t>(cfg.pixelFormat);
    CFNumberRef cfFmt = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &fmtNum);
    CFDictionarySetValue(srcAttrs, kCVPixelBufferPixelFormatTypeKey, cfFmt);
    CFDictionaryRef emptyDict = CFDictionaryCreate(
        kCFAllocatorDefault, nullptr, nullptr, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(srcAttrs, kCVPixelBufferIOSurfacePropertiesKey, emptyDict);
    CFRelease(cfFmt);

    EncodeContext encCtx;
    encCtx.cfg = &cfg;
    encCtx.decCtx.expectedWidth = cfg.width;
    encCtx.decCtx.expectedHeight = cfg.height;
    encCtx.decCtx.expectedPixelFormat = cfg.pixelFormat;

    VTCompressionSessionRef session = nullptr;
    OSStatus st = VTCompressionSessionCreate(
        kCFAllocatorDefault, cfg.width, cfg.height, cfg.codec,
        encSpec, srcAttrs, kCFAllocatorDefault,
        encodeOutputCallback, &encCtx, &session);
    CFRelease(encSpec);
    CFRelease(srcAttrs);

    auto cleanupSession = [&](bool drain) {
        if (session) {
            if (drain) (void)VTCompressionSessionCompleteFrames(session, kCMTimeInvalid);
            VTCompressionSessionInvalidate(session);
            CFRelease(session);
            session = nullptr;
        }
        encCtx.finishAndRelease();
        if (emptyDict) { CFRelease(emptyDict); emptyDict = nullptr; }
    };

    if (st != noErr || !session) {
        fprintf(stderr, "[FAIL] %s: VTCompressionSessionCreate failed (OSStatus=%d)\n", cfg.name, (int)st);
        cleanupSession(false);
        return false;
    }

    auto setChecked = [&](CFStringRef key, CFTypeRef val, const char *label) -> bool {
        const OSStatus s = VTSessionSetProperty(session, key, val);
        if (s != noErr) {
            fprintf(stderr, "[FAIL] %s: VTSessionSetProperty(%s) failed (OSStatus=%d)\n", cfg.name, label, (int)s);
            return false;
        }
        return true;
    };

    bool propsOk = setChecked(kVTCompressionPropertyKey_RealTime,
                              cfg.lowLatency ? kCFBooleanTrue : kCFBooleanFalse, "RealTime") &&
                   setChecked(kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse, "AllowFrameReordering");
    if (propsOk) {
        const int32_t bitrate = 4000000;
        CFNumberRef cfBitrate = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &bitrate);
        propsOk = setChecked(kVTCompressionPropertyKey_AverageBitRate, cfBitrate, "AverageBitRate");
        CFRelease(cfBitrate);
    }
    if (propsOk) {
        const int32_t fpsNum = cfg.fps;
        CFNumberRef cfFps = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &fpsNum);
        propsOk = setChecked(kVTCompressionPropertyKey_ExpectedFrameRate, cfFps, "ExpectedFrameRate");
        CFRelease(cfFps);
    }
    if (propsOk && isP010 && cfg.codec == kCMVideoCodecType_HEVC) {
        propsOk = setChecked(kVTCompressionPropertyKey_ProfileLevel, kVTProfileLevel_HEVC_Main10_AutoLevel, "ProfileLevel(Main10)");
    }
    if (!propsOk) {
        cleanupSession(false);
        return false;
    }

    st = VTCompressionSessionPrepareToEncodeFrames(session);
    if (st != noErr) {
        fprintf(stderr, "[FAIL] %s: PrepareToEncodeFrames failed (OSStatus=%d)\n", cfg.name, (int)st);
        cleanupSession(false);
        return false;
    }

    // Verify UsingHardwareAcceleratedVideoEncoder AFTER PrepareToEncodeFrames (software fallback strictly FAIL).
    bool isHw = false;
    OSStatus hwSt = noErr;
    if (!readBoolProperty(session, kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder, isHw, hwSt) || !isHw) {
        fprintf(stderr, "[FAIL] %s: UsingHardwareAcceleratedVideoEncoder is FALSE after Prepare (st=%d) — software fallback rejected\n",
                cfg.name, (int)hwSt);
        cleanupSession(false);
        return false;
    }
    {
        bool rtActual = !cfg.lowLatency;
        OSStatus rtSt = noErr;
        if (!readBoolProperty(session, kVTCompressionPropertyKey_RealTime, rtActual, rtSt) || rtActual != cfg.lowLatency) {
            fprintf(stderr, "[FAIL] %s: RealTime property readback mismatch (got=%d expected=%d st=%d)\n",
                    cfg.name, rtActual ? 1 : 0, cfg.lowLatency ? 1 : 0, (int)rtSt);
            cleanupSession(false);
            return false;
        }
    }

    CVPixelBufferPoolRef pool = VTCompressionSessionGetPixelBufferPool(session);
    CFMutableDictionaryRef fallbackAttrs = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(fallbackAttrs, kCVPixelBufferIOSurfacePropertiesKey, emptyDict);

    const auto startWall = std::chrono::steady_clock::now();
    const auto frameInterval = std::chrono::microseconds(1000000 / cfg.fps);
    int64_t submitted = 0;
    const int64_t maxFrames = (cfg.durationSec > 0)
        ? (static_cast<int64_t>(cfg.durationSec) * static_cast<int64_t>(cfg.fps))
        : static_cast<int64_t>(cfg.frames);

    for (int64_t i = 0; i < maxFrames; ++i) {
        @autoreleasepool {
            if (cfg.durationSec > 0) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now() - startWall).count();
                if (elapsed >= cfg.durationSec) break;
            }
            if (cfg.paced && i > 0) {
                const auto nextDue = startWall + frameInterval * i;
                if (std::chrono::steady_clock::now() < nextDue) {
                    std::this_thread::sleep_until(nextDue);
                }
            }
            CVPixelBufferRef pb = nullptr;
            if (pool) {
                st = CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &pb);
            } else {
                st = CVPixelBufferCreate(kCFAllocatorDefault, cfg.width, cfg.height, cfg.pixelFormat, fallbackAttrs, &pb);
            }
            if (st != noErr || !pb) {
                fprintf(stderr, "[FAIL] %s: CVPixelBuffer allocation failed at frame %lld (OSStatus=%d)\n",
                        cfg.name, static_cast<long long>(i), (int)st);
                CFRelease(fallbackAttrs);
                cleanupSession(true);
                return false;
            }
            if (!fillTestFrame(pb, static_cast<int>(i), cfg)) {
                fprintf(stderr, "[FAIL] %s: CVPixelBuffer format/plane/stride mismatch at frame %lld (got fmt=0x%08x)\n",
                        cfg.name, static_cast<long long>(i), static_cast<unsigned>(CVPixelBufferGetPixelFormatType(pb)));
                CVPixelBufferRelease(pb);
                CFRelease(fallbackAttrs);
                cleanupSession(true);
                return false;
            }
            const CMTime pts = CMTimeMake(i * 1001, cfg.fps * 1001);
            const CMTime dur = CMTimeMake(1001, cfg.fps * 1001);
            auto *t0 = new std::chrono::steady_clock::time_point(std::chrono::steady_clock::now());
            {
                std::lock_guard<std::mutex> lk(encCtx.mu);
                encCtx.inFlightTimers.insert(t0);
            }
            st = VTCompressionSessionEncodeFrame(session, pb, pts, dur, nullptr, t0, nullptr);
            CVPixelBufferRelease(pb);
            if (st != noErr) {
                bool erased = false;
                {
                    std::lock_guard<std::mutex> lk(encCtx.mu);
                    erased = (encCtx.inFlightTimers.erase(t0) > 0);
                }
                if (erased) delete t0;
                fprintf(stderr, "[FAIL] %s: EncodeFrame(%lld) failed (OSStatus=%d)\n",
                        cfg.name, static_cast<long long>(i), (int)st);
                CFRelease(fallbackAttrs);
                cleanupSession(true);
                return false;
            }
            ++submitted;
        }
    }
    CFRelease(fallbackAttrs);

    st = VTCompressionSessionCompleteFrames(session, kCMTimeInvalid);
    bool isHwAfter = false;
    OSStatus hwAfterSt = noErr;
    const bool hwStillOk = (st == noErr) &&
        readBoolProperty(session, kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder, isHwAfter, hwAfterSt) &&
        isHwAfter;
    VTCompressionSessionInvalidate(session);
    CFRelease(session);
    session = nullptr;
    if (emptyDict) { CFRelease(emptyDict); emptyDict = nullptr; }

    encCtx.finishAndRelease();

    if (st != noErr || !hwStillOk) {
        fprintf(stderr, "[FAIL] %s: CompleteFrames or post-encode HW verify failed (st=%d, hw=%d, hwAfterSt=%d)\n",
                cfg.name, (int)st, isHwAfter ? 1 : 0, (int)hwAfterSt);
        return false;
    }

    const int decodedCount = encCtx.decCtx.decoded.load(std::memory_order_acquire);
    const int decodeErrors = encCtx.decCtx.errors.load(std::memory_order_acquire);
    const int nonConstDecoded = encCtx.decCtx.nonConstantFrames.load(std::memory_order_acquire);
    bool decodePtsOk = false, decodeDimsOk = false, decodeFmtOk = false;
    {
        std::lock_guard<std::mutex> lk(encCtx.decCtx.mu);
        decodePtsOk = encCtx.decCtx.ptsMonotonic;
        decodeDimsOk = encCtx.decCtx.dimsOk;
        decodeFmtOk = encCtx.decCtx.fmtOk;
    }

    std::sort(encCtx.latencyMs.begin(), encCtx.latencyMs.end());
    const double p50 = percentileSorted(encCtx.latencyMs, 50.0);
    const double p95 = percentileSorted(encCtx.latencyMs, 95.0);
    const double p99 = percentileSorted(encCtx.latencyMs, 99.0);

    const int64_t minRequiredFrames = (cfg.durationSec > 0)
        ? std::max<int64_t>(1, (static_cast<int64_t>(cfg.durationSec) * cfg.fps) / 2)
        : static_cast<int64_t>(cfg.frames);
    const bool encOk = (submitted >= minRequiredFrames) && (encCtx.encoded == submitted) &&
                       (encCtx.errors == 0) && (encCtx.emptyPayloads == 0) &&
                       encCtx.ptsMonotonic;
    const bool decOk = encCtx.decInitTried && encCtx.decInitOk && encCtx.firstSyncOk && encCtx.p010FormatOk &&
                       (decodedCount == submitted) && (decodeErrors == 0) &&
                       decodePtsOk && decodeDimsOk && decodeFmtOk && (nonConstDecoded == submitted);
    const bool pass = encOk && decOk;

    printf("[%s] %s: hw=%d frames=%d/%lld decoded=%d/%lld bytes=%llu sync0=%d p010_ok=%d "
           "pts_mono=%d dec_pts_mono=%d dims_ok=%d fmt_ok=%d luma_ok=%d/%lld enc_err=%d dec_err=%d "
           "lat_ms(p50=%.2f p95=%.2f p99=%.2f)\n",
           pass ? "PASS" : "FAIL", cfg.name,
           (isHw && isHwAfter) ? 1 : 0,
           encCtx.encoded, static_cast<long long>(submitted),
           decodedCount, static_cast<long long>(submitted),
           static_cast<unsigned long long>(encCtx.totalBytes),
           encCtx.firstSyncOk ? 1 : 0, encCtx.p010FormatOk ? 1 : 0,
           encCtx.ptsMonotonic ? 1 : 0, decodePtsOk ? 1 : 0,
           decodeDimsOk ? 1 : 0, decodeFmtOk ? 1 : 0,
           nonConstDecoded, static_cast<long long>(submitted),
           encCtx.errors, decodeErrors, p50, p95, p99);
    return pass;
}

}  // namespace

int main(int argc, char **argv) {
    @autoreleasepool {
        int frames = 120;
        int durationSec = 0;
        bool sawFrames = false;
        bool sawDuration = false;
        bool testP010 = false;
        bool paced = true;
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--frames") == 0) {
                if (i + 1 >= argc || !parsePositiveInt(argv[++i], 1, 1000000, frames)) {
                    fprintf(stderr, "Invalid --frames value (expected integer in 1..1000000)\n");
                    return 2;
                }
                sawFrames = true;
            } else if (strcmp(argv[i], "--duration-sec") == 0) {
                // Per-case soak duration in seconds (4 cases default; 6 cases with --p010).
                if (i + 1 >= argc || !parsePositiveInt(argv[++i], 1, 86400, durationSec)) {
                    fprintf(stderr, "Invalid --duration-sec value (expected per-case seconds in 1..86400)\n");
                    return 2;
                }
                sawDuration = true;
            } else if (strcmp(argv[i], "--p010") == 0) {
                testP010 = true;
            } else if (strcmp(argv[i], "--unpaced") == 0) {
                paced = false;
            } else {
                fprintf(stderr, "Unknown argument: %s\n", argv[i]);
                return 2;
            }
        }
        if (sawFrames && sawDuration) {
            fprintf(stderr, "Cannot combine --frames and --duration-sec (specify one)\n");
            return 2;
        }

        std::vector<CaseConfig> cases = {
            {"h264_normal_720p60_nv12", kCMVideoCodecType_H264, false, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, 1280, 720, 60, frames, durationSec, paced},
            {"h264_lowlat_720p60_nv12", kCMVideoCodecType_H264, true,  kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, 1280, 720, 60, frames, durationSec, paced},
            {"hevc_normal_720p60_nv12", kCMVideoCodecType_HEVC, false, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, 1280, 720, 60, frames, durationSec, paced},
            {"hevc_lowlat_720p60_nv12", kCMVideoCodecType_HEVC, true,  kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, 1280, 720, 60, frames, durationSec, paced},
        };
        if (testP010) {
            cases.push_back({"hevc_normal_720p60_p010", kCMVideoCodecType_HEVC, false, kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange, 1280, 720, 60, frames, durationSec, paced});
            cases.push_back({"hevc_lowlat_720p60_p010", kCMVideoCodecType_HEVC, true,  kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange, 1280, 720, 60, frames, durationSec, paced});
        }

        int passed = 0;
        for (const auto &c : cases) {
            @autoreleasepool {
                if (runCase(c)) ++passed;
            }
        }
        printf("SUMMARY: %d/%zu cases passed (hardware-required, zero software fallback)\n",
               passed, cases.size());
        return (passed == static_cast<int>(cases.size())) ? 0 : 1;
    }
}
