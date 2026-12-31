#!/usr/bin/env python3
"""Write the reviewed IOHIDEventService ABI fixture for macOS 27.3 (26C5035r):
UniXNU-sheng/scripts/hid-event-service-26C5035r.json."""
import argparse
import hashlib
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SERIES = Path(__file__).resolve().parents[2]
for candidate in (ROOT / 'kits/XnuPrelink', SERIES / 'UniXNU/kits/XnuPrelink'):
    if (candidate / 'kc_image.py').is_file():
        sys.path.insert(0, str(candidate))
        break
else:
    raise SystemExit('kits/XnuPrelink/kc_image.py not found')
from kc_image import Image  # noqa: E402


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        '--kernelcache',
        type=Path,
        default=SERIES / 'UniXNU/out/ipsw/26C5035r/kernelcache.decompressed',
        help='Decompressed 26C5035r arm64e kernelcache',
    )
    parser.add_argument(
        '--output',
        type=Path,
        default=Path(__file__).resolve().with_name('hid-event-service-26C5035r.json'),
    )
    args = parser.parse_args()

    raw = args.kernelcache.read_bytes()
    img = Image(raw)
    fix = img.fixups()
    hid_entry = img.entries['com.apple.iokit.IOHIDFamily']
    hid = Image(raw, hid_entry[1])
    syms = {}
    for va, names in hid.symbols().items():
        for name in names:
            syms[name] = va

    vt_sym = syms['__ZTV17IOHIDEventService']
    vt = vt_sym + 16
    slots = []
    i = 0
    while True:
        entry = fix.get(vt + 8 * i)
        if not entry or entry[1] != 1:
            break
        slots.append([hex(entry[0]), hex(entry[3])])
        i += 1
    assert len(slots) == 326, f'expected 326 IOHIDEventService slots, got {len(slots)}'

    required_bindings = [
        '__ZN17IOHIDEventServiceC2EPK11OSMetaClass',
        '__ZN17IOHIDEventServiceD2Ev',
        '__ZN17IOHIDEventService10gMetaClassE',
        '__ZTV17IOHIDEventService',
        '__ZN17IOHIDEventService4freeEv',
        '__ZN17IOHIDEventService4initEP12OSDictionary',
        '__ZN17IOHIDEventService13setPropertiesEP8OSObject',
        '__ZN17IOHIDEventService5startEP9IOService',
        '__ZN17IOHIDEventService4stopEP9IOService',
        '__ZN17IOHIDEventService11handleStartEP9IOService',
        '__ZN17IOHIDEventService10handleStopEP9IOService',
        '__ZN17IOHIDEventService19setSystemPropertiesEP12OSDictionary',
        '__ZN17IOHIDEventService13dispatchEventEP10IOHIDEventj',
        '__ZN10IOHIDEvent23ambientLightSensorEventEyjjjjjj',
        '__ZN10IOHIDEvent23ambientLightSensorEventEyjhdddj',
        '__ZN10IOHIDEvent14setDoubleValueEjdj',
    ]
    bindings = {name: hex(syms[name]) for name in required_bindings}

    abi = {
        'kernelcache_sha256': hashlib.sha256(raw).hexdigest(),
        'collection_slide': hex(0x1f000000000),
        'vtable': hex(vt),
        'instance_size': hex(0xc8),
        'slots': slots,
        'bindings': bindings,
    }
    args.output.write_text(json.dumps(abi, indent=1) + '\n')
    print(f'wrote {args.output} ({len(slots)} slots, {len(bindings)} bindings)')


if __name__ == '__main__':
    main()
