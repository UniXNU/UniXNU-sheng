// SPDX-License-Identifier: BSD-2-Clause-Patent
// kern.unixnu_fp_calls (BootDiagExport.c): the external-method calls to FairPlayIOKit's user clients that the XNU patch
// iokit-fairplay-uc-call-report.patch records in IOUserClient::callExternalMethod: per-selector call and failure counts with
// the last failing result, and the last 64 calls, oldest first:
//   <seq> t=<mach_absolute_time> pid=<pid> sel=<selector> rc=0x<result> in=<scalars>/<bytes> out=<scalars>/<bytes>
// A byte count ending in "d" came through a memory descriptor. Host-tested by scripts/check-fp-calls-export-host.py.
#ifndef SHENG_FP_CALL_EXPORT_H
#define SHENG_FP_CALL_EXPORT_H
#include <stddef.h>
#include <stdint.h>

enum {
    SHENG_FP_CALL_RING = 64,
    SHENG_FP_CALL_SELECTORS = 64,
    // The widest text (every counter and field at its maximum) is about 10.5 KB.
    SHENG_FP_CALL_TEXT = 12288,
};

// Same layout as struct unixnu_uc_call in the XNU patch (40 bytes; seq is 0 while a slot is being written).
struct sheng_fp_call {
    uint32_t seq;
    int32_t pid;
    uint32_t selector;
    int32_t result;
    uint32_t scalar_in;
    uint32_t struct_in;   // bit 31: the bytes came through a memory descriptor
    uint32_t scalar_out;
    uint32_t struct_out;  // after the call; bit 31 as above
    uint64_t time;
};

struct sheng_fp_call_diag {
    uint32_t seq;     // calls recorded since boot
    uint32_t other;   // calls with a selector of 64 or more
    uint64_t now;     // mach_absolute_time() when read
    uint32_t calls[SHENG_FP_CALL_SELECTORS];
    uint32_t failures[SHENG_FP_CALL_SELECTORS];
    int32_t last_failure[SHENG_FP_CALL_SELECTORS];
    struct sheng_fp_call ring[SHENG_FP_CALL_RING];
};

static inline void sheng_fp_call_puts(char *out, size_t limit, size_t *at, const char *s)
{
    while (*s && *at < limit) {
        out[(*at)++] = *s++;
    }
}

static inline void sheng_fp_call_putu(char *out, size_t limit, size_t *at, uint64_t value)
{
    char digits[24];
    unsigned count = 0;
    do {
        digits[count++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u);
    while (count > 0 && *at < limit) {
        out[(*at)++] = digits[--count];
    }
}

static inline void sheng_fp_call_puti(char *out, size_t limit, size_t *at, int32_t value)
{
    uint64_t magnitude = (uint64_t)(value < 0 ? -(int64_t)value : (int64_t)value);
    if (value < 0) {
        sheng_fp_call_puts(out, limit, at, "-");
    }
    sheng_fp_call_putu(out, limit, at, magnitude);
}

static inline void sheng_fp_call_putx(char *out, size_t limit, size_t *at, uint32_t value)
{
    static const char hex[] = "0123456789abcdef";
    char digits[8];
    unsigned count = 0;
    sheng_fp_call_puts(out, limit, at, "0x");
    do {
        digits[count++] = hex[value & 0xfu];
        value >>= 4;
    } while (value != 0u);
    while (count > 0 && *at < limit) {
        out[(*at)++] = digits[--count];
    }
}

static inline void sheng_fp_call_putbytes(char *out, size_t limit, size_t *at, uint32_t value)
{
    sheng_fp_call_putu(out, limit, at, value & 0x7fffffffu);
    if (value & 0x80000000u) {
        sheng_fp_call_puts(out, limit, at, "d");
    }
}

static inline size_t sheng_fp_call_text(const struct sheng_fp_call_diag *diag, char *out, size_t capacity)
{
#ifdef __cplusplus
    static const struct sheng_fp_call_diag none{};
#else
    static const struct sheng_fp_call_diag none;
#endif
    const struct sheng_fp_call_diag *d = diag ? diag : &none;
    if (!out || capacity == 0) {
        return 0;
    }
    if (capacity == 1) {
        out[0] = '\0';
        return 0;
    }
    const size_t limit = capacity - 2;
    size_t at = 0;
    // The entries still in the ring: the last min(seq, 64), counted, so a sequence near UINT32_MAX ends.
    const uint32_t span = d->seq < SHENG_FP_CALL_RING ? d->seq : (uint32_t)SHENG_FP_CALL_RING;
    uint32_t recorded = 0;
    for (uint32_t i = 0; i < span; ++i) {
        const uint32_t s = d->seq - span + 1u + i;
        if (d->ring[(s - 1u) & (SHENG_FP_CALL_RING - 1u)].seq == s) {
            ++recorded;
        }
    }
    sheng_fp_call_puts(out, limit, &at, "seq=");
    sheng_fp_call_putu(out, limit, &at, d->seq);
    sheng_fp_call_puts(out, limit, &at, " now=");
    sheng_fp_call_putu(out, limit, &at, d->now);
    sheng_fp_call_puts(out, limit, &at, " other_selectors=");
    sheng_fp_call_putu(out, limit, &at, d->other);
    sheng_fp_call_puts(out, limit, &at, " recorded=");
    sheng_fp_call_putu(out, limit, &at, recorded);
    sheng_fp_call_puts(out, limit, &at, "\nselectors:");
    unsigned any = 0;
    for (unsigned sel = 0; sel < SHENG_FP_CALL_SELECTORS; ++sel) {
        if (!d->calls[sel]) {
            continue;
        }
        any = 1;
        sheng_fp_call_puts(out, limit, &at, " ");
        sheng_fp_call_putu(out, limit, &at, sel);
        sheng_fp_call_puts(out, limit, &at, ":");
        sheng_fp_call_putu(out, limit, &at, d->calls[sel]);
        if (d->failures[sel]) {
            sheng_fp_call_puts(out, limit, &at, "/");
            sheng_fp_call_putu(out, limit, &at, d->failures[sel]);
            sheng_fp_call_puts(out, limit, &at, ":");
            sheng_fp_call_putx(out, limit, &at, (uint32_t)d->last_failure[sel]);
        }
    }
    if (!any) {
        sheng_fp_call_puts(out, limit, &at, " none");
    }
    if (!recorded) {
        sheng_fp_call_puts(out, limit, &at, "\nnone");
    }
    for (uint32_t i = 0; i < span; ++i) {
        const uint32_t s = d->seq - span + 1u + i;
        const struct sheng_fp_call *e = &d->ring[(s - 1u) & (SHENG_FP_CALL_RING - 1u)];
        if (e->seq != s) {
            continue;
        }
        sheng_fp_call_puts(out, limit, &at, "\n");
        sheng_fp_call_putu(out, limit, &at, e->seq);
        sheng_fp_call_puts(out, limit, &at, " t=");
        sheng_fp_call_putu(out, limit, &at, e->time);
        sheng_fp_call_puts(out, limit, &at, " pid=");
        sheng_fp_call_puti(out, limit, &at, e->pid);
        sheng_fp_call_puts(out, limit, &at, " sel=");
        sheng_fp_call_putu(out, limit, &at, e->selector);
        sheng_fp_call_puts(out, limit, &at, " rc=");
        sheng_fp_call_putx(out, limit, &at, (uint32_t)e->result);
        sheng_fp_call_puts(out, limit, &at, " in=");
        sheng_fp_call_putu(out, limit, &at, e->scalar_in);
        sheng_fp_call_puts(out, limit, &at, "/");
        sheng_fp_call_putbytes(out, limit, &at, e->struct_in);
        sheng_fp_call_puts(out, limit, &at, " out=");
        sheng_fp_call_putu(out, limit, &at, e->scalar_out);
        sheng_fp_call_puts(out, limit, &at, "/");
        sheng_fp_call_putbytes(out, limit, &at, e->struct_out);
    }
    out[at++] = '\n';
    out[at] = '\0';
    return at;
}

#endif
