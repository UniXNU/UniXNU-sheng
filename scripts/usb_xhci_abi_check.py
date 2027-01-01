#!/usr/bin/env python3
"""Pure, importable AppleUSBXHCI ABI & Mach-O object verification helpers.

Shared directly between scripts/build-gop-legacy-display-27.py and
scripts/test-usb-xhci-abi.py so host unit tests exercise the exact production
ABI and Mach-O verification helpers directly.
"""
import struct

# Reviewed independent ground-truth pins for macOS 27.3 (26C5035r) AppleUSBXHCI.
EXPECTED_26C5035R_XHCI = {
    'kernelcache_sha256': 'd1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9',
    'collection_slide': 0x1f000000000,
    'vtable': 0xfffffe0008a0dc70,
    'vtable_sym': '__ZTV12AppleUSBXHCI',
    'vtable_sym_addr': 0xfffffe0008a0dc60,
    'metaclass_sym': '__ZN12AppleUSBXHCI10gMetaClassE',
    'metaclass_addr': 0xfffffe000cc7c3f8,
    'instance_size': 0xf88,
    'base_slots': 272,
    'slot_count': 427,
    'iso_filter_slot': 390,
    'iso_filter_target': 0xfffffe000b45fd30,
    'iso_filter_div': 0x6a76,
    'iso_filter_sym': '__ZN12AppleUSBXHCI26isochronousFilterInterruptEP28IOFilterInterruptEventSource',
    'iso_filter_returns': 'bool',
    'iso_filter_params': 'IOFilterInterruptEventSource *',
}

# Exact SHA-256 digests of reviewed pre-bump upstream QcomDwc3.cpp revisions
# (61dec8a7 pinned on UniXNU-sheng main and 7a21e1b4 on UniXNU/QcomDwc3 main)
# that predate QCOM_DWC3_HAS_XHCI_ISO_FILTER. Every other revision fails closed
# and requires an executable __TEXT call to slot 390.
PRE_ISO_FILTER_QCOM_DWC3_CPP_SHA256 = frozenset({
    '90a4069ebc2390f89a0ec90d90e04e4a3c84ffb9eaa7906bf372028b07bdbd45',  # 61dec8a7
    '47400455472e05dd7a5b52d37930eba25547478bb14496ef1af6f90ee6c42866',  # 7a21e1b4
})

# ARM64 Mach-O relocation types.
ARM64_RELOC_BRANCH26 = 2
ARM64_RELOC_PAGE21 = 3
ARM64_RELOC_PAGEOFF12 = 4
ARM64_RELOC_GOT_LOAD_PAGE21 = 5
ARM64_RELOC_GOT_LOAD_PAGEOFF12 = 6
ARM64_RELOC_ADDEND = 10

# Exact zero-addend AArch64 direct branch encodings: BL #0 and tail-call B #0.
ARM64_DIRECT_BRANCH_ZERO_INSNS = frozenset({0x94000000, 0x14000000})

S_REGULAR = 0x0
S_ATTR_PURE_INSTRUCTIONS = 0x80000000
S_ATTR_SOME_INSTRUCTIONS = 0x00000400
S_ZEROFILL_TYPES = frozenset({0x1, 0xc})


def _require(cond, why):
    if not cond:
        raise ValueError(why)


def _parse_hex_int(value, label: str) -> int:
    _require(isinstance(value, str), f'{label} must be a hex string')
    try:
        return int(value, 16)
    except ValueError as exc:
        raise ValueError(f'{label} is not valid hex: {value!r}') from exc


def _parse_exact_int(value, label: str) -> int:
    _require(isinstance(value, int) and not isinstance(value, bool), f'{label} must be an integer')
    return value


def qcom_dwc3_requires_iso_filter_call(source_sha256: str) -> bool:
    """Return True unless source_sha256 matches an explicitly reviewed pre-bump QcomDwc3.cpp."""
    return source_sha256 not in PRE_ISO_FILTER_QCOM_DWC3_CPP_SHA256


def pac_discriminator(name: str) -> int:
    """clang ptrauth_string_discriminator: SipHash-2-4 with fixed key, % 0xffff + 1."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    key = bytes([
        0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79,
        0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4,
    ])
    k0, k1 = struct.unpack('<2Q', key)
    v = [
        0x736f6d6570736575 ^ k0,
        0x646f72616e646f6d ^ k1,
        0x6c7967656e657261 ^ k0,
        0x7465646279746573 ^ k1,
    ]

    def rounds(n: int) -> None:
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask
            v[1] = rotl(v[1], 13) ^ v[0]
            v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask
            v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask
            v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask
            v[1] = rotl(v[1], 17) ^ v[2]
            v[2] = rotl(v[2], 32)

    data = name.encode('ascii')
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m
        rounds(2)
        v[0] ^= m
    b = (len(data) << 56) & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b
    rounds(2)
    v[0] ^= b
    v[2] ^= 0xff
    rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1


def _sign_extend(val: int, bits: int) -> int:
    sign = 1 << (bits - 1)
    return (val & (sign - 1)) - (val & sign)


def parse_macho_sections(data: bytes) -> dict:
    """Strictly parse and bounds-check an arm64/arm64e MH_OBJECT Mach-O image."""
    _require(isinstance(data, (bytes, bytearray)) and len(data) >= 32, 'Mach-O object too short')
    magic, cpu, _sub, filetype, ncmds, sizeofcmds, _flags, _rsv = struct.unpack_from('<8I', data)
    _require(magic == 0xfeedfacf and cpu == 0x100000c, 'arm64 Mach-O object')
    _require(filetype == 1, f'Mach-O object must be MH_OBJECT (got filetype {filetype})')
    cmd_end = 32 + sizeofcmds
    _require(cmd_end <= len(data), f'Mach-O load commands extend past EOF ({cmd_end} > {len(data)})')

    commands, segments, symtab, offset = [], [], None, 32
    for _ in range(ncmds):
        _require(offset + 8 <= cmd_end, 'Mach-O load command header truncated')
        command, size = struct.unpack_from('<2I', data, offset)
        _require(size >= 8 and (size & 7) == 0 and offset + size <= cmd_end,
                 f'Mach-O load command {command:#x} has invalid size {size}')
        commands.append((command, offset, size))
        if command == 0x2:  # LC_SYMTAB
            _require(symtab is None, 'Mach-O object must contain at most one LC_SYMTAB')
            _require(size == 24, f'LC_SYMTAB has invalid size {size}')
            symoff, nsyms, stroff, strsize = struct.unpack_from('<4I', data, offset + 8)
            _require(symoff + nsyms * 16 <= len(data), 'LC_SYMTAB symbol table extends past EOF')
            _require(stroff + strsize <= len(data), 'LC_SYMTAB string table extends past EOF')
            symtab = {'symoff': symoff, 'nsyms': nsyms, 'stroff': stroff, 'strsize': strsize}
        elif command == 0x19:  # LC_SEGMENT_64
            _require(size >= 72, 'LC_SEGMENT_64 load command truncated')
            nsects = struct.unpack_from('<I', data, offset + 64)[0]
            _require(72 + 80 * nsects == size,
                     f'LC_SEGMENT_64 section table ({nsects}) does not match load command size {size}')
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                try:
                    secname = data[at:at + 16].rstrip(b'\0').decode('ascii')
                    segname = data[at + 16:at + 32].rstrip(b'\0').decode('ascii')
                except UnicodeDecodeError as exc:
                    raise ValueError('Mach-O section/segment name is not ASCII') from exc
                va, length, fileoff = struct.unpack_from('<QQI', data, at + 32)
                reloff, nreloc, flags = struct.unpack_from('<3I', data, at + 56)
                sec_type = flags & 0xff
                if length > 0 and sec_type not in S_ZEROFILL_TYPES:
                    _require(fileoff + length <= len(data),
                             f'Mach-O section {segname},{secname} extends past EOF')
                if nreloc > 0:
                    _require(sec_type not in S_ZEROFILL_TYPES,
                             f'Mach-O zerofill section {segname},{secname} cannot carry relocations')
                    _require(reloff + nreloc * 8 <= len(data),
                             f'Mach-O section {segname},{secname} relocations extend past EOF')
                sections.append({
                    'name': secname,
                    'segname': segname,
                    'va': va,
                    'size': length,
                    'fileoff': fileoff,
                    'reloff': reloff,
                    'nreloc': nreloc,
                    'flags': flags,
                    'command_offset': at,
                })
            segments.append({'sections': sections})
        offset += size
    _require(offset == cmd_end,
             f'Mach-O load commands ended at {offset}, expected sizeofcmds end {cmd_end}')
    return {'commands': commands, 'segments': segments, 'symtab': symtab}


def validate_macho_object(data: bytes, found: list | None = None) -> dict:
    """Validate Mach-O structure, symtab strings, and all section relocations up front."""
    image = parse_macho_sections(data)
    st = image['symtab']
    _require(st is not None, 'Mach-O object missing LC_SYMTAB')
    symoff, nsyms, stroff, strsize = st['symoff'], st['nsyms'], st['stroff'], st['strsize']
    strtab = data[stroff:stroff + strsize]
    for i in range(nsyms):
        strx, _kind, _sect, _desc, _va = struct.unpack_from('<IBBHQ', data, symoff + i * 16)
        _require(strx < strsize, f'Mach-O symbol {i} string index {strx} out of bounds ({strsize})')
        _require(b'\0' in strtab[strx:], f'Mach-O symbol {i} string is not NUL-terminated')
    nsym_limit = len(found) if found is not None else nsyms
    for segment in image['segments']:
        for sec in segment['sections']:
            if _is_exec_text_section(sec):
                _require((sec['size'] & 3) == 0,
                         f'Mach-O executable section {sec["segname"]},{sec["name"]} size {sec["size"]} not 4-byte aligned')
                _parse_text_relocs(data, sec, found, nsym_limit=nsym_limit)
                continue
            ro, rc = sec['reloff'], sec['nreloc']
            pending_addend_addr = None
            for i in range(rc):
                rel_addr, bits = struct.unpack_from('<2I', data, ro + i * 8)
                r_sym = bits & 0xffffff
                r_pcrel = (bits >> 24) & 1
                r_length = (bits >> 25) & 3
                r_extern = (bits >> 27) & 1
                r_type = (bits >> 28) & 0xf
                if r_type == ARM64_RELOC_ADDEND:
                    _require(pending_addend_addr is None,
                             f'Duplicate ARM64_RELOC_ADDEND in {sec["segname"]},{sec["name"]} at {rel_addr:#x}')
                    _require(r_extern == 0 and r_pcrel == 0 and r_length == 2,
                             f'Invalid ARM64_RELOC_ADDEND encoding in {sec["segname"]},{sec["name"]} at {rel_addr:#x}')
                    _require(rel_addr + 4 <= sec['size'],
                             f'ARM64_RELOC_ADDEND in {sec["segname"]},{sec["name"]} at {rel_addr:#x} out of bounds')
                    pending_addend_addr = rel_addr
                    continue
                if pending_addend_addr is not None:
                    _require(pending_addend_addr == rel_addr,
                             f'ARM64_RELOC_ADDEND in {sec["segname"]},{sec["name"]} at {pending_addend_addr:#x} '
                             f'does not match following relocation at {rel_addr:#x}')
                    pending_addend_addr = None
                width = 1 << r_length
                _require(rel_addr + width <= sec['size'],
                         f'Mach-O relocation in {sec["segname"]},{sec["name"]} at {rel_addr:#x} (+{width}) out of bounds')
                if r_extern == 1:
                    _require(r_sym < nsym_limit,
                             f'Mach-O relocation in {sec["segname"]},{sec["name"]} references invalid symbol {r_sym}')
            _require(pending_addend_addr is None,
                     f'Dangling ARM64_RELOC_ADDEND at end of {sec["segname"]},{sec["name"]} relocation table')
    return image


def _is_exec_text_section(sec: dict) -> bool:
    sec_type = sec['flags'] & 0xff
    return (
        sec['segname'] == '__TEXT'
        and sec_type == S_REGULAR
        and sec['size'] > 0
        and (sec['flags'] & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)) != 0
    )


def _parse_text_relocs(data: bytes, sec: dict, found: list | None,
                       nsym_limit: int | None = None) -> dict[int, dict]:
    """Parse and validate relocations in an executable __TEXT section, pairing ARM64_RELOC_ADDEND.

    Returns a mapping: rel_addr -> {'sym': str|None, 'r_extern': int, 'r_type': int,
                                    'r_pcrel': int, 'r_length': int, 'addend': int}.
    Rejects dangling/duplicate ADDENDs, ADDEND on GOT_LOAD_*, or conflicting relocations at one offset.
    """
    ro, rc = sec['reloff'], sec['nreloc']
    sec_size = sec['size']
    sym_bound = nsym_limit if nsym_limit is not None else (len(found) if found is not None else 0)
    reloc_by_off: dict[int, dict] = {}
    pending_addend = None  # (rel_addr, signed_addend)
    for i in range(rc):
        rel_addr, bits = struct.unpack_from('<2I', data, ro + i * 8)
        r_sym = bits & 0xffffff
        r_pcrel = (bits >> 24) & 1
        r_length = (bits >> 25) & 3
        r_extern = (bits >> 27) & 1
        r_type = (bits >> 28) & 0xf
        _require((rel_addr & 3) == 0 and rel_addr + 4 <= sec_size,
                 f'Mach-O __TEXT relocation at {rel_addr:#x} misaligned or out of bounds')
        if r_type == ARM64_RELOC_ADDEND:
            _require(pending_addend is None,
                     f'Duplicate ARM64_RELOC_ADDEND at {rel_addr:#x}')
            _require(r_extern == 0 and r_pcrel == 0 and r_length == 2,
                     f'Invalid ARM64_RELOC_ADDEND encoding at {rel_addr:#x}')
            pending_addend = (rel_addr, _sign_extend(r_sym, 24))
            continue

        addend = 0
        if pending_addend is not None:
            pa_addr, pa_val = pending_addend
            _require(pa_addr == rel_addr,
                     f'ARM64_RELOC_ADDEND at {pa_addr:#x} does not match following relocation at {rel_addr:#x}')
            _require(r_type in (ARM64_RELOC_BRANCH26, ARM64_RELOC_PAGE21, ARM64_RELOC_PAGEOFF12),
                     f'ARM64_RELOC_ADDEND not permitted with relocation type {r_type} at {rel_addr:#x}')
            addend = pa_val
            pending_addend = None

        _require(rel_addr not in reloc_by_off,
                 f'Conflicting multiple relocations at executable offset {rel_addr:#x}')
        sym_name = None
        if r_extern == 1:
            _require(r_sym < sym_bound,
                     f'Mach-O __TEXT relocation at {rel_addr:#x} references invalid symbol {r_sym}')
            if found is not None:
                sym_name = found[r_sym][0]
        reloc_by_off[rel_addr] = {
            'sym': sym_name,
            'r_extern': r_extern,
            'r_type': r_type,
            'r_pcrel': r_pcrel,
            'r_length': r_length,
            'addend': addend,
        }
    _require(pending_addend is None, 'Dangling ARM64_RELOC_ADDEND at end of relocation table')
    return reloc_by_off


def _is_ret_insn(insn: int) -> bool:
    """Match all AArch64 return instructions: RET Xn (0xd65f0000..), RETAA, RETAB."""
    return (
        (insn & 0xfffffc1f) == 0xd65f0000
        or insn in (0xd65f0bff, 0xd65f0fff)
    )


def _is_indirect_tail_branch(insn: int) -> bool:
    """Match BR Xn, BRAA, BRAB, BRAAZ, BRABZ."""
    return (
        (insn & 0xfffffc1f) == 0xd61f0000
        or (insn & 0xfffffc00) in (0xd71f0800, 0xd71f0c00)
        or (insn & 0xfffffc1f) in (0xd61f081f, 0xd61f0c1f)
    )


def _function_ranges(sec: dict, found: list) -> list[tuple[int, int]]:
    sec_va = sec['va']
    sec_size = sec['size']
    starts = sorted({
        va - sec_va
        for name, va, kind in found
        if (kind & 0x0e) == 0x0e
        and not name.startswith(('ltmp', 'L'))
        and sec_va <= va < sec_va + sec_size
        and ((va - sec_va) & 3) == 0
    })
    if not starts or starts[0] != 0:
        starts = [0] + starts
    ranges = []
    for i, st in enumerate(starts):
        end = starts[i + 1] if i + 1 < len(starts) else sec_size
        if end > st:
            ranges.append((st, end))
    return ranges


def _is_non_fallthrough_insn(insn: int) -> bool:
    """Return True if control flow never falls through sequentially to off + 4."""
    if _is_ret_insn(insn) or _is_indirect_tail_branch(insn):
        return True
    if (insn & 0xffe0001f) == 0xd4200000 or (insn & 0xffff0000) == 0x00000000:  # BRK / UDF
        return True
    if (insn & 0xfc000000) == 0x14000000:  # unconditional B
        return True
    if (insn & 0xff000010) == 0x54000000 and (insn & 0xf) in (14, 15):  # B.AL / B.NV
        return True
    if (insn & 0x7f00001f) == 0x3400001f:  # CBZ XZR / WZR (always branches)
        return True
    if (insn & 0x7f00001f) == 0x3600001f:  # TBZ XZR / WZR (always branches)
        return True
    return False


def _reachable_offsets_in_func(data: bytes, sec_fileoff: int, f_start: int, f_end: int,
                               reloc_by_off: dict[int, dict], skip_off: int | None = None) -> set[int]:
    """Compute instruction offsets reachable from function entry via intraprocedural CFG."""
    reachable = set()
    work = [f_start]
    while work:
        off = work.pop()
        if off == skip_off or off in reachable or off < f_start or off + 4 > f_end or (off & 3) != 0:
            continue
        reachable.add(off)
        insn = struct.unpack_from('<I', data, sec_fileoff + off)[0]
        rel = reloc_by_off.get(off)
        if _is_ret_insn(insn) or _is_indirect_tail_branch(insn):
            continue
        # Trap / permanently undefined instructions (BRK #imm16, UDF #imm16) do not fall through.
        if (insn & 0xffe0001f) == 0xd4200000 or (insn & 0xffff0000) == 0x00000000:
            continue
        # Unconditional B #imm26
        if (insn & 0xfc000000) == 0x14000000:
            if rel is not None and rel['r_type'] == ARM64_RELOC_BRANCH26:
                continue  # external tail call
            target = off + _sign_extend(insn & 0x03ffffff, 26) * 4
            if f_start <= target < f_end:
                work.append(target)
            continue
        # Conditional B.cond #imm19 (cond 14/15 = AL/NV are unconditional)
        if (insn & 0xff000010) == 0x54000000:
            target = off + _sign_extend((insn >> 5) & 0x7ffff, 19) * 4
            if f_start <= target < f_end:
                work.append(target)
            if (insn & 0xf) not in (14, 15):
                work.append(off + 4)
            continue
        # CBZ / CBNZ #imm19 (CBZ XZR/WZR always branches; CBNZ XZR/WZR never branches)
        if (insn & 0x7e000000) == 0x34000000:
            rt = insn & 0x1f
            is_cbnz = ((insn >> 24) & 1) == 1
            target = off + _sign_extend((insn >> 5) & 0x7ffff, 19) * 4
            if not (rt == 31 and is_cbnz):
                if f_start <= target < f_end:
                    work.append(target)
            if not (rt == 31 and not is_cbnz):
                work.append(off + 4)
            continue
        # TBZ / TBNZ #imm14 (TBZ XZR/WZR always branches; TBNZ XZR/WZR never branches)
        if (insn & 0x7e000000) == 0x36000000:
            rt = insn & 0x1f
            is_tbnz = ((insn >> 24) & 1) == 1
            target = off + _sign_extend((insn >> 5) & 0x3fff, 14) * 4
            if not (rt == 31 and is_tbnz):
                if f_start <= target < f_end:
                    work.append(target)
            if not (rt == 31 and not is_tbnz):
                work.append(off + 4)
            continue
        # Sequential fallthrough (including BL/BLR/BLRAA calls)
        work.append(off + 4)
    return reachable


def object_direct_branch_targets(data: bytes, found: list) -> set:
    """Return external symbols invoked via reachable zero-addend BL/B BRANCH26 in executable __TEXT."""
    targets = set()
    image = validate_macho_object(data, found)
    for segment in image['segments']:
        for sec in segment['sections']:
            if not _is_exec_text_section(sec):
                continue
            _require((sec['size'] & 3) == 0,
                     f'Mach-O executable section {sec["segname"]},{sec["name"]} size {sec["size"]} not 4-byte aligned')
            _require(sec['fileoff'] + sec['size'] <= len(data),
                     f'Mach-O executable section {sec["segname"]},{sec["name"]} extends past EOF')
            sec_fileoff = sec['fileoff']
            reloc_by_off = _parse_text_relocs(data, sec, found)
            for f_start, f_end in _function_ranges(sec, found):
                reachable = _reachable_offsets_in_func(data, sec_fileoff, f_start, f_end, reloc_by_off)
                for rel_addr, rel in reloc_by_off.items():
                    if rel_addr not in reachable:
                        continue
                    if (rel['r_extern'] == 1
                            and rel['r_type'] == ARM64_RELOC_BRANCH26
                            and rel['r_pcrel'] == 1
                            and rel['r_length'] == 2
                            and rel['addend'] == 0):
                        insn = struct.unpack_from('<I', data, sec_fileoff + rel_addr)[0]
                        if insn in ARM64_DIRECT_BRANCH_ZERO_INSNS:
                            targets.add(rel['sym'])
    return targets


def _clear_stack_base(stack: dict, base_reg: int) -> None:
    for key in list(stack):
        if key[0] == base_reg:
            del stack[key]


def _invalidate_stack_range(stack: dict, base_reg: int, start_off: int, width: int) -> None:
    """Invalidate tracked 8-byte stack slots overlapping [start_off, start_off + width).

    Because SP and X29 can alias within a stack frame, a write through one base
    conservatively clears all slots tracked under the other base.
    """
    end_off = start_off + width
    for key in list(stack):
        kb, koff = key
        if kb != base_reg or (koff < end_off and koff + 8 > start_off):
            del stack[key]


def _clobber_call_regs(regs: dict) -> None:
    """Invalidate caller-saved registers x0..x18 AND link register x30."""
    for r in list(regs):
        if r <= 18 or r == 30:
            del regs[r]


def _clobber_reg(regs: dict, stack: dict, reg: int) -> None:
    if reg == 31:
        _clear_stack_base(stack, 31)
    else:
        regs.pop(reg, None)
        if reg == 29:
            _clear_stack_base(stack, 29)


def object_has_kext_vtable_supercall(data: bytes, found: list, vtable_sym: str,
                                     slot: int, expected_div: int) -> bool:
    """Verify executable __TEXT contains a reachable, sound arm64e -mkernel qualified super-call.

    Under Apple's -mkernel / -fapple-kext C++ ABI, qualified calls to a base-class virtual
    method (e.g. host->AppleUSBXHCI::isochronousFilterInterrupt(source)) lower to an
    authenticated indirect call through the base class vtable symbol:
      1. Reachable paired ADRP (PAGE21 / GOT_LOAD_PAGE21) + ADD/LDR (PAGEOFF12 /
         GOT_LOAD_PAGEOFF12, all r_length == 2) referencing `vtable_sym` with matching
         signed ADDEND materialize `('vt_ptr', addend)`.
      2. Function pointer is loaded from `vtable_sym + (16 + slot * 8)` -> `('slot_fn', slot_byte_off)`.
      3. Slot address `vtable_sym + (16 + slot * 8)` is blended with `MOVK #expected_div, lsl #48`
         -> `('slot_div', slot_byte_off, expected_div)`.
      4. `BLRAA Rn, Rm` or tail-call `BRAA Rn, Rm` executes with `Rn == ('slot_fn', slot_byte_off)`
         AND `Rm == ('slot_div', slot_byte_off, expected_div)`.

    Enforces intraprocedural CFG reachability from function entry, exact ADDEND pairing,
    byte-range SP/FP stack spill invalidation, x0..x18 + x30 call clobbering, and
    fail-closed invalidation on any unrecognized instruction.
    """
    slot_byte_off = 16 + slot * 8
    image = validate_macho_object(data, found)
    for segment in image['segments']:
        for sec in segment['sections']:
            if not _is_exec_text_section(sec):
                continue
            _require((sec['size'] & 3) == 0,
                     f'Mach-O executable section {sec["segname"]},{sec["name"]} size {sec["size"]} not 4-byte aligned')
            _require(sec['fileoff'] + sec['size'] <= len(data),
                     f'Mach-O executable section {sec["segname"]},{sec["name"]} extends past EOF')
            sec_fileoff = sec['fileoff']
            reloc_by_off = _parse_text_relocs(data, sec, found)

            for f_start, f_end in _function_ranges(sec, found):
                reachable = _reachable_offsets_in_func(data, sec_fileoff, f_start, f_end, reloc_by_off)
                adrp_starts = []
                for rel_addr, rel in reloc_by_off.items():
                    if rel_addr not in reachable:
                        continue
                    if (rel['r_extern'] == 1 and rel['sym'] == vtable_sym
                            and rel['r_type'] in (ARM64_RELOC_PAGE21, ARM64_RELOC_GOT_LOAD_PAGE21)
                            and rel['r_pcrel'] == 1 and rel['r_length'] == 2):
                        adrp_starts.append((rel_addr, rel['r_type'], rel['addend']))

                for start_off, start_rtype, start_addend in sorted(adrp_starts):
                    start_insn = struct.unpack_from('<I', data, sec_fileoff + start_off)[0]
                    if (start_insn & 0x9f000000) != 0x90000000 or (start_insn & 0x60ffffe0) != 0:  # zero-imm ADRP
                        continue
                    adrp_rd = start_insn & 0x1f
                    if adrp_rd == 31:
                        continue

                    scan_end = min(f_end, start_off + 256 * 4)
                    # Dominance gate: any instruction still reachable from function entry when
                    # `start_off` is removed can be entered without executing this ADRP, so stop
                    # propagating linear state into such join points.
                    reachable_without_start = _reachable_offsets_in_func(
                        data, sec_fileoff, f_start, f_end, reloc_by_off, skip_off=start_off
                    )
                    regs: dict[int, tuple] = {adrp_rd: ('adrp_vt', start_rtype, start_addend)}
                    stack: dict[tuple[int, int], tuple] = {}

                    for off in range(start_off + 4, scan_end, 4):
                        if off not in reachable or off in reachable_without_start:
                            break
                        insn = struct.unpack_from('<I', data, sec_fileoff + off)[0]
                        rel = reloc_by_off.get(off)
                        if rel is not None:
                            if rel['r_extern'] == 1 and rel['sym'] == vtable_sym:
                                rt_type = rel['r_type']
                                if (rt_type == ARM64_RELOC_PAGEOFF12 and rel['r_pcrel'] == 0
                                        and rel['r_length'] == 2):
                                    if (insn & 0xff800000) == 0x91000000:  # ADD Xd, Xn, sym+addend@PAGEOFF
                                        rd = insn & 0x1f
                                        rn = (insn >> 5) & 0x1f
                                        shift12 = (insn >> 22) & 1
                                        imm = (insn >> 10) & 0xfff
                                        if (rd != 31 and rn != 31 and shift12 == 0 and imm == 0
                                                and regs.get(rn) == ('adrp_vt', ARM64_RELOC_PAGE21, rel['addend'])):
                                            regs[rd] = ('vt_ptr', rel['addend'])
                                            if rd == 29:
                                                _clear_stack_base(stack, 29)
                                        else:
                                            _clobber_reg(regs, stack, rd)
                                        continue
                                    if (insn & 0xffc00000) == 0xf9400000:  # LDR Xt, [Xn, sym+addend@PAGEOFF]
                                        rt = insn & 0x1f
                                        rn = (insn >> 5) & 0x1f
                                        uimm12 = (insn >> 10) & 0xfff
                                        if (rt != 31 and rn != 31 and uimm12 == 0
                                                and regs.get(rn) == ('adrp_vt', ARM64_RELOC_PAGE21, rel['addend'])):
                                            regs[rt] = ('slot_fn', rel['addend'])
                                            if rt == 29:
                                                _clear_stack_base(stack, 29)
                                        else:
                                            _clobber_reg(regs, stack, rt)
                                        continue
                                elif (rt_type == ARM64_RELOC_GOT_LOAD_PAGEOFF12 and rel['r_pcrel'] == 0
                                      and rel['r_length'] == 2 and rel['addend'] == 0
                                      and (insn & 0xffc00000) == 0xf9400000):
                                    rt = insn & 0x1f
                                    rn = (insn >> 5) & 0x1f
                                    uimm12 = (insn >> 10) & 0xfff
                                    if (rt != 31 and rn != 31 and uimm12 == 0
                                            and regs.get(rn) == ('adrp_vt', ARM64_RELOC_GOT_LOAD_PAGE21, 0)):
                                        regs[rt] = ('vt_ptr', 0)
                                        if rt == 29:
                                            _clear_stack_base(stack, 29)
                                    else:
                                        _clobber_reg(regs, stack, rt)
                                    continue
                                elif (rt_type in (ARM64_RELOC_PAGE21, ARM64_RELOC_GOT_LOAD_PAGE21)
                                      and rel['r_pcrel'] == 1 and rel['r_length'] == 2
                                      and (insn & 0x9f000000) == 0x90000000
                                      and (insn & 0x60ffffe0) == 0):
                                    rd = insn & 0x1f
                                    if rd != 31:
                                        regs[rd] = ('adrp_vt', rt_type, rel['addend'])
                                        if rd == 29:
                                            _clear_stack_base(stack, 29)
                                    continue
                            # Relocation on another symbol or non-matching form.
                            if (insn & 0xfc000000) == 0x14000000:  # B other
                                break
                            if (insn & 0xfc000000) == 0x94000000:  # BL other
                                _clobber_call_regs(regs)
                                if not regs and not stack:
                                    break
                                continue
                            _clobber_reg(regs, stack, insn & 0x1f)
                            if (insn & 0x0a000000) == 0x08000000:
                                stack.clear()
                            if not regs and not stack:
                                break
                            continue

                        # 1. Authenticated indirect call / tail call: BLRAA Rn, Rm / BRAA Rn, Rm
                        if (insn & 0xfffffc00) in (0xd73f0800, 0xd71f0800):
                            rn = (insn >> 5) & 0x1f
                            rm = insn & 0x1f
                            if (regs.get(rn) == ('slot_fn', slot_byte_off)
                                    and regs.get(rm) == ('slot_div', slot_byte_off, expected_div)):
                                return True
                            if (insn & 0xfffffc00) == 0xd71f0800:  # BRAA terminates path
                                break
                            _clobber_call_regs(regs)
                            if not regs and not stack:
                                break
                            continue

                        # 2. Returns, traps, unconditional branches (B / B.AL / B.NV / CBZ XZR / TBZ WZR),
                        #    and indirect tail branches have no sequential fallthrough.
                        if _is_non_fallthrough_insn(insn):
                            break

                        # 3. Other calls clobber caller-saved x0..x18 and x30
                        if ((insn & 0xfc000000) == 0x94000000             # BL
                                or (insn & 0xfffffc1f) == 0xd63f0000      # BLR
                                or (insn & 0xfffffc00) == 0xd73f0c00      # BLRAB
                                or (insn & 0xfffffc1f) in (0xd63f081f, 0xd63f0c1f)):  # BLRAAZ / BLRABZ
                            _clobber_call_regs(regs)
                            if not regs and not stack:
                                break
                            continue

                        # 4. 64-bit ADD Xd, Xn, #imm12{, lsl #12} (non-flag-setting)
                        if (insn & 0xff800000) == 0x91000000:
                            rd = insn & 0x1f
                            rn = (insn >> 5) & 0x1f
                            imm = ((insn >> 10) & 0xfff) << (12 if ((insn >> 22) & 1) else 0)
                            if rd == 31:
                                _clear_stack_base(stack, 31)
                            elif rn in (29, 31):
                                # Taking a frame/stack address (ADD Xd, SP/X29, #imm) lets callees alias
                                # both SP- and FP-based stack slots; invalidate all tracked stack slots.
                                stack.clear()
                                _clobber_reg(regs, stack, rd)
                            else:
                                val = regs.get(rn)
                                if val is not None and val[0] == 'vt_ptr':
                                    regs[rd] = ('vt_ptr', val[1] + imm)
                                    if rd == 29:
                                        _clear_stack_base(stack, 29)
                                else:
                                    _clobber_reg(regs, stack, rd)
                        # 5. 64-bit MOV Xd, Xm (ORR Xd, XZR, Xm)
                        elif (insn & 0xffe0ffe0) == 0xaa0003e0:
                            rd = insn & 0x1f
                            rm = (insn >> 16) & 0x1f
                            if rd != 31:
                                if rm != 31 and rm in regs:
                                    regs[rd] = regs[rm]
                                    if rd == 29:
                                        _clear_stack_base(stack, 29)
                                else:
                                    _clobber_reg(regs, stack, rd)
                        # 6. 64-bit unsigned-offset LDR Xt, [Xn, #uimm12*8]
                        elif (insn & 0xffc00000) == 0xf9400000:
                            rt = insn & 0x1f
                            rn = (insn >> 5) & 0x1f
                            byte_off = ((insn >> 10) & 0xfff) * 8
                            if rt != 31:
                                base_val = regs.get(rn) if rn != 31 else None
                                if base_val is not None and base_val[0] == 'vt_ptr':
                                    regs[rt] = ('slot_fn', base_val[1] + byte_off)
                                    if rt == 29:
                                        _clear_stack_base(stack, 29)
                                elif rn in (29, 31) and (rn, byte_off) in stack:
                                    regs[rt] = stack[(rn, byte_off)]
                                    if rt == 29:
                                        _clear_stack_base(stack, 29)
                                else:
                                    _clobber_reg(regs, stack, rt)
                        # 7. 64-bit pre-indexed LDR Xt, [Xn, #simm9]!
                        elif (insn & 0xffe00c00) == 0xf8400c00:
                            rt = insn & 0x1f
                            rn = (insn >> 5) & 0x1f
                            simm9 = _sign_extend((insn >> 12) & 0x1ff, 9)
                            base_val = regs.get(rn) if rn != 31 else None
                            if base_val is not None and base_val[0] == 'vt_ptr':
                                new_off = base_val[1] + simm9
                                regs[rn] = ('vt_ptr', new_off)
                                if rn == 29:
                                    _clear_stack_base(stack, 29)
                                if rt != 31 and rt != rn:
                                    regs[rt] = ('slot_fn', new_off)
                                    if rt == 29:
                                        _clear_stack_base(stack, 29)
                            else:
                                _clobber_reg(regs, stack, rn)
                                if rt != 31:
                                    _clobber_reg(regs, stack, rt)
                        # 8. 64-bit post-indexed LDR Xt, [Xn], #simm9
                        elif (insn & 0xffe00c00) == 0xf8400400:
                            rt = insn & 0x1f
                            rn = (insn >> 5) & 0x1f
                            simm9 = _sign_extend((insn >> 12) & 0x1ff, 9)
                            base_val = regs.get(rn) if rn != 31 else None
                            if base_val is not None and base_val[0] == 'vt_ptr':
                                old_off = base_val[1]
                                if rt != 31 and rt != rn:
                                    regs[rt] = ('slot_fn', old_off)
                                    if rt == 29:
                                        _clear_stack_base(stack, 29)
                                regs[rn] = ('vt_ptr', old_off + simm9)
                                if rn == 29:
                                    _clear_stack_base(stack, 29)
                            else:
                                _clobber_reg(regs, stack, rn)
                                if rt != 31:
                                    _clobber_reg(regs, stack, rt)
                        # 9. 64-bit unsigned-offset STR Xt, [Xn, #uimm12*8]
                        elif (insn & 0xffc00000) == 0xf9000000:
                            rt = insn & 0x1f
                            rn = (insn >> 5) & 0x1f
                            byte_off = ((insn >> 10) & 0xfff) * 8
                            if rn in (29, 31):
                                _invalidate_stack_range(stack, rn, byte_off, 8)
                                if rt != 31 and rt in regs:
                                    stack[(rn, byte_off)] = regs[rt]
                            else:
                                # Store via arbitrary pointer may alias stack slots.
                                stack.clear()
                        # 10. 64-bit signed-offset STP Xt1, Xt2, [Xn, #simm7*8]
                        elif (insn & 0xffc00000) == 0xa9000000:
                            rt1 = insn & 0x1f
                            rn = (insn >> 5) & 0x1f
                            rt2 = (insn >> 10) & 0x1f
                            byte_off = _sign_extend((insn >> 15) & 0x7f, 7) * 8
                            if rn in (29, 31):
                                _invalidate_stack_range(stack, rn, byte_off, 16)
                                if rt1 != 31 and rt1 in regs:
                                    stack[(rn, byte_off)] = regs[rt1]
                                if rt2 != 31 and rt2 in regs:
                                    stack[(rn, byte_off + 8)] = regs[rt2]
                            else:
                                stack.clear()
                        # 11. 64-bit signed-offset LDP Xt1, Xt2, [Xn, #simm7*8]
                        elif (insn & 0xffc00000) == 0xa9400000:
                            rt1 = insn & 0x1f
                            rn = (insn >> 5) & 0x1f
                            rt2 = (insn >> 10) & 0x1f
                            byte_off = _sign_extend((insn >> 15) & 0x7f, 7) * 8
                            v1 = stack.get((rn, byte_off)) if rn in (29, 31) else None
                            v2 = stack.get((rn, byte_off + 8)) if rn in (29, 31) else None
                            if rt1 != 31:
                                if v1 is not None:
                                    regs[rt1] = v1
                                    if rt1 == 29:
                                        _clear_stack_base(stack, 29)
                                else:
                                    _clobber_reg(regs, stack, rt1)
                            if rt2 != 31:
                                if v2 is not None:
                                    regs[rt2] = v2
                                    if rt2 == 29:
                                        _clear_stack_base(stack, 29)
                                else:
                                    _clobber_reg(regs, stack, rt2)
                        # 12. 64-bit MOVK Xd, #imm16, lsl #48
                        elif (insn & 0xffe00000) == 0xf2e00000:
                            rd = insn & 0x1f
                            imm16 = (insn >> 5) & 0xffff
                            if rd != 31:
                                val = regs.get(rd)
                                if val is not None and val[0] == 'vt_ptr':
                                    regs[rd] = ('slot_div', val[1], imm16)
                                    if rd == 29:
                                        _clear_stack_base(stack, 29)
                                else:
                                    _clobber_reg(regs, stack, rd)
                        # 13. Non-register-writing instructions with strictly empty register/stack write sets
                        elif (insn == 0xd503201f                             # NOP
                              or (insn & 0xffffff3f) == 0xd503241f           # BTI
                              or (insn & 0xff000010) == 0x54000000           # B.cond
                              or (insn & 0x7e000000) == 0x34000000           # CBZ / CBNZ
                              or (insn & 0x7e000000) == 0x36000000           # TBZ / TBNZ
                              or (insn & 0x3f00001f) == 0x3100001f           # CMP / CMN imm (Rd=XZR)
                              or (insn & 0x3f20001f) == 0x2b00001f):         # CMP / CMN reg (Rd=XZR)
                            pass
                        # 14. Other non-FP unsigned-offset STOREs (STRB/STRH/STR W): invalidate overlapping stack slots
                        elif (insn & 0x3bc00000) == 0x39000000:
                            rn = (insn >> 5) & 0x1f
                            size_code = (insn >> 30) & 3
                            width = 1 << size_code
                            byte_off = ((insn >> 10) & 0xfff) * width
                            if rn in (29, 31):
                                _invalidate_stack_range(stack, rn, byte_off, width)
                            else:
                                stack.clear()
                        # 15. Other load/store class instructions (STUR, STR Q, LDR W/B/H, exclusives, CAS, LDRAA/B, LDP/STP):
                        #     fail-closed on all potential register destinations (Rt, Rt2, Rs, Rn) and stack memory.
                        elif (insn & 0x0a000000) == 0x08000000:
                            stack.clear()
                            _clobber_reg(regs, stack, insn & 0x1f)
                            _clobber_reg(regs, stack, (insn >> 5) & 0x1f)
                            _clobber_reg(regs, stack, (insn >> 10) & 0x1f)
                            _clobber_reg(regs, stack, (insn >> 16) & 0x1f)
                        # 16. Fail-closed clobber for ALL other instructions (32-bit W ALU, ADRP, MOVZ/MOVN,
                        #     PAC hints like PACIA1716/PACIASP/AUTIASP/XPACLRI, SUB SP, etc.)
                        else:
                            if (insn & 0xfffff01f) == 0xd503201f:  # HINT space (PACIA1716/PACIASP/AUTIASP/XPACLRI)
                                for r in (16, 17, 30):
                                    _clobber_reg(regs, stack, r)
                            else:
                                _clobber_reg(regs, stack, insn & 0x1f)

                        if not regs and not stack:
                            break
    return False


def validate_xhci_abi_fixture(build: str, xhci_abi: dict, expected_kc_sha: str,
                              expected_slide: int, pure_target: int) -> dict:
    """Validate AppleUSBXHCI ABI fixture against collection identity and pinned 26C5035r invariants."""
    _require(isinstance(xhci_abi, dict), 'AppleUSBXHCI fixture must be a JSON object')
    _require(xhci_abi.get('kernelcache_sha256') == expected_kc_sha,
             f'AppleUSBXHCI fixture kernelcache_sha256 mismatch: {xhci_abi.get("kernelcache_sha256")} != {expected_kc_sha}')
    fixture_slide = _parse_hex_int(xhci_abi.get('collection_slide'), 'AppleUSBXHCI collection_slide')
    vtable_addr = _parse_hex_int(xhci_abi.get('vtable'), 'AppleUSBXHCI vtable')
    instance_size = _parse_hex_int(xhci_abi.get('instance_size'), 'AppleUSBXHCI instance_size')

    _require(fixture_slide == expected_slide,
             f'AppleUSBXHCI fixture collection_slide mismatch: {fixture_slide:#x} != {expected_slide:#x}')
    vtable_sym = EXPECTED_26C5035R_XHCI['vtable_sym']
    bindings = xhci_abi.get('bindings')
    _require(isinstance(bindings, dict) and vtable_sym in bindings,
             f'AppleUSBXHCI fixture missing {vtable_sym} binding')
    vtable_sym_addr = _parse_hex_int(bindings[vtable_sym], f'AppleUSBXHCI binding {vtable_sym}')
    _require(vtable_sym_addr + 16 == vtable_addr,
             f'AppleUSBXHCI fixture {vtable_sym} ({vtable_sym_addr:#x}) + 16 != vtable ({vtable_addr:#x})')

    raw_slots = xhci_abi.get('slots')
    _require(isinstance(raw_slots, list) and len(raw_slots) > 0,
             'AppleUSBXHCI fixture slots must be a non-empty list')
    xhci_slots = []
    for i, entry in enumerate(raw_slots):
        _require(isinstance(entry, (list, tuple)) and len(entry) == 2,
                 f'AppleUSBXHCI fixture slot {i} must be a [target, diversity] pair')
        xhci_slots.append((_parse_hex_int(entry[0], f'slot[{i}].target'),
                           _parse_hex_int(entry[1], f'slot[{i}].diversity')))

    base_slots = _parse_exact_int(xhci_abi.get('base_slots', 168), 'AppleUSBXHCI base_slots')
    _require(0 < base_slots <= len(xhci_slots),
             f'AppleUSBXHCI fixture base_slots ({base_slots}) exceeds slot table length ({len(xhci_slots)})')

    raw_methods = xhci_abi.get('methods')
    _require(isinstance(raw_methods, dict), 'AppleUSBXHCI fixture methods must be a JSON object')
    xhci_methods = {}
    for k, v in raw_methods.items():
        try:
            slot_idx = int(k)
        except (TypeError, ValueError) as exc:
            raise ValueError(f'AppleUSBXHCI fixture method key {k!r} is not an integer') from exc
        _require(0 <= slot_idx < len(xhci_slots),
                 f'AppleUSBXHCI fixture method slot {slot_idx} out of range (len={len(xhci_slots)})')
        _require(isinstance(v, dict), f'AppleUSBXHCI fixture method {slot_idx} must be an object')
        for field in ('name', 'returns', 'parameters'):
            _require(isinstance(v.get(field), str),
                     f'AppleUSBXHCI fixture method {slot_idx} missing string field {field!r}')
        xhci_methods[slot_idx] = v
    for idx in range(base_slots, len(xhci_slots)):
        _require(idx in xhci_methods, f'AppleUSBXHCI fixture missing method entry for slot {idx}')

    if 'macros' in xhci_abi:
        raw_macros = xhci_abi['macros']
        _require(isinstance(raw_macros, dict), 'AppleUSBXHCI fixture macros must be a JSON object')
        xhci_names = {}
        for k, v in raw_macros.items():
            try:
                slot_idx = int(k)
            except (TypeError, ValueError) as exc:
                raise ValueError(f'AppleUSBXHCI fixture macro key {k!r} is not an integer') from exc
            _require(isinstance(v, str) and bool(v), f'AppleUSBXHCI fixture macro {k!r} must be a non-empty string')
            xhci_names[slot_idx] = v
    else:
        xhci_names = {188: 'XHCI_DESIRED_POWER', 315: 'XHCI_READ64', 317: 'XHCI_WRITE64'}
    for slot_idx in xhci_names:
        _require(slot_idx in xhci_methods,
                 f'AppleUSBXHCI fixture macro slot {slot_idx} missing from methods')

    xhci_method_names = {m['name'] for m in xhci_methods.values()}
    has_intr_hooks = {'isochronousInterrupt', 'ioInterrupt', 'ringDoorbell'} <= xhci_method_names
    has_iso_filter = has_intr_hooks and ('isochronousFilterInterrupt' in xhci_method_names)

    iso_flt_slot = None
    iso_flt_sym = EXPECTED_26C5035R_XHCI['iso_filter_sym']
    expected_iso_flt_div = pac_discriminator(iso_flt_sym[1:])

    if build == '26C5035r':
        pin = EXPECTED_26C5035R_XHCI
        _require(expected_kc_sha == pin['kernelcache_sha256'],
                 f'26C5035r collection kernelcache_sha256 {expected_kc_sha} != pinned {pin["kernelcache_sha256"]}')
        _require(expected_slide == pin['collection_slide'],
                 f'26C5035r collection_slide {expected_slide:#x} != pinned {pin["collection_slide"]:#x}')
        _require(vtable_addr == pin['vtable'],
                 f'26C5035r vtable {vtable_addr:#x} != pinned {pin["vtable"]:#x}')
        _require(vtable_sym_addr == pin['vtable_sym_addr'],
                 f'26C5035r {vtable_sym} {vtable_sym_addr:#x} != pinned {pin["vtable_sym_addr"]:#x}')
        mc_sym = pin['metaclass_sym']
        _require(mc_sym in bindings, f'26C5035r fixture missing {mc_sym} binding')
        mc_addr = _parse_hex_int(bindings[mc_sym], f'26C5035r {mc_sym}')
        _require(mc_addr == pin['metaclass_addr'],
                 f'26C5035r {mc_sym} {mc_addr:#x} != pinned {pin["metaclass_addr"]:#x}')
        _require(instance_size == pin['instance_size'],
                 f'26C5035r instance_size {instance_size:#x} != pinned {pin["instance_size"]:#x}')
        _require(base_slots == pin['base_slots'],
                 f'26C5035r base_slots {base_slots} != pinned {pin["base_slots"]}')
        _require(len(xhci_slots) == pin['slot_count'],
                 f'26C5035r slot count {len(xhci_slots)} != pinned {pin["slot_count"]}')
        _require(has_iso_filter,
                 '26C5035r AppleUSBXHCI fixture must name isochronousFilterInterrupt')

    if has_iso_filter:
        iso_flt_slots = [s for s, m in xhci_methods.items() if m['name'] == 'isochronousFilterInterrupt']
        _require(len(iso_flt_slots) == 1,
                 'AppleUSBXHCI::isochronousFilterInterrupt must appear in exactly one slot')
        iso_flt_slot = iso_flt_slots[0]
        _require(0 <= iso_flt_slot < len(xhci_slots),
                 f'AppleUSBXHCI::isochronousFilterInterrupt slot {iso_flt_slot} out of bounds')
        iso_flt_m = xhci_methods[iso_flt_slot]
        _require(iso_flt_m['returns'] == EXPECTED_26C5035R_XHCI['iso_filter_returns']
                 and iso_flt_m['parameters'] == EXPECTED_26C5035R_XHCI['iso_filter_params'],
                 f'AppleUSBXHCI::isochronousFilterInterrupt slot {iso_flt_slot} signature mismatch: {iso_flt_m}')
        slot_target, slot_div = xhci_slots[iso_flt_slot]
        _require(slot_target != 0 and slot_target != pure_target,
                 f'AppleUSBXHCI::isochronousFilterInterrupt slot {iso_flt_slot} target {slot_target:#x} is null or pure-virtual')
        _require(slot_div == expected_iso_flt_div,
                 f'AppleUSBXHCI::isochronousFilterInterrupt slot {iso_flt_slot} diversity {slot_div:#x} != {expected_iso_flt_div:#x}')
        div_matches = [i for i, (_, d) in enumerate(xhci_slots) if d == expected_iso_flt_div]
        _require(div_matches == [iso_flt_slot],
                 f'AppleUSBXHCI::isochronousFilterInterrupt diversity {expected_iso_flt_div:#x} not unique: {div_matches}')
        if build == '26C5035r':
            pin = EXPECTED_26C5035R_XHCI
            _require(iso_flt_slot == pin['iso_filter_slot'],
                     f'26C5035r isochronousFilterInterrupt slot {iso_flt_slot} != pinned {pin["iso_filter_slot"]}')
            _require(slot_div == pin['iso_filter_div'],
                     f'26C5035r isochronousFilterInterrupt diversity {slot_div:#x} != pinned {pin["iso_filter_div"]:#x}')
            _require(slot_target == pin['iso_filter_target'],
                     f'26C5035r isochronousFilterInterrupt target {slot_target:#x} != pinned {pin["iso_filter_target"]:#x}')

    return {
        'slots': xhci_slots,
        'base_slots': base_slots,
        'instance_size': instance_size,
        'methods': xhci_methods,
        'macros': xhci_names,
        'vtable_sym': vtable_sym,
        'vtable_sym_addr': vtable_sym_addr,
        'has_intr_hooks': has_intr_hooks,
        'has_iso_filter': has_iso_filter,
        'iso_flt_slot': iso_flt_slot,
        'iso_flt_sym': iso_flt_sym,
    }


def generate_xhci_header(build: str, xhci_abi: dict, expected_kc_sha: str,
                         expected_slide: int, pure_target: int) -> tuple[str, dict]:
    """Validate xHCI fixture and emit OriginalUsbXhciABI.h."""
    info = validate_xhci_abi_fixture(build, xhci_abi, expected_kc_sha, expected_slide, pure_target)
    xhci_slots = info['slots']
    xhci_methods = info['methods']
    instance_size_hex = f'{info["instance_size"]:#x}'
    xhci_header = '''// Generated from the reviewed AppleUSBXHCI fixture; opaque private storage only.
#pragma once
#include <IOKit/IOService.h>
class IOInterruptEventSource;
class IOFilterInterruptEventSource;
'''
    if info['has_intr_hooks']:
        xhci_header += '#define QCOM_DWC3_HAS_XHCI_INTR_HOOKS 1\n'
    if info['has_iso_filter']:
        xhci_header += '#define QCOM_DWC3_HAS_XHCI_ISO_FILTER 1\n'
    for slot, macro in info['macros'].items():
        xhci_header += f'#define {macro} {xhci_methods[slot]["name"]}\n'
    xhci_header += f'''class AppleUSBXHCI : public IOService {{
 OSDeclareAbstractStructors(AppleUSBXHCI)
 unsigned char originalPrivate[{instance_size_hex}-sizeof(IOService)];
public:
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 bool didTerminate(IOService *,IOOptionBits,bool *) override;
 void systemWillShutdown(IOOptionBits) override;
 void registerService(IOOptionBits options=0) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 bool open(IOService *,IOOptionBits options=0,void *arg=nullptr) override;
 void close(IOService *,IOOptionBits options=0) override;
 bool handleOpen(IOService *,IOOptionBits,void *) override;
 void handleClose(IOService *,IOOptionBits) override;
 bool handleIsOpen(const IOService *) const override;
 bool terminate(IOOptionBits options=0) override;
 bool matchPropertyTable(OSDictionary *,SInt32 *) override;
 bool attach(IOService *) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn message(UInt32,IOService *,void *arg=nullptr) override;
 void PMstop() override;
 IOReturn setPowerState(unsigned long,IOService *) override;
 unsigned long maxCapabilityForDomainState(IOPMPowerFlags) override;
 unsigned long initialPowerStateForDomainState(IOPMPowerFlags) override;
 IOReturn powerStateWillChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
 IOReturn powerStateDidChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
'''
    for i in range(info['base_slots'], len(xhci_slots)):
        m = xhci_methods[i]
        xhci_header += f' virtual {m["returns"]} {m["name"]}({m["parameters"]});\n'
    xhci_header += f'}};\nstatic_assert(sizeof(AppleUSBXHCI)=={instance_size_hex},"Original controller instance size");\n'
    return xhci_header, info


def verify_xhci_iso_filter_object(build: str, xhci_abi: dict, expected_kc_sha: str,
                                  expected_slide: int, pure_target: int,
                                  usb_raw: bytes, usb_found: list,
                                  xhci_entries: list, xhci_bindings: dict,
                                  require_code_call: bool = True) -> None:
    """Verify compiled QcomDwc3.o binds slot 390 to the exact target and (when required) calls it from __TEXT."""
    info = validate_xhci_abi_fixture(build, xhci_abi, expected_kc_sha, expected_slide, pure_target)
    validate_macho_object(usb_raw, usb_found)
    if not info['has_iso_filter']:
        return
    iso_flt_slot = info['iso_flt_slot']
    iso_flt_sym = info['iso_flt_sym']
    xhci_slots = info['slots']
    expected_target = xhci_slots[iso_flt_slot][0]
    expected_div = xhci_slots[iso_flt_slot][1]

    _require(iso_flt_slot < len(xhci_entries) and xhci_entries[iso_flt_slot] is not None,
             f'QcomDwc3Xhci vtable missing slot {iso_flt_slot}')
    vt_sym, vt_word = xhci_entries[iso_flt_slot]
    _require(vt_sym == iso_flt_sym,
             f'QcomDwc3Xhci vtable slot {iso_flt_slot} symbol {vt_sym} != {iso_flt_sym}')
    expected_vt_word = (1 << 63) | (1 << 48) | ((expected_div & 0xffff) << 32)
    _require(vt_word == expected_vt_word,
             f'QcomDwc3Xhci vtable slot {iso_flt_slot} PAC diversity, reserved bits, or addend mismatch '
             f'(word={vt_word:#x}, expected={expected_vt_word:#x})')

    _require(any(n == iso_flt_sym and k == 1 for n, _, k in usb_found),
             f'{iso_flt_sym}: missing undefined external symbol in QcomDwc3.o')
    vtable_sym = info['vtable_sym']
    expected_vtable_bound = info['vtable_sym_addr'] + expected_slide
    bound_vtable = xhci_bindings.get(vtable_sym)
    _require(bound_vtable == expected_vtable_bound,
             f'{vtable_sym}: bound vtable address {bound_vtable} != expected {expected_vtable_bound:#x}')
    if build == '26C5035r':
        pin = EXPECTED_26C5035R_XHCI
        pin_vt_bound = pin['vtable_sym_addr'] + pin['collection_slide']
        _require(bound_vtable == pin_vt_bound,
                 f'{vtable_sym}: bound vtable address {bound_vtable:#x} != pinned 26C5035r vtable {pin_vt_bound:#x}')
        mc_sym = pin['metaclass_sym']
        pin_mc_bound = pin['metaclass_addr'] + pin['collection_slide']
        bound_mc = xhci_bindings.get(mc_sym)
        _require(bound_mc == pin_mc_bound,
                 f'{mc_sym}: bound metaclass address {bound_mc} != pinned 26C5035r {pin_mc_bound:#x}')

    if require_code_call:
        direct_targets = object_direct_branch_targets(usb_raw, usb_found)
        has_direct_call = iso_flt_sym in direct_targets
        has_kext_supercall = object_has_kext_vtable_supercall(
            usb_raw, usb_found, vtable_sym, iso_flt_slot, expected_div
        )
        _require(has_direct_call or has_kext_supercall,
                 f'{iso_flt_sym}: QcomDwc3.o must invoke isochronousFilterInterrupt from reachable executable __TEXT code '
                 f'(zero-addend BL/B or arm64e -mkernel {vtable_sym}+0x{16 + iso_flt_slot * 8:x} PAC 0x{expected_div:x} '
                 f'super-call; address-load, unreachable, or vtable-only reference is insufficient)')

    bound = xhci_bindings.get(iso_flt_sym)
    _require(bound is not None and bound != 0 and bound != pure_target + expected_slide,
             f'{iso_flt_sym}: invalid or pure-virtual bound target {bound}')
    _require(bound == expected_target + expected_slide,
             f'{iso_flt_sym}: bound target {bound:#x} != expected {(expected_target + expected_slide):#x}')
    if build == '26C5035r':
        pin_bound = EXPECTED_26C5035R_XHCI['iso_filter_target'] + EXPECTED_26C5035R_XHCI['collection_slide']
        _require(bound == pin_bound,
                 f'{iso_flt_sym}: bound target {bound:#x} != pinned 26C5035r target {pin_bound:#x}')
