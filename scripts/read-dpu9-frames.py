#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compare two local sheng display samples. No device access or raw log output."""
import argparse
from pathlib import Path
import re
from uuid import UUID


def sample(text):
    lines = text.splitlines()

    def row(label):
        matches = [line[len(label):] for line in lines if line.startswith(label)]
        if len(matches) != 1:
            raise ValueError
        return matches[0]

    def values(label, spec, bits=32):
        pattern = []
        for token in spec.split():
            name, _, count = token.partition(':')
            pattern.append(re.escape(name) + '=' + '/'.join([r'([0-9]+)'] * int(count or '1')))
        match = re.fullmatch(' '.join(pattern), row(label))
        if not match:
            raise ValueError
        result = tuple(map(int, match.groups()))
        if any(n >= 1 << bits for n in result):
            raise ValueError
        return result

    boot = UUID(row('kern.bootsessionuuid: '))
    if boot.version != 4:
        raise ValueError
    clock = values('[disp clock] ', 'uptime_us mach_abs', 64)
    counts = values('[dpu9 layers] n=0/1/2/3/4 ', 'present:5 latched:5')
    proposals = values('[planes in] ', 'update:4 yuv:4 accepted_yuv rejected_yuv reject:4 detail:5 valid3 valid4')
    planes = re.fullmatch(
        r'dual=([0-9]+) three_yuv=([0-9]+) four_yuv=([0-9]+) four_dual=([0-9]+) '
        r'desktop_pair_cursor=([0-9]+) cursor=[0-3] active=[0-9a-f] yuv=[0-9a-f]',
        row('[planes out] '))
    if not planes:
        raise ValueError
    output = tuple(map(int, planes.groups()))
    if max(output) >= 1 << 32:
        raise ValueError
    store = values('[video store] ', 'nv12 p010 inherit fail bytes total_us max_us stale', 64)
    counters = (counts[4], counts[9], output[3], output[4], proposals[8], proposals[9])
    return boot, clock, counters, (store[3], store[7])


def compare(before, after):
    a, start, first, old = sample(before)
    b, end, last, new = sample(after)
    if a != b or end[0] <= start[0] or end[1] <= start[1]:
        raise ValueError
    # Reject backwards counters and ambiguous deltas. Small wraps are valid.
    delta = tuple((y - x) % (1 << 32) for x, y in zip(first, last))
    if max(delta) >= 1 << 31 or any(y < x for x, y in zip(old, new)):
        raise ValueError
    present, latched, dual, pair, accepted, rejected = delta
    fail, stale = (y - x for x, y in zip(old, new))
    # The two providers are sampled separately. Require both confirmations.
    result = bool(latched and dual and pair)
    return result, (f'accepted_yuv={accepted} rejected_yuv={rejected} '
                    f'present4={present} latched4={latched} four_dual={dual} desktop_pair_cursor={pair} '
                    f'store_fail={fail} stale={stale} confirmed={int(result)}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('before', type=Path)
    parser.add_argument('after', type=Path)
    args = parser.parse_args()
    try:
        ok, report = compare(args.before.read_text(), args.after.read_text())
    except (ValueError, OSError):
        parser.error('Expected two complete, ordered display samples from the same boot')
    print(report)
    return 0 if ok else 1


if __name__ == '__main__':
    raise SystemExit(main())
