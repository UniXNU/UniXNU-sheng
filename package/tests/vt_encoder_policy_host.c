// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host and freestanding C11/C++17 unit tests for drivers/QcomIris/kernel/VtEncoderPolicy.h:
//   - vt-encode runtime mode gating (off / H.264+HEVC / H.264-only)
//   - SM8550 VPU3 (vpu30_4v) dimension, even-alignment, and MBPF validation
//   - 128x32 NV12 plane stride/scanline/4K buffer layout calculator
//   - 8-bit 420v/420f and 10-bit x420/xf20 (P010 -> top-8-bit NV12) plane packing,
//     right/bottom macroblock edge clamping, and 4K tail zeroing
//   - pure-integer bplist00 parser (booleans, 8..128-bit signed integers, IEEE-754
//     float32/float64 via pure integer bit-shifts, NaN/Inf/corrupt fuzzing, dictionaries)
//   - VideoToolbox rate-control / GOP -> SM8550 HFI property mapping
//   - bounded vt_enc_format_diag formatting and small-buffer truncation bounds

#include "VtEncoderPolicy.h"

#if !defined(VTE_FREESTANDING_TEST)
#include <stdio.h>
#include <stdlib.h>
#define VTE_FAIL(line, expr)                                                       \
    do {                                                                           \
        fprintf(stderr, "vt_encoder_policy_host FAIL line %d: %s\n", line, expr);  \
        abort();                                                                   \
    } while (0)
#else
#define VTE_FAIL(line, expr)      \
    do {                          \
        (void)(line);             \
        (void)(expr);             \
        __builtin_trap();         \
    } while (0)
#endif

#define CHECK(expr)                                \
    do {                                           \
        if (!(expr)) VTE_FAIL(__LINE__, #expr);    \
    } while (0)

static bool str_contains(const char *hay, const char *needle)
{
    if (!hay || !needle) return false;
    if (!*needle) return true;
    for (const char *h = hay; *h; ++h) {
        const char *a = h;
        const char *b = needle;
        while (*a && *b && *a == *b) { ++a; ++b; }
        if (!*b) return true;
    }
    return false;
}

static uint32_t c_strlen(const char *s)
{
    uint32_t n = 0;
    while (s[n]) ++n;
    return n;
}

static bool c_streq(const char *a, const char *b)
{
    while (*a && *b) {
        if (*a != *b) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

/* Minimal single-object bplist00 builder for test vectors */
static uint32_t make_single_bplist(const uint8_t *obj, uint32_t obj_len, uint8_t *out, uint32_t cap)
{
    if (8u + obj_len + 1u + 32u > cap) return 0u;
    __builtin_memcpy(out, "bplist00", 8);
    __builtin_memcpy(out + 8, obj, obj_len);
    const uint32_t table_off = 8u + obj_len;
    out[table_off] = 8u; /* object 0 at byte offset 8 */
    uint8_t *tr = out + table_off + 1u;
    __builtin_memset(tr, 0, 32);
    tr[6] = 1u; /* offset_int_size = 1 */
    tr[7] = 1u; /* object_ref_size = 1 */
    tr[15] = 1u; /* num_objects = 1 */
    tr[23] = 0u; /* top_object = 0 */
    tr[31] = (uint8_t)table_off;
    return table_off + 1u + 32u;
}

typedef struct {
    const char *key;
    const uint8_t *val_obj;
    uint32_t val_len;
} DictPair;

static uint32_t make_dict_bplist(const DictPair *pairs, uint32_t count, uint8_t *out, uint32_t cap)
{
    uint32_t at = 8u;
    uint16_t offsets[64];
    const uint32_t total_objs = 1u + 2u * count;
    if (total_objs > 64u || cap < 64u) return 0u;
    __builtin_memcpy(out, "bplist00", 8);

    offsets[0] = (uint16_t)at;
    out[at++] = (uint8_t)(0xd0u | (count & 0x0fu));
    for (uint32_t i = 0; i < count; ++i) out[at++] = (uint8_t)(1u + i);
    for (uint32_t i = 0; i < count; ++i) out[at++] = (uint8_t)(1u + count + i);

    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t klen = c_strlen(pairs[i].key);
        offsets[1u + i] = (uint16_t)at;
        if (klen < 15u) {
            out[at++] = (uint8_t)(0x50u | klen);
        } else {
            out[at++] = 0x5fu;
            out[at++] = 0x10u;
            out[at++] = (uint8_t)klen;
        }
        __builtin_memcpy(out + at, pairs[i].key, klen);
        at += klen;
    }

    for (uint32_t i = 0; i < count; ++i) {
        offsets[1u + count + i] = (uint16_t)at;
        __builtin_memcpy(out + at, pairs[i].val_obj, pairs[i].val_len);
        at += pairs[i].val_len;
    }

    const uint32_t table_off = at;
    for (uint32_t i = 0; i < total_objs; ++i) {
        out[at++] = (uint8_t)(offsets[i] >> 8);
        out[at++] = (uint8_t)(offsets[i] & 0xffu);
    }
    if (at + 32u > cap) return 0u;
    uint8_t *tr = out + at;
    __builtin_memset(tr, 0, 32);
    tr[6] = 2u;
    tr[7] = 1u;
    tr[15] = (uint8_t)total_objs;
    tr[23] = 0u;
    tr[30] = (uint8_t)(table_off >> 8);
    tr[31] = (uint8_t)(table_off & 0xffu);
    return at + 32u;
}

static void test_modes_and_dimensions(void)
{
    CHECK(vt_enc_mode_valid(VT_ENC_MODE_OFF));
    CHECK(vt_enc_mode_valid(VT_ENC_MODE_ALL));
    CHECK(vt_enc_mode_valid(VT_ENC_MODE_H264_ONLY));
    CHECK(!vt_enc_mode_valid(-1));
    CHECK(!vt_enc_mode_valid(3));

    CHECK(!vt_enc_codec_offered(VT_ENC_MODE_OFF, true, VT_FOURCC_AVC1));
    CHECK(!vt_enc_codec_offered(VT_ENC_MODE_OFF, true, VT_FOURCC_HVC1));
    CHECK(vt_enc_codec_offered(VT_ENC_MODE_ALL, true, VT_FOURCC_AVC1));
    CHECK(vt_enc_codec_offered(VT_ENC_MODE_ALL, true, VT_FOURCC_HVC1));
    CHECK(vt_enc_codec_offered(VT_ENC_MODE_ALL, true, VT_FOURCC_HEV1));
    CHECK(!vt_enc_codec_offered(VT_ENC_MODE_ALL, false, VT_FOURCC_HVC1));
    CHECK(!vt_enc_codec_offered(VT_ENC_MODE_ALL, true, 0x76703039u)); /* 'vp09' */
    CHECK(vt_enc_codec_offered(VT_ENC_MODE_H264_ONLY, true, VT_FOURCC_AVC1));
    CHECK(!vt_enc_codec_offered(VT_ENC_MODE_H264_ONLY, true, VT_FOURCC_HVC1));
    CHECK(vt_enc_offered_count(VT_ENC_MODE_OFF, true) == 0u);
    CHECK(vt_enc_offered_count(VT_ENC_MODE_ALL, true) == 2u);
    CHECK(vt_enc_offered_count(VT_ENC_MODE_ALL, false) == 1u);
    CHECK(vt_enc_offered_count(VT_ENC_MODE_H264_ONLY, true) == 1u);

    CHECK(!vt_enc_dimensions_valid(0, 0));
    CHECK(!vt_enc_dimensions_valid(94, 96));
    CHECK(!vt_enc_dimensions_valid(96, 94));
    CHECK(vt_enc_dimensions_valid(96, 96));
    /* Hardware sheng vpu30_4v audit: H.264 requires >= 128x128 (64 MBs), HEVC >= 96x96 (36 MBs), max 138,240 MBPF */
    CHECK(!vt_enc_codec_dimensions_valid(VT_FOURCC_AVC1, 96, 96));
    CHECK(!vt_enc_codec_dimensions_valid(VT_FOURCC_AVC1, 126, 128));
    CHECK(vt_enc_codec_dimensions_valid(VT_FOURCC_AVC1, 128, 128));
    CHECK(vt_enc_codec_dimensions_valid(VT_FOURCC_HVC1, 96, 96));
    CHECK(!vt_enc_dimensions_valid(1919, 1080));
    CHECK(!vt_enc_dimensions_valid(1920, 1079));
    CHECK(vt_enc_dimensions_valid(1920, 1080));
    CHECK(vt_enc_dimensions_valid(1080, 1920));
    CHECK(vt_enc_dimensions_valid(3048, 2032)); /* Xiaomi Pad 6S Pro native landscape panel */
    CHECK(vt_enc_dimensions_valid(2032, 3048)); /* Xiaomi Pad 6S Pro native portrait panel */
    CHECK(vt_enc_dimensions_valid(3840, 2160));
    CHECK(vt_enc_dimensions_valid(2160, 3840)); /* Portrait 4K UHD */
    CHECK(vt_enc_dimensions_valid(8192, 4320)); /* Landscape 8K ceiling: 512 * 270 = 138,240 MBPF */
    CHECK(vt_enc_dimensions_valid(4320, 8192)); /* Portrait 8K ceiling: 270 * 512 = 138,240 MBPF */
    CHECK(!vt_enc_dimensions_valid(8192, 4352)); /* 139,264 MBPF > sheng vpu30_4v 138,240 cap */
    CHECK(!vt_enc_dimensions_valid(8194, 4320));
    CHECK(!vt_enc_dimensions_valid(4320, 8194));
}

static void test_nv12_layout_and_packing(void)
{
    VtEncNv12Layout lay;
    /* 1920x1080: stride=1920 (15*128), y_scanlines=1088 (34*32), uv_scanlines=544 */
    CHECK(vt_enc_compute_nv12_layout(1920, 1080, 0, &lay));
    CHECK(lay.stride == 1920u);
    CHECK(lay.y_scanlines == 1088u);
    CHECK(lay.uv_scanlines == 544u);
    CHECK(lay.uv_offset == 1920u * 1088u);
    CHECK(lay.buffer_bytes == ((1920u * 1088u + 1920u * 544u + 4095u) & ~4095u));

    /* 1080x1920 portrait: stride rounds up from 1080 to 1152 (9*128), y_scanlines=1920 (60*32) */
    CHECK(vt_enc_compute_nv12_layout(1080, 1920, 0, &lay));
    CHECK(lay.stride == 1152u);
    CHECK(lay.y_scanlines == 1920u);
    CHECK(lay.uv_scanlines == 960u);
    CHECK(lay.uv_offset == 1152u * 1920u);

    /* Requested stride override when >= aligned width and 128-multiple */
    CHECK(vt_enc_compute_nv12_layout(1080, 1920, 1280, &lay) && lay.stride == 1280u);

    /* Small 98x98 odd-macroblock test for right (98 -> 128) and bottom (98 -> 128) edge clamping */
    CHECK(vt_enc_compute_nv12_layout(98, 98, 0, &lay));
    CHECK(lay.stride == 128u);
    CHECK(lay.y_scanlines == 128u);
    CHECK(lay.uv_scanlines == 64u);
    CHECK(lay.uv_offset == 16384u);
    CHECK(lay.buffer_bytes == 24576u);

    /* Test 1: 8-bit 420v source with tight 100-byte row stride into 128x128 NV12 DMA buffer */
    static uint8_t src8[32768];
    static uint8_t dst[28672];
    __builtin_memset(src8, 0x11, sizeof src8);
    __builtin_memset(dst, 0xee, sizeof dst);

    const uint32_t y_bpr = 100u;
    const uint32_t uv_off_src = 100u * 98u;
    const uint32_t uv_bpr = 104u;
    for (uint32_t y = 0; y < 98u; ++y) {
        for (uint32_t x = 0; x < 98u; ++x)
            src8[y * y_bpr + x] = (uint8_t)(0x20u + ((y * 3u + x) & 0x7fu));
    }
    for (uint32_t y = 0; y < 49u; ++y) {
        for (uint32_t x = 0; x < 49u; ++x) {
            src8[uv_off_src + y * uv_bpr + 2u * x] = (uint8_t)(0x80u + (x & 0x3fu));     /* Cb */
            src8[uv_off_src + y * uv_bpr + 2u * x + 1u] = (uint8_t)(0xc0u + (y & 0x1fu)); /* Cr */
        }
    }

    CHECK(vt_enc_pack_nv12_planes(
        dst, lay.buffer_bytes, &lay,
        src8, sizeof src8, VT_FOURCC_420V,
        0u, y_bpr, 98u, 98u,
        uv_off_src, uv_bpr, 49u, 49u));

    const uint8_t last_y_row0 = src8[97u];
    CHECK(dst[0] == src8[0]);
    CHECK(dst[97] == last_y_row0);
    for (uint32_t x = 98u; x < 128u; ++x) CHECK(dst[x] == last_y_row0);
    for (uint32_t y = 98u; y < 128u; ++y)
        CHECK(__builtin_memcmp(dst + y * 128u, dst + 97u * 128u, 128u) == 0);

    const uint8_t *dst_uv = dst + lay.uv_offset;
    const uint8_t cb_last = src8[uv_off_src + 2u * 48u];
    const uint8_t cr_last = src8[uv_off_src + 2u * 48u + 1u];
    CHECK(dst_uv[2u * 48u] == cb_last && dst_uv[2u * 48u + 1u] == cr_last);
    for (uint32_t x = 98u; x < 128u; x += 2u) {
        CHECK(dst_uv[x] == cb_last);
        CHECK(dst_uv[x + 1u] == cr_last);
    }
    for (uint32_t y = 49u; y < 64u; ++y)
        CHECK(__builtin_memcmp(dst_uv + y * 128u, dst_uv + 48u * 128u, 128u) == 0);

    /* Test 2: 10-bit x420 (P010 little-endian 16-bit words, top 10 bits hold sample) -> 8-bit NV12 + 4K tail zeroing */
    VtEncNv12Layout lay10;
    /* 100x130: stride = 128, y_scanlines = 160 (20480), uv_scanlines = 80 (10240) -> used = 30720, buffer_bytes = 32768 */
    CHECK(vt_enc_compute_nv12_layout(100, 130, 0, &lay10));
    CHECK(lay10.uv_offset + lay10.stride * lay10.uv_scanlines == 30720u);
    CHECK(lay10.buffer_bytes == 32768u);

    static uint16_t src10[65536];
    static uint8_t dst10[32768];
    __builtin_memset(dst10, 0xa5, sizeof dst10);
    for (uint32_t y = 0; y < 130u; ++y)
        for (uint32_t x = 0; x < 100u; ++x)
            src10[y * 108u + x] = (uint16_t)(((0x40u + ((x + y) & 0x7fu)) << 8) | 0xc0u);
    const uint32_t uv10_word_off = 130u * 108u;
    for (uint32_t y = 0; y < 65u; ++y) {
        for (uint32_t x = 0; x < 50u; ++x) {
            src10[uv10_word_off + y * 108u + 2u * x] = (uint16_t)((0x55u << 8) | 0x40u);
            src10[uv10_word_off + y * 108u + 2u * x + 1u] = (uint16_t)((0xaau << 8) | 0x80u);
        }
    }

    CHECK(vt_enc_pack_nv12_planes(
        dst10, sizeof dst10, &lay10,
        (const uint8_t *)src10, sizeof src10, VT_FOURCC_X420,
        0u, 108u * 2u, 100u, 130u,
        uv10_word_off * 2u, 108u * 2u, 50u, 65u));

    CHECK(dst10[0] == 0x40u);
    CHECK(dst10[99] == (uint8_t)(0x40u + (99u & 0x7fu)));
    CHECK(dst10[127] == dst10[99]);
    CHECK(dst10[lay10.uv_offset] == 0x55u && dst10[lay10.uv_offset + 1u] == 0xaau);
    CHECK(dst10[lay10.uv_offset + 126u] == 0x55u && dst10[lay10.uv_offset + 127u] == 0xaau);
    for (uint32_t i = 30720u; i < 32768u; ++i) CHECK(dst10[i] == 0u);

    /* Reject invalid formats and out-of-bounds planes */
    CHECK(!vt_enc_surface_format_supported(0x42475241u));
    CHECK(!vt_enc_pack_nv12_planes(
        dst, lay.buffer_bytes, &lay, src8, sizeof src8, 0x42475241u,
        0u, y_bpr, 98u, 98u, uv_off_src, uv_bpr, 49u, 49u));
    CHECK(!vt_enc_pack_nv12_planes(
        dst, lay.buffer_bytes, &lay, src8, uv_off_src + 16u, VT_FOURCC_420V,
        0u, y_bpr, 98u, 98u, uv_off_src, uv_bpr, 49u, 49u));
    CHECK(!vt_enc_pack_nv12_planes(
        dst, lay.buffer_bytes - 1u, &lay, src8, sizeof src8, VT_FOURCC_420V,
        0u, y_bpr, 98u, 98u, uv_off_src, uv_bpr, 49u, 49u));
}

static void test_bplist_and_rate_control(void)
{
    uint8_t buf[512];
    uint32_t n;
    bool bv = false;
    int64_t iv = 0, mv = 0;

    const uint8_t obj_true[1] = {0x09u};
    const uint8_t obj_false[1] = {0x08u};
    n = make_single_bplist(obj_true, 1, buf, sizeof buf);
    CHECK(vt_bplist_read_bool(buf, n, &bv) && bv);
    n = make_single_bplist(obj_false, 1, buf, sizeof buf);
    CHECK(vt_bplist_read_bool(buf, n, &bv) && !bv);

    const uint8_t obj_i32[5] = {0x12u, 0x00u, 0x81u, 0xb3u, 0x20u}; /* 8,500,000 */
    n = make_single_bplist(obj_i32, sizeof obj_i32, buf, sizeof buf);
    CHECK(vt_bplist_read_int64(buf, n, &iv) && iv == 8500000);

    const uint8_t obj_i128_neg[17] = {
        0x14u,
        0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu,
        0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xcdu, 0x94u};
    n = make_single_bplist(obj_i128_neg, sizeof obj_i128_neg, buf, sizeof buf);
    CHECK(vt_bplist_read_int64(buf, n, &iv) && iv == -12908);

    const uint8_t obj_f64_5994[9] = {0x23u, 0x40u, 0x4du, 0xf8u, 0x51u, 0xebu, 0x85u, 0x1eu, 0xb8u};
    n = make_single_bplist(obj_f64_5994, sizeof obj_f64_5994, buf, sizeof buf);
    CHECK(vt_bplist_read_milli(buf, n, &mv) && mv == 59940);
    CHECK(vt_bplist_read_int64(buf, n, &iv) && iv == 60);

    const uint8_t obj_f32_2p5[5] = {0x22u, 0x40u, 0x20u, 0x00u, 0x00u};
    n = make_single_bplist(obj_f32_2p5, sizeof obj_f32_2p5, buf, sizeof buf);
    CHECK(vt_bplist_read_milli(buf, n, &mv) && mv == 2500);

    const uint8_t obj_nan[9] = {0x23u, 0x7fu, 0xf8u, 0, 0, 0, 0, 0, 0};
    const uint8_t obj_inf[9] = {0x23u, 0x7fu, 0xf0u, 0, 0, 0, 0, 0, 0};
    n = make_single_bplist(obj_nan, sizeof obj_nan, buf, sizeof buf);
    CHECK(!vt_bplist_read_milli(buf, n, &mv) && !vt_bplist_read_int64(buf, n, &iv));
    n = make_single_bplist(obj_inf, sizeof obj_inf, buf, sizeof buf);
    CHECK(!vt_bplist_read_milli(buf, n, &mv));

    CHECK(!vt_bplist_read_int64(buf, 39u, &iv));
    buf[0] = 'X';
    CHECK(!vt_bplist_read_int64(buf, n, &iv));

    const DictPair frame_opts[2] = {
        {"KeepAlive", obj_false, sizeof obj_false},
        {"ForceKeyFrame", obj_true, sizeof obj_true},
    };
    n = make_dict_bplist(frame_opts, 2, buf, sizeof buf);
    CHECK(n > 0u);
    CHECK(vt_bplist_dict_find_bool(buf, n, "ForceKeyFrame", &bv) && bv);
    CHECK(vt_bplist_dict_find_bool(buf, n, "KeepAlive", &bv) && !bv);
    CHECK(!vt_bplist_dict_find_bool(buf, n, "MissingKey", &bv));

    VtEncConfig cfg;
    vt_enc_config_init(&cfg);
    CHECK(cfg.fps == 30u && cfg.prepend_headers);
    CHECK(vt_enc_effective_bitrate(&cfg, 1920, 1080, false) == 7776000u);
    CHECK(vt_enc_effective_bitrate(&cfg, 1920, 1080, true) == 5832000u);
    CHECK(vt_enc_effective_gop(&cfg) == 59u);

    const uint8_t obj_gop_1[2] = {0x10u, 0x01u};
    const DictPair enc_props[5] = {
        {"AverageBitRate", obj_i32, sizeof obj_i32},
        {"ExpectedFrameRate", obj_f64_5994, sizeof obj_f64_5994},
        {"MaxKeyFrameIntervalDuration", obj_f32_2p5, sizeof obj_f32_2p5},
        {"RealTime", obj_true, sizeof obj_true},
        {"AllowFrameReordering", obj_false, sizeof obj_false},
    };
    uint32_t dirty = 0u;
    n = make_dict_bplist(enc_props, 5, buf, sizeof buf);
    CHECK(vt_enc_apply_dict_bplist(&cfg, buf, n, &dirty) == 5u);
    CHECK((dirty & (VT_ENC_DIRTY_BITRATE | VT_ENC_DIRTY_FPS | VT_ENC_DIRTY_GOP | VT_ENC_DIRTY_REALTIME)) ==
          (VT_ENC_DIRTY_BITRATE | VT_ENC_DIRTY_FPS | VT_ENC_DIRTY_GOP | VT_ENC_DIRTY_REALTIME));
    CHECK(cfg.fps == 60u && cfg.real_time && !cfg.allow_reordering);
    CHECK(vt_enc_effective_bitrate(&cfg, 1920, 1080, true) == 8500000u);
    CHECK(vt_enc_effective_gop(&cfg) == 149u);

    n = make_single_bplist(obj_gop_1, sizeof obj_gop_1, buf, sizeof buf);
    CHECK(vt_enc_apply_property(&cfg, "MaxKeyFrameInterval", buf, n, &dirty) == 0);
    CHECK(vt_enc_effective_gop(&cfg) == 0u);

    const uint8_t obj_cbr_4m[5] = {0x12u, 0x00u, 0x3du, 0x09u, 0x00u};
    const uint8_t obj_zero[2] = {0x10u, 0x00u};
    n = make_single_bplist(obj_cbr_4m, sizeof obj_cbr_4m, buf, sizeof buf);
    CHECK(vt_enc_apply_property(&cfg, "ConstantBitRate", buf, n, &dirty) == 0);
    CHECK(cfg.cbr_mode && vt_enc_effective_bitrate(&cfg, 1920, 1080, true) == 4000000u);
    n = make_single_bplist(obj_zero, sizeof obj_zero, buf, sizeof buf);
    CHECK(vt_enc_apply_property(&cfg, "ConstantBitRate", buf, n, &dirty) == 0);
    CHECK(!cfg.cbr_mode && vt_enc_effective_bitrate(&cfg, 1920, 1080, true) == 8500000u);

    n = make_single_bplist(obj_true, 1, buf, sizeof buf);
    CHECK(vt_enc_apply_property(&cfg, "UsingHardwareAcceleratedVideoEncoder", buf, n, &dirty) == VT_ERR_PROPERTY_READ_ONLY);
    CHECK(vt_enc_apply_property(&cfg, "UnknownProprietaryKey", buf, n, &dirty) == VT_ERR_PROPERTY_NOT_SUPPORTED);
}

static void test_diag_formatter(void)
{
    VtVideoDiagSnapshot snap;
    __builtin_memset(&snap, 0, sizeof snap);
    snap.enc_mode = VT_ENC_MODE_ALL;
    snap.vpu_stage = 5;
    snap.dec_sessions = 2;
    snap.enc_sessions = 1;
    snap.dec_frames_in = 120;
    snap.dec_frames_out = 118;
    snap.dec_frames_dropped = 2;
    snap.enc_frames_in = 90;
    snap.enc_frames_out = 90;
    snap.enc_keyframes = 3;
    snap.enc_bytes_out = 1048576ull;
    snap.errors = 0;
    snap.error_stage = 0;
    snap.error_value = -12908;
    snap.last_enc_codec = VT_FOURCC_HVC1;
    snap.last_enc_width = 1920;
    snap.last_enc_height = 1080;
    snap.last_enc_fps = 60;
    snap.last_enc_bitrate = 8500000;
    snap.last_enc_gop = 119;
    snap.last_enc_cbr = false;
    snap.media_opened = 3;
    snap.media_closed = 1;
    snap.media_errors = 0;

    char out[320];
    __builtin_memset(out, 0x7f, sizeof out);
    const unsigned len = vt_enc_format_diag(&snap, out, sizeof out);
    CHECK(len > 80u && len < sizeof out);
    CHECK(out[len] == '\0');
    CHECK(c_strlen(out) == len);
    CHECK(str_contains(out, "enc_mode=1(all)"));
    CHECK(str_contains(out, "enc=90/90/1048576B keys=3"));
    CHECK(str_contains(out, "err=0(0:-12908)"));
    CHECK(str_contains(out, "last=hvc1 1920x1080@60fps br=8500000(vbr) gop=119"));
    CHECK(str_contains(out, "media=3/1/0"));

    CHECK(vt_enc_format_diag(&snap, NULL, 64) == 0u);
    CHECK(vt_enc_format_diag(&snap, out, 0) == 0u);
    CHECK(vt_enc_format_diag(&snap, out, 1) == 0u);

    const unsigned caps[4] = {2u, 16u, 48u, 96u};
    for (unsigned i = 0; i < 4u; ++i) {
        char guard[128];
        __builtin_memset(guard, 0x5a, sizeof guard);
        const unsigned w = vt_enc_format_diag(&snap, guard, caps[i]);
        CHECK(w == caps[i] - 1u);
        CHECK(guard[w] == '\0');
        CHECK((uint8_t)guard[caps[i]] == 0x5au);
    }

    snap.last_enc_codec = 0u;
    vt_enc_format_diag(&snap, out, sizeof out);
    CHECK(str_contains(out, "last=none "));
    CHECK(c_streq(vt_enc_mode_name(VT_ENC_MODE_H264_ONLY), "h264"));
}

#ifdef __cplusplus
extern "C"
#endif
int main(void)
{
    test_modes_and_dimensions();
    test_nv12_layout_and_packing();
    test_bplist_and_rate_control();
    test_diag_formatter();
#if !defined(VTE_FREESTANDING_TEST)
    puts("vt_encoder_policy_host: mode/dimensions/NV12-128x32/P010/bplist00/rate-control/diag: ok");
#endif
    return 0;
}
