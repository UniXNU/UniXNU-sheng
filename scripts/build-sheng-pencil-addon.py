#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run NativeFocusPenPro host tests and build the signed uke-pencild userspace daemon for sheng iPadOS 27."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import subprocess
import tempfile

LABEL = "org.unixnu.uke.pencild"


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def run_host_tests(pen_dir: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="focus-pen-tests-") as tmp:
        tmp_path = Path(tmp)
        radio_bin = tmp_path / "native-focus-pen-radio"
        stroke_bin = tmp_path / "native-focus-pen-stroke"
        subprocess.run(
            [
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                str(pen_dir / "Test/uke_pen_radio_host.c"),
                str(pen_dir / "UkePenRadioProtocol.c"),
                "-o", str(radio_bin),
            ],
            check=True,
        )
        subprocess.run([str(radio_bin)], check=True)
        subprocess.run(
            [
                "c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                str(pen_dir / "Test/uke_pen_stroke_host.cpp"),
                "-o", str(stroke_bin),
            ],
            check=True,
        )
        subprocess.run([str(stroke_bin)], check=True)
    print("PASS: NativeFocusPenPro radio & stroke host tests")


def host_bt_address(seed_hex: str) -> bytes:
    seed = bytes.fromhex(seed_hex.zfill(16))
    value = 0xCBF29CE484222325
    for b in b"unixnu-bluetooth" + seed:
        value = ((value ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    addr = bytearray(value.to_bytes(8, "little")[:6])
    addr[0] = (addr[0] & 0xFE) | 2
    return bytes(addr)


def build_pencild(pen_dir: Path, out_dir: Path, page_size: int, seed_hex: str) -> dict:
    sdk = subprocess.check_output(
        ["xcrun", "--sdk", "iphoneos", "--show-sdk-path"], text=True
    ).strip()
    out_dir.mkdir(parents=True, exist_ok=True)
    bin_dir = out_dir / "bluetooth-bin"
    bin_dir.mkdir(parents=True, exist_ok=True)
    binary = bin_dir / "uke-pencild"

    entitlements_path = out_dir / "pencild.entitlements.plist"
    entitlements = {
        "com.apple.private.tcc.allow": ["kTCCServiceBluetoothAlways"],
        "com.apple.bluetooth.system": True,
        "com.apple.private.hid.client.event-dispatch": True,
    }
    entitlements_path.write_bytes(plistlib.dumps(entitlements))

    info_path = out_dir / "pencild.info.plist"
    info_path.write_bytes(
        plistlib.dumps(
            {
                "CFBundleIdentifier": LABEL,
                "CFBundleName": "Sheng Focus Pen Pro",
                "NSBluetoothAlwaysUsageDescription": "Connects the Xiaomi Focus Pen Pro.",
                "UIBackgroundModes": ["bluetooth-central"],
                "UkeP81cHostAddress": host_bt_address(seed_hex),
            }
        )
    )

    sources = [
        str(pen_dir / "UkePencilPair.m"),
        str(pen_dir / "UkePenRadio.m"),
        str(pen_dir / "UkePenRadioProtocol.c"),
    ]
    cmd = [
        "xcrun", "clang",
        "-target", "arm64e-apple-ios27.0",
        "-isysroot", sdk,
        "-fobjc-arc", "-fblocks",
        "-Xclang", "-fptrauth-block-descriptor-pointers",
        "-Wl,-fixup_chains",
        "-O2", "-Wall", "-Wextra",
        "-Wl,-sectcreate,__TEXT,__info_plist," + str(info_path),
        *sources,
        "-framework", "CoreBluetooth",
        "-framework", "Foundation",
        "-framework", "IOKit",
        "-o", str(binary),
    ]
    subprocess.run(cmd, check=True)
    subprocess.run(
        [
            "codesign", "--force", "--sign", "-",
            "--pagesize", str(page_size),
            "--entitlements", str(entitlements_path),
            "--identifier", LABEL,
            str(binary),
        ],
        check=True,
    )
    subprocess.run(["codesign", "--verify", "--strict", str(binary)], check=True)

    launchd_dir = out_dir / "System/Library/LaunchDaemons"
    launchd_dir.mkdir(parents=True, exist_ok=True)
    plist_path = launchd_dir / f"{LABEL}.plist"
    plist_path.write_bytes(
        plistlib.dumps(
            {
                "Label": LABEL,
                "ProgramArguments": ["/private/var/ngpu/bluetooth-bin/uke-pencild"],
                "RunAtLoad": True,
                "KeepAlive": True,
                "UserName": "root",
            }
        )
    )

    report = {
        "label": LABEL,
        "binary": str(binary.relative_to(out_dir)),
        "binary_sha256": sha256_bytes(binary.read_bytes()),
        "page_size": page_size,
        "plist": str(plist_path.relative_to(out_dir)),
        "sdk": sdk,
    }
    (out_dir / "focus-pen-report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(f"PASS: built and signed {binary} ({binary.stat().st_size} bytes)")
    return report


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--pen-dir", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--page-size", type=int, default=int(os.environ.get("UNIXNU_PAGE_SIZE", "16384")))
    ap.add_argument("--seed", default=os.environ.get("UNIXNU_UNIQUE_CHIP_ID", "00000001"))
    ap.add_argument("--host-tests-only", action="store_true")
    args = ap.parse_args(argv)
    pen_dir = args.pen_dir.resolve()
    run_host_tests(pen_dir)
    if not args.host_tests_only:
        build_pencild(pen_dir, args.out.resolve(), args.page_size, args.seed)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
