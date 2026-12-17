// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of the RPMB listener dispatcher (package/ShengRpmb.h) and the devauth session (package/ShengDevauth.h). The fake storage
// records every transfer's direction, frame count and first byte, hands out recognizable data, and can be told to fail the Nth
// transfer. The fake QTEE is the session's smc: it decodes every invocation itself, checks it against the call sequence, and answers
// by script, with callbacks on the session's local objects during the loader invocation.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ShengDevauth.h"
#include "../ShengRpmb.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

static uint32_t get32(const uint8_t *p, uint32_t off) {uint32_t v; memcpy(&v, p + off, 4); return v;}
static void put32(uint8_t *p, uint32_t off, uint32_t v) {memcpy(p + off, &v, 4);}
static int all_zero(const uint8_t *p, size_t n) {for (size_t i = 0; i < n; ++i) if (p[i]) return 0; return 1;}

struct xfer {int to_device; uint32_t frames; uint8_t first, last2[2]; int zero510;};
struct fake {
    uint32_t sectors, rel;
    int info_fails;
    unsigned fail_at;        /* 1-based transfer number that fails, 0 never */
    struct xfer log[64];
    unsigned n;
    uint8_t next_in;         /* first byte of the next SPI frame, incremented per frame */
};

static int fake_info(void *ctx, uint32_t *sectors, uint32_t *rel)
{
    struct fake *f = ctx;
    if (f->info_fails) return -5;
    *sectors = f->sectors;
    *rel = f->rel;
    return 0;
}

static int fake_transfer(void *ctx, int to_device, void *buf, uint32_t frames)
{
    struct fake *f = ctx;
    CHECK(f->n < 64);
    uint8_t *b = buf;
    struct xfer *x = &f->log[f->n++];
    x->to_device = to_device;
    x->frames = frames;
    x->first = b[0];
    x->last2[0] = b[510];
    x->last2[1] = b[511];
    x->zero510 = 1;
    for (unsigned i = 0; i < 510; ++i) if (b[i]) x->zero510 = 0;
    if (f->fail_at && f->n == f->fail_at) return -5;
    if (!to_device) for (uint32_t i = 0; i < frames; ++i) {memset(b + i * 512, 0, 512); b[i * 512] = f->next_in++;}
    return 0;
}

static struct sheng_rpmb_storage storage(struct fake *f) {return (struct sheng_rpmb_storage){f, fake_info, fake_transfer};}
static void fake_init(struct fake *f) {memset(f, 0, sizeof *f); f->sectors = 4096; f->rel = 2; f->next_in = 0x40;}

static uint8_t buf[SHENG_RPMB_BUF_LEN];

static void init_v1_v2(void)
{
    struct fake f; fake_init(&f);
    struct sheng_rpmb_storage st = storage(&f);
    struct sheng_rpmb_stats s = {0};
    memset(buf, 0xee, sizeof buf);
    put32(buf, 0, 0x101); put32(buf, 4, 1);
    CHECK(sheng_rpmb_dispatch(&st, buf, sizeof buf, &s) == 0);
    CHECK(get32(buf, 0) == 0x101 && get32(buf, 4) == 1 && get32(buf, 8) == 0 && get32(buf, 12) == 4096 && get32(buf, 16) == 2);
    CHECK(buf[20] == 0xee);   /* v1 response is exactly 20 bytes */
    memset(buf, 0xee, sizeof buf);
    put32(buf, 0, 0x101); put32(buf, 4, 2);
    CHECK(sheng_rpmb_dispatch(&st, buf, sizeof buf, &s) == 0);
    CHECK(get32(buf, 4) == 2 && get32(buf, 8) == 0 && get32(buf, 12) == 4096 && get32(buf, 16) == 2 && get32(buf, 20) == 9);
    CHECK(get32(buf, 24) == 0 && get32(buf, 36) == 0 && buf[40] == 0xee);
    CHECK(s.inits == 2 && s.errors == 0 && s.last_cmd == 0x101 && s.last_status == 0);
    f.info_fails = 1;
    put32(buf, 0, 0x101); put32(buf, 4, 2);
    CHECK(sheng_rpmb_dispatch(&st, buf, sizeof buf, &s) == 0);
    CHECK((int32_t)get32(buf, 8) == -1 && get32(buf, 12) == 0 && get32(buf, 16) == 0);
    CHECK(get32(buf, 20) == 0x7fffffffu);
    CHECK(s.inits == 3 && s.errors == 1 && s.last_status == -1);
    f.info_fails = 0;
    memset(buf, 0xee, sizeof buf);
    put32(buf, 0, 0x101); put32(buf, 4, 0);   /* version 0 is refused with a v1-shaped response */
    CHECK(sheng_rpmb_dispatch(&st, buf, sizeof buf, &s) == 0);
    CHECK(get32(buf, 4) == 1 && (int32_t)get32(buf, 8) == -1 && get32(buf, 12) == 0 && buf[20] == 0xee);
    CHECK(s.errors == 2 && f.n == 0);
}

static void read_req(uint8_t *b, uint32_t num, uint32_t off, uint32_t rel)
{
    memset(b, 0, 24);
    put32(b, 0, 0x102); put32(b, 4, num); put32(b, 8, 0); put32(b, 12, off); put32(b, 16, 1); put32(b, 20, rel);
}

static void read_in_batches(void)
{
    struct fake f; fake_init(&f);
    struct sheng_rpmb_storage st = storage(&f);
    struct sheng_rpmb_stats s = {0};
    memset(buf, 0, sizeof buf);
    read_req(buf, 5, 1024, 2);
    for (unsigned i = 0; i < 3; ++i) buf[1024 + i * 512] = (uint8_t)(0x10 + i);   /* one request frame per batch */
    CHECK(sheng_rpmb_dispatch(&st, buf, sizeof buf, &s) == 0);
    CHECK(f.n == 6);
    static const uint32_t spi[3] = {2, 2, 1};
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(f.log[2 * i].to_device == 1 && f.log[2 * i].frames == 1 && f.log[2 * i].first == 0x10 + i);
        CHECK(f.log[2 * i + 1].to_device == 0 && f.log[2 * i + 1].frames == spi[i]);
    }
    CHECK(get32(buf, 0) == 0x102 && get32(buf, 4) == 0 && get32(buf, 8) == 5 * 512 && get32(buf, 12) == 20 && get32(buf, 16) == 1);
    for (unsigned i = 0; i < 5; ++i) CHECK(buf[20 + i * 512] == 0x40 + i);
    CHECK(s.reads == 1 && s.errors == 0 && s.last_cmd == 0x102);
}

static void read_overlapping_request(void)
{
    /* The request frames sit inside the response data region; later batches' frames must survive the earlier responses. */
    struct fake f; fake_init(&f);
    struct sheng_rpmb_storage st = storage(&f);
    struct sheng_rpmb_stats s = {0};
    memset(buf, 0, sizeof buf);
    read_req(buf, 4, 24, 2);
    buf[24] = 0x21; buf[24 + 512] = 0x22;
    CHECK(sheng_rpmb_dispatch(&st, buf, sizeof buf, &s) == 0);
    CHECK(f.n == 4 && f.log[0].first == 0x21 && f.log[2].first == 0x22);
    CHECK(get32(buf, 4) == 0 && get32(buf, 8) == 4 * 512);
    for (unsigned i = 0; i < 4; ++i) CHECK(buf[20 + i * 512] == 0x40 + i);
    /* A single batch needs no cache: the SPO is done before the SPI overwrites its frame. */
    fake_init(&f);
    memset(buf, 0, sizeof buf);
    read_req(buf, 2, 24, 2);
    buf[24] = 0x23;
    CHECK(sheng_rpmb_dispatch(&st, buf, sizeof buf, &s) == 0);
    CHECK(f.n == 2 && f.log[0].first == 0x23 && f.log[1].frames == 2);
    CHECK(get32(buf, 4) == 0 && get32(buf, 8) == 2 * 512 && buf[20] == 0x40 && buf[20 + 512] == 0x41);
}

static void read_full_buffer(void)
{
    /* The largest in-bounds read: 39 sectors, 20 batches, request frames overlapping the response area. */
    struct fake f; fake_init(&f);
    struct sheng_rpmb_storage st = storage(&f);
    struct sheng_rpmb_stats s = {0};
    memset(buf, 0, sizeof buf);
    read_req(buf, 39, 24, 2);
    for (unsigned i = 0; i < 20; ++i) buf[24 + i * 512] = (uint8_t)(0x80 + i);
    CHECK(sheng_rpmb_dispatch(&st, buf, sizeof buf, &s) == 0);
    CHECK(f.n == 40 && s.errors == 0);
    unsigned done = 0;
    for (unsigned i = 0; i < 20; ++i) {
        uint32_t n = i < 19 ? 2 : 1;
        CHECK(f.log[2 * i].to_device == 1 && f.log[2 * i].frames == 1 && f.log[2 * i].first == 0x80 + i);
        CHECK(f.log[2 * i + 1].to_device == 0 && f.log[2 * i + 1].frames == n);
        done += n;
    }
    CHECK(done == 39 && get32(buf, 4) == 0 && get32(buf, 8) == 39 * 512 && get32(buf, 12) == 20);
    for (unsigned i = 0; i < 39; ++i) CHECK(buf[20 + i * 512] == 0x40 + i);
}

static void write_in_batches(void)
{
    struct fake f; fake_init(&f);
    struct sheng_rpmb_storage st = storage(&f);
    struct sheng_rpmb_stats s = {0};
    memset(buf, 0, sizeof buf);
    put32(buf, 0, 0x103); put32(buf, 4, 3); put32(buf, 8, 3 * 512); put32(buf, 12, 2048); put32(buf, 16, 1); put32(buf, 20, 2);
    buf[2048] = 0x31; buf[2048 + 2 * 512] = 0x32;
    CHECK(sheng_rpmb_dispatch(&st, buf, sizeof buf, &s) == 0);
    CHECK(f.n == 6);
    static const uint32_t spo[2] = {2, 1};
    for (unsigned i = 0; i < 2; ++i) {
        struct xfer *x = &f.log[3 * i];
        CHECK(x[0].to_device == 1 && x[0].frames == spo[i] && x[0].first == 0x31 + i);
        CHECK(x[1].to_device == 1 && x[1].frames == 1 && x[1].first == 0 && x[1].zero510 && x[1].last2[0] == 0x00 && x[1].last2[1] == 0x05);
        CHECK(x[2].to_device == 0 && x[2].frames == 1);
    }
    CHECK(get32(buf, 0) == 0x103 && get32(buf, 4) == 0 && get32(buf, 8) == 512 && get32(buf, 12) == 20 && get32(buf, 16) == 1);
    CHECK(buf[20] == 0x41);   /* the second (last) result frame */
    CHECK(s.writes == 1 && s.errors == 0);
}

static void partition(void)
{
    struct fake f; fake_init(&f);
    struct sheng_rpmb_storage st = storage(&f);
    struct sheng_rpmb_stats s = {0};
    memset(buf, 0, sizeof buf);
    put32(buf, 0, 0x104); put32(buf, 4, 0x100); put32(buf, 8, 0);
    CHECK(sheng_rpmb_dispatch(&st, buf, sizeof buf, &s) == 0);
    CHECK(get32(buf, 0) == 0x104 && (int32_t)get32(buf, 4) == -1 && get32(buf, 8) == 0 && get32(buf, 12) == 16);
    CHECK(s.partitions == 1 && f.n == 0);
}

static void oversized_refused(void)
{
    struct fake f; fake_init(&f);
    struct sheng_rpmb_storage st = storage(&f);
    struct sheng_rpmb_stats s = {0};
    /* read: offset out of range, offset+batches overflow u32, too many sectors, zero sectors */
    static const uint32_t rd[][2] = {{4, 20040}, {4, 0xfffffe00u}, {80, 24}, {0, 24}, {4, 23}};
    for (unsigned i = 0; i < sizeof rd / sizeof rd[0]; ++i) {
        memset(buf, 0, sizeof buf);
        read_req(buf, rd[i][0], rd[i][1], 2);
        CHECK(sheng_rpmb_dispatch(&st, buf, sizeof buf, &s) == 0);
        CHECK((int32_t)get32(buf, 4) == -1 && get32(buf, 8) == 0);
    }
    /* write: same, plus rel_wr_count 0 and above the device's */
    static const uint32_t wr[][3] = {{3, 20040, 2}, {3, 0xfffffe00u, 2}, {0xffffffffu, 24, 2}, {0, 24, 2}, {3, 24, 0}, {3, 24, 3}, {39, 4096, 2}, {3, 23, 2}};
    for (unsigned i = 0; i < sizeof wr / sizeof wr[0]; ++i) {
        memset(buf, 0, sizeof buf);
        put32(buf, 0, 0x103); put32(buf, 4, wr[i][0]); put32(buf, 12, wr[i][1]); put32(buf, 20, wr[i][2]);
        CHECK(sheng_rpmb_dispatch(&st, buf, sizeof buf, &s) == 0);
        CHECK((int32_t)get32(buf, 4) == -1);
    }
    CHECK(f.n == 0);
    CHECK(s.errors == 5 + 8);
    /* a buffer shorter than TZ_MAX_BUF_LEN, an unknown command */
    put32(buf, 0, 0x101); put32(buf, 4, 1);
    CHECK(sheng_rpmb_dispatch(&st, buf, SHENG_RPMB_BUF_LEN - 1, &s) == -1);
    put32(buf, 0, 0x105);
    CHECK(sheng_rpmb_dispatch(&st, buf, sizeof buf, &s) == -1);
    CHECK(f.n == 0 && s.inits == 0 && s.last_status == -1);
}

static void storage_failure_is_status(void)
{
    struct fake f; fake_init(&f);
    f.fail_at = 4;           /* the SPI of the second read batch */
    struct sheng_rpmb_storage st = storage(&f);
    struct sheng_rpmb_stats s = {0};
    memset(buf, 0, sizeof buf);
    read_req(buf, 5, 1024, 2);
    CHECK(sheng_rpmb_dispatch(&st, buf, sizeof buf, &s) == 0);
    CHECK((int32_t)get32(buf, 4) != 0 && get32(buf, 8) == 0 && f.n == 4);
    CHECK(s.errors == 1 && s.last_status != 0);
    fake_init(&f); f.fail_at = 5;   /* the result SPI of the second write batch */
    memset(buf, 0, sizeof buf);
    put32(buf, 0, 0x103); put32(buf, 4, 3); put32(buf, 12, 2048); put32(buf, 20, 2);
    CHECK(sheng_rpmb_dispatch(&st, buf, sizeof buf, &s) == 0);
    CHECK((int32_t)get32(buf, 4) != 0 && f.n == 5 && s.errors == 2);
}

/* ---- The devauth session ---- */

enum {CLIENT_ENV = 0x11, REGISTER = 0x22, LOADER = 0x33, APP = 0x44};   /* object ids the fake QTEE hands out */
#define RPMB_PA 0x0000000abcdef000ull

static const uint8_t uid0[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};
static const uint8_t challenge0[16] = {0xc0, 0xc1, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xcb, 0xcc, 0xcd, 0xce, 0xcf};
static const uint8_t token0[16] = {0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x7b, 0x7c, 0x7d, 0x7e, 0x7f};
static const uint8_t elf0[37] = {0x7f, 'E', 'L', 'F', 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0xb7, 0, 1, 0, 0, 0, 0x5a};
/* MAP_REGION's answer: {u64 pa, u64 len, u32 perms = 6}, packed, little-endian; the listener memory is 24 KiB. */
static const uint8_t mapping_want[20] = {0x00, 0xf0, 0xde, 0xbc, 0x0a, 0, 0, 0, 0x00, 0x60, 0, 0, 0, 0, 0, 0, 6, 0, 0, 0};

static uint8_t rpmb_mem[24576];
static struct fake rpmb_dev;
static struct sheng_devauth dv;

/* The 0x2020 request for uid0 and challenge0, from literals. */
static void expected_request(uint8_t req[128])
{
    memset(req, 0, 128);
    memcpy(req, "\x01\x00\x00\x00\x20\x20\x00\x00", 8);
    memcpy(req + 12, "000102030405060708090A0B0C0D0E0F", 32);
    memcpy(req + 44, "00000002", 8);
    memcpy(req + 52, challenge0, 16);
}

/* An invocation as QTEE reads it: header, argument table, and payloads packed 8-byte aligned in argument order. */
struct msg {uint32_t cxt, op, counts; unsigned n, nt[4]; uint32_t w0[QTEE_MAX_ARGS], w1[QTEE_MAX_ARGS];};

static struct {
    _Alignas(8) uint8_t in[2048];
    _Alignas(8) uint8_t out[1024];
    unsigned invokes;                         /* INVOKEs seen; the 1-based number of an invoke is the step it stands for */
    uint32_t log[16][3];                      /* cxt, op, counts of each invoke */
    int callbacks;                            /* run the callback scripts during the loader and token invokes */
    unsigned phase;                           /* callback in flight, 0 none */
    unsigned fail_at, scm_fail_at, null_oo_at; /* invoke whose result is fail_result / whose smc fails / whose OO is NULL */
    int32_t fail_result;
    int scm_err;
    uint32_t ta_status;                       /* le32 at rsp_out[0..3] */
    uint32_t rsp_size;                        /* rsp_out bytes the token invoke reports, 0 for all 128 */
    uint8_t map[20];
    uint32_t map_size, map_io, map_oo, map_tail;   /* map_tail: OB bytes 20..23 as QTEE reads them */
    unsigned map_at;                          /* invoke during which a MAP_REGION alone is called back, 0 none */
    uint32_t map_ob;                          /* the OB size that MAP_REGION gives */
    int32_t probe_result;                     /* QTEE's result for the probe registration */
    int probe_seen;
    int32_t map_result;
    int listener_checked, sleep_checked, refused_checked, mem_refused_checked, release_checked;
    unsigned token_reads;                     /* RPMB reads served during token invokes */
    uint32_t sleeps[8];
    unsigned nsleeps;
} fq;

static void decode_invoke(struct msg *m)
{
    const uint8_t *in = fq.in;
    m->cxt = get32(in, 0), m->op = get32(in, 4), m->counts = get32(in, 8), m->n = 0;
    CHECK(m->counts >> 16 == 0);
    for (unsigned t = 0; t < 4; ++t) m->nt[t] = m->counts >> (4 * t) & 0xf, m->n += m->nt[t];
    CHECK(m->n <= QTEE_MAX_ARGS && 12 + 8 * m->n <= sizeof fq.in);
    uint32_t next = (12 + 8 * m->n + 7) & ~7u;
    for (unsigned i = 0; i < m->n; ++i) {
        m->w0[i] = get32(in, 12 + 8 * i), m->w1[i] = get32(in, 16 + 8 * i);
        if (i < m->nt[0] + m->nt[1]) {
            CHECK(m->w0[i] == next && (uint64_t)m->w0[i] + m->w1[i] <= sizeof fq.in);
            next = m->w0[i] + ((m->w1[i] + 7) & ~7u);
        }
    }
}

static const uint8_t *ib_at(const struct msg *m, unsigned k) {return fq.in + m->w0[k];}
static uint32_t ib32(const struct msg *m, unsigned k) {CHECK(m->w1[k] == 4); return get32(fq.in, m->w0[k]);}
static uint32_t io_at(const struct msg *m, unsigned k) {return m->w0[m->nt[0] + m->nt[1] + k];}
static void set_ob(const struct msg *m, unsigned k, const void *data, uint32_t size)
{
    unsigned i = m->nt[0] + k;
    CHECK(size <= m->w1[i]);
    memcpy(fq.in + m->w0[i], data, size);
    put32(fq.in, 16 + 8 * i, size);
}
static void set_oo(const struct msg *m, unsigned k, uint32_t id)
{
    put32(fq.in, 12 + 8 * (m->nt[0] + m->nt[1] + m->nt[2] + k), fq.invokes == fq.null_oo_at ? QTEE_OBJ_NULL : id);
}

/* The call sequence (plan Global Constraints): each invoke must be exactly the next one. */
static void expect_invoke(const struct msg *m)
{
    unsigned seq = fq.invokes;
    static uint8_t want[128], rsp[128];
    CHECK(seq <= 16);
    fq.log[seq - 1][0] = m->cxt, fq.log[seq - 1][1] = m->op, fq.log[seq - 1][2] = m->counts;
    if (seq == 4 && fq.fail_at == 3) {   /* QTEE refused the registration: the probe registration of an unused id, own objects */
        CHECK(m->cxt == REGISTER && m->op == 0 && m->counts == 0x0201 && ib32(m, 0) == SHENG_DEVAUTH_PROBE_LISTENER);
        CHECK(io_at(m, 0) == SHENG_DEVAUTH_PROBE_CBO && io_at(m, 1) == SHENG_DEVAUTH_PROBE_MEM);
        fq.probe_seen = 1;
        return;
    }
    switch (seq) {
    case 1:   /* ROOT op 5: NULL credential -> client env */
        CHECK(m->cxt == QTEE_OBJ_ROOT && m->op == 5 && m->counts == 0x1100 && io_at(m, 0) == QTEE_OBJ_NULL);
        set_oo(m, 0, CLIENT_ENV);
        break;
    case 2:   /* open the listener registration service */
        CHECK(m->cxt == CLIENT_ENV && m->op == 0 && m->counts == 0x1001 && ib32(m, 0) == 87);
        set_oo(m, 0, REGISTER);
        break;
    case 3:   /* register the RPMB listener with its memory */
        CHECK(m->cxt == REGISTER && m->op == 0 && m->counts == 0x0201 && ib32(m, 0) == 0x2000);
        CHECK(io_at(m, 0) == SHENG_DEVAUTH_RPMB_CBO && io_at(m, 1) == SHENG_DEVAUTH_RPMB_MEM);
        break;
    case 4:   /* open the app loader */
        CHECK(m->cxt == CLIENT_ENV && m->op == 0 && m->counts == 0x1001 && ib32(m, 0) == 122);
        set_oo(m, 0, LOADER);
        break;
    case 5:   /* load from buffer */
        CHECK(m->cxt == LOADER && m->op == 1 && m->counts == 0x1012);
        CHECK(m->w1[0] == sizeof elf0 && memcmp(ib_at(m, 0), elf0, sizeof elf0) == 0);
        CHECK(m->w1[1] == 8 && memcmp(ib_at(m, 1), "devauth\0", 8) == 0);
        CHECK(m->w1[2] == 256);
        set_ob(m, 0, "devauth", 8);
        set_oo(m, 0, APP);
        break;
    default:  /* the offline token */
        CHECK(m->cxt == APP && m->op == 0 && m->counts == 0x0424);
        expected_request(want);
        CHECK(m->w1[0] == 128 && memcmp(ib_at(m, 0), want, 128) == 0);
        CHECK(m->w1[1] == 128 && all_zero(ib_at(m, 1), 128));
        CHECK(m->w1[2] == 0 && ib32(m, 3) == 1);
        CHECK(m->w1[4] == 128 && m->w1[5] == 128);
        for (unsigned k = 0; k < 4; ++k) CHECK(io_at(m, k) == QTEE_OBJ_NULL);
        set_ob(m, 0, want, 128);
        memset(rsp, 0xee, sizeof rsp);
        put32(rsp, 0, fq.ta_status), put32(rsp, 4, 0x2020);
        memcpy(rsp + 8, token0, 16);
        set_ob(m, 1, rsp, fq.rsp_size ? fq.rsp_size : 128);
        break;
    }
}

static void callback_header(uint32_t cxt, uint32_t op, uint32_t counts)
{
    memset(fq.out, 0, sizeof fq.out);
    put32(fq.out, 0, 0x55555555u), put32(fq.out, 4, cxt), put32(fq.out, 8, op), put32(fq.out, 12, counts);
}

/* The callback script of the loader invoke: MAP_REGION; an RPMB INIT request with an async release behind it; SLEEP; an object
 * nobody hosts; an op on the listener memory; RELEASE of the listener memory. Each answer is checked as QTEE would read it, then the
 * next callback goes out. */
static int callback_script(int answer)
{
    uint8_t *o = fq.out;
    switch (answer ? fq.phase : 0) {
    case 0:   /* primordial MAP_REGION: OB 20 at 40, IO the listener memory, OO */
        callback_header(SHENG_DEVAUTH_PRIMORDIAL, 0, 0x1110);
        put32(o, 16, 40), put32(o, 20, 20), put32(o, 24, SHENG_DEVAUTH_RPMB_MEM), put32(o, 32, 0xdeadbeefu);
        memset(o + 40, 0xcc, 24);
        fq.phase = 1;
        return 1;
    case 1:
        fq.map_result = (int32_t)get32(o, 0), fq.map_size = get32(o, 20), fq.map_io = get32(o, 24), fq.map_oo = get32(o, 32);
        memcpy(fq.map, o + 40, 20);
        CHECK(get32(o, 16) == 40);
        /* listener request: OB embeddedBufOffsets (16 at 64), OB is64 (4 at 80), 4 OO; then an async release at 64 + 16 + 8 */
        callback_header(SHENG_DEVAUTH_RPMB_CBO, 0, 0x4020);
        put32(o, 16, 64), put32(o, 20, 16), put32(o, 24, 80), put32(o, 28, 4);
        for (unsigned i = 0; i < 4; ++i) put32(o, 32 + 8 * i, 0xdeadbeefu);
        memset(o + 64, 0xcc, 24);
        put32(o, 88, 0x00010000u), put32(o, 92, QTEE_OP_RELEASE), put32(o, 96, 1), put32(o, 100, SHENG_DEVAUTH_RPMB_MEM);
        memset(rpmb_mem, 0xee, 64);
        put32(rpmb_mem, 0, 0x101), put32(rpmb_mem, 4, 2);
        fq.phase = 2;
        return 1;
    case 2:
        CHECK(get32(o, 0) == 0 && get32(o, 16) == 64 && get32(o, 20) == 0 && get32(o, 24) == 80 && get32(o, 28) == 4);
        CHECK(get32(o, 80) == 0);
        for (unsigned i = 0; i < 4; ++i) CHECK(get32(o, 32 + 8 * i) == QTEE_OBJ_NULL);
        CHECK(all_zero(o + 88, sizeof fq.out - 88));   /* the release was drained */
        CHECK(get32(rpmb_mem, 0) == 0x101 && get32(rpmb_mem, 4) == 2 && get32(rpmb_mem, 8) == 0);
        CHECK(get32(rpmb_mem, 12) == 4096 && get32(rpmb_mem, 16) == 2 && get32(rpmb_mem, 20) == 9);
        fq.listener_checked = 1;
        callback_header(SHENG_DEVAUTH_PRIMORDIAL, 2, 0x0001);   /* SLEEP 3 ms: IB 4 at 24 */
        put32(o, 16, 24), put32(o, 20, 4), put32(o, 24, 3);
        fq.phase = 3;
        return 1;
    case 3:
        CHECK(get32(o, 0) == 0 && fq.nsleeps == 1 && fq.sleeps[0] == 3);
        fq.sleep_checked = 1;
        callback_header(0x80000007u, 0, 0);
        fq.phase = 4;
        return 1;
    case 4:
        CHECK(get32(o, 0) == (uint32_t)QTEE_ERR_UNAVAIL);
        fq.refused_checked = 1;
        callback_header(SHENG_DEVAUTH_RPMB_MEM, 7, 0);
        fq.phase = 5;
        return 1;
    case 5:
        CHECK(get32(o, 0) == (uint32_t)QTEE_ERR_UNAVAIL);   /* the memory object serves no op */
        fq.mem_refused_checked = 1;
        callback_header(SHENG_DEVAUTH_RPMB_MEM, QTEE_OP_RELEASE, 0);
        fq.phase = 6;
        return 1;
    default:
        CHECK(get32(o, 0) == 0);                            /* RELEASE is answered */
        fq.release_checked = 1;
        fq.phase = 0;
        return 0;
    }
}

/* A MAP_REGION alone during invoke fq.map_at (the registration, where hardware calls it): OB fq.map_ob at 40, IO the listener memory,
 * OO. The answer is read as QTEE reads it. */
static int map_script(int answer)
{
    uint8_t *o = fq.out;
    if (!answer) {
        callback_header(SHENG_DEVAUTH_PRIMORDIAL, 0, 0x1110);
        put32(o, 16, 40), put32(o, 20, fq.map_ob), put32(o, 24, SHENG_DEVAUTH_RPMB_MEM), put32(o, 32, 0xdeadbeefu);
        memset(o + 40, 0xcc, 24);
        fq.phase = 20;
        return 1;
    }
    fq.map_result = (int32_t)get32(o, 0), fq.map_size = get32(o, 20), fq.map_io = get32(o, 24), fq.map_oo = get32(o, 32);
    memcpy(fq.map, o + 40, 20);
    fq.map_tail = get32(o, 60);
    fq.phase = 0;
    return 0;
}

/* The callback script of a token invoke, where the application reads RPMB: one listener request for a one-sector READ. */
static int token_script(int answer)
{
    uint8_t *o = fq.out;
    if (!answer) {
        callback_header(SHENG_DEVAUTH_RPMB_CBO, 0, 0x4020);
        put32(o, 16, 64), put32(o, 20, 16), put32(o, 24, 80), put32(o, 28, 4);
        for (unsigned i = 0; i < 4; ++i) put32(o, 32 + 8 * i, 0xdeadbeefu);
        memset(rpmb_mem, 0, 2048);
        read_req(rpmb_mem, 1, 1024, 2);
        rpmb_mem[1024] = 0x5a;   /* the request frame */
        fq.phase = 10;
        return 1;
    }
    CHECK(get32(o, 0) == 0 && get32(o, 20) == 0 && get32(o, 28) == 4 && get32(o, 80) == 0);
    for (unsigned i = 0; i < 4; ++i) CHECK(get32(o, 32 + 8 * i) == QTEE_OBJ_NULL);
    CHECK(rpmb_dev.n >= 2 && rpmb_dev.log[rpmb_dev.n - 2].to_device == 1 && rpmb_dev.log[rpmb_dev.n - 2].first == 0x5a);
    CHECK(rpmb_dev.log[rpmb_dev.n - 1].to_device == 0 && rpmb_dev.log[rpmb_dev.n - 1].frames == 1);
    CHECK(get32(rpmb_mem, 0) == 0x102 && get32(rpmb_mem, 4) == 0 && get32(rpmb_mem, 8) == 512 && get32(rpmb_mem, 12) == 20);
    CHECK(rpmb_mem[20] == (uint8_t)(rpmb_dev.next_in - 1));
    ++fq.token_reads;
    fq.phase = 0;
    return 0;
}

static int fq_smc(void *ctx, int cb_rsp, uint64_t *type, int64_t *result)
{
    struct msg m;
    CHECK(ctx == &dv);
    *type = 0, *result = 0;
    if (!cb_rsp) {
        CHECK(fq.phase == 0);
        ++fq.invokes;
        decode_invoke(&m);
        expect_invoke(&m);
        if (fq.invokes == fq.scm_fail_at) return fq.scm_err;
        if (fq.invokes == fq.map_at && map_script(0)) {*type = QTEE_RESULT_CALLBACK; return 0;}
        if (fq.invokes == 5 && fq.callbacks && callback_script(0)) {*type = QTEE_RESULT_CALLBACK; return 0;}
        if (fq.invokes >= 6 && fq.callbacks && token_script(0)) {*type = QTEE_RESULT_CALLBACK; return 0;}
    } else {
        CHECK(fq.phase != 0);
        const int more = fq.phase == 20 ? map_script(1) : fq.phase >= 10 ? token_script(1) : callback_script(1);
        if (more) {*type = QTEE_RESULT_CALLBACK; return 0;}
    }
    if (fq.invokes == fq.fail_at) *result = fq.fail_result;
    else if (fq.invokes == 4 && fq.probe_seen) *result = fq.probe_result;
    return 0;
}

static void fq_sleep(void *ctx, uint32_t ms)
{
    CHECK(ctx == &dv && fq.nsleeps < 8);
    fq.sleeps[fq.nsleeps++] = ms;
}

static void session(int callbacks)
{
    memset(&fq, 0, sizeof fq);
    fq.callbacks = callbacks;
    fake_init(&rpmb_dev);
    memset(rpmb_mem, 0, sizeof rpmb_mem);
    memset(&dv, 0, sizeof dv);
    dv.qtee = (struct qtee_session){.in = fq.in, .out = fq.out, .in_size = sizeof fq.in, .out_size = sizeof fq.out, .smc = fq_smc};
    dv.storage = storage(&rpmb_dev);
    dv.rpmb = rpmb_mem, dv.rpmb_size = sizeof rpmb_mem, dv.rpmb_pa = RPMB_PA;
    dv.sleep_ms = fq_sleep;
    sheng_devauth_init(&dv);
    CHECK(dv.qtee.ctx == &dv && dv.qtee.dispatch && dv.stage == DevauthNone);
}

static int contains(const uint8_t *hay, size_t n, const char *needle, size_t k)
{
    for (size_t i = 0; i + k <= n; ++i) if (memcmp(hay + i, needle, k) == 0) return 1;
    return 0;
}

static void request_layout(void)
{
    static uint8_t req[128], want[128];
    memset(req, 0xee, sizeof req);
    sheng_devauth_request(uid0, challenge0, req);
    CHECK(memcmp(req, "\x01\x00\x00\x00\x20\x20\x00\x00", 8) == 0 && all_zero(req + 8, 4));
    CHECK(memcmp(req + 12, "000102030405060708090A0B0C0D0E0F", 32) == 0);
    CHECK(memcmp(req + 44, "00000002", 8) == 0 && memcmp(req + 52, challenge0, 16) == 0 && all_zero(req + 68, 60));
    expected_request(want);
    CHECK(memcmp(req, want, 128) == 0);
    static const uint8_t uid1[16] = {0xff, 0xab, 0x5c, 0x09, 0xa0, 0x1e, 0xd7, 0x3b, 0x80, 0x00, 0xc4, 0xf2, 0x6d, 0x99, 0xbe, 0x10};
    sheng_devauth_request(uid1, challenge0, req);
    CHECK(memcmp(req + 12, "FFAB5C09A01ED73B8000C4F26D99BE10", 32) == 0);
}

static void open_load_and_one_token(void)
{
    static const uint32_t seq[7][3] = {{QTEE_OBJ_ROOT, 5, 0x1100}, {CLIENT_ENV, 0, 0x1001}, {REGISTER, 0, 0x0201},
                                       {CLIENT_ENV, 0, 0x1001}, {LOADER, 1, 0x1012}, {APP, 0, 0x0424}, {APP, 0, 0x0424}};
    uint8_t tok[16];
    session(1);
    CHECK(sheng_devauth_open(&dv) == 0 && dv.stage == DevauthListener);
    CHECK(dv.client_env == CLIENT_ENV && dv.register_obj == REGISTER && fq.invokes == 3);
    CHECK(sheng_devauth_load(&dv, elf0, sizeof elf0) == 0 && dv.stage == DevauthLoaded);
    CHECK(dv.loader == LOADER && dv.app == APP && fq.invokes == 5);
    CHECK(fq.listener_checked && fq.sleep_checked && fq.refused_checked && fq.mem_refused_checked && fq.release_checked);
    CHECK(fq.phase == 0 && dv.qtee.callbacks == 6 && dv.qtee.releases == 2);
    CHECK(dv.rpmb_stats.inits == 1 && dv.rpmb_stats.errors == 0 && dv.rpmb_stats.last_cmd == 0x101);
    memset(tok, 0, sizeof tok);
    CHECK(sheng_devauth_token(&dv, uid0, challenge0, tok) == 0 && memcmp(tok, token0, 16) == 0);
    CHECK(dv.tokens == 1 && dv.token_failures == 0 && dv.stage == DevauthLoaded && dv.failed_step == 0);
    CHECK(fq.token_reads == 1 && dv.rpmb_stats.reads == 1 && dv.rpmb_stats.errors == 0 && dv.qtee.callbacks == 7);
    /* The uid's text is not left behind in the inbound buffer, RPMB traffic during the invoke or not. */
    CHECK(!contains(fq.in, sizeof fq.in, "000102030405060708090A0B0C0D0E0F", 32));
    memset(tok, 0, sizeof tok);
    CHECK(sheng_devauth_token(&dv, uid0, challenge0, tok) == 0 && memcmp(tok, token0, 16) == 0 && dv.tokens == 2);
    CHECK(fq.token_reads == 2 && dv.rpmb_stats.reads == 2 && fq.phase == 0);
    CHECK(!contains(fq.in, sizeof fq.in, "000102030405060708090A0B0C0D0E0F", 32));
    CHECK(fq.invokes == 7 && dv.qtee.invokes == 7);
    for (unsigned i = 0; i < 7; ++i) CHECK(memcmp(fq.log[i], seq[i], sizeof seq[i]) == 0);
}

static void fs_listener_missing_is_fine(void)
{
    uint8_t tok[16];
    session(0);
    CHECK(sheng_devauth_open(&dv) == 0 && sheng_devauth_load(&dv, elf0, sizeof elf0) == 0);
    fq.ta_status = SHENG_DEVAUTH_FS_UNAVAILABLE;
    memset(tok, 0, sizeof tok);
    CHECK(sheng_devauth_token(&dv, uid0, challenge0, tok) == 0 && memcmp(tok, token0, 16) == 0 && dv.tokens == 1);
    fq.ta_status = 0x12345678u;
    memset(tok, 0xaa, sizeof tok);
    CHECK(sheng_devauth_token(&dv, uid0, challenge0, tok) != 0 && all_zero(tok, sizeof tok));
    CHECK(dv.token_failures == 1 && dv.tokens == 1 && dv.failed_step == 6 && dv.last_result == 0x12345678 && dv.last_scm == 0);
    /* A refused challenge leaves the application loaded: the next one gets its token. */
    CHECK(dv.stage == DevauthLoaded);
    fq.ta_status = 0;
    CHECK(sheng_devauth_token(&dv, uid0, challenge0, tok) == 0 && memcmp(tok, token0, 16) == 0 && dv.tokens == 2);
    CHECK(fq.invokes == 8);
}

static void a_failing_step_is_recorded(void)
{
    uint8_t tok[16];
    session(0);
    fq.fail_at = 5, fq.fail_result = 5;
    CHECK(sheng_devauth_open(&dv) == 0);
    CHECK(sheng_devauth_load(&dv, elf0, sizeof elf0) != 0);
    CHECK(dv.failed_step == 5 && dv.last_result == 5 && dv.last_scm == 0 && dv.stage == DevauthFailed);
    CHECK(sheng_devauth_token(&dv, uid0, challenge0, tok) == -22 && fq.invokes == 5);
}

static void a_short_token_response_is_refused(void)
{
    uint8_t tok[16];
    session(0);
    CHECK(sheng_devauth_open(&dv) == 0 && sheng_devauth_load(&dv, elf0, sizeof elf0) == 0);
    fq.rsp_size = 23;   /* the token's last byte is missing */
    memset(tok, 0xaa, sizeof tok);
    CHECK(sheng_devauth_token(&dv, uid0, challenge0, tok) == -5 && all_zero(tok, sizeof tok));
    CHECK(dv.token_failures == 1 && dv.tokens == 0 && dv.failed_step == 6 && dv.last_result == 0 && dv.last_scm == 0);
    CHECK(dv.stage == DevauthLoaded);
    fq.rsp_size = 24;
    CHECK(sheng_devauth_token(&dv, uid0, challenge0, tok) == 0 && memcmp(tok, token0, 16) == 0 && dv.tokens == 1);
    fq.rsp_size = 4, fq.ta_status = 0x12345678u;   /* a short refusal: the status is not read either */
    CHECK(sheng_devauth_token(&dv, uid0, challenge0, tok) == -5 && dv.token_failures == 2 && dv.last_result == 0);
    CHECK(fq.invokes == 8);
}

static int run_all(void)
{
    uint8_t tok[16];
    if (sheng_devauth_open(&dv)) return 1;
    if (sheng_devauth_load(&dv, elf0, sizeof elf0)) return 2;
    if (sheng_devauth_token(&dv, uid0, challenge0, tok)) return 3;
    return 0;
}

static void every_step_records_its_failure(void)
{
    uint8_t tok[16];
    for (unsigned k = 1; k <= 6; ++k) {
        /* QTEE answers with an error result. */
        session(0);
        fq.fail_at = k, fq.fail_result = 0x40 + (int32_t)k;
        CHECK(run_all() != 0 && fq.invokes == k + (k == 3) && dv.probe_tried == (k == 3) && dv.probe_result == 0);
        CHECK(dv.failed_step == k && dv.last_result == 0x40 + (int32_t)k && dv.last_scm == 0);
        CHECK(dv.stage == (k < 6 ? DevauthFailed : DevauthLoaded) && dv.token_failures == (uint32_t)(k == 6));
        /* The SMC itself fails: the session cannot be trusted any more, whatever the step. */
        session(0);
        fq.scm_fail_at = k, fq.scm_err = -5;
        CHECK(run_all() != 0 && fq.invokes == k && !dv.probe_tried);
        CHECK(dv.failed_step == k && dv.last_scm == -5 && dv.last_result == 0 && dv.stage == DevauthFailed);
        CHECK(sheng_devauth_token(&dv, uid0, challenge0, tok) == -22 && fq.invokes == k);
        /* Success with a NULL object where one is due. */
        if (k == 3 || k == 6) continue;
        session(0);
        fq.null_oo_at = k;
        CHECK(run_all() != 0 && fq.invokes == k);
        CHECK(dv.failed_step == k && dv.last_result == 0 && dv.last_scm == 0 && dv.stage == DevauthFailed);
    }
}

static void map_region_gives_the_listener_memory(void)
{
    session(1);
    CHECK(sheng_devauth_open(&dv) == 0 && sheng_devauth_load(&dv, elf0, sizeof elf0) == 0);
    CHECK(fq.map_result == 0 && fq.map_size == 20 && fq.map_io == SHENG_DEVAUTH_RPMB_MEM && fq.map_oo == SHENG_DEVAUTH_RPMB_MAP);
    CHECK(memcmp(fq.map, mapping_want, sizeof mapping_want) == 0);
    /* The session's callback records: MAP_REGION first, then the listener request, SLEEP and the three refused or answered calls. */
    const struct qtee_callback_record *r = dv.qtee.log;
    CHECK(r[0].cxt == SHENG_DEVAUTH_PRIMORDIAL && r[0].op == 0 && r[0].counts == 0x1110 && r[0].io == SHENG_DEVAUTH_RPMB_MEM);
    CHECK(r[0].oo == SHENG_DEVAUTH_RPMB_MAP && r[0].answer == 0 && r[0].ob == 20);
    CHECK(r[1].cxt == SHENG_DEVAUTH_RPMB_CBO && r[1].op == 0 && r[1].counts == 0x4020 && r[1].ob == 16 && r[1].io == 0);
    CHECK(r[1].oo == QTEE_OBJ_NULL && r[1].answer == 0);
    CHECK(r[2].cxt == SHENG_DEVAUTH_PRIMORDIAL && r[2].op == 2 && r[2].counts == 0x0001 && r[2].answer == 0);
    CHECK(r[3].cxt == 0x80000007u && r[3].answer == QTEE_ERR_UNAVAIL);
    CHECK(r[4].cxt == SHENG_DEVAUTH_RPMB_MEM && r[4].op == 7 && r[4].answer == QTEE_ERR_UNAVAIL);
    CHECK(r[5].cxt == SHENG_DEVAUTH_RPMB_MEM && r[5].op == QTEE_OP_RELEASE && r[5].answer == 0);
    CHECK(dv.qtee.callbacks == 6 && r[6].cxt == 0 && r[7].cxt == 0);
}

/* As on hardware: QTEE maps the listener memory during the registration, then refuses it with a result. The session probes an unused
 * listener id once; an SMC failure leaves QTEE's state unknown and is not followed by a probe. */
static void a_refused_registration_is_probed(void)
{
    session(0);
    fq.map_at = 3, fq.map_ob = 24, fq.fail_at = 3, fq.fail_result = 1, fq.probe_result = 1;
    CHECK(sheng_devauth_open(&dv) == -5 && fq.invokes == 4 && fq.probe_seen);
    CHECK(dv.failed_step == 3 && dv.last_result == 1 && dv.last_scm == 0 && dv.stage == DevauthFailed);
    CHECK(dv.probe_tried && dv.probe_result == 1 && dv.probe_scm == 0);
    CHECK(fq.map_result == 0 && fq.map_size == 24 && fq.map_io == SHENG_DEVAUTH_RPMB_MEM && fq.map_oo == SHENG_DEVAUTH_RPMB_MAP);
    CHECK(memcmp(fq.map, mapping_want, sizeof mapping_want) == 0 && fq.map_tail == 0xccccccccu);
    const struct qtee_callback_record *r = dv.qtee.log;
    CHECK(dv.qtee.callbacks == 1 && r[0].cxt == SHENG_DEVAUTH_PRIMORDIAL && r[0].ob == 24 && r[0].io == SHENG_DEVAUTH_RPMB_MEM);
    CHECK(r[0].oo == SHENG_DEVAUTH_RPMB_MAP && r[0].answer == 0 && r[1].cxt == 0);
    session(0);
    fq.fail_at = 3, fq.fail_result = 1;
    CHECK(sheng_devauth_open(&dv) == -5 && fq.invokes == 4 && dv.probe_tried && dv.probe_result == 0 && dv.last_result == 1);
    session(0);
    fq.scm_fail_at = 3, fq.scm_err = -5;
    CHECK(sheng_devauth_open(&dv) == -5 && fq.invokes == 3 && !dv.probe_tried);
}

static void out_of_order_calls_are_refused(void)
{
    uint8_t tok[16];
    session(0);
    CHECK(sheng_devauth_load(&dv, elf0, sizeof elf0) == -22 && sheng_devauth_token(&dv, uid0, challenge0, tok) == -22);
    dv.rpmb = NULL;
    CHECK(sheng_devauth_open(&dv) == -22);
    dv.rpmb = rpmb_mem, dv.rpmb_size = SHENG_RPMB_BUF_LEN - 1;
    CHECK(sheng_devauth_open(&dv) == -22);
    dv.rpmb_size = 20480 + 8;                                       /* big enough, not page-aligned */
    CHECK(sheng_devauth_open(&dv) == -22);
    dv.rpmb_size = sizeof rpmb_mem, dv.rpmb_pa = RPMB_PA + 0x800;
    CHECK(sheng_devauth_open(&dv) == -22);
    dv.rpmb_pa = RPMB_PA;
    CHECK(fq.invokes == 0 && dv.stage == DevauthNone && dv.failed_step == 0);
    CHECK(sheng_devauth_open(&dv) == 0 && sheng_devauth_open(&dv) == -22 && fq.invokes == 3);
    CHECK(sheng_devauth_load(&dv, NULL, 10) == -22 && sheng_devauth_load(&dv, elf0, 0) == -22);
    CHECK(sheng_devauth_token(&dv, uid0, challenge0, tok) == -22 && fq.invokes == 3);
    CHECK(sheng_devauth_load(&dv, elf0, sizeof elf0) == 0 && sheng_devauth_load(&dv, elf0, sizeof elf0) == -22 && fq.invokes == 5);
    CHECK(sheng_devauth_token(&dv, NULL, challenge0, tok) == -22 && sheng_devauth_token(&dv, uid0, NULL, tok) == -22);
    CHECK(sheng_devauth_token(&dv, uid0, challenge0, NULL) == -22 && fq.invokes == 5 && dv.failed_step == 0);
    /* init clears the session and keeps what the caller set up. It releases nothing in QTEE: the fake accepts a second
     * registration, a real QTEE needs to be fresh. */
    sheng_devauth_init(&dv);
    CHECK(dv.stage == DevauthNone && dv.app == 0 && dv.tokens == 0 && dv.rpmb == rpmb_mem && dv.qtee.smc == fq_smc);
    fq.invokes = 0;
    CHECK(run_all() == 0 && fq.invokes == 6 && dv.tokens == 1);
}

/* The local objects, called the way qtee_invoke calls them. */
static void local_objects(void)
{
    static struct qtee_callback cb;
    static uint8_t map[24];
    uint8_t ms[4] = {0x10, 0x27, 0, 0}, ob0[8], ob1[4];
    session(0);
    int32_t (*dispatch)(void *, struct qtee_callback *) = dv.qtee.dispatch;
    /* primordial YIELD and SLEEP */
    memset(&cb, 0, sizeof cb);
    cb.cxt = SHENG_DEVAUTH_PRIMORDIAL, cb.op = 1;
    CHECK(dispatch(&dv, &cb) == 0 && fq.nsleeps == 1 && fq.sleeps[0] == 1);
    cb.op = 2, cb.n = 1, cb.args[0] = (struct qtee_arg){QteeIB, ms, 4, 0};
    CHECK(dispatch(&dv, &cb) == 0 && fq.nsleeps == 2 && fq.sleeps[1] == 10000);
    cb.args[0].size = 3;
    CHECK(dispatch(&dv, &cb) == -22);
    cb.args[0] = (struct qtee_arg){QteeOB, ms, 4, 0};
    CHECK(dispatch(&dv, &cb) == -22);
    cb.n = 0;
    CHECK(dispatch(&dv, &cb) == -22 && fq.nsleeps == 2);
    /* primordial MAP_REGION */
    memset(map, 0xcc, sizeof map);
    cb.op = 0, cb.n = 3;
    cb.args[0] = (struct qtee_arg){QteeOB, map, 20, 0};
    cb.args[1] = (struct qtee_arg){QteeIO, NULL, 0, SHENG_DEVAUTH_RPMB_MEM};
    cb.args[2] = (struct qtee_arg){QteeOO, NULL, 0, 0xdeadbeefu};
    CHECK(dispatch(&dv, &cb) == 0 && cb.args[2].object == SHENG_DEVAUTH_RPMB_MAP && cb.args[0].size == 20);
    CHECK(memcmp(map, mapping_want, sizeof mapping_want) == 0 && map[20] == 0xcc);
    /* Each answer is a fresh mapping object, as Linux gives each object it sends a fresh id; a mapping object is the same memory and
     * maps again, as Linux maps any memory object it is given. QTEE's OB size stays (Linux never shortens it); 20 bytes are written. */
    memset(map, 0xcc, sizeof map);
    cb.args[0].size = 24, cb.args[1].object = SHENG_DEVAUTH_RPMB_MAP, cb.args[2].object = 0xdeadbeefu;
    CHECK(dispatch(&dv, &cb) == 0 && cb.args[2].object == SHENG_DEVAUTH_RPMB_MAP + 1 && cb.args[0].size == 24);
    CHECK(memcmp(map, mapping_want, sizeof mapping_want) == 0 && map[20] == 0xcc && map[23] == 0xcc);
    cb.args[1].object = SHENG_DEVAUTH_PROBE_MEM;                    /* the probe registration's memory is the same memory */
    CHECK(dispatch(&dv, &cb) == 0 && cb.args[2].object == SHENG_DEVAUTH_RPMB_MAP + 2);
    cb.args[1].object = SHENG_DEVAUTH_RPMB_MAP + 3;                 /* not handed out yet */
    CHECK(dispatch(&dv, &cb) == -22);
    cb.args[1].object = SHENG_DEVAUTH_RPMB_MEM, cb.args[0].size = 20;
    for (uint32_t id = SHENG_DEVAUTH_RPMB_MAP + 3; id < SHENG_DEVAUTH_MAP_END; ++id)
        CHECK(dispatch(&dv, &cb) == 0 && cb.args[2].object == id);
    CHECK(dv.map_refusals == 0 && dispatch(&dv, &cb) == -28);      /* out of ids: BUSY, as Linux when its id space is full */
    CHECK(dispatch(&dv, &cb) == -28 && dv.map_refusals == 2);
    sheng_devauth_init(&dv);                                        /* a session starts its ids again */
    CHECK(dispatch(&dv, &cb) == 0 && cb.args[2].object == SHENG_DEVAUTH_RPMB_MAP && dv.map_refusals == 0);
    cb.args[1].object = SHENG_DEVAUTH_RPMB_CBO;                     /* only the listener memory maps */
    CHECK(dispatch(&dv, &cb) == -22);
    cb.args[1].object = SHENG_DEVAUTH_RPMB_MEM, cb.args[0].size = 19;
    CHECK(dispatch(&dv, &cb) == -22);
    cb.args[0].size = 20, cb.args[2].type = QteeIO;
    CHECK(dispatch(&dv, &cb) == -22);
    cb.args[2].type = QteeOO, cb.n = 2;
    CHECK(dispatch(&dv, &cb) == -22);
    cb.op = 3, cb.n = 0;
    CHECK(dispatch(&dv, &cb) == -22);
    /* the listener memory serves no op (RELEASE and RETAIN never reach dispatch): refused, QTEE sees UNAVAIL */
    cb.cxt = SHENG_DEVAUTH_RPMB_MEM, cb.op = 0;
    CHECK(dispatch(&dv, &cb) == -22);
    cb.op = 7;
    CHECK(dispatch(&dv, &cb) == -22);
    cb.cxt = SHENG_DEVAUTH_RPMB_MAP, cb.op = 0;                     /* nor do its mapping objects, nor the probe's objects */
    CHECK(dispatch(&dv, &cb) == -22);
    cb.op = 7;
    CHECK(dispatch(&dv, &cb) == -22);
    cb.cxt = SHENG_DEVAUTH_PROBE_MEM, cb.op = 0;
    CHECK(dispatch(&dv, &cb) == -22);
    cb.cxt = SHENG_DEVAUTH_PROBE_CBO;                               /* the probe's listener waits and serves nothing */
    CHECK(dispatch(&dv, &cb) == -22);
    cb.op = 1;
    CHECK(dispatch(&dv, &cb) == 0);
    cb.op = 0;
    /* the listener: wait, request, unknown op */
    cb.cxt = SHENG_DEVAUTH_RPMB_CBO, cb.op = 1;
    CHECK(dispatch(&dv, &cb) == 0);
    cb.op = 2;
    CHECK(dispatch(&dv, &cb) == -22);
    cb.op = 0, cb.n = 6;
    memset(ob0, 0xcc, sizeof ob0), memset(ob1, 0xcc, sizeof ob1);
    cb.args[0] = (struct qtee_arg){QteeOB, ob0, sizeof ob0, 0};
    cb.args[1] = (struct qtee_arg){QteeOB, ob1, sizeof ob1, 0};
    for (unsigned i = 2; i < 6; ++i) cb.args[i] = (struct qtee_arg){QteeOO, NULL, 0, 0xdeadbeefu};
    put32(rpmb_mem, 0, 0x101), put32(rpmb_mem, 4, 1);
    CHECK(dispatch(&dv, &cb) == 0 && cb.args[0].size == 0 && cb.args[1].size == 4 && get32(ob1, 0) == 0);
    for (unsigned i = 2; i < 6; ++i) CHECK(cb.args[i].object == QTEE_OBJ_NULL);
    CHECK(dv.rpmb_stats.inits == 1 && get32(rpmb_mem, 0) == 0x101 && get32(rpmb_mem, 12) == 4096);
    cb.n = 5;                                                       /* a request of another shape is not served */
    CHECK(dispatch(&dv, &cb) == -22);
    cb.n = 6, cb.args[1].size = 3;
    CHECK(dispatch(&dv, &cb) == -22);
    cb.args[1].size = 4, cb.args[5].type = QteeOB;
    CHECK(dispatch(&dv, &cb) == -22 && dv.rpmb_stats.inits == 1);
    cb.args[5].type = QteeOO;
    put32(rpmb_mem, 0, 0x105);                                      /* a command the dispatcher does not know */
    CHECK(dispatch(&dv, &cb) == -22 && dv.rpmb_stats.errors == 1);
    /* objects nobody hosts */
    cb.cxt = 0x80000003u, cb.op = 0, cb.n = 0;
    CHECK(dispatch(&dv, &cb) == -22);
    cb.cxt = 0x80000000u + 0x10u;
    CHECK(dispatch(&dv, &cb) == -22);
    /* without a sleep function YIELD and SLEEP still succeed */
    dv.sleep_ms = NULL;
    cb.cxt = SHENG_DEVAUTH_PRIMORDIAL, cb.op = 1;
    CHECK(dispatch(&dv, &cb) == 0);
    cb.op = 2, cb.n = 1, cb.args[0] = (struct qtee_arg){QteeIB, ms, 4, 0};
    CHECK(dispatch(&dv, &cb) == 0 && fq.nsleeps == 2);
}

int main(void)
{
    init_v1_v2();
    read_in_batches();
    read_overlapping_request();
    read_full_buffer();
    write_in_batches();
    partition();
    oversized_refused();
    storage_failure_is_status();
    request_layout();
    open_load_and_one_token();
    fs_listener_missing_is_fine();
    a_failing_step_is_recorded();
    a_short_token_response_is_refused();
    every_step_records_its_failure();
    map_region_gives_the_listener_memory();
    a_refused_registration_is_probed();
    out_of_order_calls_are_refused();
    local_objects();
    printf("%u checks\n", checks);
    return 0;
}
