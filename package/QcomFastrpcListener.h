/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Freestanding C11 FastRPC adsp_listener_next2 reverse-RPC dispatcher
 * (apps_remotectl, apps_std, adspmsgd_apps) for SM8550 ADSP sensorspd. */
#ifndef QCOM_FASTRPC_LISTENER_H
#define QCOM_FASTRPC_LISTENER_H

#include <stdint.h>
#include <stddef.h>
#include "QcomFastrpcProto.h"

#if defined(__APPLE__) && defined(XNU_TARGET_OS_OSX)
#define QCOM_FLIS_DC __attribute__((section("__DATA,__firmware")))
#elif defined(__APPLE__)
#define QCOM_FLIS_DC __attribute__((section("__DATA_CONST,__const")))
#else
#define QCOM_FLIS_DC
#endif

#define FLIS_META_OFF        0x00000u
#define FLIS_PREV_OFF        0x10000u
#define FLIS_PREV_CAP        0x10000u /* 64 KiB */
#define FLIS_IN_OFF          0x20000u
#define FLIS_IN_CAP          0x10000u /* 64 KiB */
#define FLIS_HEAP_MIN_BYTES  0x40000u /* 256 KiB */
#define FLIS_MAX_FILES       16u
#define FLIS_MAX_DIRS        8u
#define FLIS_MAX_ARGS        16u

#define FLIS_H_REMOTECTL     0u
#define FLIS_H_APPS_STD      0x10u
#define FLIS_H_ADSPMSGD      0x20u

#define FLIS_AEE_SUCCESS     0
#define FLIS_AEE_EFILE       ((int32_t)0x80000402u)
#define FLIS_AEE_EBADPARM    ((int32_t)0x80000406u)
#define FLIS_AEE_ENOSUCH     ((int32_t)0x80000410u)
#define FLIS_AEE_EUNSUP      ((int32_t)0x80000414u)

typedef int  (*FlisReadFileCb)(void *ctx, const char *path, uint8_t **out_buf, uint32_t *out_len);
typedef int  (*FlisWriteFileCb)(void *ctx, const char *path, uint32_t offset, const uint8_t *buf, uint32_t len);
typedef void (*FlisFreeFileCb)(void *ctx, uint8_t *buf);
typedef int  (*FlisStatCb)(void *ctx, const char *path, int *out_is_dir, uint64_t *out_size);
typedef int  (*FlisListDirCb)(void *ctx, const char *path, uint8_t **out_names, uint32_t *out_len);
typedef void (*FlisLogCb)(void *ctx, const char *op, const char *s, uint32_t a, uint32_t b);

typedef struct {
    uint8_t  used;
    uint8_t  writable;
    uint8_t  dirty;
    uint8_t  _pad;
    uint8_t *data;
    uint32_t len;
    uint32_t cap;
    uint32_t pos;
    char     path[160];
} FlisFile;

typedef struct {
    uint8_t  used;
    uint8_t *names;   /* NUL-separated ASCII entry names */
    uint32_t len;
    uint32_t pos;
    uint32_t idx;
} FlisDir;

typedef struct {
    uint8_t *pv;
    uint32_t len;
} FlisArg;

typedef struct {
    FlisReadFileCb  read_cb;
    FlisWriteFileCb write_cb;
    FlisFreeFileCb  free_cb;
    FlisStatCb      stat_cb;
    FlisListDirCb   list_dir_cb;
    FlisLogCb       log_cb;
    void           *cb_ctx;
    uint32_t        seq;
    uint32_t        calls;
    uint32_t        out0_off;
    FlisFile        files[FLIS_MAX_FILES];
    FlisDir         dirs[FLIS_MAX_DIRS];
} QcomFastrpcListener;

static inline void qcom_flis_init(QcomFastrpcListener *l,
                                  FlisReadFileCb rcb, FlisFreeFileCb fcb,
                                  FlisStatCb scb, FlisListDirCb dcb,
                                  FlisLogCb lcb, void *ctx)
{
    for (size_t i = 0; i < sizeof(*l); ++i) ((uint8_t *)l)[i] = 0;
    l->read_cb     = rcb;
    l->free_cb     = fcb;
    l->stat_cb     = scb;
    l->list_dir_cb = dcb;
    l->log_cb      = lcb;
    l->cb_ctx      = ctx;
    l->seq         = 10u;
}

static inline void qcom_flis_set_write_cb(QcomFastrpcListener *l, FlisWriteFileCb wcb)
{
    if (l) l->write_cb = wcb;
}

static inline void qcom_flis_shutdown(QcomFastrpcListener *l)
{
    for (uint32_t i = 0; i < FLIS_MAX_FILES; ++i) {
        if (l->files[i].used && l->files[i].data && l->free_cb) l->free_cb(l->cb_ctx, l->files[i].data);
        l->files[i].used = 0; l->files[i].data = NULL; l->files[i].dirty = 0; l->files[i].path[0] = 0;
    }
    for (uint32_t i = 0; i < FLIS_MAX_DIRS; ++i) {
        if (l->dirs[i].used && l->dirs[i].names && l->free_cb) l->free_cb(l->cb_ctx, l->dirs[i].names);
        l->dirs[i].used = 0; l->dirs[i].names = NULL;
    }
}

static inline int qcom_flis_streq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) { if (*a != *b) return 0; ++a; ++b; }
    return (*a == 0 && *b == 0);
}

static inline int qcom_flis_is_cstr(const FlisArg *arg)
{
    return arg && arg->pv && arg->len > 0u && arg->pv[arg->len - 1u] == 0;
}

static inline uint32_t qcom_flis_r32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint64_t qcom_flis_r64(const uint8_t *p)
{
    return (uint64_t)qcom_flis_r32(p) | ((uint64_t)qcom_flis_r32(p + 4) << 32);
}
static inline void qcom_flis_w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static inline void qcom_flis_w64(uint8_t *p, uint64_t v)
{
    qcom_flis_w32(p, (uint32_t)v); qcom_flis_w32(p + 4, (uint32_t)(v >> 32));
}

static inline int qcom_flis_build_next2(
    QcomFastrpcListener *l, uint8_t *heap_va, uint64_t heap_pa,
    int32_t client_id, uint32_t pd,
    uint32_t prev_ctx, int32_t prev_res, uint32_t prev_len,
    QcomFastrpcMsg *out_msg)
{
    if (!l || !heap_va || !heap_pa || prev_len > FLIS_PREV_CAP || !out_msg) return -1;
    uint8_t *meta = heap_va + FLIS_META_OFF;
    for (uint32_t i = 0; i < QCOM_FASTRPC_PAGE_SIZE; ++i) meta[i] = 0;

    const uint32_t metalen = qcom_fastrpc_meta_size(4u);
    const uint32_t off0 = qcom_fastrpc_align_up(metalen, QCOM_FASTRPC_ALIGN);
    const uint32_t off2 = qcom_fastrpc_align_up(off0 + 16u, QCOM_FASTRPC_ALIGN);
    if (off2 + 16u > QCOM_FASTRPC_PAGE_SIZE) return -1;

    QcomFastrpcRemoteBuf *rpra = (QcomFastrpcRemoteBuf *)meta;
    QcomFastrpcInvokeBuf *list = (QcomFastrpcInvokeBuf *)(rpra + 4);
    QcomFastrpcPhyPage   *pgs  = (QcomFastrpcPhyPage *)(list + 4);

    const uint64_t iova_meta = qcom_fastrpc_iova(heap_pa + FLIS_META_OFF);
    const uint64_t iova_prev = qcom_fastrpc_iova(heap_pa + FLIS_PREV_OFF);
    const uint64_t iova_in   = qcom_fastrpc_iova(heap_pa + FLIS_IN_OFF);

    rpra[0].pv = off0;                          rpra[0].len = 16u;
    rpra[1].pv = prev_len ? FLIS_PREV_OFF : 0u; rpra[1].len = prev_len;
    rpra[2].pv = off2;                          rpra[2].len = 16u;
    rpra[3].pv = FLIS_IN_OFF;                   rpra[3].len = FLIS_IN_CAP;

    list[0].num = 1u; list[0].pgidx = 0u; pgs[0].addr = iova_meta; pgs[0].size = QCOM_FASTRPC_PAGE_SIZE;
    if (prev_len > 0u) {
        const uint32_t prev_pg_sz = qcom_fastrpc_align_up(prev_len, QCOM_FASTRPC_PAGE_SIZE);
        list[1].num = 1u; list[1].pgidx = 1u; pgs[1].addr = iova_prev; pgs[1].size = prev_pg_sz;
    } else {
        list[1].num = 0u; list[1].pgidx = 1u; pgs[1].addr = 0; pgs[1].size = 0;
    }
    list[2].num = 1u; list[2].pgidx = 2u; pgs[2].addr = iova_meta; pgs[2].size = QCOM_FASTRPC_PAGE_SIZE;
    list[3].num = 1u; list[3].pgidx = 3u; pgs[3].addr = iova_in;   pgs[3].size = FLIS_IN_CAP;

    uint32_t *prim_in = (uint32_t *)(meta + off0);
    prim_in[0] = prev_ctx;
    prim_in[1] = (uint32_t)prev_res;
    prim_in[2] = prev_len;
    prim_in[3] = FLIS_IN_CAP;

    l->out0_off = off2;
    l->seq++;

    out_msg->client_id = client_id;
    out_msg->tid       = client_id;
    out_msg->ctx       = ((uint64_t)l->seq << 16) | (uint64_t)(pd & 0x3u);
    out_msg->handle    = 3u; /* built-in adsp_listener handle */
    out_msg->sc        = QCOM_FASTRPC_SCALARS(4u, 2u, 2u); /* mid=4 next2 */
    out_msg->addr      = iova_meta;
    out_msg->size      = QCOM_FASTRPC_PAGE_SIZE;
    return 0;
}

static inline int32_t qcom_flis_open_file(QcomFastrpcListener *l, const char *name, const char *mode, uint32_t *out_fd)
{
    uint32_t slot = FLIS_MAX_FILES;
    for (uint32_t i = 0; i < FLIS_MAX_FILES; ++i) {
        if (!l->files[i].used) { slot = i; break; }
    }
    if (slot == FLIS_MAX_FILES) return FLIS_AEE_EFILE;

    int is_write = 0;
    int trunc = 0;
    if (mode) {
        for (const char *m = mode; *m; ++m) {
            if (*m == 'w') { is_write = 1; trunc = 1; }
            else if (*m == 'a' || *m == '+') is_write = 1;
        }
    }

    uint8_t *buf = NULL;
    uint32_t len = 0;
    const int ok = (!trunc && l->read_cb && l->read_cb(l->cb_ctx, name, &buf, &len) == 0);
    if (!ok && is_write) {
        l->files[slot].used = 1u;
        l->files[slot].writable = 1u;
        l->files[slot].dirty = 0u;
        l->files[slot].data = NULL;
        l->files[slot].len = 0u;
        l->files[slot].cap = 0u;
        l->files[slot].pos = 0u;
        size_t n = 0;
        while (name[n] && n + 1u < sizeof(l->files[slot].path)) { l->files[slot].path[n] = name[n]; ++n; }
        l->files[slot].path[n] = 0;
        if (trunc && l->write_cb && l->files[slot].path[0]) {
            (void)l->write_cb(l->cb_ctx, l->files[slot].path, 0u, NULL, 0u);
        }
        *out_fd = slot + 1u;
        if (l->log_cb) l->log_cb(l->cb_ctx, "STD_OPEN_W", name, *out_fd, 0u);
        return FLIS_AEE_SUCCESS;
    }
    if (!ok) {
        if (l->log_cb) l->log_cb(l->cb_ctx, "STD_OPEN_MISS", name, 0u, 0u);
        return FLIS_AEE_EFILE;
    }

    l->files[slot].used = 1u;
    l->files[slot].writable = (uint8_t)is_write;
    l->files[slot].dirty = 0u;
    l->files[slot].data = buf;
    l->files[slot].len = len;
    l->files[slot].cap = len;
    l->files[slot].pos = 0u;
    size_t n = 0;
    while (name[n] && n + 1u < sizeof(l->files[slot].path)) { l->files[slot].path[n] = name[n]; ++n; }
    l->files[slot].path[n] = 0;
    *out_fd = slot + 1u;
    if (l->log_cb) l->log_cb(l->cb_ctx, "STD_OPEN_HIT", name, *out_fd, len);
    return FLIS_AEE_SUCCESS;
}

static inline int32_t qcom_flis_dispatch(
    QcomFastrpcListener *l, uint8_t *heap_va,
    uint32_t handle, uint32_t sc, uint32_t in_req_len,
    uint32_t *out_prev_len)
{
    *out_prev_len = 0u;
    const uint32_t mid     = (sc >> 24) & 0x1fu;
    const uint32_t inbufs  = (sc >> 16) & 0xffu;
    const uint32_t outbufs = (sc >> 8)  & 0xffu;
    if (inbufs + outbufs > FLIS_MAX_ARGS || in_req_len > FLIS_IN_CAP) {
        return FLIS_AEE_EBADPARM;
    }

    uint8_t *in_base = heap_va + FLIS_IN_OFF;
    uint32_t cur = 0;
    FlisArg args[FLIS_MAX_ARGS];
    for (uint32_t i = 0; i < FLIS_MAX_ARGS; ++i) { args[i].pv = NULL; args[i].len = 0; }

    for (uint32_t i = 0; i < inbufs; ++i) {
        if (cur + 4u > in_req_len) return FLIS_AEE_EBADPARM;
        const uint32_t blen = qcom_flis_r32(in_base + cur);
        cur += 4u;
        args[i].len = blen;
        if (blen > 0u) {
            cur = (cur + 7u) & ~7u;
            if (cur + blen > in_req_len) return FLIS_AEE_EBADPARM;
            args[i].pv = in_base + cur;
            cur += blen;
        }
    }
    for (uint32_t j = 0; j < outbufs; ++j) {
        if (cur + 4u > in_req_len) return FLIS_AEE_EBADPARM;
        args[inbufs + j].len = qcom_flis_r32(in_base + cur);
        cur += 4u;
    }

    uint8_t *out_base = heap_va + FLIS_PREV_OFF;
    uint32_t ocs = 0;
    for (uint32_t j = 0; j < outbufs; ++j) {
        const uint32_t blen = args[inbufs + j].len;
        if (ocs + 4u > FLIS_PREV_CAP) return FLIS_AEE_EBADPARM;
        qcom_flis_w32(out_base + ocs, blen);
        ocs += 4u;
        if (blen > 0u) {
            ocs = (ocs + 7u) & ~7u;
            if (ocs + blen > FLIS_PREV_CAP) return FLIS_AEE_EBADPARM;
            args[inbufs + j].pv = out_base + ocs;
            for (uint32_t k = 0; k < blen; ++k) out_base[ocs + k] = 0;
            ocs += blen;
        }
    }
    *out_prev_len = ocs;
    l->calls++;

    if (handle == FLIS_H_REMOTECTL) {
        if (mid == 0u && inbufs == 2u && outbufs == 2u && qcom_flis_is_cstr(&args[1]) && args[2].pv && args[2].len >= 8u) {
            const char *mod = (const char *)args[1].pv;
            uint32_t oh = 0, dlerr = 0;
            if (qcom_flis_streq(mod, "apps_std")) {
                oh = FLIS_H_APPS_STD;
            } else if (qcom_flis_streq(mod, "adspmsgd_apps")) {
                oh = FLIS_H_ADSPMSGD;
            } else {
                dlerr = (uint32_t)FLIS_AEE_ENOSUCH;
            }
            qcom_flis_w32(args[2].pv + 0, oh);
            qcom_flis_w32(args[2].pv + 4, dlerr);
            if (l->log_cb) l->log_cb(l->cb_ctx, "RCTL_OPEN", mod, oh, dlerr);
            return FLIS_AEE_SUCCESS;
        }
        if (mid == 1u && outbufs >= 1u && args[inbufs].pv && args[inbufs].len >= 4u) {
            qcom_flis_w32(args[inbufs].pv, 0u);
            return FLIS_AEE_SUCCESS;
        }
        return FLIS_AEE_EUNSUP;
    }

    if (handle == FLIS_H_ADSPMSGD) {
        return FLIS_AEE_SUCCESS;
    }

    if (handle == FLIS_H_APPS_STD) {
        switch (mid) {
        case 0u: /* apps_std_fopen(name, mode, &fd) */
            if (inbufs == 3u && outbufs == 1u && qcom_flis_is_cstr(&args[1]) && qcom_flis_is_cstr(&args[2]) &&
                args[3].pv && args[3].len >= 4u) {
                uint32_t fd = 0;
                const int32_t rc = qcom_flis_open_file(l, (const char *)args[1].pv, (const char *)args[2].pv, &fd);
                qcom_flis_w32(args[3].pv, fd);
                return rc;
            }
            return FLIS_AEE_EBADPARM;

        case 19u: /* apps_std_fopen_with_env(env, delim, name, mode, &fd) */
            if (inbufs == 5u && outbufs == 1u && qcom_flis_is_cstr(&args[3]) && qcom_flis_is_cstr(&args[4]) &&
                args[5].pv && args[5].len >= 4u) {
                uint32_t fd = 0;
                const int32_t rc = qcom_flis_open_file(l, (const char *)args[3].pv, (const char *)args[4].pv, &fd);
                qcom_flis_w32(args[5].pv, fd);
                return rc;
            }
            return FLIS_AEE_EBADPARM;

        case 2u:  /* fflush */
        case 14u: /* clearerr */
        case 17u: /* setenv */
        case 18u: /* unsetenv */
        case 23u: /* fsync */
        case 24u: /* fremove */
        case 29u: /* mkdir */
        case 30u: /* rmdir */
            return FLIS_AEE_SUCCESS;

        case 20u: /* apps_std_fgets(fd, buf, bufLen, &bEOF) */
            if (inbufs == 1u && outbufs == 2u && args[0].pv && args[0].len >= 8u && args[1].pv && args[1].len >= 4u) {
                const uint32_t fd = qcom_flis_r32(args[0].pv + 0);
                uint32_t cap = qcom_flis_r32(args[0].pv + 4);
                if (fd < 1u || fd > FLIS_MAX_FILES || !l->files[fd - 1u].used) return FLIS_AEE_EFILE;
                FlisFile *f = &l->files[fd - 1u];
                if (cap > args[2].len) cap = args[2].len;
                if (!f->data || f->pos >= f->len || cap == 0u) {
                    if (args[2].pv && cap > 0u) args[2].pv[0] = 0;
                    qcom_flis_w32(args[1].pv, 1u);
                    return FLIS_AEE_SUCCESS;
                }
                uint32_t n = 0;
                while (f->pos < f->len && n + 1u < cap) {
                    const uint8_t ch = f->data[f->pos++];
                    if (args[2].pv) args[2].pv[n] = ch;
                    ++n;
                    if (ch == '\n') break;
                }
                if (args[2].pv) args[2].pv[n] = 0;
                qcom_flis_w32(args[1].pv, 0u);
                return FLIS_AEE_SUCCESS;
            }
            return FLIS_AEE_EBADPARM;

        case 3u: /* fclose(fd) */
            if (inbufs >= 1u && args[0].pv && args[0].len >= 4u) {
                const uint32_t fd = qcom_flis_r32(args[0].pv);
                if (fd >= 1u && fd <= FLIS_MAX_FILES && l->files[fd - 1u].used) {
                    FlisFile *f = &l->files[fd - 1u];
                    if (f->data && l->free_cb) l->free_cb(l->cb_ctx, f->data);
                    f->data = NULL;
                    f->used = 0;
                    f->dirty = 0;
                    f->path[0] = 0;
                }
                return FLIS_AEE_SUCCESS;
            }
            return FLIS_AEE_EBADPARM;

        case 4u: /* fread(fd, buf, bufLen, &bytesRead, &bEOF) */
            if (inbufs == 1u && outbufs == 2u && args[0].pv && args[0].len >= 8u && args[1].pv && args[1].len >= 8u) {
                const uint32_t fd = qcom_flis_r32(args[0].pv + 0);
                const uint32_t req = qcom_flis_r32(args[0].pv + 4);
                if (fd < 1u || fd > FLIS_MAX_FILES || !l->files[fd - 1u].used) return FLIS_AEE_EFILE;
                FlisFile *f = &l->files[fd - 1u];
                const uint32_t rem = (f->pos < f->len) ? (f->len - f->pos) : 0u;
                uint32_t n = (req < rem) ? req : rem;
                if (n > args[2].len) n = args[2].len;
                if (n > 0u && f->data && args[2].pv) {
                    for (uint32_t i = 0; i < n; ++i) args[2].pv[i] = f->data[f->pos + i];
                }
                f->pos += n;
                const uint32_t eof = (f->pos >= f->len && n < req) ? 1u : 0u;
                qcom_flis_w32(args[1].pv + 0, n);
                qcom_flis_w32(args[1].pv + 4, eof);
                return FLIS_AEE_SUCCESS;
            }
            return FLIS_AEE_EBADPARM;

        case 5u: /* fwrite(fd, buf, bufLen, &bytesWritten, &bEOF) */
            if (inbufs == 2u && outbufs == 1u && args[0].pv && args[0].len >= 8u && args[2].pv && args[2].len >= 8u) {
                const uint32_t fd = qcom_flis_r32(args[0].pv + 0);
                const uint32_t req = qcom_flis_r32(args[0].pv + 4);
                const uint32_t wlen = (req <= args[1].len) ? req : args[1].len;
                if (fd >= 1u && fd <= FLIS_MAX_FILES && l->files[fd - 1u].used && l->files[fd - 1u].writable &&
                    l->write_cb && args[1].pv && l->files[fd - 1u].path[0]) {
                    if (wlen > 0u) {
                        (void)l->write_cb(l->cb_ctx, l->files[fd - 1u].path, l->files[fd - 1u].pos, args[1].pv, wlen);
                    }
                    l->files[fd - 1u].pos += wlen;
                    if (l->files[fd - 1u].pos > l->files[fd - 1u].len) l->files[fd - 1u].len = l->files[fd - 1u].pos;
                }
                qcom_flis_w32(args[2].pv + 0, req);
                qcom_flis_w32(args[2].pv + 4, 0u);
                return FLIS_AEE_SUCCESS;
            }
            return FLIS_AEE_EBADPARM;

        case 8u: /* ftell(fd, &pos) */
            if (inbufs == 1u && outbufs == 1u && args[0].pv && args[1].pv && args[1].len >= 4u) {
                const uint32_t fd = qcom_flis_r32(args[0].pv);
                const uint32_t pos = (fd >= 1u && fd <= FLIS_MAX_FILES && l->files[fd - 1u].used) ? l->files[fd - 1u].pos : 0u;
                qcom_flis_w32(args[1].pv, pos);
                return FLIS_AEE_SUCCESS;
            }
            return FLIS_AEE_EBADPARM;

        case 9u: /* fseek(fd, off, whence) */
            if (inbufs == 1u && args[0].pv && args[0].len >= 12u) {
                const uint32_t fd = qcom_flis_r32(args[0].pv + 0);
                const int32_t off = (int32_t)qcom_flis_r32(args[0].pv + 4);
                const uint32_t wh = qcom_flis_r32(args[0].pv + 8);
                if (fd < 1u || fd > FLIS_MAX_FILES || !l->files[fd - 1u].used) return FLIS_AEE_EFILE;
                FlisFile *f = &l->files[fd - 1u];
                int64_t np = (wh == 0u) ? (int64_t)off : (wh == 1u) ? ((int64_t)f->pos + off) : ((int64_t)f->len + off);
                if (np < 0) np = 0;
                if (np > (int64_t)f->len) np = (int64_t)f->len;
                f->pos = (uint32_t)np;
                return FLIS_AEE_SUCCESS;
            }
            return FLIS_AEE_EBADPARM;

        case 10u: /* flen(fd, &len64) */
            if (inbufs == 1u && outbufs == 1u && args[0].pv && args[1].pv && args[1].len >= 8u) {
                const uint32_t fd = qcom_flis_r32(args[0].pv);
                if (fd < 1u || fd > FLIS_MAX_FILES || !l->files[fd - 1u].used) return FLIS_AEE_EFILE;
                qcom_flis_w64(args[1].pv, (uint64_t)l->files[fd - 1u].len);
                return FLIS_AEE_SUCCESS;
            }
            return FLIS_AEE_EBADPARM;

        case 11u: /* rewind */
            if (inbufs == 1u && args[0].pv && args[0].len >= 4u) {
                const uint32_t fd = qcom_flis_r32(args[0].pv);
                if (fd >= 1u && fd <= FLIS_MAX_FILES && l->files[fd - 1u].used) l->files[fd - 1u].pos = 0;
                return FLIS_AEE_SUCCESS;
            }
            return FLIS_AEE_EBADPARM;

        case 12u: /* feof */
        case 13u: /* ferror */
            if (outbufs >= 1u && args[inbufs].pv && args[inbufs].len >= 4u) {
                qcom_flis_w32(args[inbufs].pv, 0u);
            }
            return FLIS_AEE_SUCCESS;

        case 15u: /* print_string */
            if (inbufs >= 2u && qcom_flis_is_cstr(&args[1]) && l->log_cb) {
                l->log_cb(l->cb_ctx, "DSP_PRINT", (const char *)args[1].pv, 0u, 0u);
            }
            return FLIS_AEE_SUCCESS;

        case 16u: /* getenv(name, val, valLen, &valLenReq) */
            if (inbufs == 2u && outbufs == 2u && qcom_flis_is_cstr(&args[1]) && args[2].pv && args[2].len >= 4u) {
                const char *en = (const char *)args[1].pv;
                if (l->log_cb) l->log_cb(l->cb_ctx, "STD_GETENV", en, 0u, 0u);
                if (qcom_flis_streq(en, "ADSP_LIBRARY_PATH") || qcom_flis_streq(en, "DSP_LIBRARY_PATH")) {
                    static const char kPath[] QCOM_FLIS_DC = "/vendor/dsp/adsp;/vendor/etc/sensors/config;/mnt/vendor/persist/sensors/registry/registry";
                    const uint32_t plen = (uint32_t)sizeof(kPath);
                    qcom_flis_w32(args[2].pv, plen);
                    if (args[3].pv && args[3].len >= plen) {
                        for (uint32_t i = 0; i < plen; ++i) args[3].pv[i] = (uint8_t)kPath[i];
                    }
                    return FLIS_AEE_SUCCESS;
                }
                qcom_flis_w32(args[2].pv, 0u);
                return FLIS_AEE_ENOSUCH;
            }
            return FLIS_AEE_EBADPARM;

        case 22u: /* fileExists(path, &exists) */
            if (inbufs == 2u && outbufs == 1u && qcom_flis_is_cstr(&args[1]) && args[2].pv && args[2].len >= 1u) {
                int is_dir = 0; uint64_t fsz = 0;
                const int ex = (l->stat_cb && l->stat_cb(l->cb_ctx, (const char *)args[1].pv, &is_dir, &fsz) == 0);
                args[2].pv[0] = ex ? 1u : 0u;
                return FLIS_AEE_SUCCESS;
            }
            return FLIS_AEE_EBADPARM;

        case 26u: /* apps_std_opendir(name, &dir) */
            if (inbufs == 2u && outbufs == 1u && qcom_flis_is_cstr(&args[1]) && args[2].pv && args[2].len >= 8u) {
                uint32_t slot = FLIS_MAX_DIRS;
                for (uint32_t i = 0; i < FLIS_MAX_DIRS; ++i) {
                    if (!l->dirs[i].used) { slot = i; break; }
                }
                if (slot == FLIS_MAX_DIRS) return 24; /* EMFILE */
                const char *dname = (const char *)args[1].pv;
                uint8_t *nbuf = NULL; uint32_t nlen = 0;
                if (!l->list_dir_cb || l->list_dir_cb(l->cb_ctx, dname, &nbuf, &nlen) != 0) {
                    if (l->log_cb) l->log_cb(l->cb_ctx, "STD_OPENDIR_MISS", dname, 0u, 0u);
                    return 2; /* ENOENT */
                }
                l->dirs[slot].used = 1u;
                l->dirs[slot].names = nbuf;
                l->dirs[slot].len = nlen;
                l->dirs[slot].pos = 0u;
                l->dirs[slot].idx = 0u;
                qcom_flis_w64(args[2].pv, (uint64_t)(slot + 1u));
                if (l->log_cb) l->log_cb(l->cb_ctx, "STD_OPENDIR_HIT", dname, slot + 1u, nlen);
                return FLIS_AEE_SUCCESS;
            }
            return FLIS_AEE_EBADPARM;

        case 27u: /* apps_std_closedir(&dir) */
            if (inbufs == 1u && args[0].pv && args[0].len >= 8u) {
                const uint64_t dh = qcom_flis_r64(args[0].pv);
                if (dh >= 1ull && dh <= FLIS_MAX_DIRS && l->dirs[dh - 1u].used) {
                    if (l->dirs[dh - 1u].names && l->free_cb) l->free_cb(l->cb_ctx, l->dirs[dh - 1u].names);
                    l->dirs[dh - 1u].names = NULL;
                    l->dirs[dh - 1u].used = 0;
                }
                return FLIS_AEE_SUCCESS;
            }
            return FLIS_AEE_EBADPARM;

        case 28u: /* apps_std_readdir(&dir, &dirent[260], &bEOF[4]) */
            if (inbufs == 1u && outbufs == 1u && args[0].pv && args[0].len >= 8u && args[1].pv && args[1].len >= 264u) {
                const uint64_t dh = qcom_flis_r64(args[0].pv);
                if (dh < 1ull || dh > FLIS_MAX_DIRS || !l->dirs[dh - 1u].used) return 22; /* EINVAL */
                FlisDir *d = &l->dirs[dh - 1u];
                if (!d->names || d->pos >= d->len) {
                    qcom_flis_w32(args[1].pv + 260, 1u);
                    return FLIS_AEE_SUCCESS;
                }
                d->idx++;
                qcom_flis_w32(args[1].pv + 0, d->idx);
                uint32_t k = 0;
                while (d->pos < d->len && d->names[d->pos] != 0) {
                    if (k < 254u) args[1].pv[4u + k++] = d->names[d->pos];
                    d->pos++;
                }
                args[1].pv[4u + k] = 0;
                if (d->pos < d->len && d->names[d->pos] == 0) d->pos++;
                qcom_flis_w32(args[1].pv + 260, 0u);
                return FLIS_AEE_SUCCESS;
            }
            return FLIS_AEE_EBADPARM;

        case 31u: /* Extended method table */
            if (inbufs >= 1u && args[0].pv && args[0].len >= 4u) {
                const uint32_t sub = qcom_flis_r32(args[0].pv);
                if (sub == 31u && inbufs == 2u && outbufs == 1u && qcom_flis_is_cstr(&args[1]) &&
                    args[2].pv && args[2].len >= 96u) {
                    const char *spath = (const char *)args[1].pv;
                    int is_dir = 0; uint64_t fsz = 0;
                    if (!l->stat_cb || l->stat_cb(l->cb_ctx, spath, &is_dir, &fsz) != 0) {
                        if (l->log_cb) l->log_cb(l->cb_ctx, "STD_STAT_MISS", spath, 0u, 0u);
                        return FLIS_AEE_EFILE;
                    }
                    uint8_t *st = args[2].pv;
                    qcom_flis_w64(st + 0,  0ull);
                    qcom_flis_w64(st + 8,  1ull);
                    qcom_flis_w64(st + 16, 1ull);
                    qcom_flis_w32(st + 24, is_dir ? 0x41edu : 0x81a4u);
                    qcom_flis_w32(st + 28, 1u);
                    qcom_flis_w64(st + 32, 0ull);
                    qcom_flis_w64(st + 40, fsz);
                    qcom_flis_w64(st + 48, 1230768000ull);
                    qcom_flis_w64(st + 64, 1230768000ull);
                    qcom_flis_w64(st + 80, 1230768000ull);
                    if (l->log_cb) l->log_cb(l->cb_ctx, "STD_STAT_HIT", spath, is_dir ? 1u : 0u, (uint32_t)fsz);
                    return FLIS_AEE_SUCCESS;
                }
                if (sub == 32u || sub == 33u) return FLIS_AEE_SUCCESS; /* ftrunc / frename */
                if (l->log_cb) l->log_cb(l->cb_ctx, "STD_EXT_UNSUP", "", sub, sc);
                return FLIS_AEE_EUNSUP;
            }
            return FLIS_AEE_EBADPARM;

        default:
            if (l->log_cb) l->log_cb(l->cb_ctx, "STD_UNSUP", "", mid, sc);
            return FLIS_AEE_EUNSUP;
        }
    }

    if (l->log_cb) l->log_cb(l->cb_ctx, "RPC_UNSUP", "", handle, sc);
    return FLIS_AEE_EUNSUP;
}

#endif /* QCOM_FASTRPC_LISTENER_H */
