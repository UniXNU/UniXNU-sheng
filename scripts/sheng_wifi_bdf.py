#!/usr/bin/env python3
"""Derive sheng c7 BDFs from the pinned upstream board-2.bin, without vendor blobs."""
import hashlib
import struct
SOURCE_SHA256 = '6a98237c743d864773a547e81e23f0c6dc721dcd7331926bee7381e2152e00fd'
def records(data):
    at = 0
    while at < len(data):
        if len(data)-at < 8: raise ValueError('truncated BDF TLV')
        tag, size = struct.unpack_from('<II', data, at)
        end = at + 8 + size
        padded = (end + 3) & ~3
        if padded > len(data): raise ValueError('BDF TLV out of bounds')
        yield tag, data[at+8:end], data[end:padded]
        at = padded

def pack(tag, data, padding=b''):
    count = (-len(data)) & 3
    return struct.pack('<II', tag, len(data)) + data + b'\0'*count

def derive(source):
    if hashlib.sha256(source).hexdigest() != SOURCE_SHA256: raise ValueError('unexpected upstream BDF SHA-256')
    outer = list(records(source[20:])); boards = [i for i,r in enumerate(outer) if r[0] == 0]
    def payload(index):
        return next(v for k,v,_ in records(outer[boards[index]][1]) if k == 1)
    mobile, fallback = payload(7), payload(20)
    for index in (6,20):
        at=boards[index]; tag,data,padding=outer[at]
        data=b''.join(pack(k,mobile if k==1 else v,pad) for k,v,pad in records(data))
        outer[at]=(tag,data,padding)
    for at in boards:
        tag,data,padding=outer[at]
        outer[at]=(tag,b''.join(pack(k,v,pad) for k,v,pad in records(data)),padding)
    return {'board-2.bin':source[:20]+b''.join(pack(*r) for r in outer),'board.bin':fallback}
