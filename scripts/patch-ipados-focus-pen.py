#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Idempotent Focus Pen Pro (NativeFocusPenPro) kernel & board patcher for sheng iPadOS 27.

Wires NativeFocusPenPro (UkePenFrameSysctl.c + UkePenBleBridge.cpp) into sheng's
iPadOS 27.0.1 (24A446) build without permanently modifying upstream board files:
  - Adds ApplePencilDriver and AppleInputDeviceSupport to iPadOS 27 prelink roots
  - Adds uke-pencil=4 and timebase-hz=24000000 to iPadOS 27 kernel_args
  - Hooks NT36532 auxiliary stylus frames (0x1d) in package/TouchProbe.cpp into a
    lock-protected ring buffer exported via uke_pen_frame_take() / uke_pen_hover_submit()
  - Compiles UkePenFrameSysctl.c and UkePenBleBridge.cpp in build-gop-legacy-display-27.py
"""
from __future__ import annotations

import argparse
from pathlib import Path
import shutil

DEVICE_ROOT = Path(__file__).resolve().parents[1]

TOUCH_PEN_STREAM_CPP = r'''
// --- Focus Pen Pro (NativeFocusPenPro) frame stream & hover bridge ---
#include "UkePenFrames.h"
#include <sys/errno.h>

extern "C" int native_hid_pen_hover(unsigned x, unsigned y, bool inRange, bool tipDown,
                                    unsigned pressure, int tiltX, int tiltY,
                                    uint64_t sampleTicks) __attribute__((weak_import));

namespace {
struct ShengPenStream {
    static constexpr unsigned kCapacity = 8;
    IOLock *lock = nullptr;
    bool active = false;
    unsigned head = 0;
    unsigned count = 0;
    uint64_t nextSequence = 1;
    uint64_t dequeuedSequence = 0;
    uint64_t dequeuedNs = 0;
    UkePenFrame records[kCapacity]{};
};

ShengPenStream *gPenStream = nullptr;
bool gPenEnabled = false;

static inline uint64_t penNowNs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
    return ns;
}

static void penStreamInitOnce() {
    if (__atomic_load_n(&gPenStream, __ATOMIC_ACQUIRE)) return;
    unsigned mode = 0;
    if (!PE_parse_boot_argn("uke-pencil", &mode, sizeof mode) || !mode) return;
    auto *stream = static_cast<ShengPenStream *>(IOMallocZero(sizeof(ShengPenStream)));
    if (!stream) return;
    stream->lock = IOLockAlloc();
    if (!stream->lock) {
        IOFree(stream, sizeof(ShengPenStream));
        return;
    }
    stream->active = true;
    gPenEnabled = true;
    __atomic_store_n(&gPenStream, stream, __ATOMIC_RELEASE);
}

static void penStreamPush(const uint8_t *frame, size_t frameBytes) {
    auto *stream = __atomic_load_n(&gPenStream, __ATOMIC_ACQUIRE);
    if (!stream || !frame || !frameBytes) return;
    const size_t copyLen = frameBytes < UKE_PEN_FRAME_CAPACITY ? frameBytes : UKE_PEN_FRAME_CAPACITY;
    IOLockLock(stream->lock);
    if (stream->active) {
        unsigned slot = (stream->head + stream->count) % ShengPenStream::kCapacity;
        if (stream->count == ShengPenStream::kCapacity) {
            stream->head = (stream->head + 1) % ShengPenStream::kCapacity;
            --stream->count;
        }
        auto &dst = stream->records[slot];
        dst.version = UKE_PEN_FRAME_ABI;
        dst.generation = 1;
        dst.sequence = stream->nextSequence++;
        dst.continuous_ns = penNowNs();
        dst.length = static_cast<uint32_t>(copyLen);
        memcpy(dst.bytes, frame, copyLen);
        ++stream->count;
        IOLockWakeup(stream->lock, &stream->count, true);
    }
    IOLockUnlock(stream->lock);
}
}  // namespace

extern "C" size_t uke_pen_frame_take(struct UkePenFrame *record) {
    auto *stream = __atomic_load_n(&gPenStream, __ATOMIC_ACQUIRE);
    if (!stream || !record) return 0;
    IOLockLock(stream->lock);
    if (stream->active && !stream->count) {
        uint64_t deadline = 0;
        clock_interval_to_deadline(2, kMillisecondScale, &deadline);
        IOLockSleepDeadline(stream->lock, &stream->count, deadline, THREAD_INTERRUPTIBLE);
    }
    size_t length = 0;
    if (stream->active && stream->count) {
        const auto &src = stream->records[stream->head];
        length = offsetof(struct UkePenFrame, bytes) + src.length;
        memcpy(record, &src, length);
        stream->dequeuedSequence = src.sequence;
        stream->dequeuedNs = src.continuous_ns;
        stream->head = (stream->head + 1) % ShengPenStream::kCapacity;
        --stream->count;
    }
    IOLockUnlock(stream->lock);
    return length;
}

extern "C" int uke_pen_hover_submit(const struct UkePenHoverReport *report) {
    auto *stream = __atomic_load_n(&gPenStream, __ATOMIC_ACQUIRE);
    if (!stream || !report) return ENODEV;
    const bool tipDown = report->tip_state == UKE_PEN_TIP_CONTACT ||
        (report->tip_state == UKE_PEN_TIP_FROM_PRESSURE && report->pressure);
    if (report->in_range > 1 || report->x > 32767 || report->y > 32767 ||
        report->pressure > 16383 || report->tip_state > UKE_PEN_TIP_CONTACT ||
        (!report->in_range && tipDown) || (!tipDown && report->pressure) ||
        report->tilt_x < -60 || report->tilt_x > 60 || report->tilt_y < -60 || report->tilt_y > 60) {
        return EINVAL;
    }
    if (&native_hid_pen_hover) {
        return native_hid_pen_hover(report->x, report->y, report->in_range != 0, tipDown,
                                    report->pressure, report->tilt_x, report->tilt_y,
                                    mach_absolute_time());
    }
    // Fallback when ShengHidInput lacks native_hid_pen_hover: map tip contact onto touch slot 0
    // scaled to sheng's 3048x2032 panel (0..30479 x 0..20319).
    if (tipDown) {
        nvt_contact c{};
        c.tracking_id = 1;
        c.x = static_cast<int>((static_cast<uint64_t>(report->x) * 30479ULL) / 32767ULL);
        c.y = static_cast<int>((static_cast<uint64_t>(report->y) * 20319ULL) / 32767ULL);
        publish(1, &c);
    } else {
        publish(0, kNoContacts);
    }
    return 0;
}
// --- End Focus Pen Pro bridge ---
'''


def replace_once(path: Path, old: str, new: str, label: str) -> None:
    text = path.read_text(encoding="utf-8")
    if new in text:
        return
    if text.count(old) != 1:
        raise SystemExit(f"error: {path}: expected 1 match for {label}, found {text.count(old)}")
    path.write_text(text.replace(old, new, 1), encoding="utf-8", newline="\n")


def patch_board_toml(device: Path) -> None:
    board = device / "board.toml"
    text = board.read_text(encoding="utf-8")

    # 1. Add ApplePencilDriver and AppleInputDeviceSupport to iPadOS 27 prelink roots
    old_roots = '"com.apple.iokit.IOHIDEventDriver", "com.apple.iokit.IOUSBDeviceFamily"'
    new_roots = (
        '"com.apple.iokit.IOHIDEventDriver", '
        '"com.apple.driver.ApplePencilDriver", "com.apple.driver.AppleInputDeviceSupport", '
        '"com.apple.iokit.IOUSBDeviceFamily"'
    )
    if '"com.apple.driver.ApplePencilDriver"' not in text:
        replace_once(board, old_roots, new_roots, "board.toml iPadOS 27 prelink roots")

    # 2. Add uke-pencil=4 and timebase-hz=24000000 to base [payload] kernel_args (used by iPadOS 27)
    text = board.read_text(encoding="utf-8")
    old_args = '"gpu-addon=1", "usb=1", "appsync=1"]'
    new_args = '"gpu-addon=1", "usb=1", "appsync=1", "uke-pencil=4", "timebase-hz=24000000"]'
    if '"uke-pencil=4"' not in text:
        replace_once(board, old_args, new_args, "board.toml iPadOS 27 kernel_args")


def patch_touch_probe(device: Path, pen_dir: Path) -> None:
    shutil.copyfile(pen_dir / "UkePenFrames.h", device / "package/UkePenFrames.h")
    tp = device / "package/TouchProbe.cpp"

    # Insert ring buffer + sysctl callbacks right after publish() and before touchThread()
    old_snap = 'bool snapshot(Session &s) {'
    new_snap = TOUCH_PEN_STREAM_CPP + '\nbool snapshot(Session &s) {'
    replace_once(tp, old_snap, new_snap, "TouchProbe.cpp pen stream definitions")

    # Initialize pen stream inside native_touch_probe()
    old_probe = 'extern "C" void native_touch_probe(void) {'
    new_probe = 'extern "C" void native_touch_probe(void) {\n    penStreamInitOnce();'
    replace_once(tp, old_probe, new_probe, "TouchProbe.cpp pen stream init")

    # When uke-pencil is enabled, read full AUX (0x1d) frames instead of skipping at peek
    old_peek = '                if (lidFeed.lifted || peekDataType == NVT_DATA_TYPE_AUX) {'
    new_peek = '                if (lidFeed.lifted || (peekDataType == NVT_DATA_TYPE_AUX && !gPenEnabled)) {'
    replace_once(tp, old_peek, new_peek, "TouchProbe.cpp allow AUX peek when pen enabled")

    # Forward full AUX stylus frames to gPenStream instead of silently dropping them
    old_aux = (
        '                if (nvt_frame_data_type(s->frame) == NVT_DATA_TYPE_AUX) {\n'
        '                    native_touch_filter[0] = native_touch_filter[0] + 1;\n'
        '                    fingerModeConfirmed = false;\n'
        '                    break;\n'
        '                }'
    )
    new_aux = (
        '                if (nvt_frame_data_type(s->frame) == NVT_DATA_TYPE_AUX) {\n'
        '                    native_touch_filter[0] = native_touch_filter[0] + 1;\n'
        '                    if (gPenEnabled) {\n'
        '                        penStreamPush(s->frame, sizeof(s->frame));\n'
        '                    } else {\n'
        '                        fingerModeConfirmed = false;\n'
        '                    }\n'
        '                    break;\n'
        '                }'
    )
    replace_once(tp, old_aux, new_aux, "TouchProbe.cpp forward AUX stylus frames")


def patch_display_builder(device: Path, pen_dir: Path) -> None:
    builder = device / "scripts/build-gop-legacy-display-27.py"
    old_anchor = (
        "compile_c(KITS / 'AdspFirmware.c', board_dir / 'AdspFirmware.o', 'bsd/DEVELOPMENT/kern_exec.o.json')\n"
        "board_objects.append(board_dir / 'AdspFirmware.o')"
    )
    pen_block = (
        "compile_c(KITS / 'AdspFirmware.c', board_dir / 'AdspFirmware.o', 'bsd/DEVELOPMENT/kern_exec.o.json')\n"
        "board_objects.append(board_dir / 'AdspFirmware.o')\n"
        "PEN = next((p for p in (ROOT / 'drivers/NativeFocusPenPro', DEVICE / 'drivers/NativeFocusPenPro') if (p / 'UkePenFrameSysctl.c').is_file()), None)\n"
        "if not MACOS and PEN is not None:\n"
        "    compile_c(PEN / 'UkePenFrameSysctl.c', board_dir / 'UkePenFrameSysctl.o', 'bsd/DEVELOPMENT/kern_exec.o.json')\n"
        "    board_objects.append(board_dir / 'UkePenFrameSysctl.o')\n"
        "    pen_macsdk = run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()\n"
        "    compile_cpp(PEN / 'UkePenBleBridge.cpp', board_dir / 'UkePenBleBridge.o',\n"
        "                ('-I', str(ROOT / 'build/sheng-source-drivers/headers/include'),\n"
        "                 '-idirafter', f'{pen_macsdk}/System/Library/Frameworks/Kernel.framework/Versions/A/Headers'))\n"
        "    board_objects.append(board_dir / 'UkePenBleBridge.o')\n"
        "    print('FocusPenPro: compiled UkePenFrameSysctl.o and UkePenBleBridge.o for iPadOS 27')"
    )
    replace_once(builder, old_anchor, pen_block, "build-gop-legacy-display-27.py NativeFocusPenPro objects")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--device", type=Path, default=DEVICE_ROOT)
    ap.add_argument("--pen-dir", type=Path, required=True, help="Path to NativeFocusPenPro checkout")
    args = ap.parse_args(argv)
    pen_dir = args.pen_dir.resolve()
    for required in ("UkePenFrames.h", "UkePenFrameSysctl.c", "UkePenBleBridge.cpp"):
        if not (pen_dir / required).is_file():
            raise SystemExit(f"error: missing {pen_dir / required}")
    patch_board_toml(args.device)
    patch_touch_probe(args.device, pen_dir)
    patch_display_builder(args.device, pen_dir)
    print(f"PASS: Focus Pen Pro kernel patches applied (pen_dir={pen_dir})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
