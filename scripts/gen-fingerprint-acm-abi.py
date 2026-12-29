#!/usr/bin/env python3
"""Write the reviewed AppleCredentialManager symbol fixture for macOS 27.3 (26C5035r):
UniXNU-sheng/scripts/fingerprint-acm-26C5035r.json."""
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

KEXT = 'com.apple.driver.AppleCredentialManager'
REQUIRED_SYMBOLS = [
    '_ACMKernContextCreateWithExternalForm',
    '_ACMKernContextDelete',
    '_ACMKernCredentialCreate',
    '_ACMKernCredentialDelete',
    '_LibCall_ACMCredentialSetProperty',
    '_LibCall_ACMContexAddCredentialWithScope',
    '_ProcessRawCommand',
    '_Env_SetVariable',
]
BTI_C = b'\x5f\x24\x03\xd5'  # bti c (0xd503245f little-endian)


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
        default=Path(__file__).resolve().with_name('fingerprint-acm-26C5035r.json'),
    )
    args = parser.parse_args()

    raw = args.kernelcache.read_bytes()
    img = Image(raw)
    entry = img.entries.get(KEXT)
    if entry is None:
        raise SystemExit(f'{KEXT}: fileset entry missing')
    kext = Image(raw, entry[1])
    syms = {}
    for va, names in kext.symbols().items():
        for name in names:
            if name in REQUIRED_SYMBOLS:
                if name in syms:
                    raise SystemExit(f'{name}: duplicate symbol in {KEXT}')
                syms[name] = va
    missing = [name for name in REQUIRED_SYMBOLS if name not in syms]
    if missing:
        raise SystemExit(f'{KEXT}: missing symbols: {", ".join(missing)}')
    for name in REQUIRED_SYMBOLS:
        va = syms[name]
        if kext.read(va, 4) != BTI_C:
            raise SystemExit(f'{name}: entry at {va:#x} is not bti c')

    abi = {
        'kernelcache_sha256': hashlib.sha256(raw).hexdigest(),
        'collection_slide': hex(0x1f000000000),
        'kext': KEXT,
        'bindings': {name: hex(syms[name]) for name in REQUIRED_SYMBOLS},
    }
    args.output.write_text(json.dumps(abi, indent=1) + '\n')
    print(f'wrote {args.output} ({len(abi["bindings"])} symbols)')


if __name__ == '__main__':
    main()
