#!/usr/bin/env python3
"""Extract fpcsheng.mbn from an official NON-HLOS.bin image.

Usage:
    python3 scripts/extract-fpcsheng.py /path/to/NON-HLOS.bin

The input image is opened read-only.  It is expected to be a FAT16 filesystem
containing the split fingerprint TA files fpcsheng.mdt and fpcsheng.b00...
The output fpcsheng.mbn is written to the current working directory.
"""
from __future__ import annotations

import argparse
import hashlib
import mmap
import os
import struct
import sys
from pathlib import Path


class ExtractError(RuntimeError):
    pass


def u16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


class Fat16Image:
    def __init__(self, path: Path):
        self.path = path
        self.file = path.open("rb")
        self.data = mmap.mmap(self.file.fileno(), 0, access=mmap.ACCESS_READ)
        data = self.data
        if len(data) < 512:
            raise ExtractError("input is too small to be a FAT16 image")
        self.bytes_per_sector = u16(data, 11)
        self.sectors_per_cluster = data[13]
        self.reserved_sectors = u16(data, 14)
        self.fat_count = data[16]
        self.root_entry_count = u16(data, 17)
        total16 = u16(data, 19)
        self.fat_size = u16(data, 22)
        total32 = u32(data, 32)
        if self.bytes_per_sector not in (512, 1024, 2048, 4096):
            raise ExtractError("unsupported FAT sector size")
        if self.sectors_per_cluster not in (1, 2, 4, 8, 16, 32, 64, 128):
            raise ExtractError("unsupported FAT cluster size")
        if self.reserved_sectors < 1 or self.fat_count < 1 or self.root_entry_count == 0 or self.fat_size == 0:
            raise ExtractError("not a supported FAT16 image")
        total_sectors = total16 or total32
        if total_sectors == 0:
            raise ExtractError("invalid FAT total sector count")
        root_dir_sectors = (self.root_entry_count * 32 + self.bytes_per_sector - 1) // self.bytes_per_sector
        self.fat_start = self.reserved_sectors * self.bytes_per_sector
        self.root_start = self.fat_start + self.fat_count * self.fat_size * self.bytes_per_sector
        self.root_bytes = self.root_entry_count * 32
        self.data_start = self.root_start + root_dir_sectors * self.bytes_per_sector
        data_sectors = total_sectors - (self.reserved_sectors + self.fat_count * self.fat_size + root_dir_sectors)
        self.cluster_bytes = self.bytes_per_sector * self.sectors_per_cluster
        self.cluster_count = data_sectors // self.sectors_per_cluster
        if not (4085 <= self.cluster_count < 65525):
            raise ExtractError("image is not FAT16 (cluster count outside FAT16 range)")
        if self.fat_start + self.fat_size * self.bytes_per_sector > len(data):
            raise ExtractError("FAT table extends beyond image")
        if self.data_start > len(data):
            raise ExtractError("data region starts beyond image")

    def close(self):
        self.data.close()
        self.file.close()

    def fat_entry(self, cluster):
        offset = self.fat_start + cluster * 2
        if offset + 2 > self.fat_start + self.fat_size * self.bytes_per_sector:
            raise ExtractError(f"cluster {cluster} outside FAT table")
        return u16(self.data, offset)

    def read_clusters(self, start, size=None):
        if start < 2:
            raise ExtractError(f"invalid start cluster {start}")
        out = bytearray()
        cluster = start
        seen = set()
        while 2 <= cluster < 0xFFF8:
            if cluster in seen:
                raise ExtractError("FAT cluster chain loop")
            if cluster >= self.cluster_count + 2:
                raise ExtractError(f"cluster {cluster} outside data region")
            seen.add(cluster)
            offset = self.data_start + (cluster - 2) * self.cluster_bytes
            chunk = self.data[offset : offset + self.cluster_bytes]
            if len(chunk) != self.cluster_bytes:
                raise ExtractError(f"cluster {cluster} extends beyond image")
            out.extend(chunk)
            if size is not None and len(out) >= size:
                return bytes(out[:size])
            cluster = self.fat_entry(cluster)
        if cluster < 0xFFF8:
            raise ExtractError("invalid FAT cluster chain terminator")
        if size is not None:
            if len(out) < size:
                raise ExtractError("short FAT cluster chain for file")
            return bytes(out[:size])
        return bytes(out)

    @staticmethod
    def lfn_piece(entry):
        return entry[1:11] + entry[14:26] + entry[28:32]

    @staticmethod
    def short_name(entry):
        base = entry[0:8].decode("latin1").rstrip(" ")
        ext = entry[8:11].decode("latin1").rstrip(" ")
        if base.startswith("\x05"):
            base = "\xe5" + base[1:]
        return base + ("." + ext if ext else "")

    def directory_entries(self, raw, prefix, seen_dirs):
        results = []
        lfn_parts = []
        for offset in range(0, len(raw) - 31, 32):
            entry = raw[offset : offset + 32]
            first = entry[0]
            if first == 0x00:
                break
            if first == 0xE5:
                lfn_parts = []
                continue
            attr = entry[11]
            if attr == 0x0F:
                seq = first & 0x1F
                if first & 0x40:
                    lfn_parts = []
                lfn_parts.append((seq, self.lfn_piece(entry)))
                continue
            if attr & 0x08:
                lfn_parts = []
                continue
            short = self.short_name(entry)
            long_name = None
            if lfn_parts:
                pieces = [piece for _, piece in sorted(lfn_parts, key=lambda item: item[0])]
                try:
                    long_name = b"".join(pieces).decode("utf-16le").split("\x00", 1)[0]
                except UnicodeDecodeError:
                    long_name = None
            lfn_parts = []
            if short in (".", ".."):
                continue
            name = long_name or short
            cluster = u16(entry, 26)
            size = u32(entry, 28)
            full_path = prefix + name
            if attr & 0x10:
                if cluster < 2:
                    continue
                if cluster in seen_dirs:
                    continue
                seen_dirs.add(cluster)
                raw_dir = self.read_clusters(cluster)
                results.extend(self.directory_entries(raw_dir, full_path + "/", seen_dirs))
            else:
                results.append((full_path, cluster, size))
        return results

    def list_files(self):
        root = bytes(self.data[self.root_start : self.root_start + self.root_bytes])
        return self.directory_entries(root, "", set())


def find_manifest(start: Path = Path.cwd()) -> Path | None:
    script_root = Path(__file__).resolve().parents[1]
    device = Path(os.environ.get("UNIXNU_DEVICE") or start)
    candidates = [
        start / "firmware/fingerprint/manifest.json",
        start / "UniXNU-sheng/firmware/fingerprint/manifest.json",
        device / "firmware/fingerprint/manifest.json",
        script_root / "UniXNU-sheng/firmware/fingerprint/manifest.json",
        script_root / "firmware/fingerprint/manifest.json",
    ]
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    return None


def verify_manifest(output: bytes) -> tuple[bool, str]:
    manifest_path = find_manifest()
    if manifest_path is None:
        return False, "manifest.json not found; skipped stock hash verification"
    import json

    manifest = json.loads(manifest_path.read_text())
    entry = manifest.get("files", {}).get("fpcsheng.mbn")
    if not isinstance(entry, dict):
        raise ExtractError(f"{manifest_path}: no fpcsheng.mbn entry")
    digest = hashlib.sha256(output).hexdigest()
    allowed = [entry.get("sha256", "")] + list(entry.get("alt_sha256", []))
    if len(output) != entry.get("bytes") or digest not in allowed:
        raise ExtractError(
            f"reconstructed fpcsheng.mbn does not match {manifest_path} "
            f"(size {len(output)}, sha256 {digest})"
        )
    return True, f"matches {manifest_path}"


def extract(image_path: Path) -> bytes:
    fat = Fat16Image(image_path)
    try:
        files = {}
        for full_path, cluster, size in fat.list_files():
            base = full_path.rsplit("/", 1)[-1].lower()
            if base == "fpcsheng.mdt" or (base.startswith("fpcsheng.b") and len(base) == 12 and base[10:].isdigit()):
                if base in files:
                    raise ExtractError(f"duplicate {base} in FAT image")
                files[base] = (full_path, cluster, size)

        if "fpcsheng.mdt" not in files:
            raise ExtractError("fpcsheng.mdt not found in NON-HLOS.bin")
        _, cluster, size = files["fpcsheng.mdt"]
        mdt = fat.read_clusters(cluster, size)

        if len(mdt) < 64 or mdt[:4] != b"\x7fELF" or mdt[4] != 2 or mdt[5] != 1:
            raise ExtractError("fpcsheng.mdt is not a 64-bit little-endian ELF file")
        (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags,
         e_ehsize, e_phentsize, e_phnum) = struct.unpack_from("<HHIQQQIHHH", mdt, 16)
        if e_machine != 183 or e_phentsize != 56 or e_phnum == 0:
            raise ExtractError("unexpected fpcsheng.mdt ELF header")
        if e_phoff + e_phnum * e_phentsize > len(mdt):
            raise ExtractError("fpcsheng.mdt program headers are truncated")

        headers = []
        for index in range(e_phnum):
            p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from(
                "<IIQQQQQQ", mdt, e_phoff + index * e_phentsize
            )
            headers.append((p_offset, p_filesz))

        output_size = max(offset + filesz for offset, filesz in headers)
        if output_size <= 0 or output_size > 512 * 1024 * 1024:
            raise ExtractError(f"unreasonable fpcsheng.mbn size {output_size}")
        output = bytearray(output_size)

        for index, (p_offset, p_filesz) in enumerate(headers):
            if p_filesz == 0:
                continue
            name = f"fpcsheng.b{index:02d}"
            if name not in files:
                raise ExtractError(f"missing split TA segment {name}")
            _, seg_cluster, seg_size = files[name]
            if seg_size != p_filesz:
                raise ExtractError(f"{name} size {seg_size} does not match ELF segment size {p_filesz}")
            segment = fat.read_clusters(seg_cluster, seg_size)
            existing = output[p_offset : p_offset + p_filesz]
            for old, new in zip(existing, segment):
                if old and old != new:
                    raise ExtractError(f"overlapping ELF segments disagree at {name}")
            output[p_offset : p_offset + p_filesz] = segment

        return bytes(output)
    finally:
        fat.close()


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("non_hlos", type=Path, help="path to NON-HLOS.bin")
    args = parser.parse_args(argv)

    image = args.non_hlos
    if not image.is_file():
        print(f"error: file not found: {image}", file=sys.stderr)
        return 1
    try:
        output = extract(image)
        verified, note = verify_manifest(output)
    except (OSError, ExtractError, ValueError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1

    destination = Path.cwd() / "fpcsheng.mbn"
    temporary = Path.cwd() / ".fpcsheng.mbn.tmp"
    temporary.write_bytes(output)
    temporary.replace(destination)
    digest = hashlib.sha256(output).hexdigest()
    print(f"wrote {destination} ({len(output)} bytes)")
    print(f"sha256 {digest}")
    if verified:
        print(note)
    else:
        print(f"warning: {note}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
