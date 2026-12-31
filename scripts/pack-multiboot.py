#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-Python Android v4 multiboot selector image packer, verifier, and unpacker.

Wraps a stock HyperOS ARM64 Linux kernel (ANDROID! v4 boot image) with the
bare-metal sheng-selector (PIANO-UEFI-SEL1) and BootShim + SILICIUM_UEFI.fd
payload so boot_a cold-boots persistently into the UEFI menu (macOS / Linux /
Windows 11 / HyperOS) while keeping the image under the 96 MiB boot_a limit.

Adapted from mccding/UniXNU-xiaomipad6spro (BSD-2-Clause-Patent).
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys

PAGE = 4096
V4_HEADER_SIZE = 1584
META_MAGIC = b"PIANO-UEFI-SEL1\0"
SEL_TAG = b"PIANO-SW-SEL-V1\0"
SELECTOR_ARGS = b"bootmonitor.bootmode=recovery\0bootmonitor.bootmode=poweroff_cg\0"
SELECTOR_STACK = 8192
BRANCH_RANGE = 1 << 27
ABL_KERNEL_BASE = 0xA8010000
KERNEL_RESERVED_END = 0xA8000000 + (256 << 20)
STOCK_PARTITION = 100663296  # 96 MiB boot_a / boot_b on Xiaomi Pad 6S Pro (sheng)
UNSIGNED_LIMIT = STOCK_PARTITION - (1 << 20)
SELECTOR_LIMIT = 65536


def fail(msg: str) -> None:
    raise SystemExit(f"error: {msg}")


def align(n: int, a: int = PAGE) -> int:
    return (n + a - 1) // a * a


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def avb_orig_size(data: bytes) -> int:
    if len(data) < 64:
        return len(data)
    f = data[-64:]
    if f[:4] != b"AVBf":
        return len(data)
    _, _, orig, vb_off, vb_size = struct.unpack_from(">IIQQQ", f, 4)
    if not (0 < orig <= vb_off and vb_off + vb_size <= len(data) - 64):
        fail("Malformed AVB footer on boot image")
    return orig


def read_v4_boot(data: bytes) -> dict:
    if len(data) < PAGE or data[:8] != b"ANDROID!":
        fail("Not a valid ANDROID! boot image")
    kernel_size, ramdisk_size, os_version, header_size = struct.unpack_from("<4I", data, 8)
    version = struct.unpack_from("<I", data, 40)[0]
    if version != 4 or header_size != V4_HEADER_SIZE:
        fail(f"Expected Android boot header v4 ({V4_HEADER_SIZE} B), got v{version} ({header_size} B)")
    sig_size = struct.unpack_from("<I", data, V4_HEADER_SIZE - 4)[0]
    ramdisk_offset = PAGE + align(kernel_size)
    end = ramdisk_offset + align(ramdisk_size) + align(sig_size)
    if end > len(data):
        fail(f"Boot image truncated: need {end} B, have {len(data)} B")
    return {
        "header": bytearray(data[:header_size]),
        "kernel": data[PAGE : PAGE + kernel_size],
        "ramdisk": data[ramdisk_offset : ramdisk_offset + ramdisk_size],
        "ramdisk_offset": ramdisk_offset,
        "ramdisk_size": ramdisk_size,
        "sig_size": sig_size,
        "os_version": os_version,
        "kernel_size": kernel_size,
    }


def wrap_v4_selector(kernel: bytes, selector: bytes, uefi: bytes, ramdisk_size: int) -> tuple[bytes, dict]:
    if len(kernel) < 64 or kernel[:2] != b"MZ" or kernel[56:60] != b"ARMd":
        fail("Stock kernel is not an ARM64 Linux Image (missing MZ / ARMd)")
    code1, _, image_size, flags = struct.unpack_from("<IQQQ", kernel, 4)
    if (code1 >> 26) != 0b000101:
        fail(f"Stock kernel second instruction {code1:#x} is not an unconditional AArch64 B branch")
    imm = code1 & 0x3FFFFFF
    if imm & 0x2000000:
        imm -= 0x4000000
    target_off = 4 + imm * 4
    if not (64 <= target_off <= len(kernel) - 4):
        fail(f"Stock kernel branch target {target_off:#x} out of kernel bounds")
    if image_size < len(kernel) or (flags & 1):
        fail("Unsupported stock kernel image_size or big-endian flags")
    if META_MAGIC in kernel:
        fail("Input kernel already contains PIANO-UEFI-SEL1 metadata")

    if not (SELECTOR_STACK < len(selector) <= SELECTOR_LIMIT) or (len(selector) % 4) != 0:
        fail(f"Invalid selector binary size: {len(selector)}")
    m = selector.find(META_MAGIC)
    if m < 0 or selector.find(META_MAGIC, m + 1) >= 0:
        fail("Selector must contain exactly one PIANO-UEFI-SEL1 metadata block")
    if selector[m + 80 : m + 96] != SEL_TAG:
        fail("Selector version tag mismatch (expected PIANO-SW-SEL-V1)")
    if any(selector[m + 16 : m + 80]):
        fail("Selector metadata fields must be zeroed prior to packing")
    args_end = m + 96 + len(SELECTOR_ARGS)
    stack = align(args_end, 16)
    if (m % 16) != 0 or stack + SELECTOR_STACK > len(selector):
        fail("Selector stack alignment or size out of range")
    if selector[m + 96 : args_end] != SELECTOR_ARGS or any(selector[stack : stack + SELECTOR_STACK]):
        fail("Selector bootmode args or uninitialized stack check failed")

    sel_off = align(image_size)
    uefi_off = align(sel_off + len(selector), 0x10000)
    end = uefi_off + len(uefi)
    total = align(end)
    if sel_off - 4 >= BRANCH_RANGE:
        fail(f"Selector offset {sel_off:#x} exceeds +/-128 MiB ARM64 B branch range")
    if ABL_KERNEL_BASE + total > KERNEL_RESERVED_END:
        fail(f"Combined image end {ABL_KERNEL_BASE + total:#x} exceeds ABL 256 MiB window")
    if PAGE + total + align(ramdisk_size) > UNSIGNED_LIMIT:
        fail("Combined boot image exceeds 95 MiB unsigned partition ceiling")

    out = bytearray(end)
    out[: len(kernel)] = kernel
    out[sel_off : sel_off + len(selector)] = selector
    out[uefi_off:end] = uefi
    struct.pack_into(
        "<QIIQQQQQQ",
        out,
        sel_off + m + 16,
        sel_off,
        code1,
        image_size & 0xFFFFFFFF,
        image_size,
        uefi_off,
        len(uefi),
        len(kernel),
        0,
        0,
    )
    struct.pack_into("<I", out, 4, 0x14000000 | ((sel_off - 4) // 4))
    struct.pack_into("<Q", out, 16, total)

    check = bytearray(out[: len(kernel)])
    struct.pack_into("<I", check, 4, code1)
    struct.pack_into("<Q", check, 16, image_size)
    if bytes(check) != kernel:
        fail("Internal error: stock kernel round-trip recovery check failed")

    return bytes(out), {
        "selector_offset": sel_off,
        "uefi_offset": uefi_off,
        "uefi_size": len(uefi),
        "image_size_old": image_size,
        "image_size_new": total,
        "kernel_size_old": len(kernel),
        "kernel_size_new": len(out),
    }


def pack_multiboot_image(stock_boot: bytes, selector: bytes, uefi_payload: bytes) -> tuple[bytes, dict]:
    orig_sz = avb_orig_size(stock_boot)
    boot = read_v4_boot(stock_boot[:orig_sz])
    wrapped_k, lay = wrap_v4_selector(boot["kernel"], selector, uefi_payload, boot["ramdisk_size"])
    h = bytearray(boot["header"])
    struct.pack_into("<I", h, 8, len(wrapped_k))
    struct.pack_into("<I", h, 1580, 0)
    ramdisk_tail = b""
    if boot["ramdisk_size"] > 0:
        ramdisk_tail = boot["ramdisk"] + b"\0" * (align(boot["ramdisk_size"]) - boot["ramdisk_size"])
    combined = (
        bytes(h)
        + b"\0" * (PAGE - len(h))
        + wrapped_k
        + b"\0" * (align(len(wrapped_k)) - len(wrapped_k))
        + ramdisk_tail
    )
    lay["total_bytes"] = len(combined)
    lay["sha256"] = sha256_bytes(combined)
    return combined, lay


def verify_multiboot_image(combined: bytes) -> dict:
    boot = read_v4_boot(combined)
    k = boot["kernel"]
    if len(combined) > STOCK_PARTITION:
        fail(f"Combined boot.img ({len(combined)} B) exceeds stock 96 MiB partition ({STOCK_PARTITION} B)")
    if len(k) < 64 or k[:2] != b"MZ" or k[56:60] != b"ARMd":
        fail("Wrapped kernel missing MZ/ARMd header")
    branch_insn, _, image_size, _ = struct.unpack_from("<IQQQ", k, 4)
    if (branch_insn >> 26) != 0b000101:
        fail(f"Wrapped kernel instruction 1 is not B imm26: {branch_insn:#x}")
    m = k.find(META_MAGIC)
    if m < 0:
        fail("Combined kernel missing PIANO-UEFI-SEL1 metadata")
    if k[m + 80 : m + 96] != SEL_TAG:
        fail("Combined kernel selector tag mismatch")
    sel_off, orig_code1, _, orig_img_sz, uefi_off, uefi_sz, k_orig_sz, _, _ = struct.unpack_from(
        "<QIIQQQQQQ", k, m + 16
    )
    expected_branch = 0x14000000 | ((sel_off - 4) // 4)
    if branch_insn != expected_branch:
        fail(f"Branch instruction mismatch: got {branch_insn:#x}, expected {expected_branch:#x}")
    if uefi_off + uefi_sz > len(k) or k_orig_sz > sel_off:
        fail("Metadata offsets out of bounds")
    return {
        "total_bytes": len(combined),
        "selector_offset": sel_off,
        "uefi_offset": uefi_off,
        "uefi_size": uefi_sz,
        "orig_kernel_size": k_orig_sz,
        "orig_image_size": orig_img_sz,
        "wrapped_image_size": image_size,
        "sha256": sha256_bytes(combined),
    }


def unpack_stock_boot(combined: bytes) -> bytes:
    boot = read_v4_boot(combined)
    k = boot["kernel"]
    m = k.find(META_MAGIC)
    if m < 0:
        fail("Not a PIANO-UEFI-SEL1 multiboot image")
    _, orig_code1, _, orig_img_sz, _, _, k_orig_sz, _, _ = struct.unpack_from("<QIIQQQQQQ", k, m + 16)
    orig_k = bytearray(k[:k_orig_sz])
    struct.pack_into("<I", orig_k, 4, orig_code1)
    struct.pack_into("<Q", orig_k, 16, orig_img_sz)
    h = bytearray(boot["header"])
    struct.pack_into("<I", h, 8, len(orig_k))
    struct.pack_into("<I", h, 1580, 0)
    ramdisk_tail = b""
    if boot["ramdisk_size"] > 0:
        ramdisk_tail = boot["ramdisk"] + b"\0" * (align(boot["ramdisk_size"]) - boot["ramdisk_size"])
    return (
        bytes(h)
        + b"\0" * (PAGE - len(h))
        + bytes(orig_k)
        + b"\0" * (align(len(orig_k)) - len(orig_k))
        + ramdisk_tail
    )


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_pack = sub.add_parser("pack", help="Combine stock HyperOS boot.img + selector.bin + UEFI payload")
    p_pack.add_argument("--stock-boot", type=Path, required=True, help="Stock HyperOS v4 boot.img")
    p_pack.add_argument("--selector", type=Path, required=True, help="Compiled selector.bin")
    p_pack.add_argument("--uefi", type=Path, required=True, help="BootShim + SILICIUM_UEFI.fd combined binary")
    p_pack.add_argument("-o", "--output", type=Path, required=True, help="Output multiboot boot_a.img")

    p_ver = sub.add_parser("verify", help="Verify a packed multiboot boot_a.img")
    p_ver.add_argument("image", type=Path)

    p_unp = sub.add_parser("unpack", help="Recover stock HyperOS boot.img from a multiboot image")
    p_unp.add_argument("image", type=Path)
    p_unp.add_argument("-o", "--output", type=Path, required=True)

    args = ap.parse_args(argv)
    if args.cmd == "pack":
        combined, info = pack_multiboot_image(
            args.stock_boot.read_bytes(),
            args.selector.read_bytes(),
            args.uefi.read_bytes(),
        )
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_bytes(combined)
        verify_multiboot_image(combined)
        print(json.dumps(info, indent=2))
        return 0
    if args.cmd == "verify":
        info = verify_multiboot_image(args.image.read_bytes())
        print(json.dumps(info, indent=2))
        return 0
    if args.cmd == "unpack":
        stock = unpack_stock_boot(args.image.read_bytes())
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_bytes(stock)
        print(f"Unpacked stock boot image ({len(stock)} bytes) -> {args.output}")
        return 0
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
