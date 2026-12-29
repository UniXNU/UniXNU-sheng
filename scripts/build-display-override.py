#!/usr/bin/env python3
"""Stage the sheng built-in panel display override for the macOS Data addon."""
import argparse
import json
import plistlib
import struct
from pathlib import Path

VENDOR_ID = 0x610       # SkyLight's DisplayVendorID-610 directory for the built-in panel
PRODUCT_ID = 0x8550     # matches NativeLegacyDisplay EDID/ProductAttributes
LOGICAL_SIZES = (
    (1696, 1131),
    (1524, 1016),
    (1354, 903),
    (1184, 790),
    (1016, 678),
)

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('output', type=Path, help='runtime addon tool output directory')
args = parser.parse_args()
out = args.output.resolve()
out.mkdir(parents=True, exist_ok=True)
override = out / 'DisplayVendorID-610'
override.mkdir(exist_ok=True)
(override / 'DisplayProductID-8550').write_bytes(plistlib.dumps({
    'DisplayVendorID': VENDOR_ID,
    'DisplayProductID': PRODUCT_ID,
    'DisplayProductName': 'Color LCD',
    'IOGFlags': 4,
    'scale-resolutions': [struct.pack('>II', 2 * w, 2 * h) for w, h in LOGICAL_SIZES],
}, fmt=plistlib.FMT_XML))
(out / 'report.json').write_text(json.dumps({
    'directories': {
        'Library/Displays/Contents/Resources/Overrides/DisplayVendorID-610': 'DisplayVendorID-610',
    },
}, indent=2) + '\n')
print('Staged sheng display override: ' + str(override / 'DisplayProductID-8550'))
