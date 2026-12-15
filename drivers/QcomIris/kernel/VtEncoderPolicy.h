/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Clean-room freestanding VideoToolbox hardware encoder policy, SM8550 VPU3
 * 128x32 NV12 plane packer, pure-integer bplist00 property/dictionary reader,
 * and runtime diagnostic formatter for QcomIris.
 *
 * Compiles as both C11 and C++17 with -ffreestanding -mgeneral-regs-only
 * (zero floating-point/SIMD types or instructions, zero IOKit dependencies).
 */
#ifndef QCOM_IRIS_VT_ENCODER_POLICY_H
#define QCOM_IRIS_VT_ENCODER_POLICY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    VT_ENC_MODE_OFF = 0,       /* encoder disabled; VideoToolbox uses software */
    VT_ENC_MODE_ALL = 1,       /* H.264 + HEVC hardware encoders (default) */
    VT_ENC_MODE_H264_ONLY = 2, /* H.264 hardware encoder only */
};

enum {
    VT_ENC_MIN_DIM = 96u,        /* HEVC encoder minimum dimension on sheng vpu30_4v */
    VT_ENC_MIN_DIM_H264 = 128u,  /* H.264 encoder minimum dimension on sheng vpu30_4v (block-count >= 64) */
    VT_ENC_MAX_WIDTH = 8192u,
    VT_ENC_MAX_HEIGHT = 8192u,   /* supports both landscape 8192x4320 and portrait 4320x8192 under MBPF cap */
    VT_ENC_MAX_MBPF = 138240u,   /* sheng vpu30_4v block-count ceiling: (8192/16) * (4320/16) = 512 * 270 */
    VT_ENC_STRIDE_ALIGN = 128u,
    VT_ENC_Y_SCANLINE_ALIGN = 32u,
    VT_ENC_UV_SCANLINE_ALIGN = 16u,
    VT_ENC_PAGE_ALIGN = 4096u,
    VT_ENC_BITRATE_MIN = 64000u,
    VT_ENC_BITRATE_MAX = 160000000u, /* SM8550 CABAC hardware ceiling */
    VT_ENC_DEFAULT_BITRATE_MIN = 250000u,
    VT_ENC_DEFAULT_BITRATE_MAX = 24000000u,
    VT_ENC_FPS_MIN = 1u,
    VT_ENC_FPS_MAX = 240u,
};

enum {
    VT_FOURCC_AVC1 = 0x61766331u, /* 'avc1' */
    VT_FOURCC_HVC1 = 0x68766331u, /* 'hvc1' */
    VT_FOURCC_HEV1 = 0x68657631u, /* 'hev1' */
    VT_FOURCC_420V = 0x34323076u, /* '420v' */
    VT_FOURCC_420F = 0x34323066u, /* '420f' */
    VT_FOURCC_X420 = 0x78343230u, /* 'x420' */
    VT_FOURCC_XF20 = 0x78663230u, /* 'xf20' */
};

/* Bitmask of dynamic/session encoder settings changed by eset/emul. */
enum {
    VT_ENC_DIRTY_BITRATE = 1u << 0,
    VT_ENC_DIRTY_RC_MODE = 1u << 1,
    VT_ENC_DIRTY_FPS = 1u << 2,
    VT_ENC_DIRTY_GOP = 1u << 3,
    VT_ENC_DIRTY_REALTIME = 1u << 4,
};

/* VideoToolbox OSStatus codes matched by VtHost.cpp. */
enum {
    VT_ERR_PROPERTY_NOT_SUPPORTED = -12900,
    VT_ERR_PROPERTY_READ_ONLY = -12901,
    VT_ERR_PARAMETER = -12902,
};

typedef struct VtEncNv12Layout {
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t y_scanlines;
    uint32_t uv_scanlines;
    uint32_t uv_offset;
    uint32_t buffer_bytes;
} VtEncNv12Layout;

typedef struct VtEncConfig {
    uint32_t bitrate_bps;          /* active or requested target bitrate */
    uint32_t constant_bitrate_bps; /* >0 when ConstantBitRate was set */
    uint32_t fps;                  /* 1..240, default 30 */
    uint32_t max_key_interval;     /* frames; 0 = automatic (2 * fps) */
    uint32_t key_duration_ms;      /* milliseconds; 0 = unset */
    bool bitrate_set;
    bool cbr_mode;
    bool real_time;
    bool allow_reordering;
    bool prepend_headers;
} VtEncConfig;

typedef struct VtVideoDiagSnapshot {
    int32_t enc_mode;
    int32_t vpu_stage;
    uint32_t dec_sessions;
    uint32_t enc_sessions;
    uint32_t dec_frames_in;
    uint32_t dec_frames_out;
    uint32_t dec_frames_dropped;
    uint32_t enc_frames_in;
    uint32_t enc_frames_out;
    uint32_t enc_keyframes;
    uint64_t enc_bytes_out;
    uint32_t errors;
    uint32_t error_stage;
    int32_t error_value;
    uint32_t last_enc_codec;
    uint32_t last_enc_width;
    uint32_t last_enc_height;
    uint32_t last_enc_fps;
    uint32_t last_enc_bitrate;
    uint32_t last_enc_gop;
    bool last_enc_cbr;
    uint32_t media_opened;
    uint32_t media_closed;
    uint32_t media_errors;
} VtVideoDiagSnapshot;

static inline bool vt_enc_mode_valid(int mode)
{
    return mode >= VT_ENC_MODE_OFF && mode <= VT_ENC_MODE_H264_ONLY;
}

static inline const char *vt_enc_mode_name(int mode)
{
    switch (mode) {
    case VT_ENC_MODE_OFF: return "off";
    case VT_ENC_MODE_ALL: return "all";
    case VT_ENC_MODE_H264_ONLY: return "h264";
    default: return "unknown";
    }
}

static inline bool vt_enc_codec_offered(int mode, bool hevc_boot_allowed, uint32_t codec_fourcc)
{
    if (mode == VT_ENC_MODE_OFF) return false;
    if (codec_fourcc == VT_FOURCC_AVC1) return mode == VT_ENC_MODE_ALL || mode == VT_ENC_MODE_H264_ONLY;
    if (codec_fourcc == VT_FOURCC_HVC1 || codec_fourcc == VT_FOURCC_HEV1)
        return mode == VT_ENC_MODE_ALL && hevc_boot_allowed;
    return false;
}

static inline uint32_t vt_enc_offered_count(int mode, bool hevc_boot_allowed)
{
    if (mode == VT_ENC_MODE_OFF) return 0u;
    if (mode == VT_ENC_MODE_ALL && hevc_boot_allowed) return 2u;
    return 1u;
}

static inline uint32_t vt_enc_align_up(uint32_t v, uint32_t a)
{
    if (!a) return v;
    const uint64_t r = ((uint64_t)v + (uint64_t)a - 1ull) / (uint64_t)a * (uint64_t)a;
    return r > 0xffffffffull ? 0u : (uint32_t)r;
}

static inline bool vt_enc_codec_dimensions_valid(uint32_t codec_fourcc, uint32_t width, uint32_t height)
{
    const uint32_t min_dim = (codec_fourcc == VT_FOURCC_AVC1) ? VT_ENC_MIN_DIM_H264 : VT_ENC_MIN_DIM;
    if (width < min_dim || height < min_dim) return false;
    if (width > VT_ENC_MAX_WIDTH || height > VT_ENC_MAX_HEIGHT) return false;
    if ((width & 1u) != 0u || (height & 1u) != 0u) return false;
    const uint64_t mb_w = ((uint64_t)width + 15ull) / 16ull;
    const uint64_t mb_h = ((uint64_t)height + 15ull) / 16ull;
    return mb_w * mb_h <= (uint64_t)VT_ENC_MAX_MBPF;
}

static inline bool vt_enc_dimensions_valid(uint32_t width, uint32_t height)
{
    return vt_enc_codec_dimensions_valid(VT_FOURCC_HVC1, width, height);
}

static inline bool vt_enc_compute_nv12_layout(uint32_t width, uint32_t height, uint32_t req_stride, VtEncNv12Layout *out)
{
    if (!out || !vt_enc_dimensions_valid(width, height)) return false;
    uint32_t stride = vt_enc_align_up(width, VT_ENC_STRIDE_ALIGN);
    if (req_stride >= stride && (req_stride & (VT_ENC_STRIDE_ALIGN - 1u)) == 0u && req_stride <= 32768u)
        stride = req_stride;
    const uint32_t y_scan = vt_enc_align_up(height, VT_ENC_Y_SCANLINE_ALIGN);
    const uint32_t uv_scan = vt_enc_align_up((height + 1u) >> 1, VT_ENC_UV_SCANLINE_ALIGN);
    if (!stride || !y_scan || !uv_scan) return false;
    const uint64_t y_bytes = (uint64_t)stride * (uint64_t)y_scan;
    const uint64_t uv_bytes = (uint64_t)stride * (uint64_t)uv_scan;
    const uint64_t total = ((y_bytes + uv_bytes + (VT_ENC_PAGE_ALIGN - 1ull)) / VT_ENC_PAGE_ALIGN) * VT_ENC_PAGE_ALIGN;
    if (y_bytes > 0x7fffffffull || total > 0x7fffffffull) return false;
    out->width = width;
    out->height = height;
    out->stride = stride;
    out->y_scanlines = y_scan;
    out->uv_scanlines = uv_scan;
    out->uv_offset = (uint32_t)y_bytes;
    out->buffer_bytes = (uint32_t)total;
    return true;
}

static inline bool vt_enc_surface_format_supported(uint32_t format)
{
    return format == VT_FOURCC_420V || format == VT_FOURCC_420F ||
           format == VT_FOURCC_X420 || format == VT_FOURCC_XF20;
}

/*
 * Pack a 2-plane 8-bit NV12 ('420v'/'420f') or 10-bit P010 ('x420'/'xf20')
 * IOSurface into an SM8550 VPU3 128-stride / 32-scanline NV12 input buffer.
 * Padded right/bottom macroblock strips repeat the last valid sample/row so
 * transform blocks never see green YCbCr(0,0,0) edges or stale kernel bytes.
 */
static inline bool vt_enc_pack_nv12_planes(
    uint8_t *dst, uint32_t dst_cap, const VtEncNv12Layout *lay,
    const uint8_t *src, uint64_t src_size, uint32_t src_format,
    uint64_t y_off, uint64_t y_bpr, uint64_t y_w, uint64_t y_h,
    uint64_t uv_off, uint64_t uv_bpr, uint64_t uv_w, uint64_t uv_h)
{
    if (!dst || !lay || !src || dst_cap < lay->buffer_bytes) return false;
    if (!lay->width || !lay->height || lay->stride < lay->width) return false;
    const bool p010 = (src_format == VT_FOURCC_X420 || src_format == VT_FOURCC_XF20);
    if (!p010 && src_format != VT_FOURCC_420V && src_format != VT_FOURCC_420F && src_format != 0u)
        return false;

    const uint32_t sample_bytes = p010 ? 2u : 1u;
    const uint32_t copy_w = (y_w && y_w < lay->width) ? (uint32_t)y_w : lay->width;
    const uint32_t copy_h = (y_h && y_h < lay->height) ? (uint32_t)y_h : lay->height;
    const uint32_t chroma_pairs_want = lay->width >> 1;
    const uint32_t copy_uv_pairs = (uv_w && uv_w < chroma_pairs_want) ? (uint32_t)uv_w : chroma_pairs_want;
    const uint32_t chroma_h_want = lay->height >> 1;
    const uint32_t copy_uv_h = (uv_h && uv_h < chroma_h_want) ? (uint32_t)uv_h : chroma_h_want;

    if (!copy_w || !copy_h || !copy_uv_pairs || !copy_uv_h) return false;
    if (y_bpr < (uint64_t)copy_w * sample_bytes) return false;
    if (uv_bpr < (uint64_t)copy_uv_pairs * 2ull * sample_bytes) return false;
    if (y_off > src_size || (uint64_t)(copy_h - 1u) * y_bpr + (uint64_t)copy_w * sample_bytes > src_size - y_off)
        return false;
    if (uv_off > src_size || (uint64_t)(copy_uv_h - 1u) * uv_bpr + (uint64_t)copy_uv_pairs * 2ull * sample_bytes > src_size - uv_off)
        return false;

    for (uint32_t y = 0; y < copy_h; ++y) {
        uint8_t *out_row = dst + (size_t)y * lay->stride;
        const uint8_t *in_row = src + y_off + (uint64_t)y * y_bpr;
        if (!p010) {
            __builtin_memcpy(out_row, in_row, copy_w);
        } else {
            for (uint32_t x = 0; x < copy_w; ++x)
                out_row[x] = in_row[x * 2u + 1u]; /* little-endian P010 top 8 bits */
        }
        const uint8_t edge = out_row[copy_w - 1u];
        if (lay->stride > copy_w)
            __builtin_memset(out_row + copy_w, edge, lay->stride - copy_w);
    }
    const uint8_t *last_y_row = dst + (size_t)(copy_h - 1u) * lay->stride;
    for (uint32_t y = copy_h; y < lay->y_scanlines; ++y)
        __builtin_memcpy(dst + (size_t)y * lay->stride, last_y_row, lay->stride);

    uint8_t *uv_base = dst + lay->uv_offset;
    const uint32_t copy_uv_bytes = copy_uv_pairs * 2u;
    for (uint32_t y = 0; y < copy_uv_h; ++y) {
        uint8_t *out_row = uv_base + (size_t)y * lay->stride;
        const uint8_t *in_row = src + uv_off + (uint64_t)y * uv_bpr;
        if (!p010) {
            __builtin_memcpy(out_row, in_row, copy_uv_bytes);
        } else {
            for (uint32_t x = 0; x < copy_uv_bytes; ++x)
                out_row[x] = in_row[x * 2u + 1u];
        }
        const uint8_t u_edge = out_row[copy_uv_bytes - 2u];
        const uint8_t v_edge = out_row[copy_uv_bytes - 1u];
        for (uint32_t x = copy_uv_bytes; x + 1u < lay->stride; x += 2u) {
            out_row[x] = u_edge;
            out_row[x + 1u] = v_edge;
        }
    }
    const uint8_t *last_uv_row = uv_base + (size_t)(copy_uv_h - 1u) * lay->stride;
    for (uint32_t y = copy_uv_h; y < lay->uv_scanlines; ++y)
        __builtin_memcpy(uv_base + (size_t)y * lay->stride, last_uv_row, lay->stride);

    const uint32_t used_end = lay->uv_offset + lay->stride * lay->uv_scanlines;
    if (lay->buffer_bytes > used_end)
        __builtin_memset(dst + used_end, 0, lay->buffer_bytes - used_end);
    return true;
}

/* ---- Pure-integer freestanding bplist00 decoder (-mgeneral-regs-only safe) ---- */

typedef struct VtBplistView {
    const uint8_t *data;
    uint32_t size;
    uint32_t body_end;
    uint32_t offset_size;
    uint32_t ref_size;
    uint64_t num_objects;
    uint64_t top_object;
    uint64_t table_offset;
} VtBplistView;

static inline uint32_t vt_bp_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline uint64_t vt_bp_be64(const uint8_t *p)
{
    return ((uint64_t)vt_bp_be32(p) << 32) | (uint64_t)vt_bp_be32(p + 4);
}

static inline uint64_t vt_bp_be_n(const uint8_t *p, uint32_t n)
{
    uint64_t v = 0;
    for (uint32_t i = 0; i < n; ++i) v = (v << 8) | (uint64_t)p[i];
    return v;
}

static inline bool vt_bplist_open(const uint8_t *p, uint32_t n, VtBplistView *v)
{
    if (!p || !v || n < 40u || __builtin_memcmp(p, "bplist00", 8) != 0) return false;
    const uint8_t *tr = p + (n - 32u);
    const uint32_t off_sz = tr[6], ref_sz = tr[7];
    const uint64_t objs = vt_bp_be64(tr + 8);
    const uint64_t top = vt_bp_be64(tr + 16);
    const uint64_t tbl = vt_bp_be64(tr + 24);
    const uint32_t body_end = n - 32u;
    if (!off_sz || off_sz > 8u || !ref_sz || ref_sz > 8u || !objs || objs > 4096ull) return false;
    if (top >= objs || tbl >= body_end || objs * (uint64_t)off_sz > (uint64_t)body_end - tbl) return false;
    v->data = p;
    v->size = n;
    v->body_end = body_end;
    v->offset_size = off_sz;
    v->ref_size = ref_sz;
    v->num_objects = objs;
    v->top_object = top;
    v->table_offset = tbl;
    return true;
}

static inline bool vt_bplist_obj_offset(const VtBplistView *v, uint64_t index, uint32_t *out_off)
{
    if (!v || !out_off || index >= v->num_objects) return false;
    const uint64_t entry = v->table_offset + index * (uint64_t)v->offset_size;
    const uint64_t off = vt_bp_be_n(v->data + entry, v->offset_size);
    if (off < 8ull || off >= (uint64_t)v->body_end) return false;
    *out_off = (uint32_t)off;
    return true;
}

static inline bool vt_bplist_count(const VtBplistView *v, uint32_t at, uint8_t low_nibble, uint64_t *count, uint32_t *after)
{
    if (low_nibble != 0x0fu) {
        *count = low_nibble;
        *after = at;
        return true;
    }
    if (at >= v->body_end || (v->data[at] & 0xf0u) != 0x10u) return false;
    const uint32_t exp = v->data[at] & 0x0fu;
    if (exp > 3u) return false;
    const uint32_t bytes = 1u << exp;
    if (at + 1u + bytes > v->body_end) return false;
    *count = vt_bp_be_n(v->data + at + 1u, bytes);
    *after = at + 1u + bytes;
    return true;
}

/* Convert IEEE-754 binary64 bit pattern to value * 1000 using pure integer shifts. */
static inline bool vt_bplist_ieee64_to_milli(uint64_t bits, int64_t *out_milli)
{
    const uint64_t sign = bits >> 63;
    const int exp = (int)((bits >> 52) & 0x7ffull);
    const uint64_t frac = bits & ((1ull << 52) - 1ull);
    if (exp == 0x7ff) return false; /* NaN or Inf */
    if (exp == 0) {
        *out_milli = 0;
        return true;
    }
    const uint64_t mant = (1ull << 52) | frac;
    const uint64_t scaled = mant * 1000ull; /* < 9.008e18 < 2^63 */
    const int shift = exp - 1075;           /* 1023 + 52 */
    uint64_t mag = 0;
    if (shift >= 0) {
        if (shift >= 63 || scaled > ((uint64_t)INT64_MAX >> shift)) return false;
        mag = scaled << shift;
    } else {
        const unsigned rshift = (unsigned)(-shift);
        if (rshift >= 64u) mag = 0;
        else mag = (scaled + (1ull << (rshift - 1u))) >> rshift;
    }
    if (mag > (uint64_t)INT64_MAX) return false;
    *out_milli = sign ? -(int64_t)mag : (int64_t)mag;
    return true;
}

/* Convert IEEE-754 binary32 bit pattern to value * 1000 using pure integer shifts. */
static inline bool vt_bplist_ieee32_to_milli(uint32_t bits, int64_t *out_milli)
{
    const uint32_t sign = bits >> 31;
    const int exp = (int)((bits >> 23) & 0xffu);
    const uint32_t frac = bits & ((1u << 23) - 1u);
    if (exp == 0xff) return false; /* NaN or Inf */
    if (exp == 0) {
        *out_milli = 0;
        return true;
    }
    const uint64_t mant = (1ull << 23) | (uint64_t)frac;
    const uint64_t scaled = mant * 1000ull;
    const int shift = exp - 150; /* 127 + 23 */
    uint64_t mag = 0;
    if (shift >= 0) {
        if (shift >= 63 || scaled > ((uint64_t)INT64_MAX >> shift)) return false;
        mag = scaled << shift;
    } else {
        const unsigned rshift = (unsigned)(-shift);
        if (rshift >= 64u) mag = 0;
        else mag = (scaled + (1ull << (rshift - 1u))) >> rshift;
    }
    if (mag > (uint64_t)INT64_MAX) return false;
    *out_milli = sign ? -(int64_t)mag : (int64_t)mag;
    return true;
}

static inline bool vt_bplist_obj_bool(const VtBplistView *v, uint64_t index, bool *out)
{
    uint32_t off = 0;
    if (!vt_bplist_obj_offset(v, index, &off)) return false;
    const uint8_t m = v->data[off];
    if (m == 0x08u) { *out = false; return true; }
    if (m == 0x09u) { *out = true; return true; }
    if ((m & 0xf0u) == 0x10u) {
        const uint32_t exp = m & 0x0fu;
        if (exp > 3u) return false;
        const uint32_t bytes = 1u << exp;
        if (off + 1u + bytes > v->body_end) return false;
        *out = vt_bp_be_n(v->data + off + 1u, bytes) != 0ull;
        return true;
    }
    return false;
}

static inline bool vt_bplist_obj_int64(const VtBplistView *v, uint64_t index, int64_t *out)
{
    uint32_t off = 0;
    if (!vt_bplist_obj_offset(v, index, &off)) return false;
    const uint8_t m = v->data[off];
    if (m == 0x08u) { *out = 0; return true; }
    if (m == 0x09u) { *out = 1; return true; }
    if ((m & 0xf0u) == 0x10u) {
        const uint32_t exp = m & 0x0fu;
        if (exp > 4u) return false;
        const uint32_t bytes = 1u << exp;
        if (off + 1u + bytes > v->body_end) return false;
        if (bytes == 16u) {
            /* 128-bit CFNumber represents negative 64-bit signed integers with 0xffffffffffffffff high word */
            const uint64_t hi = vt_bp_be64(v->data + off + 1u);
            const uint64_t lo = vt_bp_be64(v->data + off + 9u);
            if (hi == 0ull && lo <= (uint64_t)INT64_MAX) { *out = (int64_t)lo; return true; }
            if (hi == ~0ull && (lo >> 63) != 0ull) { *out = (int64_t)lo; return true; }
            return false;
        }
        const uint64_t raw = vt_bp_be_n(v->data + off + 1u, bytes);
        if (bytes == 8u) *out = (int64_t)raw;
        else *out = (int64_t)raw;
        return true;
    }
    if (m == 0x22u) {
        if (off + 5u > v->body_end) return false;
        int64_t milli = 0;
        if (!vt_bplist_ieee32_to_milli(vt_bp_be32(v->data + off + 1u), &milli)) return false;
        *out = (milli + (milli >= 0 ? 500 : -500)) / 1000;
        return true;
    }
    if (m == 0x23u) {
        if (off + 9u > v->body_end) return false;
        int64_t milli = 0;
        if (!vt_bplist_ieee64_to_milli(vt_bp_be64(v->data + off + 1u), &milli)) return false;
        *out = (milli + (milli >= 0 ? 500 : -500)) / 1000;
        return true;
    }
    return false;
}

static inline bool vt_bplist_obj_milli(const VtBplistView *v, uint64_t index, int64_t *out_milli)
{
    uint32_t off = 0;
    if (!vt_bplist_obj_offset(v, index, &off)) return false;
    const uint8_t m = v->data[off];
    if (m == 0x22u) {
        if (off + 5u > v->body_end) return false;
        return vt_bplist_ieee32_to_milli(vt_bp_be32(v->data + off + 1u), out_milli);
    }
    if (m == 0x23u) {
        if (off + 9u > v->body_end) return false;
        return vt_bplist_ieee64_to_milli(vt_bp_be64(v->data + off + 1u), out_milli);
    }
    int64_t iv = 0;
    if (!vt_bplist_obj_int64(v, index, &iv)) return false;
    if (iv > INT64_MAX / 1000 || iv < INT64_MIN / 1000) return false;
    *out_milli = iv * 1000;
    return true;
}

static inline bool vt_bplist_obj_ascii(const VtBplistView *v, uint64_t index, char *out, uint32_t out_cap)
{
    uint32_t off = 0;
    if (!out || !out_cap || !vt_bplist_obj_offset(v, index, &off)) return false;
    const uint8_t m = v->data[off];
    if ((m & 0xf0u) != 0x50u) return false;
    uint64_t len = 0;
    uint32_t at = 0;
    if (!vt_bplist_count(v, off + 1u, m & 0x0fu, &len, &at)) return false;
    if (len >= (uint64_t)out_cap || (uint64_t)at + len > (uint64_t)v->body_end) return false;
    __builtin_memcpy(out, v->data + at, (size_t)len);
    out[len] = '\0';
    return true;
}

static inline bool vt_bplist_read_bool(const uint8_t *p, uint32_t n, bool *out)
{
    VtBplistView v;
    return out && vt_bplist_open(p, n, &v) && vt_bplist_obj_bool(&v, v.top_object, out);
}

static inline bool vt_bplist_read_int64(const uint8_t *p, uint32_t n, int64_t *out)
{
    VtBplistView v;
    return out && vt_bplist_open(p, n, &v) && vt_bplist_obj_int64(&v, v.top_object, out);
}

static inline bool vt_bplist_read_milli(const uint8_t *p, uint32_t n, int64_t *out_milli)
{
    VtBplistView v;
    return out_milli && vt_bplist_open(p, n, &v) && vt_bplist_obj_milli(&v, v.top_object, out_milli);
}

static inline bool vt_str_eq(const char *a, const char *b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        if (*a != *b) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static inline bool vt_bplist_top_dict(const VtBplistView *v, uint64_t *out_count, uint32_t *out_keys_at)
{
    uint32_t off = 0;
    if (!vt_bplist_obj_offset(v, v->top_object, &off)) return false;
    const uint8_t m = v->data[off];
    if ((m & 0xf0u) != 0xd0u) return false;
    uint64_t count = 0;
    uint32_t at = 0;
    if (!vt_bplist_count(v, off + 1u, m & 0x0fu, &count, &at)) return false;
    if (count > 256ull || (uint64_t)at + 2ull * count * (uint64_t)v->ref_size > (uint64_t)v->body_end) return false;
    *out_count = count;
    *out_keys_at = at;
    return true;
}

static inline bool vt_bplist_dict_find_bool(const uint8_t *p, uint32_t n, const char *key, bool *out)
{
    VtBplistView v;
    uint64_t count = 0;
    uint32_t at = 0;
    if (!key || !out || !vt_bplist_open(p, n, &v) || !vt_bplist_top_dict(&v, &count, &at)) return false;
    const uint32_t vals_at = at + (uint32_t)(count * v.ref_size);
    char name[96];
    for (uint64_t i = 0; i < count; ++i) {
        const uint64_t kref = vt_bp_be_n(v.data + at + (uint32_t)(i * v.ref_size), v.ref_size);
        if (!vt_bplist_obj_ascii(&v, kref, name, sizeof name)) continue;
        if (vt_str_eq(name, key)) {
            const uint64_t vref = vt_bp_be_n(v.data + vals_at + (uint32_t)(i * v.ref_size), v.ref_size);
            return vt_bplist_obj_bool(&v, vref, out);
        }
    }
    return false;
}

/* ---- Encoder Rate-Control & GOP Policy ---- */

static inline void vt_enc_config_init(VtEncConfig *cfg)
{
    if (!cfg) return;
    __builtin_memset(cfg, 0, sizeof *cfg);
    cfg->fps = 30u;
    cfg->prepend_headers = true;
}

static inline uint32_t vt_enc_clamp_bitrate(int64_t bps)
{
    if (bps < (int64_t)VT_ENC_BITRATE_MIN) return VT_ENC_BITRATE_MIN;
    if (bps > (int64_t)VT_ENC_BITRATE_MAX) return VT_ENC_BITRATE_MAX;
    return (uint32_t)bps;
}

static inline uint32_t vt_enc_default_bitrate(uint32_t width, uint32_t height, uint32_t fps, bool hevc)
{
    const uint32_t f = fps < VT_ENC_FPS_MIN ? 30u : (fps > VT_ENC_FPS_MAX ? (uint32_t)VT_ENC_FPS_MAX : fps);
    const uint64_t pps = (uint64_t)width * (uint64_t)height * (uint64_t)f;
    /* ~0.125 bpp for AVC (7.78 Mbps @ 1080p30), ~0.094 bpp for HEVC (5.83 Mbps @ 1080p30) */
    uint64_t bps = hevc ? (pps * 3ull) / 32ull : pps / 8ull;
    if (bps < VT_ENC_DEFAULT_BITRATE_MIN) bps = VT_ENC_DEFAULT_BITRATE_MIN;
    if (bps > VT_ENC_DEFAULT_BITRATE_MAX) bps = VT_ENC_DEFAULT_BITRATE_MAX;
    return (uint32_t)bps;
}

static inline uint32_t vt_enc_effective_bitrate(const VtEncConfig *cfg, uint32_t width, uint32_t height, bool hevc)
{
    if (!cfg) return vt_enc_default_bitrate(width, height, 30u, hevc);
    if (cfg->cbr_mode && cfg->constant_bitrate_bps) return cfg->constant_bitrate_bps;
    if (cfg->bitrate_set && cfg->bitrate_bps) return cfg->bitrate_bps;
    return vt_enc_default_bitrate(width, height, cfg->fps, hevc);
}

/*
 * Convert VideoToolbox MaxKeyFrameInterval (frames) and MaxKeyFrameIntervalDuration
 * (milliseconds) into SM8550 HFI HFI_PROP_MAX_GOP_FRAMES (P-frames per GOP:
 * 0 = all-intra, K-1 = 1 IDR + (K-1) P-frames).
 */
static inline uint32_t vt_enc_effective_gop(const VtEncConfig *cfg)
{
    const uint32_t fps = (cfg && cfg->fps >= VT_ENC_FPS_MIN) ? (cfg->fps > VT_ENC_FPS_MAX ? (uint32_t)VT_ENC_FPS_MAX : cfg->fps) : 30u;
    uint32_t interval = 0u;
    if (cfg && cfg->max_key_interval > 0u) interval = cfg->max_key_interval;
    if (cfg && cfg->key_duration_ms > 0u) {
        uint64_t by_dur = ((uint64_t)cfg->key_duration_ms * (uint64_t)fps + 500ull) / 1000ull;
        if (by_dur < 1ull) by_dur = 1ull;
        if (by_dur > 0x7fffffffull) by_dur = 0x7fffffffull;
        if (!interval || (uint32_t)by_dur < interval) interval = (uint32_t)by_dur;
    }
    if (!interval) interval = 2u * fps;
    return interval <= 1u ? 0u : (interval - 1u);
}

static inline int32_t vt_enc_apply_property_obj(
    VtEncConfig *cfg, const char *name, const VtBplistView *v, uint64_t obj, uint32_t *dirty_out)
{
    if (!cfg || !name || !v) return VT_ERR_PARAMETER;
    uint32_t dirty = 0u;
    if (vt_str_eq(name, "UsingHardwareAcceleratedVideoEncoder"))
        return VT_ERR_PROPERTY_READ_ONLY;
    if (vt_str_eq(name, "AverageBitRate")) {
        int64_t bps = 0;
        if (!vt_bplist_obj_int64(v, obj, &bps) || bps <= 0) return VT_ERR_PARAMETER;
        cfg->bitrate_bps = vt_enc_clamp_bitrate(bps);
        cfg->bitrate_set = true;
        dirty |= VT_ENC_DIRTY_BITRATE;
    } else if (vt_str_eq(name, "ConstantBitRate")) {
        int64_t bps = 0;
        if (!vt_bplist_obj_int64(v, obj, &bps) || bps < 0) return VT_ERR_PARAMETER;
        if (bps == 0) {
            cfg->constant_bitrate_bps = 0u;
            cfg->cbr_mode = false;
        } else {
            cfg->constant_bitrate_bps = vt_enc_clamp_bitrate(bps);
            cfg->cbr_mode = true;
        }
        dirty |= VT_ENC_DIRTY_RC_MODE | VT_ENC_DIRTY_BITRATE;
    } else if (vt_str_eq(name, "ExpectedFrameRate")) {
        int64_t mfps = 0;
        if (!vt_bplist_obj_milli(v, obj, &mfps) || mfps < 0) return VT_ERR_PARAMETER;
        if (mfps == 0) cfg->fps = 30u;
        else {
            uint64_t fps = ((uint64_t)mfps + 500ull) / 1000ull;
            if (fps < VT_ENC_FPS_MIN) fps = VT_ENC_FPS_MIN;
            if (fps > VT_ENC_FPS_MAX) fps = VT_ENC_FPS_MAX;
            cfg->fps = (uint32_t)fps;
        }
        dirty |= VT_ENC_DIRTY_FPS | VT_ENC_DIRTY_GOP;
    } else if (vt_str_eq(name, "MaxKeyFrameInterval")) {
        int64_t frames = 0;
        if (!vt_bplist_obj_int64(v, obj, &frames) || frames < 0) return VT_ERR_PARAMETER;
        cfg->max_key_interval = frames > 0x7fffffffll ? 0x7fffffffu : (uint32_t)frames;
        dirty |= VT_ENC_DIRTY_GOP;
    } else if (vt_str_eq(name, "MaxKeyFrameIntervalDuration")) {
        int64_t ms = 0;
        if (!vt_bplist_obj_milli(v, obj, &ms) || ms < 0) return VT_ERR_PARAMETER;
        cfg->key_duration_ms = ms > 36000000ll ? 36000000u : (uint32_t)ms;
        dirty |= VT_ENC_DIRTY_GOP;
    } else if (vt_str_eq(name, "RealTime")) {
        bool rt = false;
        if (!vt_bplist_obj_bool(v, obj, &rt)) return VT_ERR_PARAMETER;
        cfg->real_time = rt;
        dirty |= VT_ENC_DIRTY_REALTIME;
    } else if (vt_str_eq(name, "AllowFrameReordering")) {
        bool reorder = false;
        if (!vt_bplist_obj_bool(v, obj, &reorder)) return VT_ERR_PARAMETER;
        cfg->allow_reordering = reorder;
    } else {
        return VT_ERR_PROPERTY_NOT_SUPPORTED;
    }
    if (dirty_out) *dirty_out |= dirty;
    return 0;
}

static inline int32_t vt_enc_apply_property(
    VtEncConfig *cfg, const char *name, const uint8_t *val_bplist, uint32_t val_size, uint32_t *dirty_out)
{
    if (!cfg || !name) return VT_ERR_PARAMETER;
    if (vt_str_eq(name, "UsingHardwareAcceleratedVideoEncoder"))
        return VT_ERR_PROPERTY_READ_ONLY;
    VtBplistView v;
    if (!vt_bplist_open(val_bplist, val_size, &v)) return VT_ERR_PARAMETER;
    return vt_enc_apply_property_obj(cfg, name, &v, v.top_object, dirty_out);
}

static inline uint32_t vt_enc_apply_dict_bplist(
    VtEncConfig *cfg, const uint8_t *dict_bplist, uint32_t dict_size, uint32_t *dirty_out)
{
    VtBplistView v;
    uint64_t count = 0;
    uint32_t at = 0;
    if (!cfg || !vt_bplist_open(dict_bplist, dict_size, &v) || !vt_bplist_top_dict(&v, &count, &at))
        return 0u;
    const uint32_t vals_at = at + (uint32_t)(count * v.ref_size);
    char name[96];
    uint32_t applied = 0u;
    for (uint64_t i = 0; i < count; ++i) {
        const uint64_t kref = vt_bp_be_n(v.data + at + (uint32_t)(i * v.ref_size), v.ref_size);
        if (!vt_bplist_obj_ascii(&v, kref, name, sizeof name)) continue;
        const uint64_t vref = vt_bp_be_n(v.data + vals_at + (uint32_t)(i * v.ref_size), v.ref_size);
        if (vt_enc_apply_property_obj(cfg, name, &v, vref, dirty_out) == 0)
            ++applied;
    }
    return applied;
}

/* ---- Freestanding bounded text formatter for kern.unixnu_video_diag & [video enc] ---- */

static inline void vt_diag_putc(char *buf, unsigned cap, unsigned *len, char c)
{
    if (*len + 1u < cap) buf[*len] = c;
    *len += 1u;
}

static inline void vt_diag_puts(char *buf, unsigned cap, unsigned *len, const char *s)
{
    if (!s) return;
    while (*s) vt_diag_putc(buf, cap, len, *s++);
}

static inline void vt_diag_putu(char *buf, unsigned cap, unsigned *len, uint64_t v)
{
    char tmp[24];
    unsigned n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10ull));
        v /= 10ull;
    } while (v && n < sizeof tmp);
    while (n--) vt_diag_putc(buf, cap, len, tmp[n]);
}

static inline void vt_diag_puti(char *buf, unsigned cap, unsigned *len, int64_t v)
{
    uint64_t mag;
    if (v < 0) {
        vt_diag_putc(buf, cap, len, '-');
        mag = (uint64_t)(-(v + 1ll)) + 1ull;
    } else {
        mag = (uint64_t)v;
    }
    vt_diag_putu(buf, cap, len, mag);
}

static inline unsigned vt_enc_format_diag(const VtVideoDiagSnapshot *s, char *buf, unsigned cap)
{
    if (!s || !buf || cap < 2u) return 0u;
    unsigned len = 0u;
    vt_diag_puts(buf, cap, &len, "enc_mode=");
    vt_diag_puti(buf, cap, &len, s->enc_mode);
    vt_diag_putc(buf, cap, &len, '(');
    vt_diag_puts(buf, cap, &len, vt_enc_mode_name(s->enc_mode));
    vt_diag_puts(buf, cap, &len, ") vpu=");
    vt_diag_puti(buf, cap, &len, s->vpu_stage);
    vt_diag_puts(buf, cap, &len, " dec_sess=");
    vt_diag_putu(buf, cap, &len, s->dec_sessions);
    vt_diag_puts(buf, cap, &len, " enc_sess=");
    vt_diag_putu(buf, cap, &len, s->enc_sessions);
    vt_diag_puts(buf, cap, &len, " dec=");
    vt_diag_putu(buf, cap, &len, s->dec_frames_in);
    vt_diag_putc(buf, cap, &len, '/');
    vt_diag_putu(buf, cap, &len, s->dec_frames_out);
    vt_diag_putc(buf, cap, &len, '/');
    vt_diag_putu(buf, cap, &len, s->dec_frames_dropped);
    vt_diag_puts(buf, cap, &len, " enc=");
    vt_diag_putu(buf, cap, &len, s->enc_frames_in);
    vt_diag_putc(buf, cap, &len, '/');
    vt_diag_putu(buf, cap, &len, s->enc_frames_out);
    vt_diag_putc(buf, cap, &len, '/');
    vt_diag_putu(buf, cap, &len, s->enc_bytes_out);
    vt_diag_puts(buf, cap, &len, "B keys=");
    vt_diag_putu(buf, cap, &len, s->enc_keyframes);
    vt_diag_puts(buf, cap, &len, " err=");
    vt_diag_putu(buf, cap, &len, s->errors);
    vt_diag_putc(buf, cap, &len, '(');
    vt_diag_putu(buf, cap, &len, s->error_stage);
    vt_diag_putc(buf, cap, &len, ':');
    vt_diag_puti(buf, cap, &len, s->error_value);
    vt_diag_puts(buf, cap, &len, ") last=");
    if (s->last_enc_codec) {
        char cc[5];
        cc[0] = (char)((s->last_enc_codec >> 24) & 0x7fu);
        cc[1] = (char)((s->last_enc_codec >> 16) & 0x7fu);
        cc[2] = (char)((s->last_enc_codec >> 8) & 0x7fu);
        cc[3] = (char)(s->last_enc_codec & 0x7fu);
        cc[4] = '\0';
        for (unsigned i = 0; i < 4u; ++i)
            if (cc[i] < 0x20 || cc[i] > 0x7e) cc[i] = '?';
        vt_diag_puts(buf, cap, &len, cc);
        vt_diag_putc(buf, cap, &len, ' ');
        vt_diag_putu(buf, cap, &len, s->last_enc_width);
        vt_diag_putc(buf, cap, &len, 'x');
        vt_diag_putu(buf, cap, &len, s->last_enc_height);
        vt_diag_putc(buf, cap, &len, '@');
        vt_diag_putu(buf, cap, &len, s->last_enc_fps);
        vt_diag_puts(buf, cap, &len, "fps br=");
        vt_diag_putu(buf, cap, &len, s->last_enc_bitrate);
        vt_diag_putc(buf, cap, &len, '(');
        vt_diag_puts(buf, cap, &len, s->last_enc_cbr ? "cbr" : "vbr");
        vt_diag_puts(buf, cap, &len, ") gop=");
        vt_diag_putu(buf, cap, &len, s->last_enc_gop);
    } else {
        vt_diag_puts(buf, cap, &len, "none");
    }
    vt_diag_puts(buf, cap, &len, " media=");
    vt_diag_putu(buf, cap, &len, s->media_opened);
    vt_diag_putc(buf, cap, &len, '/');
    vt_diag_putu(buf, cap, &len, s->media_closed);
    vt_diag_putc(buf, cap, &len, '/');
    vt_diag_putu(buf, cap, &len, s->media_errors);
    const unsigned written = len < cap ? len : (cap - 1u);
    buf[written] = '\0';
    return written;
}

#ifdef __cplusplus
}
#endif

#endif /* QCOM_IRIS_VT_ENCODER_POLICY_H */
