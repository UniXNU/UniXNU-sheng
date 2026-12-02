#!/usr/bin/env python3
"""Bounded CS35L43 HALO WMFW/WMDR import; no device I/O or bundled tuning.

The register windows and byte/word addressing follow the manufacturer sheng
protocol and Cirrus WMFW schemas. Coefficients retain algorithm IDs: offsets
are resolved against the DSP's actual algorithm table after firmware loading.
"""
import struct
from sheng_stock_audio import Invalid, Reader, require, sha

# HALO memory windows, inclusive end rounded to the final register word.
MEMORY = {5: (0x2800000, 0x8000, 4), 6: (0x3400000, 0x1ff8, 4),
          0x10: (0x3800000, 0x4fec, 5), 0x11: (0x2000000, 0x6000, 3),
          0x12: (0x2c00000, 0x17f4, 3)}


def register(kind, words, size):
    require(kind in MEMORY and words >= 0 and 0 < size <= 1024 * 1024, 'HALO memory kind/size')
    base, span, stride = MEMORY[kind]
    offset = words * stride
    if kind in (0x11, 0x12):
        offset &= ~3
    require(not offset % 4 and not size % 4 and offset <= span and size <= span - offset, 'HALO memory bounds')
    return base + offset


def string(r, size):
    length = int.from_bytes(r.take(size), 'little')
    body = r.take(length)
    r.take(-(length + size) % 4)
    require(b'\0' not in body, 'embedded metadata NUL')
    return body.decode('ascii')


def controls(data):
    r, result = Reader(data), []
    algorithm, = r.words()
    name = string(r, 1)
    string(r, 2)
    count, = r.words()
    require(algorithm and count <= 4096, 'algorithm metadata')
    for _ in range(count):
        offset, kind, size = struct.unpack('<HHI', r.take(8))
        c = Reader(r.take(size))
        short = string(c, 1)
        string(c, 1)
        string(c, 2)
        ctl_type, flags, length = struct.unpack('<HHI', c.take(8))
        c.done()
        require(kind in (5, 6) and length and length <= 65536, 'control memory')
        require(ctl_type in (4, 0x1000, 0x1001, 0x1002, 0x1004), 'control type')
        result.append(dict(algorithm=algorithm, algorithm_name=name, name=short, words=offset,
                           kind=kind, bytes=length, flags=flags, control_type=ctl_type))
    r.done()
    return result


def firmware(data):
    require(40 <= len(data) <= 1024 * 1024, 'WMFW size')
    r = Reader(data)
    require(r.take(4) == b'WMFW', 'WMFW magic')
    header, = r.words()
    revision, core, version = struct.unpack('<HBB', r.take(4))
    require(header == 40 and core == 4 and version == 3, 'WMFW header/core/version')
    xm, ym, pm, zm = r.words(4)
    require(0 < xm <= 8192 and 0 < ym <= 2048 and 0 < pm <= 5115 and zm == 0, 'WMFW memory sizes')
    r.take(12)  # timestamp/checksum; input SHA256 is verified by the caller
    declared = {5: xm * 4, 6: ym * 4, 0x10: (pm * 5 + 3) & ~3,
                0x11: (xm * 3 + 3) & ~3, 0x12: (ym * 3 + 3) & ~3}
    segments, metadata = [], []
    while r.pos < len(data):
        offset, length = r.words(2)
        kind, words = offset >> 24, offset & 0xffffff
        body = r.take(length)
        if kind in MEMORY:
            reg = register(kind, words, length)
            require(reg - MEMORY[kind][0] + length <= declared[kind], 'WMFW declared memory bounds')
            segments.append(dict(kind=kind, words=words, register=reg, data=body))
        elif kind == 0xf2:
            metadata.extend(controls(body))
        else:
            require(kind in (0xfe, 0xff), 'unsupported WMFW region')
        require(len(segments) <= 1024 and len(metadata) <= 4096, 'WMFW record count')
    r.done()
    require(segments and metadata, 'WMFW empty image')
    identities = [(x['algorithm'], x['kind'], x['name']) for x in metadata]
    require(len(set(identities)) == len(identities), 'duplicate firmware control')
    return dict(sha256=sha(data), revision=revision, memory_words=(xm, ym, pm), segments=segments, controls=metadata)


def coefficients(data, fw):
    require(16 <= len(data) <= 1024 * 1024, 'WMDR size')
    r = Reader(data)
    require(r.take(4) == b'WMDR', 'WMDR magic')
    header, = r.words()
    version, core = r.take(4), r.take(4)
    require(header == 16 and version[3] == 1 and core[3] == 4, 'WMDR header/version/core')
    require(fw['segments'], 'firmware required before coefficients')
    result = []
    while r.pos < len(data):
        offset, kind, algorithm, version, rate, size = struct.unpack('<HHIIII', r.take(20))
        body = r.take(size)
        r.take(-size % 4)
        if kind in MEMORY:
            require(kind != 0x10 and algorithm and size and not size % 4 and not offset % 4,
                    'coefficient identity/alignment')
            require(rate in (0, 48000), 'coefficient sample rate')
            result.append(dict(kind=kind, offset=offset, algorithm=algorithm, version=version, rate=rate, data=body))
        else:
            require(kind in (0xfe00, 0xff00, 0xfc00), 'unsupported WMDR type')
    r.done()
    require(result, 'empty coefficients')
    return result
