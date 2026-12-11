#!/usr/bin/env python3
"""Host ASan/UBSan suite for ThermalPolicy.h (CPU/GPU ACK thermal & DCVS rules) and Prime CPU 7 lease concurrency."""
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / "package"

PRIME_CONCURRENCY_C = r"""/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define SHENG_GPU_RENDER_SLOTS 8
struct sheng_gpu_render_slot {
    _Atomic uint32_t seq;
    _Atomic uint64_t tid;
    _Atomic uint64_t tg_id;
    _Atomic uint64_t expire_abs;
};
static struct sheng_gpu_render_slot g_slots[SHENG_GPU_RENDER_SLOTS];
static _Atomic uint32_t g_wlock;
static _Atomic uint64_t g_max_expire;
static _Atomic uint64_t g_now = 1000;

static void note_gpu(uint64_t tid, uint64_t tg_id, uint64_t now, uint64_t lease) {
    const uint64_t expire = now + lease;
    uint32_t expected = 0u;
    if (!atomic_compare_exchange_strong_explicit(&g_wlock, &expected, 1u, memory_order_acquire, memory_order_relaxed))
        return;
    int target = -1, expired_slot = -1, oldest_slot = 0;
    uint64_t oldest_exp = UINT64_MAX;
    for (int i = 0; i < SHENG_GPU_RENDER_SLOTS; ++i) {
        const uint64_t stid = atomic_load_explicit(&g_slots[i].tid, memory_order_relaxed);
        const uint64_t sexp = atomic_load_explicit(&g_slots[i].expire_abs, memory_order_relaxed);
        if (stid == tid) { target = i; break; }
        if (stid == 0 || sexp <= now) { if (expired_slot < 0) expired_slot = i; }
        if (sexp < oldest_exp) { oldest_exp = sexp; oldest_slot = i; }
    }
    if (target < 0) target = expired_slot >= 0 ? expired_slot : oldest_slot;
    struct sheng_gpu_render_slot *s = &g_slots[target];
    if (atomic_load_explicit(&s->tid, memory_order_relaxed) == tid &&
        atomic_load_explicit(&s->tg_id, memory_order_relaxed) == tg_id) {
        atomic_store_explicit(&s->expire_abs, expire, memory_order_release);
    } else {
        const uint32_t seq = atomic_load_explicit(&s->seq, memory_order_relaxed);
        atomic_store_explicit(&s->seq, seq + 1u, memory_order_relaxed);
        atomic_thread_fence(memory_order_release);
        atomic_store_explicit(&s->tid, tid, memory_order_relaxed);
        atomic_store_explicit(&s->tg_id, tg_id, memory_order_relaxed);
        atomic_store_explicit(&s->expire_abs, expire, memory_order_relaxed);
        atomic_store_explicit(&s->seq, seq + 2u, memory_order_release);
    }
    if (expire > atomic_load_explicit(&g_max_expire, memory_order_relaxed))
        atomic_store_explicit(&g_max_expire, expire, memory_order_release);
    atomic_store_explicit(&g_wlock, 0u, memory_order_release);
}

static bool tid_active(uint64_t tid, uint64_t now) {
    if (atomic_load_explicit(&g_max_expire, memory_order_acquire) <= now) return false;
    for (int i = 0; i < SHENG_GPU_RENDER_SLOTS; ++i) {
        const uint32_t s1 = atomic_load_explicit(&g_slots[i].seq, memory_order_acquire);
        if (s1 & 1u) continue;
        const uint64_t stid = atomic_load_explicit(&g_slots[i].tid, memory_order_relaxed);
        const uint64_t sexp = atomic_load_explicit(&g_slots[i].expire_abs, memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        const uint32_t s2 = atomic_load_explicit(&g_slots[i].seq, memory_order_relaxed);
        if (s1 == s2 && stid == tid && sexp > now) return true;
    }
    return false;
}

static bool tg_active(uint64_t tg_id, uint64_t now) {
    if (atomic_load_explicit(&g_max_expire, memory_order_acquire) <= now) return false;
    for (int i = 0; i < SHENG_GPU_RENDER_SLOTS; ++i) {
        const uint32_t s1 = atomic_load_explicit(&g_slots[i].seq, memory_order_acquire);
        if (s1 & 1u) continue;
        const uint64_t stg = atomic_load_explicit(&g_slots[i].tg_id, memory_order_relaxed);
        const uint64_t sexp = atomic_load_explicit(&g_slots[i].expire_abs, memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        const uint32_t s2 = atomic_load_explicit(&g_slots[i].seq, memory_order_relaxed);
        if (s1 == s2 && stg == tg_id && sexp > now) return true;
    }
    return false;
}

static int pick_idle_model(uint64_t map, int prime_cpu, bool wants_prime) {
    const uint64_t prime_bit = 1ULL << prime_cpu;
    if (wants_prime) {
        if (map & prime_bit) return prime_cpu;
    } else if (map & ~prime_bit) {
        map &= ~prime_bit;
    }
    return map ? __builtin_ctzll(map) : -1;
}

static bool ep_bg_keep_active_model(int mode, bool has_gpu_render, int prime_cpu, uint32_t prime_role, uint64_t p_rec_mask) {
    if (mode == 0 || !has_gpu_render) return false;
    if (mode > 1) return true;
    if (prime_cpu >= 0 && prime_cpu < 64 && prime_role >= 3u) return true;
    const int rec_cpus = __builtin_popcountll(p_rec_mask);
    return rec_cpus > 0 && rec_cpus <= 4 && (p_rec_mask & (1ULL << 6)) == 0;
}

static _Atomic bool g_stop = false;
static void *reader_fn(void *arg) {
    (void)arg;
    while (!atomic_load_explicit(&g_stop, memory_order_relaxed)) {
        const uint64_t now = atomic_load_explicit(&g_now, memory_order_relaxed);
        (void)tid_active(9472, now);
        (void)tg_active(42, now);
    }
    return NULL;
}

int main(void) {
    /* Functional lease + expiry + per-thread isolation (Render tid=9472 vs C2 tid=9496). */
    note_gpu(9472, 42, 1000, 250);
    assert(tid_active(9472, 1100) == true);
    assert(tid_active(9496, 1100) == false);
    assert(tg_active(42, 1100) == true);
    assert(tid_active(9472, 1250) == false); /* expired */
    assert(tg_active(42, 1250) == false);

    /* Prime CPU 7 selection: Render prefers CPU 7; non-prime prefers Gold (3-6) and only uses 7 if Gold busy. */
    const uint64_t gold_and_prime = (1ULL << 3) | (1ULL << 4) | (1ULL << 7);
    assert(pick_idle_model(gold_and_prime, 7, true) == 7);
    assert(pick_idle_model(gold_and_prime, 7, false) == 3);
    assert(pick_idle_model(1ULL << 7, 7, false) == 7);

    /* ep-bg-keep gating: desktop 250 ms lease without active Prime render or Gold park allows E->P steal;
     * active Prime render (role >= 3), Gold park (0xBF/0x9F), or strict mode 2 blocks E->P UT/BG steal. */
    const uint64_t p_all = (1ULL << 3) | (1ULL << 4) | (1ULL << 5) | (1ULL << 6) | (1ULL << 7);
    const uint64_t p_shed1 = (1ULL << 3) | (1ULL << 4) | (1ULL << 5) | (1ULL << 7);
    const uint64_t p_shed2 = (1ULL << 3) | (1ULL << 4) | (1ULL << 7);
    assert(!ep_bg_keep_active_model(0, true, 7, 3, p_shed1));
    assert(!ep_bg_keep_active_model(1, false, 7, 3, p_shed1));
    assert(!ep_bg_keep_active_model(1, true, 7, 0, p_all));
    assert(!ep_bg_keep_active_model(1, true, 7, 2, p_all));
    assert(ep_bg_keep_active_model(1, true, 7, 3, p_all));
    assert(ep_bg_keep_active_model(1, true, 7, 0, p_shed1));
    assert(ep_bg_keep_active_model(1, true, 7, 0, p_shed2));
    assert(ep_bg_keep_active_model(2, true, 7, 0, p_all));

    /* Concurrent reader/writer stress under ASan/UBSan. */
    pthread_t readers[3];
    for (int i = 0; i < 3; ++i) assert(pthread_create(&readers[i], NULL, reader_fn, NULL) == 0);
    for (uint64_t step = 0; step < 20000; ++step) {
        const uint64_t now = 2000 + step;
        atomic_store_explicit(&g_now, now, memory_order_relaxed);
        note_gpu(9472 + (step % 12), 42 + (step % 4), now, 250);
    }
    atomic_store_explicit(&g_stop, true, memory_order_release);
    for (int i = 0; i < 3; ++i) assert(pthread_join(readers[i], NULL) == 0);
    printf("PASS: prime_lease_concurrency (functional + 20k concurrent seqlock stress)\n");
    return 0;
}
"""

cc = os.environ.get("CC", "clang")
flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined"]
with tempfile.TemporaryDirectory(prefix="thermal-policy-host-") as td:
    td_path = Path(td)
    exe1 = td_path / "thermal_policy_host"
    subprocess.run([cc, *flags, "-I", str(PACKAGE), str(PACKAGE / "tests/thermal_policy_host.c"), "-o", str(exe1)], check=True)
    subprocess.run([str(exe1)], check=True)

    c2 = td_path / "prime_lease.c"
    exe2 = td_path / "prime_lease"
    c2.write_text(PRIME_CONCURRENCY_C)
    subprocess.run([cc, *flags, "-pthread", str(c2), "-o", str(exe2)], check=True)
    subprocess.run([str(exe2)], check=True)

print("PASS: thermal policy & prime lease host suite")
