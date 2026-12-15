#!/usr/bin/env python3
"""Host tests of ShengAudioDsp.c, ShengCs35l43 integration, and extracted production BootDiagExport.c / BootLog.c hooks."""
import os
import platform
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'
CC = os.environ.get('CC', 'cc')

arch = platform.machine().lower()
no_fp_flags = (['-mgeneral-regs-only'] if arch in ('aarch64', 'arm64')
               else ['-mno-sse', '-mno-sse2', '-mno-mmx', '-mno-80387'] if arch in ('x86_64', 'amd64')
               else [])


def build_sysctl_tu_c() -> str:
    """Extracts the exact production unixnu_audio_eq & unixnu_audio_eq_diag block from BootDiagExport.c into its own C TU."""
    export_src = (PACKAGE / 'BootDiagExport.c').read_text()
    start = export_src.index('// Runtime speaker equalization & excursion/clipping protection mode')
    diag_decl = export_src.index('SYSCTL_PROC(_kern, OID_AUTO, unixnu_audio_eq_diag,', start)
    end = export_src.index(';\n', diag_decl) + 2
    edit_src = export_src[start:end].replace('__attribute__((weak_import))', '__attribute__((weak))')

    return r'''
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct sysctl_oid { int unused; };
struct sysctl_req { const void *oldptr; size_t oldlen; const void *newptr; size_t newlen; };
#define CTLTYPE_INT 2u
#define CTLTYPE_STRING 3u
#define CTLFLAG_RD 0x80000000u
#define CTLFLAG_RW 0x60000000u
#define CTLFLAG_ANYBODY 0x10000000u
#define CTLFLAG_LOCKED 0x00800000u
#define OID_AUTO (-1)
#define SYSCTL_HANDLER_ARGS (struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)

char host_out[512];
size_t host_out_len;
static int host_sysctl_out(struct sysctl_req *req, const void *data, size_t len) {
    if (len > sizeof host_out) return EOVERFLOW;
    memcpy(host_out, data, len);
    host_out_len = len;
    req->oldptr = host_out;
    req->oldlen = len;
    return 0;
}
static int sysctl_handle_int(struct sysctl_oid *oidp, int *valp, int arg2, struct sysctl_req *req) {
    (void)oidp; (void)arg2;
    if (req->oldptr) *(int *)(uintptr_t)req->oldptr = *valp;
    if (req->newptr) {
        if (req->newlen != sizeof(int)) return EINVAL;
        *valp = *(const int *)req->newptr;
    }
    return 0;
}
#define SYSCTL_OUT(req, data, len) host_sysctl_out((req), (data), (len))
#define JOIN2(a, b) a##b
#define JOIN(a, b) JOIN2(a, b)
#define SYSCTL_PROC(_a, _b, _c, flags, _e, _f, handler, _g, desc) \
    int (*const JOIN(h_, _c))(struct sysctl_oid *, void *, int, struct sysctl_req *) = handler; \
    const unsigned JOIN(f_, _c) = (flags); \
    const char *const JOIN(d_, _c) = (desc)

''' + edit_src + '\n'


def build_integration_driver_c() -> str:
    bootlog_src = (PACKAGE / 'BootLog.c').read_text()
    bl_start = bootlog_src.index('if (&sheng_audio_eq_diag) {')
    bl_end = bootlog_src.index('    }\n  }\n  // The microphone path', bl_start) + len('    }\n')
    bootlog_block = bootlog_src[bl_start:bl_end].replace('&sheng_audio_eq_diag', '1')

    return r'''
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ShengAudioDsp.h"
#include "ShengCs35l43.h"

struct sysctl_oid { int unused; };
struct sysctl_req { const void *oldptr; size_t oldlen; const void *newptr; size_t newlen; };
#define CTLTYPE_INT 2u
#define CTLTYPE_STRING 3u
#define CTLFLAG_RD 0x80000000u
#define CTLFLAG_RW 0x60000000u
#define CTLFLAG_ANYBODY 0x10000000u
#define CTLFLAG_LOCKED 0x00800000u

extern char host_out[512];
extern size_t host_out_len;
extern int (*const h_unixnu_audio_eq)(struct sysctl_oid *, void *, int, struct sysctl_req *);
extern int (*const h_unixnu_audio_eq_diag)(struct sysctl_oid *, void *, int, struct sysctl_req *);
extern const unsigned f_unixnu_audio_eq, f_unixnu_audio_eq_diag;
extern const char *const d_unixnu_audio_eq, *const d_unixnu_audio_eq_diag;

static int32_t sim_eq_ready;
static uint32_t sim_eq_mode = SHENG_AUDIO_EQ_BALANCED;
static ShengAudioDsp sim_dsp;
static uint8_t sim_amp_gain[CS35_AMPS];
static uint32_t sim_stepdowns;
static uint8_t sim_next_poll;
static uint32_t sim_amp_regs[CS35_AMPS][0x20000 / 4];

static uint32_t be32(const uint8_t *b) {
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}
static int run_sim_program(unsigned amp, const Cs35Step *steps, unsigned count, Cs35Run *run) {
    Cs35Action a;
    cs35_run_start(run, steps, count);
    for (unsigned g = 0; g < 200; ++g) {
        const int k = cs35_run_next(run, &a);
        if (k == Cs35Finished) return 1;
        if (k == Cs35Wait) continue;
        const uint32_t reg = be32(a.bytes);
        assert(reg < sizeof(sim_amp_regs[0]) && !(reg & 3u));
        if (a.read_length) {
            cs35_run_result(run, sim_amp_regs[amp][reg / 4u]);
        } else {
            sim_amp_regs[amp][reg / 4u] = be32(a.bytes + 4);
            cs35_run_result(run, 0);
        }
    }
    return 0;
}

int sheng_audio_eq_ctl(int set, int value) {
    if (!sim_eq_ready) return -1;
    if (!set) return (int)sim_eq_mode;
    if (!sheng_audio_dsp_valid_mode(value)) return -1;
    sim_eq_mode = (uint32_t)value;
    return value;
}
size_t sheng_audio_eq_diag(char *out, size_t capacity) {
    if (!sim_eq_ready) return 0;
    ShengAudioDspStats stats;
    sheng_audio_dsp_snapshot(&sim_dsp, &stats);
    stats.mode = sim_eq_mode;
    return sheng_audio_dsp_diag_text(&stats, sim_amp_gain, sim_stepdowns, out, capacity);
}

static size_t put(char *out, size_t at, size_t cap, const char *row, size_t row_cap) {
    (void)row_cap;
    const size_t n = strlen(row);
    assert(at + n + 2 < cap);
    memcpy(out + at, row, n);
    at += n;
    out[at++] = '\n';
    out[at] = '\0';
    return at;
}

int main(void) {
    unsigned checks = 0;
    #define CHK(x) do { if (!(x)) { fprintf(stderr, "integration:%d: FAIL %s\n", __LINE__, #x); return 1; } ++checks; } while (0)

    CHK(f_unixnu_audio_eq == (CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED) && d_unixnu_audio_eq[0] != '\0');
    CHK(f_unixnu_audio_eq_diag == (CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED) && d_unixnu_audio_eq_diag[0] != '\0');

    struct sysctl_req req = {0};
    CHK(h_unixnu_audio_eq(0, 0, 0, &req) == ENOENT);
    CHK(h_unixnu_audio_eq_diag(0, 0, 0, &req) == ENOENT);

    sim_eq_ready = 1;
    sheng_audio_dsp_init(&sim_dsp, sim_eq_mode);
    Cs35Step steps[CS35_MAX_STEPS];
    Cs35Run run;
    for (unsigned amp = 0; amp < CS35_AMPS; ++amp) {
        sim_amp_regs[amp][CS35_DEVID / 4] = 0x35a43u;
        sim_amp_regs[amp][CS35_AMP_GAIN / 4] = 0x13u;
        sim_amp_gain[amp] = (uint8_t)cs35_default_gain_db(amp);
        CHK(run_sim_program(amp, steps, cs35_init_program_gain(steps, cs35_slot(amp), sim_amp_gain[amp]), &run));
        const unsigned expected_db = (amp == 1u || amp == 3u) ? 15u : 18u;
        CHK(((sim_amp_regs[amp][CS35_AMP_GAIN / 4] >> 5) & 0x1fu) == expected_db);
    }

    int16_t period[480 * 2];
    for (unsigned i = 0; i < 480; ++i) {
        const int16_t s = (i >= 100 && i < 170) ? 0 : (int16_t)((i & 8u) ? 28000 : -28000);
        period[2 * i] = period[2 * i + 1] = s;
    }
    uint32_t run_q = 0, longest = 0, loud = 0;
    for (uint32_t i = 0; i < 480; ++i) {
        const int quiet = period[2 * i] == 0 && period[2 * i + 1] == 0;
        run_q = quiet ? run_q + 1 : 0;
        if (run_q > longest) longest = run_q;
        if (!quiet) ++loud;
    }
    CHK(longest == 70u && loud == 410u);
    sheng_audio_dsp_process(&sim_dsp, sim_eq_mode, period, 480);
    int nonzero_in_gap = 0;
    for (unsigned i = 100; i < 170; ++i) if (period[2 * i] != 0) ++nonzero_in_gap;
    CHK(nonzero_in_gap > 10);

    /* Also test dynamic 1 ms (48-frame) periods matching upstream PR #182 macOS low-latency mode! */
    int16_t fast_period[48 * 2];
    for (unsigned i = 0; i < 48; ++i) fast_period[2 * i] = fast_period[2 * i + 1] = 20000;
    sheng_audio_dsp_process(&sim_dsp, sim_eq_mode, fast_period, 48);

    sim_amp_regs[1][CS35_IRQ1_EINT_1 / 4] = 0x04000000u; /* TLH tweeter 15 -> 12 dB */
    sim_amp_regs[4][CS35_IRQ1_EINT_1 / 4] = 0x00400000u; /* BLL woofer  18 -> 15 dB */
    for (unsigned p = 1; p <= 1536; ++p) {
        if ((p & 255u) == 0u) {
            const unsigned amp = sim_next_poll++ % CS35_AMPS;
            CHK(run_sim_program(amp, steps, cs35_status_program(steps), &run));
            if (run.reads[0] & CS35_EINT1_ERRORS) {
                const unsigned next = cs35_protect_stepdown_db(sim_amp_gain[amp], run.reads[0]);
                if (next < sim_amp_gain[amp]) {
                    CHK(run_sim_program(amp, steps, cs35_gain_program(steps, next), &run));
                    sim_amp_gain[amp] = (uint8_t)next;
                    ++sim_stepdowns;
                }
            }
        }
    }
    CHK(sim_stepdowns == 2u);
    CHK(sim_amp_gain[1] == 12u && ((sim_amp_regs[1][CS35_AMP_GAIN / 4] >> 5) & 0x1fu) == 12u);
    CHK(sim_amp_gain[3] == 15u && sim_amp_gain[4] == 15u && ((sim_amp_regs[4][CS35_AMP_GAIN / 4] >> 5) & 0x1fu) == 15u);

    int cur = -1;
    req = (struct sysctl_req){ .oldptr = &cur, .oldlen = sizeof cur };
    CHK(h_unixnu_audio_eq(0, 0, 0, &req) == 0 && cur == 1);

    int bad = 3;
    req = (struct sysctl_req){ .oldptr = &cur, .oldlen = sizeof cur, .newptr = &bad, .newlen = sizeof bad };
    CHK(h_unixnu_audio_eq(0, 0, 0, &req) == EINVAL && sim_eq_mode == 1u);

    int m2 = SHENG_AUDIO_EQ_PROTECT_ONLY;
    req = (struct sysctl_req){ .oldptr = &cur, .oldlen = sizeof cur, .newptr = &m2, .newlen = sizeof m2 };
    CHK(h_unixnu_audio_eq(0, 0, 0, &req) == 0 && sim_eq_mode == 2u);

    req = (struct sysctl_req){0};
    CHK(h_unixnu_audio_eq_diag(0, 0, 0, &req) == 0);
    CHK(host_out_len > 40u && host_out[host_out_len - 1] == '\0' && strlen(host_out) + 1u == host_out_len);
    CHK(strstr(host_out, "mode=2 frames=528 ") == host_out);
    CHK(strstr(host_out, "amps=18/12/18/15/15/18 stepdowns=2") != NULL);

    char out[512] = {0}, row[240] = {0};
    size_t at = 0, cap = sizeof out;
    ''' + bootlog_block + r'''
    CHK(strstr(out, "[audio-eq] mode=2 frames=528 ") == out);
    CHK(strstr(out, "amps=18/12/18/15/15/18 stepdowns=2\n") != NULL);

    printf("PASS audio_integration: %u checks\n", checks);
    return 0;
}
'''


UNLINKED_CHECK_C = r'''
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
struct sysctl_oid { int unused; };
struct sysctl_req { const void *oldptr; size_t oldlen; const void *newptr; size_t newlen; };
extern int (*const h_unixnu_audio_eq)(struct sysctl_oid *, void *, int, struct sysctl_req *);
extern int (*const h_unixnu_audio_eq_diag)(struct sysctl_oid *, void *, int, struct sysctl_req *);
int main(void) {
    struct sysctl_req req = {0};
    if (h_unixnu_audio_eq(0, 0, 0, &req) != ENOTSUP) return 1;
    if (h_unixnu_audio_eq_diag(0, 0, 0, &req) != ENOTSUP) return 2;
    return 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    # 1. Verify ShengAudioDsp.c compiles cleanly with hardware floating-point/SIMD registers disabled (XNU kernel invariant).
    if no_fp_flags:
        nofp_obj = Path(tmp) / 'ShengAudioDsp.nofp.o'
        subprocess.run([CC, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O2', *no_fp_flags,
                        '-c', str(PACKAGE / 'ShengAudioDsp.c'), '-o', str(nofp_obj)], check=True)

    # 2. Build and run full frequency-response, 32-band smoothness, THD+N, SMPTE IMD, limiter and silence-decay checks under ASan+UBSan.
    exe = Path(tmp) / 'audio-dsp-host'
    subprocess.run([CC, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    str(PACKAGE / 'tests/audio_dsp_host.c'), str(PACKAGE / 'ShengAudioDsp.c'), '-lm', '-o', str(exe)], check=True)
    r1 = subprocess.run([str(exe)], capture_output=True, text=True)

    # 3. Compile extracted production BootDiagExport.c sysctl TU separately and verify weak-symbol ENOTSUP when AudioProbe is absent.
    sysctl_c = Path(tmp) / 'sysctl_tu.c'
    sysctl_c.write_text(build_sysctl_tu_c())
    sysctl_o = Path(tmp) / 'sysctl_tu.o'
    subprocess.run([CC, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    '-c', str(sysctl_c), '-o', str(sysctl_o)], check=True)

    unlinked_c = Path(tmp) / 'unlinked_main.c'
    unlinked_c.write_text(UNLINKED_CHECK_C)
    unlinked_exe = Path(tmp) / 'unlinked-host'
    subprocess.run([CC, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    str(unlinked_c), str(sysctl_o), '-o', str(unlinked_exe)], check=True)
    subprocess.run([str(unlinked_exe)], check=True)

    # 4. Link production sysctl TU + BootLog.c [audio-eq] + 6-amp CS35L43 fault protection + 1ms/10ms period checks under ASan+UBSan.
    integ_c = Path(tmp) / 'audio_integration.c'
    integ_c.write_text(build_integration_driver_c())
    integ_exe = Path(tmp) / 'audio-integration-host'
    subprocess.run([CC, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    '-I', str(PACKAGE), str(integ_c), str(sysctl_o), str(PACKAGE / 'ShengAudioDsp.c'), str(PACKAGE / 'ShengCs35l43.c'),
                    '-o', str(integ_exe)], check=True)
    r2 = subprocess.run([str(integ_exe)], capture_output=True, text=True)

sys.stderr.write(r1.stderr + r2.stderr)
out1 = r1.stdout.strip()
out2 = r2.stdout.strip()
print(f'{out1}; {out2}')
sys.exit(0 if r1.returncode == 0 and r2.returncode == 0 and out1.startswith('PASS') and out2.startswith('PASS') else 1)
