#!/usr/bin/env python3
"""Decode the versioned binary snapshot from kern.unixnu_cpufreq_lut."""
import argparse
import struct
import sys
from pathlib import Path


VERSION = 2
DOMAINS = 3
ENTRIES = 40
HEADER = struct.Struct("<4I")
DOMAIN = struct.Struct("<4IQQI40I4x")
FLAG_CAPTURED = 1 << 0
FLAG_ENABLED = 1 << 1
FLAG_DUPLICATE_FREQUENCY = 1 << 2
NO_DUPLICATE_INDEX = 0xFFFFFFFF
DOMAIN_INFO = ((0x17D91000, "0-2", 0, 3), (0x17D92000, "3-6", 3, 4), (0x17D93000, "7", 7, 1))


def parse(data: bytes):
    expected_size = HEADER.size + DOMAINS * DOMAIN.size
    if len(data) != expected_size:
        raise ValueError(f"expected {expected_size} bytes, got {len(data)}")
    version, byte_size, domain_count, entries_per_domain = HEADER.unpack_from(data)
    if (version, byte_size, domain_count, entries_per_domain) != (VERSION, expected_size, DOMAINS, ENTRIES):
        raise ValueError(
            "unsupported or malformed snapshot header: "
            f"version={version} size={byte_size} domains={domain_count} entries={entries_per_domain}"
        )
    result = []
    offset = HEADER.size
    for index in range(DOMAINS):
        values = DOMAIN.unpack_from(data, offset)
        offset += DOMAIN.size
        flags, row_count, first_cpu, cpu_count, base, sample_ns, duplicate_index, *rows = values
        if row_count > ENTRIES:
            raise ValueError(f"domain {index}: row_count {row_count} exceeds {ENTRIES}")
        if flags & ~(FLAG_CAPTURED | FLAG_ENABLED | FLAG_DUPLICATE_FREQUENCY):
            raise ValueError(f"domain {index}: unknown flags 0x{flags:x}")
        if bool(flags & FLAG_CAPTURED) != bool(row_count):
            raise ValueError(f"domain {index}: captured flag and row_count disagree")
        captured = bool(flags & FLAG_CAPTURED)
        if captured and (not flags & FLAG_ENABLED or row_count != ENTRIES):
            raise ValueError(f"domain {index}: captured LUT must contain all {ENTRIES} enabled rows")
        has_candidate = duplicate_index != NO_DUPLICATE_INDEX
        if bool(flags & FLAG_DUPLICATE_FREQUENCY) != has_candidate:
            raise ValueError(f"domain {index}: duplicate-frequency flag and candidate index disagree")
        if has_candidate and (not captured or duplicate_index == 0 or duplicate_index >= row_count):
            raise ValueError(f"domain {index}: invalid duplicate-frequency candidate index {duplicate_index}")
        if not captured and duplicate_index != NO_DUPLICATE_INDEX:
            raise ValueError(f"domain {index}: uncaptured LUT has a duplicate-frequency candidate")
        expected_base, _, expected_first_cpu, expected_cpu_count = DOMAIN_INFO[index]
        if base not in (0, expected_base):
            raise ValueError(f"domain {index}: unexpected register base 0x{base:x}")
        if captured and (first_cpu, cpu_count, base) != (expected_first_cpu, expected_cpu_count, expected_base):
            raise ValueError(f"domain {index}: CPU range or register base does not match the SM8550 domain")
        result.append({
            "index": index,
            "flags": flags,
            "row_count": row_count,
            "first_cpu": first_cpu,
            "cpu_count": cpu_count,
            "base": base,
            "sample_ns": sample_ns,
            "duplicate_frequency_index": duplicate_index if has_candidate else None,
            "rows": rows[:row_count],
        })
    return result


def frequency_khz(raw: int) -> int:
    source = (raw >> 30) & 0x3
    l_value = raw & 0xFF
    return 300_000 if source == 0 else 19_200 * l_value


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("snapshot", type=Path, help="raw bytes saved with sysctl -b")
    args = parser.parse_args()
    try:
        domains = parse(args.snapshot.read_bytes())
    except (OSError, ValueError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2

    print(f"version={VERSION} domains={DOMAINS} entries_per_domain={ENTRIES}")
    print("domain index raw_hex source core_count l_value decoded_khz duplicate_frequency_candidate")
    for domain in domains:
        index = domain["index"]
        flags = domain["flags"]
        base, cpus, _, _ = DOMAIN_INFO[index]
        print(
            f"d{index} cpus={cpus} base=0x{base:08x} captured={int(bool(flags & FLAG_CAPTURED))} "
            f"enabled={int(bool(flags & FLAG_ENABLED))} rows={domain['row_count']} "
            f"duplicate_frequency_index={domain['duplicate_frequency_index']} sample_ns={domain['sample_ns']}"
        )
        for row_index, raw in enumerate(domain["rows"]):
            source = (raw >> 30) & 0x3
            core_count = (raw >> 16) & 0x7
            l_value = raw & 0xFF
            candidate = row_index == domain["duplicate_frequency_index"]
            print(
                f"{index} {row_index} {raw:08x} {source} {core_count} {l_value} "
                f"{frequency_khz(raw)} {int(candidate)}"
            )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
