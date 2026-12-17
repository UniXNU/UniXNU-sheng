// SPDX-License-Identifier: BSD-2-Clause-Patent
// kern.unixnu_dt_miss (BootDiagExport.c): the last 64 properties a caller asked a device-tree entry for by name
// (IORegistryEntry::getProperty(const char *)) and did not find. The XNU patch iokit-dt-property-miss-report.patch records
// them in unixnu_dt_misses; this formats one line per entry, oldest first:
//   <seq> t=<mach_absolute_time> id=0x<registry entry ID> caller=0x<unslid return address> key=<property name>
// Host-tested by scripts/check-dt-miss-export-host.py.
#ifndef SHENG_DT_MISS_EXPORT_H
#define SHENG_DT_MISS_EXPORT_H
#include <stddef.h>
#include <stdint.h>

enum {
    SHENG_DT_MISS_RING = 64,
    // The widest text (every field at its maximum, 64 keys of 31 bytes) is about 7.6 KB.
    SHENG_DT_MISS_TEXT = 8192,
};

// Same layout as struct unixnu_dt_miss in the XNU patch (64 bytes; seq is 0 while a slot is being written).
struct sheng_dt_miss {
    uint32_t seq;
    uint32_t reserved;
    uint64_t entry_id;
    uint64_t caller;
    uint64_t time;
    char key[32];
};

struct sheng_dt_miss_diag {
    uint32_t seq;   // misses recorded since boot
    uint64_t now;   // mach_absolute_time() when read
    struct sheng_dt_miss ring[SHENG_DT_MISS_RING];
};

static inline void sheng_dt_miss_puts(char *out, size_t limit, size_t *at, const char *s)
{
    while (*s && *at < limit) {
        out[(*at)++] = *s++;
    }
}

static inline void sheng_dt_miss_putu(char *out, size_t limit, size_t *at, uint64_t value)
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

static inline void sheng_dt_miss_putx(char *out, size_t limit, size_t *at, uint64_t value)
{
    static const char hex[] = "0123456789abcdef";
    char digits[16];
    unsigned count = 0;
    sheng_dt_miss_puts(out, limit, at, "0x");
    do {
        digits[count++] = hex[value & 0xfu];
        value >>= 4;
    } while (value != 0u);
    while (count > 0 && *at < limit) {
        out[(*at)++] = digits[--count];
    }
}

static inline size_t sheng_dt_miss_text(const struct sheng_dt_miss_diag *diag, char *out, size_t capacity)
{
#ifdef __cplusplus
    static const struct sheng_dt_miss_diag none{};
#else
    static const struct sheng_dt_miss_diag none;
#endif
    const struct sheng_dt_miss_diag *d = diag ? diag : &none;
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
    const uint32_t span = d->seq < SHENG_DT_MISS_RING ? d->seq : (uint32_t)SHENG_DT_MISS_RING;
    uint32_t recorded = 0;
    for (uint32_t i = 0; i < span; ++i) {
        const uint32_t s = d->seq - span + 1u + i;
        if (d->ring[(s - 1u) & (SHENG_DT_MISS_RING - 1u)].seq == s) {
            ++recorded;
        }
    }
    sheng_dt_miss_puts(out, limit, &at, "seq=");
    sheng_dt_miss_putu(out, limit, &at, d->seq);
    sheng_dt_miss_puts(out, limit, &at, " now=");
    sheng_dt_miss_putu(out, limit, &at, d->now);
    sheng_dt_miss_puts(out, limit, &at, " recorded=");
    sheng_dt_miss_putu(out, limit, &at, recorded);
    if (!recorded) {
        sheng_dt_miss_puts(out, limit, &at, "\nnone");
    }
    for (uint32_t i = 0; i < span; ++i) {
        const uint32_t s = d->seq - span + 1u + i;
        const struct sheng_dt_miss *e = &d->ring[(s - 1u) & (SHENG_DT_MISS_RING - 1u)];
        if (e->seq != s) {
            continue;
        }
        sheng_dt_miss_puts(out, limit, &at, "\n");
        sheng_dt_miss_putu(out, limit, &at, e->seq);
        sheng_dt_miss_puts(out, limit, &at, " t=");
        sheng_dt_miss_putu(out, limit, &at, e->time);
        sheng_dt_miss_puts(out, limit, &at, " id=");
        sheng_dt_miss_putx(out, limit, &at, e->entry_id);
        sheng_dt_miss_puts(out, limit, &at, " caller=");
        sheng_dt_miss_putx(out, limit, &at, e->caller);
        sheng_dt_miss_puts(out, limit, &at, " key=");
        for (size_t k = 0; k + 1 < sizeof e->key && e->key[k] && at < limit; ++k) {
            const unsigned char c = (unsigned char)e->key[k];
            out[at++] = (c >= 0x20 && c < 0x7f) ? (char)c : '?';
        }
    }
    out[at++] = '\n';
    out[at] = '\0';
    return at;
}

#endif
