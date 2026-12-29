// SPDX-License-Identifier: GPL-2.0-only
// macOS adaptation of xiaomi-pen-status main.cpp,
// fcf349109d2e69aedf7170479cc38b102ba1d4c0 (ianchb).
// See licenses/GPL-2.0.txt. Native API calls are outside this portable policy.
// Modified 2026-11-28: monotonic deadlines, fresh snapshots and exact-address gating.
#ifndef SHENG_PEN_CONNECTION_POLICY_H
#define SHENG_PEN_CONNECTION_POLICY_H
#include <stdint.h>
enum { PenWait, PenScan, PenConnect, PenConnected, PenExpired, PenUnavailable };
typedef struct {
    uint64_t address, deadline_ms, next_action_ms, retry_ms;
    uint32_t sequence, stable;
    int has_identity, was_docked;
} PenConnectionPolicy;
typedef struct {
    uint64_t address, sampled_ms;
    uint32_t sequence;
    int valid, docked, powered, found, paired, connected;
} PenConnectionInput;
// Only the native system pairing record authorizes retaining a previously
// observed identity. This input is for reconnect policy, never pairing consent.
static inline PenConnectionInput pen_retain_paired_identity(PenConnectionInput in,
        uint64_t address, int paired, uint64_t now) {
    if (!in.address && address && address != 0xffffffffffffULL && paired) {
        in.address = address; in.valid = 1; in.sampled_ms = now;
    }
    return in;
}
static inline int pen_connection_step(PenConnectionPolicy *p, PenConnectionInput in, uint64_t now) {
    if (!in.valid || !in.address || in.address == 0xffffffffffffULL ||
        now < in.sampled_ms || now - in.sampled_ms > 5000) {
        p->has_identity = 0; p->stable = 0; p->deadline_ms = p->retry_ms = 0;
        p->was_docked = 0; return PenUnavailable;
    }
    // Match upstream's valid-MAC trigger. Removing the pen must not cancel its pairing window.
    if (p->address != in.address || !p->has_identity) {
        p->address = in.address; p->has_identity = 1; p->stable = 1; p->sequence = in.sequence;
        p->deadline_ms = p->next_action_ms = p->retry_ms = 0;
        p->was_docked = in.docked; return PenWait;
    }
    // A fresh physical redock starts a new attempt even for the same address.
    if(in.docked && !p->was_docked && !in.connected) {
        p->was_docked=1;p->stable=1;p->sequence=in.sequence;
        p->deadline_ms=p->next_action_ms=p->retry_ms=0;return PenWait;
    }
    p->was_docked=in.docked;
    if (p->sequence != in.sequence) { p->sequence = in.sequence; if (p->stable < 2) ++p->stable; }
    if (p->stable < 2) return PenWait;
    if (in.connected) {p->deadline_ms=p->next_action_ms=p->retry_ms=0;return PenConnected;}
    // Only initiate or continue pairing when the pen is physically docked.
    if (!in.docked && !in.paired) {p->deadline_ms=p->next_action_ms=p->retry_ms=0;return PenWait;}
    if (!in.powered) return PenWait;
    if (!p->deadline_ms) p->deadline_ms = now + 30000;
    if (now >= p->deadline_ms) {
        if(!p->retry_ms)p->retry_ms=now+15000;
        if(!in.docked || now<p->retry_ms)return PenExpired;
        // Retry only with current valid docked identity, after a quiet period.
        p->deadline_ms=now+30000;p->next_action_ms=p->retry_ms=0;
    }
    if (now < p->next_action_ms) return PenWait;
    p->next_action_ms = now + (in.found ? 5000 : 2000);
    return in.found ? PenConnect : PenScan;
}
#endif
