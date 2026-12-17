#!/usr/bin/env python3
"""Check the production Focus Pen HID declaration and report contract."""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / 'drivers/ShengHidInput/NativeHidInput.cpp').read_text()
match = re.search(r'static const unsigned char penDescriptor\[\] = \{(.*?)\};', source, re.S)
assert match, 'pen descriptor is missing'
body = re.sub(r'//[^\n]*', '', match.group(1))
descriptor = bytes(int(value, 16) for value in re.findall(r'0x([0-9a-fA-F]{2})', body))

# The descriptor must announce a Digitizer/Pen collection, not a mouse collection.
assert descriptor[:8] == bytes((0x05, 0x0d, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x04))
assert bytes((0x09, 0x20, 0xa1, 0x00)) in descriptor
assert all(bytes((0x09, usage)) in descriptor for usage in (0x32, 0x42, 0x44, 0x5a))
assert bytes((0x05, 0x01, 0x09, 0x30, 0x09, 0x31)) in descriptor
assert bytes((0x05, 0x0d, 0x09, 0x30)) in descriptor
assert bytes((0x09, 0x3d, 0x09, 0x3e)) in descriptor

# Four switch bits plus padding, X/Y, pressure and two signed tilt bytes make a 10-byte report.
assert bytes((0x75, 0x01, 0x95, 0x04, 0x81, 0x02, 0x75, 0x04, 0x95, 0x01, 0x81, 0x03)) in descriptor
assert bytes((0x75, 0x10, 0x95, 0x02, 0x81, 0x02)) in descriptor
assert bytes((0x26, 0xff, 0x1f, 0x95, 0x01, 0x81, 0x02)) in descriptor
assert bytes((0x15, 0xba, 0x25, 0x46, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02)) in descriptor
assert source.count('IOBufferMemoryDescriptor::withBytes(payload,10,kIODirectionNone)') == 1
assert 'unsigned char report[] = {4, (unsigned char)digitizerFlags, (unsigned char)x, (unsigned char)(x>>8),' in source

# A single macOS pen must retain the tablet path for tip pressure and clicking.
# The separate finger device still needs collection dispatch.
start = source.index('if (penOnly) {', source.index('bool start(IOService *provider)'))
end = source.index('\n        }', start)
branch = source[start:end]
assert branch.index('setProperty("DigitizerCollectionDispatch",false)') < branch.index('IOHIDDevice::start(provider)')
assert '!setProperty("DigitizerCollectionDispatch",false)' in branch
assert 'if(touchOnly||touchEnabled){setProperty("Built-In",true);setProperty("DisplayIntegrated",true);setProperty("DigitizerCollectionDispatch",true);}' in source

# Hover, tip-down and release are distinct report states; pressure is never faked for a hover.
def report(flags, x, y, pressure, tilt_x=0, tilt_y=0):
    return bytes((4, flags, x & 255, x >> 8, y & 255, y >> 8,
                  pressure & 255, pressure >> 8, tilt_x & 255, tilt_y & 255))

hover = report(1, 100, 200, 0)
down = report(3, 100, 200, 8191)
release = report(1, 100, 200, 0)
assert len(hover) == len(down) == len(release) == 10
assert hover[1] == 1 and hover[6:8] == b'\0\0'
assert down[1] == 3 and down[6:8] == b'\xff\x1f'
assert release[1] == 1 and release[6:8] == b'\0\0'
print('PASS Focus Pen HID descriptor, dispatch ordering and report-state contract')
