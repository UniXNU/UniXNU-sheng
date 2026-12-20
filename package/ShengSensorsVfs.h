/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Freestanding C11 virtual filesystem for SM8550 ADSP sensor_pd (shared by TFTP-over-QRTR
 * and FastRPC apps_std). Serves:
 *   1. Built-in sns_reg_config and sys/devices/soc0 metadata matching SM8550 (soc_id=519).
 *   2. Embedded ROM sensor config/registry entries (ShengSensorsRegistryData.h).
 *   3. Bounded in-memory RW overlay so ADSP sensor_pd registry writes persist for the boot. */
#ifndef SHENG_SENSORS_VFS_H
#define SHENG_SENSORS_VFS_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__APPLE__) && defined(XNU_TARGET_OS_OSX)
#define SHENG_VFS_DC __attribute__((section("__DATA,__firmware")))
#elif defined(__APPLE__)
#define SHENG_VFS_DC __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_VFS_DC
#endif

typedef struct {
    const char *path;     /* normalized relative path, forward slashes, no leading slash */
    const uint8_t *data;
    uint32_t size;
} ShengSensorRegFile;

#define SHENG_SNS_RW_MAX_FILES 512u
#define SHENG_SNS_RW_MAX_BYTES 32768u

typedef void *(*ShengSnsAllocFn)(void *ctx, size_t n);
typedef void  (*ShengSnsFreeFn)(void *ctx, void *p);

typedef struct {
    uint8_t used;
    char name[128];
    uint32_t size;
    uint8_t *data;
} ShengSnsRwFile;

typedef struct {
    const ShengSensorRegFile *ro_files;
    uint32_t ro_count;
    ShengSnsAllocFn alloc_fn;
    ShengSnsFreeFn free_fn;
    void *alloc_ctx;
    ShengSnsRwFile rw[SHENG_SNS_RW_MAX_FILES];
} ShengSensorsVfs;

static inline char sheng_sns_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static inline int sheng_sns_eq_ci(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        if (sheng_sns_lower(*a) != sheng_sns_lower(*b)) return 0;
        ++a; ++b;
    }
    return (*a == 0 && *b == 0);
}

static inline int sheng_sns_starts_ci(const char *s, const char *pfx)
{
    while (*pfx) {
        if (sheng_sns_lower(*s) != sheng_sns_lower(*pfx)) return 0;
        ++s; ++pfx;
    }
    return 1;
}

static inline size_t sheng_sns_len(const char *s)
{
    size_t n = 0;
    while (s && s[n]) ++n;
    return n;
}

/* Normalizes separators to '/', strips leading slashes, resolves '.' and '..'. */
static inline void sheng_sns_norm_path(const char *in, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!in) return;
    size_t pos = 0;
    size_t i = 0;
    while (in[i] && pos + 2u < cap) {
        while (in[i] == '/' || in[i] == '\\') ++i;
        if (!in[i]) break;
        size_t s = i;
        while (in[i] && in[i] != '/' && in[i] != '\\') ++i;
        size_t slen = i - s;
        if (slen == 1u && in[s] == '.') continue;
        if (slen == 2u && in[s] == '.' && in[s + 1u] == '.') {
            if (pos > 0 && out[pos - 1u] == '/') --pos;
            while (pos > 0 && out[pos - 1u] != '/') --pos;
            out[pos] = 0;
            continue;
        }
        if (pos > 0 && out[pos - 1u] != '/' && pos + 1u < cap) out[pos++] = '/';
        for (size_t k = 0; k < slen && pos + 1u < cap; ++k) out[pos++] = in[s + k];
    }
    while (pos > 0 && out[pos - 1u] == '/') --pos;
    out[pos] = 0;
}

static inline void sheng_sns_vfs_init(ShengSensorsVfs *v, const ShengSensorRegFile *ro_files, uint32_t ro_count,
                                      ShengSnsAllocFn alloc_fn, ShengSnsFreeFn free_fn, void *alloc_ctx)
{
    for (size_t i = 0; i < sizeof(*v); ++i) ((uint8_t *)v)[i] = 0;
    v->ro_files = ro_files;
    v->ro_count = ro_count;
    v->alloc_fn = alloc_fn;
    v->free_fn = free_fn;
    v->alloc_ctx = alloc_ctx;
}

static inline void sheng_sns_vfs_shutdown(ShengSensorsVfs *v)
{
    if (!v) return;
    for (uint32_t i = 0; i < SHENG_SNS_RW_MAX_FILES; ++i) {
        if (v->rw[i].used && v->rw[i].data && v->free_fn) v->free_fn(v->alloc_ctx, v->rw[i].data);
        v->rw[i].used = 0;
        v->rw[i].data = NULL;
        v->rw[i].size = 0;
    }
}

static inline int sheng_sns_lookup_virtual(const char *norm, const char **out_data, uint32_t *out_len)
{
    static const char kSnsRegCfg[] SHENG_VFS_DC =
        "version=14\n"
        "file=hw_platform=/sys/devices/soc0/hw_platform\n"
        "file=platform_subtype=/sys/devices/soc0/platform_subtype\n"
        "file=platform_subtype_id=/sys/devices/soc0/platform_subtype_id\n"
        "file=platform_version=/sys/devices/soc0/platform_version\n"
        "file=soc_id=/sys/devices/soc0/soc_id\n"
        "file=revision=/sys/devices/soc0/revision\n"
        "file=output=/mnt/vendor/persist/sensors/registry/registry\n"
        "property=persist.vendor.sensors.enable.property=/mnt/vendor/persist/sensors/registry/file1\n"
        "property=persist.vendor.sensors.enable.property1=/mnt/vendor/persist/sensors/registry/file2\n";
    static const char vp0[] SHENG_VFS_DC = "vendor/etc/sensors/sns_reg_config";
    static const char vp1[] SHENG_VFS_DC = "sys/devices/soc0/hw_platform";
    static const char vp2[] SHENG_VFS_DC = "sys/devices/soc0/platform_subtype";
    static const char vp3[] SHENG_VFS_DC = "sys/devices/soc0/platform_subtype_id";
    static const char vp4[] SHENG_VFS_DC = "sys/devices/soc0/platform_version";
    static const char vp5[] SHENG_VFS_DC = "sys/devices/soc0/soc_id";
    static const char vp6[] SHENG_VFS_DC = "sys/devices/soc0/revision";
    static const char vd1[] SHENG_VFS_DC = "QRD\n";
    static const char vd2[] SHENG_VFS_DC = "Unknown\n";
    static const char vd3[] SHENG_VFS_DC = "0\n";
    static const char vd4[] SHENG_VFS_DC = "65536\n";
    static const char vd5[] SHENG_VFS_DC = "519\n";
    static const char vd6[] SHENG_VFS_DC = "2.0\n";
    static const struct { const char *path; const char *data; uint32_t len; } kVirt[] = {
        { vp0, kSnsRegCfg, (uint32_t)(sizeof(kSnsRegCfg) - 1u) },
        { vp1, vd1, 4u },
        { vp2, vd2, 8u },
        { vp3, vd3, 2u },
        { vp4, vd4, 6u },
        { vp5, vd5, 4u },
        { vp6, vd6, 4u },
    };
    for (size_t i = 0; i < sizeof(kVirt) / sizeof(kVirt[0]); ++i) {
        if (sheng_sns_eq_ci(norm, kVirt[i].path)) {
            if (out_data) *out_data = kVirt[i].data;
            if (out_len) *out_len = kVirt[i].len;
            return 0;
        }
    }
    return -1;
}

static inline const char *sheng_sns_basename(const char *norm)
{
    const char *base = norm;
    for (const char *p = norm; *p; ++p) if (*p == '/') base = p + 1;
    return base;
}

static inline const char *sheng_sns_strip_prefix(const char *norm)
{
    static const char p00[] SHENG_VFS_DC = "readonly/vendor/firmware/";
    static const char p01[] SHENG_VFS_DC = "readonly/firmware/";
    static const char p02[] SHENG_VFS_DC = "readonly/";
    static const char p03[] SHENG_VFS_DC = "readwrite/";
    static const char p04[] SHENG_VFS_DC = "mnt/vendor/persist/sensors/registry/registry/";
    static const char p05[] SHENG_VFS_DC = "mnt/vendor/persist/sensors/registry/";
    static const char p06[] SHENG_VFS_DC = "mnt/vendor/persist/sensors/";
    static const char p07[] SHENG_VFS_DC = "mnt/vendor/persist/";
    static const char p08[] SHENG_VFS_DC = "persist/sensors/registry/registry/";
    static const char p09[] SHENG_VFS_DC = "persist/sensors/registry/";
    static const char p10[] SHENG_VFS_DC = "persist/sensors/";
    static const char p11[] SHENG_VFS_DC = "persist/";
    static const char p12[] SHENG_VFS_DC = "odm/etc/sensors/config/";
    static const char p13[] SHENG_VFS_DC = "vendor/etc/sensors/config/";
    static const char p14[] SHENG_VFS_DC = "etc/sensors/config/";
    static const char p15[] SHENG_VFS_DC = "sensors/config/";
    static const char p16[] SHENG_VFS_DC = "sensors/registry/registry/";
    static const char p17[] SHENG_VFS_DC = "sensors/registry/";
    static const char p18[] SHENG_VFS_DC = "sensors/";
    static const char p19[] SHENG_VFS_DC = "vendor/etc/";
    static const char p20[] SHENG_VFS_DC = "odm/etc/";
    static const char *const kPrefixes[] = {
        p00, p01, p02, p03, p04, p05, p06, p07, p08, p09, p10,
        p11, p12, p13, p14, p15, p16, p17, p18, p19, p20,
    };
    for (size_t i = 0; i < sizeof(kPrefixes) / sizeof(kPrefixes[0]); ++i) {
        if (sheng_sns_starts_ci(norm, kPrefixes[i])) return norm + sheng_sns_len(kPrefixes[i]);
    }
    return norm;
}

static inline int sheng_sns_is_config_dir(const char *norm)
{
    static const char c0[] SHENG_VFS_DC = "odm/etc/sensors/config";
    static const char c1[] SHENG_VFS_DC = "vendor/etc/sensors/config";
    static const char c2[] SHENG_VFS_DC = "etc/sensors/config";
    static const char c3[] SHENG_VFS_DC = "sensors/config";
    return sheng_sns_eq_ci(norm, c0) ||
           sheng_sns_eq_ci(norm, c1) ||
           sheng_sns_eq_ci(norm, c2) ||
           sheng_sns_eq_ci(norm, c3);
}

static inline int sheng_sns_is_registry_dir(const char *norm)
{
    static const char r0[] SHENG_VFS_DC = "mnt/vendor/persist/sensors/registry/registry";
    static const char r1[] SHENG_VFS_DC = "persist/sensors/registry/registry";
    static const char r2[] SHENG_VFS_DC = "sensors/registry/registry";
    return sheng_sns_eq_ci(norm, r0) ||
           sheng_sns_eq_ci(norm, r1) ||
           sheng_sns_eq_ci(norm, r2);
}

static inline int sheng_sns_match_ro(const ShengSensorsVfs *v, const char *norm, const ShengSensorRegFile **out_f)
{
    if (!v || !v->ro_files || !norm[0]) return -1;
    const char *stripped = sheng_sns_strip_prefix(norm);
    const char *base = sheng_sns_basename(norm);
    /* 1. exact normalized path match */
    for (uint32_t i = 0; i < v->ro_count; ++i) {
        if (sheng_sns_eq_ci(v->ro_files[i].path, norm)) {
            if (out_f) *out_f = &v->ro_files[i];
            return 0;
        }
    }
    /* 2. stripped relative path match */
    if (stripped != norm && stripped[0]) {
        for (uint32_t i = 0; i < v->ro_count; ++i) {
            const char *rstrip = sheng_sns_strip_prefix(v->ro_files[i].path);
            if (sheng_sns_eq_ci(v->ro_files[i].path, stripped) || sheng_sns_eq_ci(rstrip, stripped)) {
                if (out_f) *out_f = &v->ro_files[i];
                return 0;
            }
        }
    }
    /* 3. basename match (for TFTP/registry lookups) */
    if (base[0]) {
        for (uint32_t i = 0; i < v->ro_count; ++i) {
            if (sheng_sns_eq_ci(sheng_sns_basename(v->ro_files[i].path), base)) {
                if (out_f) *out_f = &v->ro_files[i];
                return 0;
            }
        }
    }
    return -1;
}

static inline int sheng_sns_match_rw(const ShengSensorsVfs *v, const char *norm)
{
    const char *base = sheng_sns_basename(norm);
    if (!base[0]) return -1;
    for (uint32_t i = 0; i < SHENG_SNS_RW_MAX_FILES; ++i) {
        if (v->rw[i].used && (sheng_sns_eq_ci(v->rw[i].name, base) || sheng_sns_eq_ci(v->rw[i].name, norm))) {
            return (int)i;
        }
    }
    return -1;
}

static inline int sheng_sns_vfs_read(const ShengSensorsVfs *v, const char *req_path, uint8_t **out_buf, uint32_t *out_len)
{
    if (!v || !v->alloc_fn || !req_path || !req_path[0]) return -1;
    char norm[256];
    sheng_sns_norm_path(req_path, norm, sizeof(norm));
    if (!norm[0]) return -1;

    const char *vdata = NULL;
    uint32_t vlen = 0;
    if (sheng_sns_lookup_virtual(norm, &vdata, &vlen) == 0) {
        uint8_t *buf = (uint8_t *)v->alloc_fn(v->alloc_ctx, vlen ? vlen : 1u);
        if (!buf) return -1;
        for (uint32_t i = 0; i < vlen; ++i) buf[i] = (uint8_t)vdata[i];
        *out_buf = buf; *out_len = vlen;
        return 0;
    }

    const int rw_idx = sheng_sns_match_rw(v, norm);
    if (rw_idx >= 0) {
        const uint32_t sz = v->rw[rw_idx].size;
        uint8_t *buf = (uint8_t *)v->alloc_fn(v->alloc_ctx, sz ? sz : 1u);
        if (!buf) return -1;
        for (uint32_t i = 0; i < sz; ++i) buf[i] = v->rw[rw_idx].data[i];
        *out_buf = buf; *out_len = sz;
        return 0;
    }

    const ShengSensorRegFile *rf = NULL;
    if (sheng_sns_match_ro(v, norm, &rf) == 0 && rf) {
        uint8_t *buf = (uint8_t *)v->alloc_fn(v->alloc_ctx, rf->size ? rf->size : 1u);
        if (!buf) return -1;
        for (uint32_t i = 0; i < rf->size; ++i) buf[i] = rf->data[i];
        *out_buf = buf; *out_len = rf->size;
        return 0;
    }
    return -1;
}

static inline int sheng_sns_vfs_write_at(ShengSensorsVfs *v, const char *req_path, uint32_t offset,
                                         const uint8_t *data, uint32_t len)
{
    if (!v || !v->alloc_fn || !req_path || !req_path[0]) return -1;
    if (offset > SHENG_SNS_RW_MAX_BYTES || len > SHENG_SNS_RW_MAX_BYTES - offset) return -1;
    char norm[256];
    sheng_sns_norm_path(req_path, norm, sizeof(norm));
    const char *base = sheng_sns_basename(norm);
    if (!base[0]) return -1;

    int slot = sheng_sns_match_rw(v, norm);
    if (slot < 0) {
        for (uint32_t i = 0; i < SHENG_SNS_RW_MAX_FILES; ++i) {
            if (!v->rw[i].used) { slot = (int)i; break; }
        }
    }
    if (slot < 0) return -1;

    const uint32_t old_sz = (v->rw[slot].used && v->rw[slot].data) ? v->rw[slot].size : 0u;
    const uint32_t end_sz = offset + len;
    const uint32_t new_sz = (offset == 0u && len == 0u) ? 0u : (end_sz > old_sz ? end_sz : old_sz);
    uint8_t *copy = (uint8_t *)v->alloc_fn(v->alloc_ctx, new_sz ? new_sz : 1u);
    if (!copy) return -1;
    for (uint32_t i = 0; i < new_sz; ++i) copy[i] = 0;
    if (offset > 0u && v->rw[slot].data) {
        const uint32_t keep = (old_sz < new_sz) ? old_sz : new_sz;
        for (uint32_t i = 0; i < keep; ++i) copy[i] = v->rw[slot].data[i];
    }
    for (uint32_t i = 0; i < len; ++i) copy[offset + i] = data ? data[i] : 0;

    if (v->rw[slot].data && v->free_fn) v->free_fn(v->alloc_ctx, v->rw[slot].data);
    v->rw[slot].data = copy;
    v->rw[slot].size = new_sz;
    v->rw[slot].used = 1u;
    size_t n = 0;
    while (base[n] && n + 1u < sizeof(v->rw[slot].name)) { v->rw[slot].name[n] = base[n]; ++n; }
    v->rw[slot].name[n] = 0;
    return 0;
}

static inline int sheng_sns_vfs_write(ShengSensorsVfs *v, const char *req_path, const uint8_t *data, uint32_t len)
{
    return sheng_sns_vfs_write_at(v, req_path, 0u, data, len);
}

static inline int sheng_sns_vfs_stat(const ShengSensorsVfs *v, const char *req_path, int *out_is_dir, uint64_t *out_size)
{
    if (!v || !req_path || !req_path[0]) return -1;
    char norm[256];
    sheng_sns_norm_path(req_path, norm, sizeof(norm));
    if (!norm[0]) return -1;

    uint32_t vlen = 0;
    if (sheng_sns_lookup_virtual(norm, NULL, &vlen) == 0) {
        if (out_is_dir) *out_is_dir = 0;
        if (out_size) *out_size = vlen;
        return 0;
    }
    if (sheng_sns_is_config_dir(norm) || sheng_sns_is_registry_dir(norm)) {
        if (out_is_dir) *out_is_dir = 1;
        if (out_size) *out_size = 0;
        return 0;
    }
    const int rw_idx = sheng_sns_match_rw(v, norm);
    if (rw_idx >= 0) {
        if (out_is_dir) *out_is_dir = 0;
        if (out_size) *out_size = v->rw[rw_idx].size;
        return 0;
    }
    const ShengSensorRegFile *rf = NULL;
    if (sheng_sns_match_ro(v, norm, &rf) == 0 && rf) {
        if (out_is_dir) *out_is_dir = 0;
        if (out_size) *out_size = rf->size;
        return 0;
    }
    return -1;
}

static inline int sheng_sns_vfs_list_dir(const ShengSensorsVfs *v, const char *req_path, uint8_t **out_names, uint32_t *out_len)
{
    if (!v || !v->alloc_fn || !req_path || !req_path[0]) return -1;
    char norm[256];
    sheng_sns_norm_path(req_path, norm, sizeof(norm));
    const int want_cfg = sheng_sns_is_config_dir(norm);
    const int want_reg = sheng_sns_is_registry_dir(norm);
    if (!want_cfg && !want_reg) return -1;

    const uint32_t cap = 32768u;
    uint8_t *buf = (uint8_t *)v->alloc_fn(v->alloc_ctx, cap);
    if (!buf) return -1;
    uint32_t pos = 0;

    if (want_cfg && v->ro_files) {
        for (uint32_t i = 0; i < v->ro_count; ++i) {
            if (!sheng_sns_starts_ci(v->ro_files[i].path, "config/")) continue;
            const char *name = sheng_sns_basename(v->ro_files[i].path);
            const size_t n = sheng_sns_len(name);
            if (n > 0 && pos + n + 1u <= cap) {
                for (size_t k = 0; k < n; ++k) buf[pos++] = (uint8_t)name[k];
                buf[pos++] = 0;
            }
        }
    }
    if (want_reg) {
        if (v->ro_files) {
            for (uint32_t i = 0; i < v->ro_count; ++i) {
                if (!sheng_sns_starts_ci(v->ro_files[i].path, "registry/")) continue;
                const char *name = sheng_sns_basename(v->ro_files[i].path);
                const size_t n = sheng_sns_len(name);
                if (n > 0 && pos + n + 1u <= cap) {
                    for (size_t k = 0; k < n; ++k) buf[pos++] = (uint8_t)name[k];
                    buf[pos++] = 0;
                }
            }
        }
        for (uint32_t i = 0; i < SHENG_SNS_RW_MAX_FILES; ++i) {
            if (!v->rw[i].used) continue;
            const size_t n = sheng_sns_len(v->rw[i].name);
            if (n > 0 && pos + n + 1u <= cap) {
                for (size_t k = 0; k < n; ++k) buf[pos++] = (uint8_t)v->rw[i].name[k];
                buf[pos++] = 0;
            }
        }
    }

    *out_names = buf;
    *out_len = pos;
    return 0;
}

#ifdef __cplusplus
}
#endif
#endif /* SHENG_SENSORS_VFS_H */
