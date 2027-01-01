#!/usr/bin/env python3
"""Host unit tests for AppleUSBXHCI macOS 26C5035r ISO filter ABI wiring.

Imports and executes the exact production verification functions in
scripts/usb_xhci_abi_check.py against real fixtures, realistic arm64e Mach-O
objects, and invalid negative test cases.
"""
import copy
import json
import struct
import sys
import tomllib
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))

from usb_xhci_abi_check import (  # noqa: E402
    ARM64_RELOC_ADDEND,
    ARM64_RELOC_BRANCH26,
    ARM64_RELOC_GOT_LOAD_PAGE21,
    ARM64_RELOC_GOT_LOAD_PAGEOFF12,
    ARM64_RELOC_PAGE21,
    ARM64_RELOC_PAGEOFF12,
    EXPECTED_26C5035R_XHCI,
    PRE_ISO_FILTER_QCOM_DWC3_CPP_SHA256,
    generate_xhci_header,
    object_direct_branch_targets,
    object_has_kext_vtable_supercall,
    pac_discriminator,
    qcom_dwc3_requires_iso_filter_call,
    validate_macho_object,
    validate_xhci_abi_fixture,
    verify_xhci_iso_filter_object,
)

# Per-relocation-type (r_pcrel, r_length, r_extern) encoding matching LLVM arm64e Mach-O output.
# All instruction-patching relocations (including GOT_LOAD_PAGEOFF12) carry r_length == 2 (4-byte insn).
RELOC_META = {
    ARM64_RELOC_BRANCH26: (1, 2, 1),
    ARM64_RELOC_PAGE21: (1, 2, 1),
    ARM64_RELOC_PAGEOFF12: (0, 2, 1),
    ARM64_RELOC_GOT_LOAD_PAGE21: (1, 2, 1),
    ARM64_RELOC_GOT_LOAD_PAGEOFF12: (0, 2, 1),
    ARM64_RELOC_ADDEND: (0, 2, 0),
    11: (0, 3, 1),  # ARM64_RELOC_AUTHENTICATED_POINTER (8-byte pointer)
}


def make_synthetic_macho(symbols: list[tuple[str, int, int]],
                         text_relocs: list[tuple] | None = None,
                         const_relocs: list[tuple] | None = None,
                         include_text: bool = True,
                         text_insns: list[int] | None = None,
                         text_raw: bytes | None = None,
                         text_flags: int = 0x80000400) -> bytes:
    """Build a valid 64-bit arm64 Mach-O MH_OBJECT with __TEXT,__text and __DATA_CONST,__const.

    Each reloc tuple is (addr, sym_or_addend, r_type) or
    (addr, sym_or_addend, r_type, r_pcrel, r_length, r_extern).
    """
    text_relocs = text_relocs or []
    const_relocs = const_relocs or []
    sections = []
    if include_text:
        if text_raw is not None:
            text_bytes = text_raw
        elif text_insns is not None:
            text_bytes = b''.join(struct.pack('<I', insn) for insn in text_insns)
        else:
            text_bytes = struct.pack('<2I', 0x94000000, 0xd65f0fff)  # bl #0; retab
        sections.append(('__text', '__TEXT', text_bytes, text_flags, text_relocs))
    sections.append(('__const', '__DATA_CONST', b'\x00' * 32, 0x0, const_relocs))

    seg_cmd_size = 72 + 80 * len(sections)
    symtab_cmd_size = 24
    header_size = 32
    load_cmds_size = seg_cmd_size + symtab_cmd_size

    sec_data_off = header_size + load_cmds_size
    sec_layouts = []
    cur = sec_data_off
    for name, seg, payload, flags, relocs in sections:
        sec_layouts.append((name, seg, payload, flags, relocs, cur))
        cur += len(payload)

    reloc_offsets = []
    for _name, _seg, _payload, _flags, relocs, _off in sec_layouts:
        if relocs:
            reloc_offsets.append((cur, len(relocs)))
            cur += len(relocs) * 8
        else:
            reloc_offsets.append((0, 0))

    symoff = cur
    strtab = bytearray(b'\x00')
    sym_entries = bytearray()
    for name, va, kind in symbols:
        strx = len(strtab)
        strtab.extend(name.encode('ascii') + b'\x00')
        sym_entries.extend(struct.pack('<IBBHQ', strx, kind, 0, 0, va))
    stroff = symoff + len(sym_entries)

    out = bytearray()
    # mach_header_64: magic, cputype(ARM64), cpusubtype, filetype(MH_OBJECT=1), ncmds=2, sizeofcmds, flags, reserved
    out.extend(struct.pack('<8I', 0xfeedfacf, 0x100000c, 0, 1, 2, load_cmds_size, 0, 0))
    # LC_SEGMENT_64 (0x19)
    out.extend(struct.pack('<2I16s4Q4I', 0x19, seg_cmd_size, b'', 0, 0x1000, sec_data_off,
                           symoff - sec_data_off, 7, 7, len(sections), 0))
    va_cursor = 0
    for (name, seg, payload, flags, _relocs, off), (ro, rc) in zip(sec_layouts, reloc_offsets):
        out.extend(struct.pack('<16s16s2Q8I',
                               name.encode('ascii').ljust(16, b'\0'),
                               seg.encode('ascii').ljust(16, b'\0'),
                               va_cursor, len(payload), off, 2, ro, rc, flags, 0, 0, 0))
        va_cursor += 0x100
    # LC_SYMTAB (2)
    out.extend(struct.pack('<6I', 2, symtab_cmd_size, symoff, len(symbols), stroff, len(strtab)))
    # Section payloads
    for _name, _seg, payload, _flags, _relocs, _off in sec_layouts:
        out.extend(payload)
    # Relocations
    for _name, _seg, _payload, _flags, relocs, _off in sec_layouts:
        for entry in relocs:
            if len(entry) == 3:
                addr, sym_val, r_type = entry
                r_pcrel, r_length, r_extern = RELOC_META.get(r_type, (0, 2, 1))
            else:
                addr, sym_val, r_type, r_pcrel, r_length, r_extern = entry
            bits = (
                (sym_val & 0xffffff)
                | ((r_pcrel & 1) << 24)
                | ((r_length & 3) << 25)
                | ((r_extern & 1) << 27)
                | ((r_type & 0xf) << 28)
            )
            out.extend(struct.pack('<2I', addr, bits))
    # Symtab + strtab
    out.extend(sym_entries)
    out.extend(strtab)
    return bytes(out)


def enc_adrp(rd: int) -> int:
    return 0x90000000 | (rd & 0x1f)


def enc_ldr64_uimm(rt: int, rn: int, byte_off: int) -> int:
    assert byte_off % 8 == 0
    return 0xf9400000 | (((byte_off // 8) & 0xfff) << 10) | ((rn & 0x1f) << 5) | (rt & 0x1f)


def enc_ldr32_uimm(rt: int, rn: int, byte_off: int) -> int:
    assert byte_off % 4 == 0
    return 0xb9400000 | (((byte_off // 4) & 0xfff) << 10) | ((rn & 0x1f) << 5) | (rt & 0x1f)


def enc_ldrb_uimm(rt: int, rn: int, byte_off: int) -> int:
    return 0x39400000 | ((byte_off & 0xfff) << 10) | ((rn & 0x1f) << 5) | (rt & 0x1f)


def enc_ldrh_uimm(rt: int, rn: int, byte_off: int) -> int:
    assert byte_off % 2 == 0
    return 0x79400000 | (((byte_off // 2) & 0xfff) << 10) | ((rn & 0x1f) << 5) | (rt & 0x1f)


def enc_str64_uimm(rt: int, rn: int, byte_off: int) -> int:
    assert byte_off % 8 == 0
    return 0xf9000000 | (((byte_off // 8) & 0xfff) << 10) | ((rn & 0x1f) << 5) | (rt & 0x1f)


def enc_str32_uimm(rt: int, rn: int, byte_off: int) -> int:
    assert byte_off % 4 == 0
    return 0xb9000000 | (((byte_off // 4) & 0xfff) << 10) | ((rn & 0x1f) << 5) | (rt & 0x1f)


def enc_stur64(rt: int, rn: int, simm9: int) -> int:
    return 0xf8000000 | ((simm9 & 0x1ff) << 12) | ((rn & 0x1f) << 5) | (rt & 0x1f)


def enc_str_q_uimm(vt: int, rn: int, byte_off: int) -> int:
    assert byte_off % 16 == 0
    return 0x3d800000 | (((byte_off // 16) & 0xfff) << 10) | ((rn & 0x1f) << 5) | (vt & 0x1f)


def enc_ldr64_pre(rt: int, rn: int, simm9: int) -> int:
    assert -256 <= simm9 <= 255
    return 0xf8400c00 | ((simm9 & 0x1ff) << 12) | ((rn & 0x1f) << 5) | (rt & 0x1f)


def enc_stp64_off(rt1: int, rt2: int, rn: int, byte_off: int) -> int:
    assert byte_off % 8 == 0
    imm7 = (byte_off // 8) & 0x7f
    return 0xa9000000 | (imm7 << 15) | ((rt2 & 0x1f) << 10) | ((rn & 0x1f) << 5) | (rt1 & 0x1f)


def enc_ldp64_off(rt1: int, rt2: int, rn: int, byte_off: int) -> int:
    assert byte_off % 8 == 0
    imm7 = (byte_off // 8) & 0x7f
    return 0xa9400000 | (imm7 << 15) | ((rt2 & 0x1f) << 10) | ((rn & 0x1f) << 5) | (rt1 & 0x1f)


def enc_add64_imm(rd: int, rn: int, imm12: int, shift12: bool = False) -> int:
    return 0x91000000 | ((1 if shift12 else 0) << 22) | ((imm12 & 0xfff) << 10) | ((rn & 0x1f) << 5) | (rd & 0x1f)


def enc_mov64(rd: int, rm: int) -> int:
    return 0xaa0003e0 | ((rm & 0x1f) << 16) | (rd & 0x1f)


def enc_movz32(rd: int, imm16: int) -> int:
    return 0x52800000 | ((imm16 & 0xffff) << 5) | (rd & 0x1f)


def enc_movk_lsl48(rd: int, imm16: int) -> int:
    return 0xf2e00000 | ((imm16 & 0xffff) << 5) | (rd & 0x1f)


def enc_blraa(rn: int, rm: int) -> int:
    return 0xd73f0800 | ((rn & 0x1f) << 5) | (rm & 0x1f)


def enc_braa(rn: int, rm: int) -> int:
    return 0xd71f0800 | ((rn & 0x1f) << 5) | (rm & 0x1f)


def enc_blrab(rn: int, rm: int) -> int:
    return 0xd73f0c00 | ((rn & 0x1f) << 5) | (rm & 0x1f)


def enc_blraaz(rn: int) -> int:
    return 0xd63f081f | ((rn & 0x1f) << 5)


def enc_blrabz(rn: int) -> int:
    return 0xd63f0c1f | ((rn & 0x1f) << 5)


def enc_ret(rn: int = 30) -> int:
    return 0xd65f0000 | ((rn & 0x1f) << 5)


def enc_b_rel(word_delta: int) -> int:
    return 0x14000000 | (word_delta & 0x03ffffff)


def signed_vtable_word(div: int) -> int:
    """Encode an authenticated IA + addr-div vtable pointer word matching build script check."""
    return (1 << 63) | (1 << 48) | ((div & 0xffff) << 32)


class TestUsbXhciIsoAbi(unittest.TestCase):
    def setUp(self) -> None:
        self.abi26 = json.loads((ROOT / 'scripts/usb-xhci-26C5035r.json').read_text(encoding='utf-8'))
        self.legacy26 = json.loads((ROOT / 'scripts/legacy-display-26C5035r.json').read_text(encoding='utf-8'))
        self.abi24 = json.loads((ROOT / 'scripts/usb-xhci-24A446.json').read_text(encoding='utf-8'))
        self.legacy24 = json.loads((ROOT / 'scripts/legacy-display-24A446.json').read_text(encoding='utf-8'))
        self.kc26 = self.legacy26['kernelcache_sha256']
        self.slide26 = int(self.legacy26['collection_slide'], 16)
        self.pure26 = int(self.legacy26['pure_target'], 16)

    def _valid_object_inputs(self):
        sym = EXPECTED_26C5035R_XHCI['iso_filter_sym']
        vt_sym = EXPECTED_26C5035R_XHCI['vtable_sym']
        mc_sym = EXPECTED_26C5035R_XHCI['metaclass_sym']
        div = EXPECTED_26C5035R_XHCI['iso_filter_div']
        target = EXPECTED_26C5035R_XHCI['iso_filter_target']
        vt_addr = EXPECTED_26C5035R_XHCI['vtable_sym_addr']
        mc_addr = EXPECTED_26C5035R_XHCI['metaclass_addr']
        symbols = [(sym, 0, 1), (vt_sym, 0, 1), ('__Z5otherv', 0, 1)]
        raw = make_synthetic_macho(
            symbols,
            text_relocs=[(0, 0, ARM64_RELOC_BRANCH26)],
            const_relocs=[(0, 0, 11)],
            include_text=True,
            text_insns=[0x94000000, 0xd65f0fff],  # bl __ZN12AppleUSBXHCI26isochronousFilterInterrupt...; retab
        )
        slots = [(int(t, 16), int(d, 16)) for t, d in self.abi26['slots']]
        entries = [(f'__dummy_{i}', signed_vtable_word(d)) for i, (_, d) in enumerate(slots)]
        entries[390] = (sym, signed_vtable_word(div))
        bindings = {
            sym: target + self.slide26,
            vt_sym: vt_addr + self.slide26,
            mc_sym: mc_addr + self.slide26,
        }
        return raw, symbols, entries, bindings

    def _kext_supercall_object(self, slot: int, div: int, *, tail: bool = False,
                               include_branch: bool = True, loop_hoist_spill: bool = False,
                               use_pageoff12: bool = False, use_str_ldr_spill: bool = False,
                               use_pre_indexed: bool = False, use_addend_folded: bool = False):
        sym = EXPECTED_26C5035R_XHCI['iso_filter_sym']
        vt_sym = EXPECTED_26C5035R_XHCI['vtable_sym']
        symbols = [(sym, 0, 1), (vt_sym, 0, 1), ('__Z5otherv', 0, 1)]
        byte_off = 16 + slot * 8
        if use_addend_folded:
            # LLVM PAGE+0xc40 / PAGEOFF+0xc40 folded into ARM64_RELOC_ADDEND:
            insns = [
                enc_adrp(8),
                enc_add64_imm(8, 8, 0),    # vt_ptr = byte_off
                enc_ldr64_uimm(16, 8, 0),  # slot_fn = byte_off
                enc_movk_lsl48(8, div),    # slot_div = (byte_off, div)
            ]
            if include_branch:
                insns.append(enc_braa(16, 8) if tail else enc_blraa(16, 8))
            insns.append(0xd65f0fff)
            relocs = [
                (0, byte_off, ARM64_RELOC_ADDEND),
                (0, 1, ARM64_RELOC_PAGE21),
                (4, byte_off, ARM64_RELOC_ADDEND),
                (4, 1, ARM64_RELOC_PAGEOFF12),
            ]
            return make_synthetic_macho(
                symbols, text_relocs=relocs, const_relocs=[(0, 0, 11)],
                include_text=True, text_insns=insns,
            ), symbols

        insns = [
            enc_adrp(8),
            enc_add64_imm(8, 8, 0) if use_pageoff12 else enc_ldr64_uimm(8, 8, 0),
        ]
        if loop_hoist_spill:
            insns += [
                enc_ldr64_uimm(9, 8, byte_off),
                enc_add64_imm(8, 8, byte_off),
                enc_movk_lsl48(8, div),
                enc_stp64_off(8, 9, 31, 0),
                enc_movz32(8, 0),
                enc_movz32(9, 0),
                enc_ldp64_off(9, 8, 31, 0),
            ]
            if include_branch:
                insns.append(enc_blraa(8, 9))
        elif use_str_ldr_spill:
            insns += [
                enc_str64_uimm(8, 31, 16),
                enc_movz32(8, 0),
                enc_ldr64_uimm(10, 31, 16),
                enc_ldr64_uimm(11, 10, byte_off),
                enc_str64_uimm(11, 31, 24),
                enc_add64_imm(12, 10, byte_off),
                enc_movk_lsl48(12, div),
                enc_movz32(11, 0),
                enc_ldr64_uimm(16, 31, 24),
            ]
            if include_branch:
                insns.append(enc_blraa(16, 12))
        elif use_pre_indexed:
            insns += [
                enc_add64_imm(8, 8, byte_off - 8),
                enc_ldr64_pre(16, 8, 8),
                enc_movk_lsl48(8, div),
            ]
            if include_branch:
                insns.append(enc_blraa(16, 8))
        else:
            insns += [
                enc_add64_imm(9, 8, byte_off),
                enc_ldr64_uimm(8, 8, byte_off),
                enc_mov64(17, 9),
                enc_movk_lsl48(17, div),
            ]
            if include_branch:
                insns.append(enc_braa(8, 17) if tail else enc_blraa(8, 17))
        insns.append(0xd65f0fff)  # retab
        relocs = [
            (0, 1, ARM64_RELOC_PAGE21 if use_pageoff12 else ARM64_RELOC_GOT_LOAD_PAGE21),
            (4, 1, ARM64_RELOC_PAGEOFF12 if use_pageoff12 else ARM64_RELOC_GOT_LOAD_PAGEOFF12),
        ]
        raw = make_synthetic_macho(
            symbols,
            text_relocs=relocs,
            const_relocs=[(0, 0, 11)],
            include_text=True,
            text_insns=insns,
        )
        return raw, symbols

    def test_26c5035r_and_24a446_production_header_generation(self) -> None:
        hdr26, info26 = generate_xhci_header('26C5035r', self.abi26, self.kc26, self.slide26, self.pure26)
        self.assertTrue(info26['has_intr_hooks'])
        self.assertTrue(info26['has_iso_filter'])
        self.assertEqual(info26['iso_flt_slot'], 390)
        self.assertIn('#define QCOM_DWC3_HAS_XHCI_INTR_HOOKS 1', hdr26)
        self.assertIn('#define QCOM_DWC3_HAS_XHCI_ISO_FILTER 1', hdr26)
        self.assertIn('void close(IOService *,IOOptionBits options=0) override;', hdr26)
        self.assertIn('virtual bool isochronousFilterInterrupt(IOFilterInterruptEventSource *);', hdr26)
        self.assertEqual(pac_discriminator(EXPECTED_26C5035R_XHCI['iso_filter_sym'][1:]), 0x6a76)

        kc24 = self.legacy24['kernelcache_sha256']
        slide24 = int(self.legacy24['collection_slide'], 16)
        pure24 = int(self.legacy24['slots'][214][0], 16)
        hdr24, info24 = generate_xhci_header('24A446', self.abi24, kc24, slide24, pure24)
        self.assertFalse(info24['has_iso_filter'])
        self.assertNotIn('#define QCOM_DWC3_HAS_XHCI_ISO_FILTER 1', hdr24)

    def test_pre_bump_sha_gate_fails_closed(self) -> None:
        expected_pre_bump = frozenset({
            '90a4069ebc2390f89a0ec90d90e04e4a3c84ffb9eaa7906bf372028b07bdbd45',  # QcomDwc3@61dec8a7
            '47400455472e05dd7a5b52d37930eba25547478bb14496ef1af6f90ee6c42866',  # QcomDwc3@7a21e1b4
        })
        self.assertEqual(PRE_ISO_FILTER_QCOM_DWC3_CPP_SHA256, expected_pre_bump)
        for digest in expected_pre_bump:
            self.assertFalse(qcom_dwc3_requires_iso_filter_call(digest))
        self.assertTrue(qcom_dwc3_requires_iso_filter_call('0' * 64))

    def test_valid_direct_and_tail_branch_pass_verifier(self) -> None:
        raw, symbols, entries, bindings = self._valid_object_inputs()
        self.assertIn(EXPECTED_26C5035R_XHCI['iso_filter_sym'], object_direct_branch_targets(raw, symbols))
        verify_xhci_iso_filter_object(
            '26C5035r', self.abi26, self.kc26, self.slide26, self.pure26,
            raw, symbols, entries, bindings,
        )
        # Tail call B #0 also accepted.
        raw_tail = make_synthetic_macho(
            symbols,
            text_relocs=[(0, 0, ARM64_RELOC_BRANCH26)],
            const_relocs=[(0, 0, 11)],
            include_text=True,
            text_insns=[0x14000000],
        )
        verify_xhci_iso_filter_object(
            '26C5035r', self.abi26, self.kc26, self.slide26, self.pure26,
            raw_tail, symbols, entries, bindings,
        )

    def test_valid_arm64e_mkernel_vtable_supercall_passes_verifier(self) -> None:
        _, _, entries, bindings = self._valid_object_inputs()
        div = EXPECTED_26C5035R_XHCI['iso_filter_div']
        for kwargs in (
            {'tail': False},
            {'tail': True},
            {'loop_hoist_spill': True},
            {'use_pageoff12': True},
            {'use_str_ldr_spill': True},
            {'use_pre_indexed': True},
            {'use_addend_folded': True},
            {'use_addend_folded': True, 'tail': True},
        ):
            raw, symbols = self._kext_supercall_object(390, div, **kwargs)
            self.assertNotIn(EXPECTED_26C5035R_XHCI['iso_filter_sym'], object_direct_branch_targets(raw, symbols))
            self.assertTrue(object_has_kext_vtable_supercall(
                raw, symbols, EXPECTED_26C5035R_XHCI['vtable_sym'], 390, div
            ), f'failed for {kwargs}')
            verify_xhci_iso_filter_object(
                '26C5035r', self.abi26, self.kc26, self.slide26, self.pure26,
                raw, symbols, entries, bindings,
            )

    def test_invalid_code_sequences_all_rejected(self) -> None:
        div = EXPECTED_26C5035R_XHCI['iso_filter_div']
        _, symbols_ok, entries_ok, bindings_ok = self._valid_object_inputs()
        byte_off = 16 + 390 * 8

        def assert_rejected(raw, syms=symbols_ok, pattern='executable __TEXT code'):
            with self.assertRaisesRegex(ValueError, pattern):
                verify_xhci_iso_filter_object(
                    '26C5035r', self.abi26, self.kc26, self.slide26, self.pure26,
                    raw, syms, entries_ok, bindings_ok,
                )

        # A. GOT load of iso_flt_sym followed by RET (no call).
        raw_got_only = make_synthetic_macho(
            symbols_ok,
            text_relocs=[(0, 0, ARM64_RELOC_GOT_LOAD_PAGE21), (4, 0, ARM64_RELOC_GOT_LOAD_PAGEOFF12)],
            const_relocs=[(0, 0, 11)],
            text_insns=[enc_adrp(8), enc_ldr64_uimm(8, 8, 0), 0xd65f0fff],
        )
        assert_rejected(raw_got_only)

        # B. NOP with BRANCH26 relocation, and BL with non-zero imm26 or non-zero ADDEND.
        for insn, rels in (
            (0xd503201f, [(0, 0, ARM64_RELOC_BRANCH26)]),
            (0x94000001, [(0, 0, ARM64_RELOC_BRANCH26)]),
            (0x94000000, [(0, 4, ARM64_RELOC_ADDEND), (0, 0, ARM64_RELOC_BRANCH26)]),
        ):
            raw = make_synthetic_macho(symbols_ok, text_relocs=rels, const_relocs=[(0, 0, 11)],
                                       text_insns=[insn, 0xd65f0fff])
            assert_rejected(raw)

        # C. GOT_LOAD_PAGEOFF12 with wrong r_length == 3 MUST be rejected (LLVM emits r_length == 2).
        raw_got_len3 = make_synthetic_macho(
            symbols_ok,
            text_relocs=[
                (0, 1, ARM64_RELOC_GOT_LOAD_PAGE21, 1, 2, 1),
                (4, 1, ARM64_RELOC_GOT_LOAD_PAGEOFF12, 0, 3, 1),
            ],
            const_relocs=[(0, 0, 11)],
            text_insns=[
                enc_adrp(8), enc_ldr64_uimm(8, 8, 0),
                enc_ldr64_uimm(16, 8, byte_off),
                enc_add64_imm(17, 8, byte_off),
                enc_movk_lsl48(17, div),
                enc_blraa(16, 17), 0xd65f0fff,
            ],
        )
        assert_rejected(raw_got_len3)

        # D. ADDEND +8 on @PAGE/@PAGEOFF plus #0xc40 targets slot 391 (+0xc48), NOT slot 390!
        raw_addend_slot391 = make_synthetic_macho(
            symbols_ok,
            text_relocs=[
                (0, 8, ARM64_RELOC_ADDEND), (0, 1, ARM64_RELOC_PAGE21),
                (4, 8, ARM64_RELOC_ADDEND), (4, 1, ARM64_RELOC_PAGEOFF12),
            ],
            const_relocs=[(0, 0, 11)],
            text_insns=[
                enc_adrp(8), enc_add64_imm(8, 8, 0),
                enc_ldr64_uimm(16, 8, byte_off),
                enc_add64_imm(17, 8, byte_off),
                enc_movk_lsl48(17, div),
                enc_blraa(16, 17), 0xd65f0fff,
            ],
        )
        assert_rejected(raw_addend_slot391)

        # E. Slot 391 fn + slot 390 div, or missing fn load.
        for insns in (
            [enc_adrp(8), enc_ldr64_uimm(8, 8, 0), enc_ldr64_uimm(16, 8, 16 + 391 * 8),
             enc_add64_imm(17, 8, byte_off), enc_movk_lsl48(17, div), enc_blraa(16, 17), 0xd65f0fff],
            [enc_adrp(8), enc_ldr64_uimm(8, 8, 0),
             enc_add64_imm(17, 8, byte_off), enc_movk_lsl48(17, div), enc_blraa(16, 17), 0xd65f0fff],
        ):
            raw = make_synthetic_macho(
                symbols_ok,
                text_relocs=[(0, 1, ARM64_RELOC_GOT_LOAD_PAGE21), (4, 1, ARM64_RELOC_GOT_LOAD_PAGEOFF12)],
                const_relocs=[(0, 0, 11)], text_insns=insns,
            )
            assert_rejected(raw)

        # F. Clobbers after MOVK / load: MOVZ W17, LDR W16, LDRB W17, LDRH W16, BL/BLRAB/BLRAAZ/BLRABZ,
        #    and X30 clobbered across BL!
        for clobber_insn in (
            enc_movz32(17, 0),
            enc_ldr32_uimm(16, 0, 0),
            enc_ldrb_uimm(17, 0, 0),
            enc_ldrh_uimm(16, 0, 0),
            0x94000000,
            enc_blrab(1, 2),
            enc_blraaz(1),
            enc_blrabz(1),
        ):
            raw = make_synthetic_macho(
                symbols_ok,
                text_relocs=[(0, 1, ARM64_RELOC_GOT_LOAD_PAGE21), (4, 1, ARM64_RELOC_GOT_LOAD_PAGEOFF12)],
                const_relocs=[(0, 0, 11)],
                text_insns=[
                    enc_adrp(8), enc_ldr64_uimm(8, 8, 0),
                    enc_ldr64_uimm(16, 8, byte_off),
                    enc_add64_imm(17, 8, byte_off),
                    enc_movk_lsl48(17, div),
                    clobber_insn,
                    enc_blraa(16, 17), 0xd65f0fff,
                ],
            )
            assert_rejected(raw)

        # F2. Function pointer in X30 clobbered by BL before BLRAA x30, x19.
        raw_x30_clobber = make_synthetic_macho(
            symbols_ok,
            text_relocs=[(0, 1, ARM64_RELOC_GOT_LOAD_PAGE21), (4, 1, ARM64_RELOC_GOT_LOAD_PAGEOFF12)],
            const_relocs=[(0, 0, 11)],
            text_insns=[
                enc_adrp(8), enc_ldr64_uimm(8, 8, 0),
                enc_ldr64_uimm(30, 8, byte_off),
                enc_add64_imm(19, 8, byte_off),
                enc_movk_lsl48(19, div),
                0x94000000,  # BL clobbers X30!
                enc_blraa(30, 19), 0xd65f0fff,
            ],
        )
        assert_rejected(raw_x30_clobber)

        # G. Stack corruption between STP and LDP: STR WZR,[SP], STUR XZR,[SP], STR Q0,[SP], swapped reload.
        for corrupt_insn in (
            enc_str32_uimm(31, 31, 0),
            enc_stur64(31, 31, 0),
            enc_str_q_uimm(0, 31, 0),
        ):
            raw = make_synthetic_macho(
                symbols_ok,
                text_relocs=[(0, 1, ARM64_RELOC_GOT_LOAD_PAGE21), (4, 1, ARM64_RELOC_GOT_LOAD_PAGEOFF12)],
                const_relocs=[(0, 0, 11)],
                text_insns=[
                    enc_adrp(8), enc_ldr64_uimm(8, 8, 0),
                    enc_ldr64_uimm(16, 8, byte_off),
                    enc_add64_imm(17, 8, byte_off),
                    enc_movk_lsl48(17, div),
                    enc_stp64_off(16, 17, 31, 0),
                    enc_movz32(16, 0),
                    enc_movz32(17, 0),
                    corrupt_insn,
                    enc_ldp64_off(16, 17, 31, 0),
                    enc_blraa(16, 17), 0xd65f0fff,
                ],
            )
            assert_rejected(raw)

        # H. Unreachable code: RET; BL #0, B skip; BL #0; skip: RET, RET X1 before BLRAA, RET before ADRP.
        for insns, rels in (
            ([enc_ret(30), 0x94000000, 0xd65f0fff], [(4, 0, ARM64_RELOC_BRANCH26)]),
            ([enc_b_rel(2), 0x94000000, 0xd65f0fff], [(4, 0, ARM64_RELOC_BRANCH26)]),
            ([enc_adrp(8), enc_ldr64_uimm(8, 8, 0), enc_ret(1),
              enc_ldr64_uimm(16, 8, byte_off), enc_add64_imm(17, 8, byte_off),
              enc_movk_lsl48(17, div), enc_blraa(16, 17), 0xd65f0fff],
             [(0, 1, ARM64_RELOC_GOT_LOAD_PAGE21), (4, 1, ARM64_RELOC_GOT_LOAD_PAGEOFF12)]),
            ([enc_ret(30), enc_adrp(8), enc_ldr64_uimm(8, 8, 0),
              enc_ldr64_uimm(16, 8, byte_off), enc_add64_imm(17, 8, byte_off),
              enc_movk_lsl48(17, div), enc_blraa(16, 17), 0xd65f0fff],
             [(4, 1, ARM64_RELOC_GOT_LOAD_PAGE21), (8, 1, ARM64_RELOC_GOT_LOAD_PAGEOFF12)]),
        ):
            raw = make_synthetic_macho(symbols_ok, text_relocs=rels, const_relocs=[(0, 0, 11)], text_insns=insns)
            assert_rejected(raw)

        # I. Mismatched ADRP / PAGEOFF12 symbols, non-zero ADRP imm, shifted PAGEOFF12,
        #    SP/FP stack-escape aliasing, CFG path splicing via B.AL/join, and S_ZEROFILL __text.
        raw_mismatched_adrp = make_synthetic_macho(
            symbols_ok,
            text_relocs=[(0, 2, ARM64_RELOC_GOT_LOAD_PAGE21), (4, 1, ARM64_RELOC_GOT_LOAD_PAGEOFF12)],
            const_relocs=[(0, 0, 11)],
            text_insns=[
                enc_adrp(8), enc_ldr64_uimm(8, 8, 0),
                enc_ldr64_uimm(16, 8, byte_off),
                enc_add64_imm(17, 8, byte_off),
                enc_movk_lsl48(17, div),
                enc_blraa(16, 17), 0xd65f0fff,
            ],
        )
        assert_rejected(raw_mismatched_adrp)

        raw_nonzero_adrp = make_synthetic_macho(
            symbols_ok,
            text_relocs=[(0, 1, ARM64_RELOC_GOT_LOAD_PAGE21), (4, 1, ARM64_RELOC_GOT_LOAD_PAGEOFF12)],
            const_relocs=[(0, 0, 11)],
            text_insns=[
                enc_adrp(8) | 0x20000000, enc_ldr64_uimm(8, 8, 0),
                enc_ldr64_uimm(16, 8, byte_off),
                enc_add64_imm(17, 8, byte_off),
                enc_movk_lsl48(17, div),
                enc_blraa(16, 17), 0xd65f0fff,
            ],
        )
        assert_rejected(raw_nonzero_adrp)

        raw_shifted_pageoff = make_synthetic_macho(
            symbols_ok,
            text_relocs=[(0, 1, ARM64_RELOC_PAGE21), (4, 1, ARM64_RELOC_PAGEOFF12)],
            const_relocs=[(0, 0, 11)],
            text_insns=[
                enc_adrp(8), enc_add64_imm(8, 8, 0, shift12=True),
                enc_ldr64_uimm(16, 8, byte_off),
                enc_add64_imm(17, 8, byte_off),
                enc_movk_lsl48(17, div),
                enc_blraa(16, 17), 0xd65f0fff,
            ],
        )
        assert_rejected(raw_shifted_pageoff)

        # SP/FP stack-escape alias: STP to [X29], ADD X0, SP, #0 (escapes frame), BL callee, LDP from [X29].
        raw_fp_sp_alias = make_synthetic_macho(
            symbols_ok,
            text_relocs=[(0, 1, ARM64_RELOC_GOT_LOAD_PAGE21), (4, 1, ARM64_RELOC_GOT_LOAD_PAGEOFF12)],
            const_relocs=[(0, 0, 11)],
            text_insns=[
                enc_adrp(8), enc_ldr64_uimm(8, 8, 0),
                enc_ldr64_uimm(16, 8, byte_off),
                enc_add64_imm(17, 8, byte_off),
                enc_movk_lsl48(17, div),
                enc_stp64_off(16, 17, 29, 0),
                enc_add64_imm(0, 31, 0),       # ADD x0, sp, #0 -> invalidates both SP & X29 slots
                0x94000000,                    # BL callee
                enc_ldp64_off(16, 17, 29, 0),
                enc_blraa(16, 17), 0xd65f0fff,
            ],
        )
        assert_rejected(raw_fp_sp_alias)

        # CFG splicing: path 1 branches around ADRP to BLRAA; path 2 runs ADRP then B.AL to RET.
        raw_cfg_splice = make_synthetic_macho(
            symbols_ok,
            text_relocs=[(4, 1, ARM64_RELOC_GOT_LOAD_PAGE21), (8, 1, ARM64_RELOC_GOT_LOAD_PAGEOFF12)],
            const_relocs=[(0, 0, 11)],
            text_insns=[
                0x340000e0,                    # cbz x0, +28 (jumps directly to blraa at insn 7!)
                enc_adrp(8), enc_ldr64_uimm(8, 8, 0),
                enc_ldr64_uimm(16, 8, byte_off),
                enc_add64_imm(17, 8, byte_off),
                enc_movk_lsl48(17, div),
                0x5400004e,                    # b.al +8 (skips blraa straight to retab!)
                enc_blraa(16, 17),             # insn 7: reachable from cbz without executing ADRP!
                0xd65f0fff,                    # insn 8: retab
            ],
        )
        assert_rejected(raw_cfg_splice)

        raw_zerofill_text = make_synthetic_macho(
            symbols_ok,
            text_relocs=[(0, 0, ARM64_RELOC_BRANCH26)],
            const_relocs=[(0, 0, 11)],
            text_insns=[0x94000000, 0xd65f0fff],
            text_flags=0x80000401,  # S_ZEROFILL!
        )
        assert_rejected(raw_zerofill_text, pattern='zerofill')

    def test_negative_counterexamples_all_rejected(self) -> None:
        sym = EXPECTED_26C5035R_XHCI['iso_filter_sym']
        mc_sym = EXPECTED_26C5035R_XHCI['metaclass_sym']
        raw_ok, symbols_ok, entries_ok, bindings_ok = self._valid_object_inputs()

        # 1. Vtable-only Mach-O & pre-bump require_code_call=False path.
        raw_no_call = make_synthetic_macho(
            symbols_ok, text_relocs=[], const_relocs=[(0, 0, 11)], include_text=True,
            text_insns=[0xd503201f, 0xd65f0fff],
        )
        with self.assertRaisesRegex(ValueError, 'executable __TEXT code'):
            verify_xhci_iso_filter_object(
                '26C5035r', self.abi26, self.kc26, self.slide26, self.pure26,
                raw_no_call, symbols_ok, entries_ok, bindings_ok,
            )
        verify_xhci_iso_filter_object(
            '26C5035r', self.abi26, self.kc26, self.slide26, self.pure26,
            raw_no_call, symbols_ok, entries_ok, bindings_ok,
            require_code_call=False,
        )

        # 2. Fixture mutations including null/float JSON corruption and gMetaClass tamper.
        for mutate, pattern in (
            (lambda a: a['slots'][390].__setitem__(0, a['slots'][391][0]), 'target'),
            (lambda a: a.__setitem__('kernelcache_sha256', '0' * 64), 'kernelcache_sha256'),
            (lambda a: a.__setitem__('collection_slide', '0x20000000000'), 'collection_slide'),
            (lambda a: a['methods']['390'].__setitem__('returns', 'void'), 'signature mismatch'),
            (lambda a: a['slots'][390].__setitem__(0, hex(self.pure26)), 'pure-virtual'),
            (lambda a: a.__setitem__('instance_size', '0xf90'), 'instance_size'),
            (lambda a: a.__setitem__('base_slots', 272.5), 'integer'),
            (lambda a: a.__setitem__('slots', None), 'non-empty list'),
            (lambda a: a.__setitem__('methods', None), 'JSON object'),
            (lambda a: a['methods']['390'].pop('parameters'), 'parameters'),
            (lambda a: a['bindings'].__setitem__(mc_sym, '0x1'), 'gMetaClassE'),
            (lambda a: a['bindings'].__setitem__('__ZTV12AppleUSBXHCI', hex(EXPECTED_26C5035R_XHCI['vtable'])), 'vtable'),
        ):
            mut = copy.deepcopy(self.abi26)
            mutate(mut)
            with self.assertRaisesRegex(ValueError, pattern):
                validate_xhci_abi_fixture('26C5035r', mut, self.kc26, self.slide26, self.pure26)

        # 3. Malformed Mach-O objects (trailing sizeofcmds, bad LC_SYMTAB strsize, unaligned __text,
        #    OOB reloc, and invalid ADDEND even on pre-bump require_code_call=False path).
        raw_extra_sizeofcmds = bytearray(raw_ok)
        orig_sizeofcmds = struct.unpack_from('<I', raw_extra_sizeofcmds, 20)[0]
        struct.pack_into('<I', raw_extra_sizeofcmds, 20, orig_sizeofcmds + 8)
        with self.assertRaisesRegex(ValueError, 'sizeofcmds'):
            validate_macho_object(bytes(raw_extra_sizeofcmds), symbols_ok)

        raw_bad_strtab = bytearray(raw_ok)
        # LC_SYMTAB starts after header (32) + LC_SEGMENT_64 (72 + 2*80 = 232) = 264; strsize is at +20.
        struct.pack_into('<I', raw_bad_strtab, 264 + 20, 0x100000)
        with self.assertRaisesRegex(ValueError, 'string table extends past EOF'):
            validate_macho_object(bytes(raw_bad_strtab), symbols_ok)

        raw_dangling_addend = make_synthetic_macho(
            symbols_ok,
            text_relocs=[(0, 8, ARM64_RELOC_ADDEND)],
            const_relocs=[(0, 0, 11)],
            include_text=True,
            text_insns=[0xd503201f, 0xd65f0fff],
        )
        with self.assertRaisesRegex(ValueError, 'Dangling ARM64_RELOC_ADDEND'):
            verify_xhci_iso_filter_object(
                '26C5035r', self.abi26, self.kc26, self.slide26, self.pure26,
                raw_dangling_addend, symbols_ok, entries_ok, bindings_ok,
                require_code_call=False,
            )

        raw_unaligned_text = make_synthetic_macho(
            symbols_ok, text_relocs=[], const_relocs=[(0, 0, 11)], include_text=True, text_raw=b'\x00',
        )
        with self.assertRaisesRegex(ValueError, '4-byte aligned'):
            verify_xhci_iso_filter_object(
                '26C5035r', self.abi26, self.kc26, self.slide26, self.pure26,
                raw_unaligned_text, symbols_ok, entries_ok, bindings_ok,
            )

        raw_oob_reloc = bytearray(raw_ok)
        struct.pack_into('<I', raw_oob_reloc, 32 + 72 + 56, 0xffff0000)
        with self.assertRaisesRegex(ValueError, 'relocations extend past EOF'):
            validate_macho_object(bytes(raw_oob_reloc), symbols_ok)

        # 4. Compiled vtable PAC diversity, reserved bits (51 / 62), and non-zero addend.
        for bad_word in (
            signed_vtable_word(0x1234),
            signed_vtable_word(EXPECTED_26C5035R_XHCI['iso_filter_div']) | 8,
            signed_vtable_word(EXPECTED_26C5035R_XHCI['iso_filter_div']) | (1 << 51),
            signed_vtable_word(EXPECTED_26C5035R_XHCI['iso_filter_div']) | (1 << 62),
        ):
            bad_entries = list(entries_ok)
            bad_entries[390] = (sym, bad_word)
            with self.assertRaisesRegex(ValueError, 'PAC diversity'):
                verify_xhci_iso_filter_object(
                    '26C5035r', self.abi26, self.kc26, self.slide26, self.pure26,
                    raw_ok, symbols_ok, bad_entries, bindings_ok,
                )

        # 5. Wrong bound addresses (iso_flt_sym, __ZTV12AppleUSBXHCI, gMetaClass).
        for bad_key, bad_val, pattern in (
            (sym, 0xfffffff00b46010c, 'bound target'),
            (EXPECTED_26C5035R_XHCI['vtable_sym'], EXPECTED_26C5035R_XHCI['vtable'] + self.slide26, 'bound vtable'),
            (mc_sym, 1 + self.slide26, 'bound metaclass'),
        ):
            bad_bind = dict(bindings_ok)
            bad_bind[bad_key] = bad_val
            with self.assertRaisesRegex(ValueError, pattern):
                verify_xhci_iso_filter_object(
                    '26C5035r', self.abi26, self.kc26, self.slide26, self.pure26,
                    raw_ok, symbols_ok, entries_ok, bad_bind,
                )

    def test_build_script_imports_production_checker_and_porting_toml_valid(self) -> None:
        src = (ROOT / 'scripts/build-gop-legacy-display-27.py').read_text(encoding='utf-8')
        self.assertIn('from usb_xhci_abi_check import', src)
        self.assertIn('validate_macho_object', src)
        self.assertIn('qcom_dwc3_requires_iso_filter_call', src)
        self.assertIn('verify_xhci_iso_filter_object(', src)
        self.assertIn("'usb_xhci_abi_check.py'", src)
        data = tomllib.loads((ROOT / 'porting.toml').read_text(encoding='utf-8'))
        self.assertIsInstance(data, dict)
        txt = (ROOT / 'porting.toml').read_text(encoding='utf-8')
        self.assertIn('QCOM_DWC3_HAS_XHCI_ISO_FILTER', txt)
        self.assertIn('isochronousFilterInterrupt', txt)


if __name__ == '__main__':
    unittest.main(verbosity=2)
