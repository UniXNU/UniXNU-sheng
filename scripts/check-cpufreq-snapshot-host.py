#!/usr/bin/env python3
"""Compile and run host tests against the production CPU-frequency snapshot code."""
import os
import importlib.util
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'package'
FIXTURE = PACKAGE / 'tests/cpufreq_snapshot_host.cpp'
EXPORT = PACKAGE / 'BootDiagExport.c'


def run(command, **kwargs):
    result = subprocess.run(command, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=30, **kwargs)
    if result.returncode:
        if result.stdout:
            print(result.stdout, end='')
        if result.stderr:
            print(result.stderr, end='', file=__import__('sys').stderr)
        raise SystemExit('FAIL: command exited {}'.format(result.returncode))
    if result.stdout:
        print(result.stdout, end='')
    if result.stderr:
        print(result.stderr, end='', file=__import__('sys').stderr)
    return result


def sysctl_fixture():
    source = EXPORT.read_text()
    start = source.index('// The cached CPU sampler is independent of diagnostic export;')
    lut_decl = source.index('SYSCTL_PROC(_kern, OID_AUTO, unixnu_cpufreq_lut,', start)
    end = source.index(';\n', lut_decl) + 2
    production = source[start:end]
    prefix = r'''#include <errno.h>
#include <stddef.h>
#include <string.h>
struct sysctl_oid { int unused; };
struct sysctl_req { const void *data; size_t length; };
#define CTLTYPE_STRING 1u
#define CTLTYPE_OPAQUE 8u
#define CTLFLAG_RD 2u
#define CTLFLAG_LOCKED 4u
#define OID_AUTO 0
#define SYSCTL_HANDLER_ARGS (struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
static char host_output[2048];
static size_t host_length;
static int host_sysctl_out(struct sysctl_req *req, const void *data, size_t length) {
  if (length > sizeof host_output) return EOVERFLOW;
  memcpy(host_output, data, length);
  host_length = length;
  req->data = host_output;
  req->length = length;
  return 0;
}
#define SYSCTL_OUT(req, data, length) host_sysctl_out((req), (data), (length))
#define HOST_JOIN_INNER(a, b) a##b
#define HOST_JOIN(a, b) HOST_JOIN_INNER(a, b)
#define SYSCTL_PROC(_a,_b,_c,flags,_e,_f,handler,_g,_h) \
  static int (*const HOST_JOIN(host_handler_, _c))(struct sysctl_oid *, void *, int, struct sysctl_req *) = handler; \
  static const unsigned HOST_JOIN(host_flags_, _c) = (flags)
'''
    suffix = r'''
int host_sysctl_test(void) {
  if (host_flags_unixnu_cpufreq != (CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED)) return 1;
  struct sysctl_req req = {0};
  if (host_handler_unixnu_cpufreq(0, 0, 0, &req)) return 2;
  if (req.data != host_output || req.length != host_length || !host_length) return 3;
  if (host_output[host_length - 1] != '\0') return 4;
  if (strlen(host_output) + 1 != host_length) return 5;
  return 0;
}
int host_sysctl_lut_test(void) {
  if (host_flags_unixnu_cpufreq_lut != (CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED)) return 1;
  struct sysctl_req req = {0};
  if (host_handler_unixnu_cpufreq_lut(0, 0, 0, &req)) return 2;
  if (req.data != host_output || req.length != sizeof(sheng_cpufreq_lut_snapshot)) return 3;
  sheng_cpufreq_lut_snapshot snapshot;
  memcpy(&snapshot, req.data, sizeof snapshot);
  if (snapshot.version != SHENG_CPUFREQ_LUT_VERSION || snapshot.byte_size != sizeof snapshot) return 4;
  return 0;
}
'''
    return prefix + production + suffix


def check_decoder():
    decoder_path = ROOT / 'scripts/decode-cpufreq-lut.py'
    spec = importlib.util.spec_from_file_location('decode_cpufreq_lut', decoder_path)
    decoder = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(decoder)
    rows_with_candidate = [0, 0] + [((1 << 30) | (2 << 16) | i) for i in range(3, 41)]
    rows_without_candidate = [((1 << 30) | (2 << 16) | i) for i in range(1, 41)]
    packed_domains = [
        decoder.DOMAIN.pack(7, 40, 0, 3, 0x17D91000, 123456, 1, *rows_with_candidate),
        decoder.DOMAIN.pack(3, 40, 3, 4, 0x17D92000, 123457, decoder.NO_DUPLICATE_INDEX, *rows_without_candidate),
        decoder.DOMAIN.pack(0, 0, 0, 0, 0, 0, decoder.NO_DUPLICATE_INDEX, *([0] * 40)),
    ]
    size = decoder.HEADER.size + decoder.DOMAINS * decoder.DOMAIN.size
    data = decoder.HEADER.pack(decoder.VERSION, size, decoder.DOMAINS, decoder.ENTRIES) + b''.join(packed_domains)
    parsed = decoder.parse(data)
    assert len(parsed[0]['rows']) == 40 and parsed[0]['duplicate_frequency_index'] == 1
    assert parsed[0]['rows'][0] == parsed[0]['rows'][1] == 0
    assert decoder.frequency_khz(parsed[0]['rows'][0]) == 300_000
    assert parsed[1]['duplicate_frequency_index'] is None and len(parsed[1]['rows']) == 40
    assert not parsed[2]['rows'] and parsed[2]['duplicate_frequency_index'] is None
    with tempfile.TemporaryDirectory(prefix='cpufreq-lut-decode-') as temp:
        snapshot_path = Path(temp) / 'snapshot.bin'
        snapshot_path.write_bytes(data)
        decoded = subprocess.run([sys.executable, str(decoder_path), str(snapshot_path)],
                                 text=True, capture_output=True, timeout=10)
        if decoded.returncode:
            raise SystemExit('FAIL: LUT decoder CLI: ' + decoded.stderr.strip())
        assert 'version=2 domains=3 entries_per_domain=40' in decoded.stdout
        assert 'duplicate_frequency_index=1' in decoded.stdout
        assert '0 39 40020028' in decoded.stdout
    bad = decoder.DOMAIN.pack(7, 40, 0, 3, 0x17D91000, 123456, 40, *rows_with_candidate)
    try:
        decoder.parse(decoder.HEADER.pack(decoder.VERSION, size, decoder.DOMAINS, decoder.ENTRIES) + bad + b''.join(packed_domains[1:]))
    except ValueError:
        pass
    else:
        raise SystemExit('FAIL: decoder accepted an out-of-range duplicate-frequency candidate')
    print('PASS: LUT decoder ABI v2, complete rows, candidate marker and malformed-index rejection')


with tempfile.TemporaryDirectory(prefix='cpufreq-snapshot-host-') as temp:
    temp = Path(temp)
    fake = temp / 'fake'
    for header in ('IOKit/IOService.h', 'IOKit/IOLib.h', 'IOKit/IOMemoryDescriptor.h',
                   'pexpert/pexpert.h', 'kern/thread.h', 'mach/mach_time.h'):
        path = fake / header
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('#pragma once\n')

    c_source = temp / 'sysctl_host.c'
    c_object = temp / 'sysctl_host.o'
    rpmh_object = temp / 'qcom_rpmh.o'
    c_source.write_text(sysctl_fixture())
    exe = temp / 'cpufreq-snapshot-host'
    cc = os.environ.get('CC', 'clang')
    cxx = os.environ.get('CXX', 'clang++')
    sanitizers = ['-fsanitize=address,undefined']
    common = ['-Wall', '-Wextra', '-Werror', '-O1', '-g'] + sanitizers
    run([cc, '-std=c11'] + common + ['-I', str(PACKAGE), '-c', str(c_source), '-o', str(c_object)])
    run([cc, '-std=c11'] + common + ['-I', str(PACKAGE), '-c', str(PACKAGE / 'QcomRpmh.c'), '-o', str(rpmh_object)])
    run([cxx, '-std=gnu++2b'] + common + ['-Wno-unused-parameter', '-pthread', '-Wl,-U,_qcom_pmgr_bcm_batch_kbps', '-I', str(fake),
         '-I', str(PACKAGE), str(FIXTURE), str(c_object), str(rpmh_object), '-o', str(exe)])

    scenarios = ('disabled', 'lock-failure', 'mode1', 'mode2', 'mode3', 'no-thread', 'mode4',
                 'lut-full-preserved', 'boost-default-off', 'boost-thermal-gate', 'mem-bcm-completion',
                 'power-policy-lpm', 'panel-off-policy', 'thermal-derating', 'sleep-quiesce',
                 'ack-thermal-policy', 'e-headroom-policy', 'gold-shed-policy', 'desktop-framing-no-choke',
                 'd0-hid-boost', 'game-knee-policy', 'bright-idle-l3', 'panel-off-park', 'bright-save-policy')
    for scenario in scenarios:
        run([str(exe), scenario])

check_decoder()

print('PASS: production CPU frequency snapshot host suite')
