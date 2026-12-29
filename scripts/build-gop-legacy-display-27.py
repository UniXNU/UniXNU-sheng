#!/usr/bin/env python3
"""Bind the owned GOP backend to the original IOMobileFramebufferLegacy of the iPadOS 27 (24A446) fileset.

The class ABI (vtable targets and diversities, instance size, field offsets, original bindings) comes from the reviewed fixture
legacy-display-24A446.json. The kernel is arm64e: every vtable entry of the owned subclass must carry the diversity the original
callers authenticate with, so every original slot is declared under a name whose discriminator is that slot's diversity. Original
code is bound at its fileset address plus the collection slide; no original instruction or vtable is changed.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
from kernel_target import ARCH, IOS_VERSION, TRIPLE, check_object

_parser = argparse.ArgumentParser(add_help=False)
_parser.add_argument('--pagesize', default=os.environ.get('UNIXNU_PAGE_SIZE') or '16384')
_cli_args, _ = _parser.parse_known_args()
PAGE_SIZE = int(_cli_args.pagesize)
if PAGE_SIZE not in (4096, 16384):
    raise SystemExit(f'Unsupported --pagesize {PAGE_SIZE} (expected 4096 or 16384)')
# The OS profile's build selects the class fixtures: the reviewed iPadOS 27 ones, or the macOS 27.3 ones that
# gen-board-abi.py writes from the symbols of the macOS collection.
BUILD = os.environ.get('UNIXNU_IPSW_BUILD') or '24A446'
MACOS = os.environ.get('UNIXNU_XNU_TARGET') == 'macosx'
if ARCH != 'arm64e' or IOS_VERSION.split('.')[0] != '27' or (BUILD, MACOS) not in (('24A446', False), ('26C5035r', True)):
    raise SystemExit('This Legacy display builder supports arm64e iPadOS 27 (24A446) and macOS 27.3 (26C5035r).')
ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/native-legacy-display'
OUT.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(ROOT / 'kits/XnuPrelink'))
ABI_PATH = Path(__file__).resolve().with_name(f'legacy-display-{BUILD}.json')
abi = json.loads(ABI_PATH.read_text())
# IOService's vtable length in this kernel and the pure-virtual target of the collection: fixed for iPadOS 27, recorded
# in the fixture for macOS.
BASE = abi.get('base_slots', 168)
slide = int(abi['collection_slide'], 16)
# Original targets are fixed collection addresses. XnuPrelink recomputes the
# BTI/B adapter displacement after placing native text; no prior build is needed.
slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
D, R, N = abi['display'], abi['request'], abi.get('notify', {})


def run(cmd, **kw):
    return subprocess.check_output([str(x) for x in cmd], timeout=300, **kw)


def require(v, why):
    if not v:
        raise SystemExit(why)


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def discriminator(name):
    """clang ptrauth_string_discriminator: SipHash-2-4 with the fixed key, modulo 0xffff, plus one."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    key = bytes([0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79, 0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4])
    k0, k1 = struct.unpack('<2Q', key)
    v = [0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1, 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask; v[1] = rotl(v[1], 13) ^ v[0]; v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask; v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask; v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask; v[1] = rotl(v[1], 17) ^ v[2]; v[2] = rotl(v[2], 32)
    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m; rounds(2); v[0] ^= m
    b = len(data) << 56 & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b; rounds(2); v[0] ^= b; v[2] ^= 0xff; rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1


# Prototypes of the original slots the owned backend overrides or calls; every other slot is an opaque dispatch target.
PROTOTYPES = {
    'isMainDisplay': 'bool isMainDisplay()', 'getDotPitch': 'IOReturn getDotPitch(uint32_t *)',
    'supportedFrameInfo': 'IOReturn supportedFrameInfo(uint32_t,uint32_t *,char *,uint32_t *)=0',
    'getDisplayDimensions': 'void getDisplayDimensions(uint32_t *,uint32_t *)', 'startHardware': 'bool startHardware()',
    'kickSwapQueue': 'void kickSwapQueue()', 'completeCurrentSwap': 'void completeCurrentSwap()',
    'validateSwap': 'bool validateSwap(const OriginalLegacySwapRequest *)',
    'getRefreshAttributes': 'bool getRefreshAttributes(uint64_t *,bool)',
    'collectCompletionReports': 'IOReturn collectCompletionReports(uint32_t,void *,uint32_t *,uint32_t)=0',
    'applyStateRequest': 'int applyStateRequest(OriginalLegacyStateRequest *,bool)',
    # Slot 366: swap_wait_gated calls it (this only, result logged) after a swap waited 5 s, then cancels its own queue (slot 367).
    'cancelSwapsAfterTimeout': 'bool cancelSwapsAfterTimeout()',
    # Slot 316 initializes optional family state and returns void; x0 is not an IOSurface result.
    'create_default_fb_surface': 'void create_default_fb_surface()',
    # Slot 367 (macOS 26C5035r) / 263 (iPadOS 24A446): IOMobileFramebuffer::protection_bits() (div 0x3ede)
    # feeds IOMobileFramebufferGetProtectionOptions (selector 82); returning 0 prevents protected IOSurfaces.
    'protectionBits': 'uint64_t protectionBits()'}
# A macOS fixture carries its own prototypes (the reference labels plus the family hooks it implements).
PROTOTYPES = abi.get('prototypes', PROTOTYPES)
by_slot = {slot: name for name, slot in abi['methods'].items()}
if MACOS:
    # Both displays override cleanup. Only the internal one overrides setProperties.
    # Qualified calls need the originals even when neither vtable imports them.
    for slot, symbol, declaration in (
        (100, '__ZN25IOMobileFramebufferLegacy13setPropertiesEP8OSObject', '_ZN15IORegistryEntry13setPropertiesEP8OSObject'),
        (471, '__ZN25IOMobileFramebufferLegacy25clear_up_swap_queue_gatedEv', '_ZN25IOMobileFramebufferLegacy25clear_up_swap_queue_gatedEv'),
    ):
        require(abi['bindings'].get(symbol) == hex(slots[slot][0]) and
                slots[slot][1] == discriminator(declaration), f'Invalid original binding for slot {slot}: {symbol}')
PLANAR_BINDINGS = {'_native_legacy_surface_plane_' + field for field in
                   ('offset', 'stride', 'width', 'height', 'element', 'size')} | {'_native_legacy_surface_copy_value'}
HAS_PLANAR_IOSURFACE = all(int(abi['bindings'].get(symbol, '0'), 16) != 0 for symbol in PLANAR_BINDINGS)
require(HAS_PLANAR_IOSURFACE or (not MACOS and PLANAR_BINDINGS.isdisjoint(abi['bindings'])),
        'Incomplete planar IOSurface bindings')
PURE_TARGET = int(abi['pure_target'], 16) if 'pure_target' in abi else slots[214][0]
pure = {i for i, (t, _) in enumerate(slots) if t == PURE_TARGET}
renames = []
for base, (name, suffix) in abi['names'].items():
    cv = 'K' if PROTOTYPES.get(base, '').endswith(' const') else ''
    mangled = f'_ZN{cv}25IOMobileFramebufferLegacy{len(name)}{name}{suffix}'
    slot = abi['methods'].get(base) or int(base[len('opaque'):])
    require(discriminator(mangled) == slots[slot][1], f'Reviewed name {name} has the diversity of slot {slot}')
    renames.append(f'#define {base} {name}\n')
leaves = ' '.join(f'LEAF({i})' for i in abi['leaves'])
# The macOS family's swap request and notification fields (gen-board-abi.py); the iPadOS header has none of them.
MACOS_CONSTANTS = ('#define NATIVE_LEGACY_MACOS 1\n'
    f"static constexpr unsigned kLegacyCurrentSwap={D['current']};\n"
    f"static constexpr unsigned kRequestDropReasons={R.get('drop_reasons', 0)},kRequestSwapInfoA={R.get('swap_info_a', 0)},kRequestSwapInfoB={R.get('swap_info_b', 0)};\n"
    f"static constexpr unsigned kLegacySwapInfoTime={D.get('swap_info_time', 0)},kLegacySwapInfoHeld={D.get('swap_info_held', 0)};\n"
    f"static constexpr unsigned kNotifyAsyncReference={N.get('async_reference', 0)},kNotifyMask={N.get('mask', 0)},kNotifyLastTime={N.get('last_time', 0)};\n"
    ) if MACOS else ''
PROTECTION_DEFINE = '#define NATIVE_LEGACY_PROTECTION_BITS 1\n' if 'protectionBits' in abi['methods'] else ''
CLEAR_QUEUE_DEFINE = (
    '#define NATIVE_LEGACY_CLEAR_SWAP_QUEUE 1\n' if 'clear_up_swap_queue_gated' in abi['methods']
    else '#define NATIVE_LEGACY_CANCEL_SWAPS 1\n'
)
DIGITAL_MODE_BLOCK_DEFINE = '#define NATIVE_LEGACY_DIGITAL_MODE_BLOCK 1\n' if 'getDigitalModeBlock' in abi['methods'] else ''
header = f'''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Opaque ABI storage for the original iPadOS 27 (24A446) class, generated from {ABI_PATH.name}. Each original slot is declared
// under a name whose pointer-authentication discriminator is the original slot's diversity (the names below), so original
// callers authenticate the owned subclass's entries. Only qualified base prototypes may be called from source.
#pragma once
#include <IOKit/IOService.h>
#include <libkern/libkern.h>
extern "C" OSObject *native_legacy_default_surface_create(OSObject *,uint32_t,uint32_t);
struct OriginalLegacySwapRequest;
struct OriginalLegacyStateRequest {{uint32_t skipRequested,requested,skipPowered,powered;uint8_t changed;uint8_t pad[11];}};
static constexpr unsigned kLegacyVsyncClients={D['vsync_clients']};
static constexpr unsigned kRequestRect0={R['rect0']},kRequestRect1={R['rect1']},kRequestMasks={R['masks']},kRequestOptions={R['options']},kRequestDims={R['dims']},kRequestSurfaces={R['surfaces']},kRequestNext={R['next']};
#define NATIVE_LEGACY_LEAVES(LEAF) {leaves}
#define NATIVE_LEGACY_DEFAULT_SURFACE 1
#define NATIVE_LEGACY_HAS_PLANAR_IOSURFACE {int(HAS_PLANAR_IOSURFACE)}
{CLEAR_QUEUE_DEFINE}{DIGITAL_MODE_BLOCK_DEFINE}{PROTECTION_DEFINE}{MACOS_CONSTANTS}static constexpr unsigned kLegacyDefaultSurface={D['default_surface']};
{''.join(renames)}class IOMobileFramebufferLegacy : public IOService {{
 OSDeclareAbstractStructors(IOMobileFramebufferLegacy)
 unsigned char originalPrivate[{abi['instance_size']}-sizeof(IOService)];
public:
 bool installDefaultSurface(uint32_t width,uint32_t height) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  OSObject *root=nullptr,*surface=nullptr;
  memcpy(&surface,self+kLegacyDefaultSurface,sizeof(surface));
  if(surface)return true;
  memcpy(&root,self+{D['surface_root']},sizeof(root));
  if(!root)return false;
  surface=native_legacy_default_surface_create(root,width,height);
  if(!surface)return false;
  // Transfer the factory reference to the family; its stop path releases this field.
  memcpy(self+kLegacyDefaultSurface,&surface,sizeof(surface));
  return true;
 }}
 void installBootDimensions(uint32_t width,uint32_t height) {{
  memcpy(reinterpret_cast<unsigned char *>(this)+{D['width']},&width,4);memcpy(reinterpret_cast<unsigned char *>(this)+{D['height']},&height,4);
 }}
 const OriginalLegacySwapRequest *pendingSwapRequest() const {{
  const OriginalLegacySwapRequest *request=nullptr;
  memcpy(&request,reinterpret_cast<const unsigned char *>(this)+{D['head']},sizeof(request));return request;
 }}
 const OriginalLegacySwapRequest *queuedAfter(const OriginalLegacySwapRequest *request) const {{
  if(!request)return nullptr;
  const OriginalLegacySwapRequest *next=nullptr;
  memcpy(&next,reinterpret_cast<const unsigned char *>(request)+kRequestNext,sizeof(next));return next;
 }}
 // Tail queue: head {D['head']}, tail pointer {D['tail']}, each request's next {R['next']} and previous-link {R['prev']}; the head moves
 // to the current-swap slot {D['current']} for the original completion body.
 bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *request) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  auto bytes=reinterpret_cast<const unsigned char *>(request);
  const void *current=nullptr,*head=nullptr,*tail=nullptr,*next=nullptr,*previous=nullptr;
  memcpy(&current,self+{D['current']},8);memcpy(&head,self+{D['head']},8);memcpy(&tail,self+{D['tail']},8);
  if(!request || current || head!=request)return false;
  memcpy(&next,bytes+{R['next']},8);memcpy(&previous,bytes+{R['prev']},8);
  if(previous!=self+{D['head']})return false;
  if(next) {{
   const void *link=self+{D['head']};
   memcpy(const_cast<unsigned char *>(reinterpret_cast<const unsigned char *>(next))+{R['prev']},&link,8);
  }} else if(tail!=bytes+{R['next']})return false;
  memcpy(self+{D['current']},&request,8);
  if(next) {{memcpy(self+{D['head']},&next,8);}}
  else {{const void *empty=nullptr,*emptyTail=self+{D['head']};memcpy(self+{D['head']},&empty,8);memcpy(self+{D['tail']},&emptyTail,8);}}
  return true;
 }}
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 void systemWillShutdown(IOOptionBits) override;
 IOService *probe(IOService *,SInt32 *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn newUserClient(task_t,void *,UInt32,IOUserClient **) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
'''
for i in range(BASE, len(slots)):
    if i in by_slot:
        header += f' virtual {PROTOTYPES[by_slot[i]]};\n'
    elif i in pure:
        header += f' virtual __attribute__((noreturn)) void opaque{i}()=0;\n'
    else:
        header += f' virtual __attribute__((deprecated("Unclassified ABI: never call from source"))) void opaque{i}();\n'
header += f'}};\nstatic_assert(sizeof(IOMobileFramebufferLegacy)=={abi["instance_size"]},"Actual original instance extent");\n'
(OUT / 'OriginalLegacyFramebufferABI.h').write_text(header)

# The board probe and the owned support code, compiled with the kernel's own C++ flags.
r = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))


def compile_cpp(src, dst, extra=(), *, record=False):
    cmd, args, i = [], r['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == r['file']:
            cmd.append(str(src))
        elif value == '-o':
            cmd += ['-o', str(dst)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Os', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier', '-Wno-c99-designator',
            '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-I', str(ROOT / '.cache/xnu-work/osfmk'), *extra]
    if record:
        (OUT / 'compile-command.json').write_text(json.dumps(cmd, indent=2) + '\n')
        result = subprocess.run(cmd, cwd=r['directory'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, timeout=300)
        (OUT / 'compile.log').write_text(result.stdout)
        require(not result.returncode, result.stdout[-6000:])
    else:
        run(cmd, cwd=r['directory'])


frontend = OUT / 'sheng-gop'
paired = MACOS and BUILD == '26C5035r' and HAS_PLANAR_IOSURFACE
if paired:
    from sheng_dpu9_frontend import INCLUDES, OUTPUTS, stage_frontend

    gop = ROOT / 'drivers/GopFramebuffer'
    display = ROOT / 'kits/sheng/display'
    stage_frontend(gop, display, frontend)
    destination = OUT / 'NativeLegacyDisplay.o'
    compile_cpp(frontend / 'NativeLegacyDisplay.cpp', destination,
                ('-I', str(OUT), '-I', str(gop)), record=True)
    check_object(destination.read_bytes(), 'NativeLegacyDisplay')
    library = OUT / 'libNativeLegacyDisplay.a'
    library.unlink(missing_ok=True)
    run(['xcrun', 'ar', 'rcs', library, destination])
else:
    print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeLegacyDisplay'], text=True), end='')


def macho(data):
    """Load commands, segments and sections of an arm64e relocatable object."""
    magic, cpu, _, _, count = struct.unpack_from('<5I', data)
    require(magic == 0xfeedfacf and cpu == 0x100000c, 'arm64 Mach-O object')
    commands, segments, offset = [], [], 32
    for _ in range(count):
        command, size = struct.unpack_from('<2I', data, offset)
        commands.append((command, offset, size))
        if command == 0x19:
            nsects = struct.unpack_from('<I', data, offset + 64)[0]
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                va, length, fileoff = struct.unpack_from('<QQI', data, at + 32)
                sections.append({'name': data[at:at + 16].rstrip(b'\0').decode(), 'va': va, 'size': length,
                                 'fileoff': fileoff, 'command_offset': at})
            segments.append({'sections': sections})
        offset += size
    return {'commands': commands, 'segments': segments}


obj = OUT / 'NativeLegacyDisplay.o'
raw = obj.read_bytes()
image = macho(raw)
st = next(p for c, p, _ in image['commands'] if c == 2)
sy, count, strings, _ = struct.unpack_from('<4I', raw, st + 8)
symbols = []
for i in range(count):
    ix, kind, section, _, va = struct.unpack_from('<IBBHQ', raw, sy + i * 16)
    symbols.append((raw[strings + ix:raw.index(b'\0', strings + ix)].decode(), va, kind))
vtable = next(va for name, va, _ in symbols if name == '__ZTV19NativeLegacyDisplay')
entries = {}
for segment in image['segments']:
    for sec in segment['sections']:
        if sec['va'] <= vtable < sec['va'] + sec['size']:
            ro, rc = struct.unpack_from('<2I', raw, sec['command_offset'] + 56)
            for i in range(rc):
                offset, bits = struct.unpack_from('<2I', raw, ro + i * 8)
                # extern, 8 bytes, ARM64_RELOC_AUTHENTICATED_POINTER
                if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                    word = struct.unpack_from('<Q', raw, sec['fileoff'] + offset)[0]
                    entries[sec['va'] + offset] = (symbols[bits & 0xffffff][0], word)
compiled = [entries.get(vtable + 16 + i * 8) for i in range(len(slots))]
require(all(compiled) and vtable + 16 + len(slots) * 8 not in entries, f'Exact owned {len(slots)}-entry vtable')
for i, (name, word) in enumerate(compiled):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
            f'Slot {i} ({name}) signed with IA, address diversity and the original diversity {slots[i][1]:#x}')
legacy_family = range(*(int(x, 16) for x in abi['family_text'])) if 'family_text' in abi else range(0xfffffe000a27c000, 0xfffffe000a29a000)
family = legacy_family
bindings = {name: int(va, 16) + slide for name, va in abi['bindings'].items()}
owned, native = [], []
for i, (name, _) in enumerate(compiled):
    if name.startswith(('__ZN19NativeLegacyDisplay', '__ZNK19NativeLegacyDisplay')):
        owned.append(i)
    elif '25IOMobileFramebufferLegacy' in name:
        require(i not in pure, f'No unresolved original abstract target at slot {i}')
        require(bindings.get(name, slots[i][0] + slide) == slots[i][0] + slide, 'One original address per name')
        bindings[name] = slots[i][0] + slide
    else:
        require(i < BASE and slots[i][0] not in family, f'Slot {i} ({name}) is inherited unchanged by the original family')
        native.append(i)
require(pure <= set(owned), 'Every original abstract slot is implemented by the owned backend')
undefined = {n for n, _, k in symbols if k == 1 and 'IOMobileFramebufferLegacy' in n}
require(undefined <= set(bindings), 'Every original-class import is bound: ' + ', '.join(sorted(undefined - set(bindings))))

sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
llvm = Path(run(['brew', '--prefix', 'llvm'], text=True).strip()) / 'bin'
late = OUT / 'NativeLegacyDisplay.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeLegacyDisplay.cpp', obj, late])

source = ROOT / 'kits/sheng/LegacyDisplayProbe.cpp'


def compile_c(src, dst, recipe='osfmk/DEVELOPMENT/startup.o.json', extra=()):
    """A C board core with the flags of one kernel C file (osfmk for the cores, bsd for the VFS readers)."""
    rc = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837' / recipe).read_text().strip().rstrip(','))
    cmd, args, i = [], rc['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == rc['file']:
            cmd.append(str(src))
        elif value in ('-o', '-MF', '-MT', '-MJ'):
            if value == '-o':
                cmd += ['-o', str(dst)]
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Os', '-Wall', '-Wextra', '-Werror', '-mgeneral-regs-only', '-I', str(ROOT / '.cache/xnu-work/osfmk'), '-I', str(ROOT / 'kits/sheng'), *extra]
    run(cmd, cwd=rc['directory'])


def compile_cpp_asm(src, dst, extra=()):
    """Compile a kernel C++ source to assembly (-S) for post-processing."""
    cmd, args, i = [], r['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == r['file']:
            cmd.append(str(src))
        elif value == '-c':
            cmd.append('-S')
        elif value == '-o':
            cmd += ['-o', str(dst)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Os', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier', '-Wno-c99-designator',
            '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-I', str(ROOT / '.cache/xnu-work/osfmk'), *extra]
    run(cmd, cwd=r['directory'])


compile_cpp(source, OUT / 'LegacyDisplayProbe.o')
support = OUT / 'LegacyDisplaySupport27.cpp'
support.write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Generated by build-gop-legacy-display-27.py. The iPadOS 27 IOSurface has no allocation-size getter: bound the copy by the
// surface's memory descriptor instead. Board probes not yet built for iPadOS 27 start nothing.
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);
extern "C" OSObject *native_legacy_surface_create(OSObject *,void *,OSDictionary *);
extern "C" IOReturn native_legacy_surface_allocate(OSObject *);
extern "C" uint64_t native_legacy_surface_width(OSObject *),native_legacy_surface_height(OSObject *);
extern "C" uint64_t native_legacy_surface_stride(OSObject *);
extern "C" uint32_t native_legacy_surface_format(OSObject *),native_legacy_surface_planes(OSObject *);
extern "C" OSObject *native_legacy_default_surface_create(OSObject *root,uint32_t width,uint32_t height) {
    if(!root || !width || !height || width>16384 || height>16384)return nullptr;
    const uint64_t stride=(uint64_t(width)*4+127)&~uint64_t(127);
    const uint64_t bytes=(stride*height+16383)&~uint64_t(16383);
    OSDictionary *properties=OSDictionary::withCapacity(6);
    if(!properties)return nullptr;
    const char *keys[]={"IOSurfaceWidth","IOSurfaceHeight","IOSurfaceBytesPerRow",
                        "IOSurfaceBytesPerElement","IOSurfacePixelFormat","IOSurfaceAllocSize"};
    const uint64_t values[]={width,height,stride,4,0x42475241,bytes};
    bool valid=true;
    for(unsigned i=0;i<6 && valid;++i) {
        OSNumber *number=OSNumber::withNumber(values[i],64);
        valid=number && properties->setObject(keys[i],number);
        if(number)number->release();
    }
    OSObject *surface=valid?native_legacy_surface_create(root,nullptr,properties):nullptr;
    properties->release();
    if(!surface){printf("sheng-fb: default surface factory failed\\n");return nullptr;}
    IOReturn status=native_legacy_surface_allocate(surface);
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
    valid=status==kIOReturnSuccess && memory && memory->getLength()>=bytes &&
          native_legacy_surface_width(surface)==width && native_legacy_surface_height(surface)==height &&
          native_legacy_surface_stride(surface)==stride && native_legacy_surface_format(surface)==0x42475241 &&
          native_legacy_surface_planes(surface)==0;
    printf("sheng-fb: default surface %p status 0x%x valid %u %ux%u stride %llu bytes %llu\\n",
           surface,status,valid,width,height,stride,bytes);
    if(!valid){surface->release();return nullptr;}
    return surface;
}
extern "C" uint64_t native_legacy_surface_allocation(OSObject *surface) {
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);return memory?memory->getLength():0;
}
// The board diagnostic page is not drawn on iPadOS 27: the keystore service's extension rows go nowhere.
extern "C" {char boot_progress_ext[8][48];}
// No boot progress animation runs on iPadOS 27: the scanout is always free and no pulse anchors to the framebuffer.
extern "C" int boot_progress_prepare_scanout(void) {return 1;}
extern "C" void boot_progress_cancel_scanout(void) {}
extern "C" void boot_progress_stage(const char *) {}
extern "C" int boot_progress_pulse_anchor(uintptr_t,uint64_t,unsigned,unsigned,unsigned) {return 0;}
// Backlight is owned by AppleARMBacklight on sheng; strong stubs (not weak, which emits chained-fixup imports rejected by XnuPrelink)
// satisfy GopFramebuffer weak_import hooks on static arm64e kernel links.
extern "C" IOReturn qcom_dsi_backlight_set_level(int32_t) {return kIOReturnUnsupported;}
extern "C" IOReturn sheng_backlight_set_level(int32_t) {return kIOReturnUnsupported;}
extern "C" IOReturn qcom_dsi_backlight_set_nits(int32_t) {return kIOReturnUnsupported;}
''' + ('''// Fixture omits planar IOSurface getters; strong zero/null fallbacks keep static arm64e links free of chained-fixup imports.
extern "C" uint64_t native_legacy_surface_plane_offset(OSObject *,uint32_t) {return 0;}
extern "C" uint64_t native_legacy_surface_plane_stride(OSObject *,uint32_t) {return 0;}
extern "C" uint64_t native_legacy_surface_plane_width(OSObject *,uint32_t) {return 0;}
extern "C" uint64_t native_legacy_surface_plane_height(OSObject *,uint32_t) {return 0;}
extern "C" uint64_t native_legacy_surface_plane_element(OSObject *,uint32_t) {return 0;}
extern "C" uint64_t native_legacy_surface_plane_size(OSObject *,uint32_t) {return 0;}
extern "C" OSObject *native_legacy_surface_copy_value(OSObject *,const char *,uint32_t *) {return nullptr;}
''' if not HAS_PLANAR_IOSURFACE else ''))
compile_cpp(support, OUT / 'LegacyDisplaySupport27.o')
# The keystore state service (AppleKeyStoreState) and its probe, unchanged from iPadOS 17.
keystore_source = ROOT / 'kits/sheng/KeyStoreProbe.cpp'
compile_cpp(keystore_source, OUT / 'KeyStoreProbe.o', ('-I', str(ROOT / 'drivers/AppleKeyStoreState')))
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeKeyStoreEvents'], text=True), end='')
keyevents = ROOT / 'build/apple-key-store-state'
keyevents_late = keyevents / 'NativeKeyStoreEvents.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeKeyStoreEvents.cpp',
     keyevents / 'NativeKeyStoreEvents.o', keyevents_late])
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeGOPPresenter'], text=True), end='')
gop = ROOT / 'build/native-gop-presenter'
gop_late = gop / 'NativeGOPPresenter.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeGOPPresenter.cpp',
     gop / 'NativeGOPPresenter.o', gop_late])
# Keyboard, buttons and touch, the iPadOS 17 drivers: their source-API objects (public IOHIDFamily headers, so every IOHIDDevice
# virtual keeps its real name and pointer-authentication discriminator), linked against the original IOHIDDevice of this fileset.
DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or (ROOT / 'kits/sheng').resolve().parent)
# The UniXNU checkout's copy: it reads the OS profile next to it.
# The HID source is the tree's refer link (a clean pinned clone of the feed), not a hand-placed copy.
print(run(['python3', ROOT / 'scripts/build-sheng-source-drivers.py', '--tree', ROOT, '--device', DEVICE], text=True), end='')
SRC = ROOT / 'build/sheng-source-drivers'
hid_abi = json.loads(Path(__file__).resolve().with_name(f'hid-device-{BUILD}.json').read_text())
hid_slots = [(int(t, 16), int(d, 16)) for t, d in hid_abi['slots']]
hid_pure = {i for i, (t, _) in enumerate(hid_slots) if t == PURE_TARGET}


def object_symbols(data):
    commands = macho(data)['commands']
    st = next(p for c, p, _ in commands if c == 2)
    sy, count, strings, _ = struct.unpack_from('<4I', data, st + 8)
    found = []
    for i in range(count):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', data, sy + i * 16)
        found.append((data[strings + ix:data.index(b'\0', strings + ix)].decode(), va, kind))
    return found


def object_vtable(data, found, name, count):
    """[(symbol, signed word)] of the first count entries of vtable name (authenticated pointer relocations)."""
    va = next(v for n, v, _ in found if n == name)
    entries = {}
    for segment in macho(data)['segments']:
        for sec in segment['sections']:
            if sec['va'] <= va < sec['va'] + sec['size']:
                ro, rc = struct.unpack_from('<2I', data, sec['command_offset'] + 56)
                for i in range(rc):
                    offset, bits = struct.unpack_from('<2I', data, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        entries[sec['va'] + offset] = (found[bits & 0xffffff][0],
                                                       struct.unpack_from('<Q', data, sec['fileoff'] + offset)[0])
    return [entries.get(va + 16 + i * 8) for i in range(count)]


# The keyboard cover's HID device (KeyboardCover.cpp) with the command NativeHidInput was compiled with: the same public IOHIDFamily
# headers, so its IOHIDDevice virtuals sign with the original discriminators and bind to the same original entries.
KEYBOARD_DIR = OUT / 'keyboard'
KEYBOARD_DIR.mkdir(exist_ok=True)
hid_command = json.loads((SRC / 'NativeHidInput.command.json').read_text())
hid_source = next(a for a in hid_command if a.endswith('NativeHidInput.cpp'))
keyboard_command, i = [], 0
while i < len(hid_command):
    value = hid_command[i]
    if value == hid_source:
        keyboard_command.append(str(ROOT / 'kits/sheng/KeyboardCover.cpp'))
    elif value in ('-o', '-MF'):
        keyboard_command += [value, str(KEYBOARD_DIR / ('KeyboardCover.o' if value == '-o' else 'KeyboardCover.d'))]
        i += 1
    elif value != '-DNATIVE_HID_SOURCE_API=1':
        keyboard_command.append(value)
    i += 1
run(keyboard_command, cwd=r['directory'])
hid_bindings = {n: int(v, 16) + slide for n, v in hid_abi['bindings'].items()}
by_diversity = {}
for i, (_, d) in enumerate(hid_slots):
    by_diversity.setdefault(d, []).append(i)
hid_vtables = []
slot_of = {}
for hid_object in (SRC / 'NativeHidInput.o', KEYBOARD_DIR / 'KeyboardCover.o'):
    hid_raw = hid_object.read_bytes()
    hid_found = object_symbols(hid_raw)
    vtables = [n for n, _, k in hid_found if n.startswith('__ZTV') and k != 1 and '9MetaClassE' not in n]
    # An original method in an owned vtable is bound to the original entry of that slot (a base-class override signs with the
    # discriminator of the introducing IOService declaration, so its own name does not identify the slot); any other import by
    # the slot whose discriminator its name has.
    for vt_name in vtables:
        for i, entry in enumerate(object_vtable(hid_raw, hid_found, vt_name, len(hid_slots))):
            if entry and '11IOHIDDevice' in entry[0]:
                require(slot_of.setdefault(entry[0], i) == i, f'{entry[0]}: one slot in every owned vtable')
    for name in sorted({n for n, _, k in hid_found if k == 1 and ('11IOHIDDevice' in n)} - set(hid_bindings)):
        if name in slot_of:
            slot = slot_of[name]
        else:
            matches = by_diversity.get(discriminator(name[1:]), [])
            require(len(matches) == 1, f'{name}: one original IOHIDDevice slot with its discriminator')
            slot = matches[0]
        require(slot not in hid_pure, f'{name}: not an abstract original slot')
        hid_bindings[name] = hid_slots[slot][0] + slide
    for vt_name in vtables:
        entries = object_vtable(hid_raw, hid_found, vt_name, len(hid_slots))
        require(all(entries), f'{vt_name}: at least the {len(hid_slots)} IOHIDDevice entries')
        for i, (name, word) in enumerate(entries):
            require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == hid_slots[i][1],
                    f'{vt_name} slot {i} ({name}) signed with the original diversity {hid_slots[i][1]:#x}')
            if '11IOHIDDevice' in name:
                require(hid_bindings.get(name) == hid_slots[i][0] + slide, f'{vt_name} slot {i} ({name}) is the original entry')
    hid_vtables += vtables
HID_DATA = {'__ZN11IOHIDDevice10gMetaClassE', '__ZTV11IOHIDDevice'}
hid_text, hid_addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(hid_bindings.items()):
    if name in HID_DATA:
        hid_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        hid_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        hid_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(OUT / 'hid-bindings.S').write_text(hid_text)
(OUT / 'hid-addresses.S').write_text(hid_addresses)
for stem in ('hid-bindings', 'hid-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / (stem + '.S'), '-o', OUT / (stem + '.o')])
hid_late = OUT / 'NativeHidInput.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeHidInput.cpp',
     SRC / 'NativeHidInput.o', hid_late])
# The keyboard probe registers the class once IOHIDFamily is loaded, as HidInputProbe does for NativeHidInput.
keyboard_late = KEYBOARD_DIR / 'KeyboardCover.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_KeyboardCover.cpp',
     KEYBOARD_DIR / 'KeyboardCover.o', keyboard_late])
hid_probe = ROOT / 'kits/sheng/HidInputProbe.cpp'
compile_cpp(hid_probe, OUT / 'HidInputProbe.o')
input_objects = [hid_late, keyboard_late, OUT / 'hid-bindings.o', OUT / 'hid-addresses.o', OUT / 'HidInputProbe.o'] + \
    [SRC / (stem + '.o') for stem in ('TouchProbe', 'ButtonProbe', 'GeniSpi', 'NvtProtocol', 'NvtTouchCore', 'NvtFirmware')]
print(f'HID: {len(hid_bindings)} original IOHIDDevice bindings, vtables {hid_vtables} match the original diversities')
# macOS native ALS IOHIDEventService (ShengAlsHidService.cpp): compiled with the same pinned public IOHIDFamily
# headers as NativeHidInput/KeyboardCover and PAC-verified against scripts/hid-event-service-<BUILD>.json.
ALS_HID_ABI_PATH = Path(__file__).resolve().with_name(f'hid-event-service-{BUILD}.json')
HAS_ALS_HID = MACOS and ALS_HID_ABI_PATH.is_file()
if HAS_ALS_HID:
    ALS_HID_DIR = OUT / 'als-hid'
    ALS_HID_DIR.mkdir(exist_ok=True)
    # Public IOHIDFamily source drops omit IOKit/hid/IOHIDEventTypes.h; supply the Apple ABI typedefs
    # and ALS event enum needed by IOHIDEvent.h / IOHIDEventService.h (PAC-checked below).
    als_hid_inc = ALS_HID_DIR / 'include/IOKit/hid'
    als_hid_inc.mkdir(parents=True, exist_ok=True)
    (als_hid_inc / 'IOHIDEventTypes.h').write_text(
        '#ifndef _IOKIT_HID_IOHIDEVENTTYPES_H\n'
        '#define _IOKIT_HID_IOHIDEVENTTYPES_H\n'
        '#include <stdint.h>\n'
        'typedef uint32_t IOHIDEventType;\n'
        'typedef uint32_t IOHIDEventField;\n'
        'typedef uint32_t IOHIDEventOptionBits;\n'
        'typedef uint8_t IOHIDEventPhaseBits;\n'
        'typedef uint32_t IOHIDEventTimestampType;\n'
        'typedef uint32_t IOHIDBiometricEventType;\n'
        'typedef uint32_t IOHIDDigitizerTransducerType;\n'
        'typedef uint32_t IOHIDUnicodeEncodingType;\n'
        'typedef uint32_t IOHIDGenericGestureType;\n'
        'typedef uint32_t IOHIDMotionType;\n'
        'typedef uint32_t IOHIDMotionPath;\n'
        'typedef uint32_t IOHIDPowerType;\n'
        'typedef uint32_t IOHIDPowerSubType;\n'
        'typedef uint32_t IOHIDProximityDetectionMask;\n'
        'typedef double IOHIDDouble;\n'
        'typedef double IOHIDFloat;\n'
        'enum {\n'
        '    kIOHIDEventTypeNULL = 0,\n'
        '    kIOHIDEventTypeAmbientLightSensor = 12,\n'
        '};\n'
        'enum {\n'
        '    kIOHIDEventOptionNone = 0,\n'
        '    kIOHIDEventOptionContinuousTime = (1u << 23),\n'
        '};\n'
        '#endif\n'
    )
    als_hid_abi = json.loads(ALS_HID_ABI_PATH.read_text())
    require(als_hid_abi['kernelcache_sha256'] == abi['kernelcache_sha256'], 'ALS HIDEventService fixture of the same collection')
    als_hid_slots = [(int(t, 16), int(d, 16)) for t, d in als_hid_abi['slots']]
    als_hid_pure = {i for i, (t, _) in enumerate(als_hid_slots) if t == PURE_TARGET}
    als_hid_command, i = [], 0
    while i < len(hid_command):
        value = hid_command[i]
        if value == hid_source:
            als_hid_command.append(str(ROOT / 'kits/sheng/ShengAlsHidService.cpp'))
        elif value in ('-o', '-MF'):
            als_hid_command += [value, str(ALS_HID_DIR / ('ShengAlsHidService.o' if value == '-o' else 'ShengAlsHidService.d'))]
            i += 1
        elif value != '-DNATIVE_HID_SOURCE_API=1':
            als_hid_command.append(value)
        i += 1
    als_hid_command += ['-Oz', '-I', str(ROOT / 'kits/sheng'), '-I', str(ALS_HID_DIR / 'include')]
    run(als_hid_command, cwd=r['directory'])
    als_hid_raw = (ALS_HID_DIR / 'ShengAlsHidService.o').read_bytes()
    als_hid_found = object_symbols(als_hid_raw)
    als_hid_vtables = [n for n, _, k in als_hid_found if n.startswith('__ZTV') and k != 1 and '9MetaClassE' not in n]
    als_hid_bindings = {n: int(v, 16) + slide for n, v in als_hid_abi['bindings'].items()}
    als_by_div = {}
    for idx, (_, d) in enumerate(als_hid_slots):
        als_by_div.setdefault(d, []).append(idx)
    als_slot_of = {}
    for vt_name in als_hid_vtables:
        for idx, entry in enumerate(object_vtable(als_hid_raw, als_hid_found, vt_name, len(als_hid_slots))):
            if entry and '17IOHIDEventService' in entry[0]:
                require(als_slot_of.setdefault(entry[0], idx) == idx, f'{entry[0]}: one slot in ShengAlsHidService vtable')
    for name in sorted({n for n, _, k in als_hid_found if k == 1 and ('17IOHIDEventService' in n)} - set(als_hid_bindings)):
        if name in als_slot_of:
            slot = als_slot_of[name]
        else:
            matches = als_by_div.get(discriminator(name[1:]), [])
            require(len(matches) == 1, f'{name}: one original IOHIDEventService slot with its discriminator')
            slot = matches[0]
        require(slot not in als_hid_pure, f'{name}: not an abstract original slot')
        als_hid_bindings[name] = als_hid_slots[slot][0] + slide
    for vt_name in als_hid_vtables:
        entries = object_vtable(als_hid_raw, als_hid_found, vt_name, len(als_hid_slots))
        require(all(entries), f'{vt_name}: at least the {len(als_hid_slots)} IOHIDEventService entries')
        for idx, (name, word) in enumerate(entries):
            require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == als_hid_slots[idx][1],
                    f'{vt_name} slot {idx} ({name}) signed with the original diversity {als_hid_slots[idx][1]:#x}')
            if '17IOHIDEventService' in name:
                require(als_hid_bindings.get(name) == als_hid_slots[idx][0] + slide, f'{vt_name} slot {idx} ({name}) is the original entry')
    ALS_HID_DATA = {'__ZN17IOHIDEventService10gMetaClassE', '__ZTV17IOHIDEventService'}
    als_text, als_addrs = '.text\n.p2align 2\n', ''
    for name, va in sorted(als_hid_bindings.items()):
        if name in hid_bindings:
            continue
        if name in ALS_HID_DATA:
            als_addrs += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            als_addrs += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            als_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    (ALS_HID_DIR / 'als-hid-bindings.S').write_text(als_text)
    (ALS_HID_DIR / 'als-hid-addresses.S').write_text(als_addrs)
    for stem in ('als-hid-bindings', 'als-hid-addresses'):
        run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', ALS_HID_DIR / (stem + '.S'), '-o', ALS_HID_DIR / (stem + '.o')])
    als_hid_late = ALS_HID_DIR / 'ShengAlsHidService.late.o'
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_ShengAlsHidService.cpp',
         ALS_HID_DIR / 'ShengAlsHidService.o', als_hid_late])
    input_objects += [als_hid_late, ALS_HID_DIR / 'als-hid-bindings.o', ALS_HID_DIR / 'als-hid-addresses.o']
    print(f'HID ALS: {len(als_hid_bindings)} original IOHIDEventService bindings, vtables {als_hid_vtables} match the original diversities')
ACM_ABI_PATH = Path(__file__).resolve().with_name(f'fingerprint-acm-{BUILD}.json')
HAS_ACM_SYMBOLS = MACOS
if HAS_ACM_SYMBOLS:
    acm_abi = None
    if ACM_ABI_PATH.is_file():
        candidate = json.loads(ACM_ABI_PATH.read_text())
        if candidate.get('kernelcache_sha256') == abi['kernelcache_sha256']:
            acm_abi = candidate
    if acm_abi is None:
        kernelcache = os.environ.get('UNIXNU_KERNELCACHE_DECOMPRESSED') or os.environ.get('UNIXNU_KERNELCACHE')
        require(bool(kernelcache) and Path(kernelcache).is_file(),
                'fingerprint ACM fixture missing or mismatched and no kernelcache is available')
        acm_gen = ROOT / 'scripts/gen-fingerprint-acm-abi.py'
        require(acm_gen.is_file(), f'fingerprint ACM generator missing: {acm_gen}')
        generated = OUT / 'generated'
        generated.mkdir(parents=True, exist_ok=True)
        ACM_ABI_PATH = generated / ACM_ABI_PATH.name
        run([sys.executable, str(acm_gen), '--kernelcache', str(kernelcache), '--output', str(ACM_ABI_PATH)])
        acm_abi = json.loads(ACM_ABI_PATH.read_text())
        require(acm_abi.get('kernelcache_sha256') == abi['kernelcache_sha256'],
                'generated fingerprint ACM fixture of the same collection')
    require(int(acm_abi['collection_slide'], 16) == slide, 'fingerprint ACM fixture same collection slide')
    require(acm_abi.get('kext') == 'com.apple.driver.AppleCredentialManager', 'fingerprint ACM fixture kext')
    ACM_WRAPPERS = (
        ('sheng_acm_context_create_with_external_form', '_ACMKernContextCreateWithExternalForm'),
        ('sheng_acm_context_delete', '_ACMKernContextDelete'),
        ('sheng_acm_credential_create', '_ACMKernCredentialCreate'),
        ('sheng_acm_credential_delete', '_ACMKernCredentialDelete'),
        ('sheng_acm_credential_set_property', '_LibCall_ACMCredentialSetProperty'),
        ('sheng_acm_add_credential_with_scope', '_LibCall_ACMContexAddCredentialWithScope'),
        ('sheng_acm_process_raw_command', '_ProcessRawCommand'),
        ('sheng_acm_env_set_variable', '_Env_SetVariable'),
    )
    acm_fixture = acm_abi.get('bindings', {})
    ACM_DIR = OUT / 'fingerprint-acm'
    ACM_DIR.mkdir(exist_ok=True)
    acm_text, acm_addrs = '.text\n.p2align 2\n', ''
    for wrapper, symbol in ACM_WRAPPERS:
        require(symbol in acm_fixture, f'fingerprint ACM symbol missing from fixture: {symbol}')
        va = int(acm_fixture[symbol], 16) + slide
        macho_name = '_' + wrapper
        target = f'{macho_name}.original'
        acm_addrs += f'.globl {target}\n.set {target}, {va:#x}\n'
        acm_text += f'.globl {macho_name}\n{macho_name}:\n bti c\n b {target}\n'
    (ACM_DIR / 'acm-bindings.S').write_text(acm_text)
    (ACM_DIR / 'acm-addresses.S').write_text(acm_addrs)
    for stem in ('acm-bindings', 'acm-addresses'):
        run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', ACM_DIR / (stem + '.S'), '-o', ACM_DIR / (stem + '.o')])
    input_objects += [ACM_DIR / 'acm-bindings.o', ACM_DIR / 'acm-addresses.o']
    print(f'Fingerprint ACM: {len(ACM_WRAPPERS)} kernel symbols bound')
# The iPadOS 17 board drivers, unchanged: CPU frequency, WiFi, audio DSP (and the battery manager on it), speaker and microphone,
# brightness, battery and panel timing. Their classes derive from xnu's own (IOService, IOUserClient, IOPMPowerSource), so the native
# kernel flags give them the kernel's ABI. Classes registered late leave __mod_init_func; their probes run the initializers.
board_dir = OUT / 'board'
board_dir.mkdir(exist_ok=True)
KITS = ROOT / 'kits/sheng'
# As on iPadOS 17, ATH12K_WIFI_DIR names a checkout whose deps/linux holds the driver sources.
WIFI = Path(os.environ.get('ATH12K_WIFI_DIR') or DEVICE / 'drivers/Ath12kWifi')
require((WIFI / 'include/nw_abi.h').exists(), 'Ath12kWifi module directory')
BLUETOOTH = Path(os.environ.get('QCA_BLUETOOTH_DIR') or
                 (ROOT / 'drivers/QcaBluetooth' if (ROOT / 'drivers/QcaBluetooth').is_dir() else DEVICE / 'drivers/QcaBluetooth'))
require((BLUETOOTH / 'include/qbt.h').exists(), 'QcaBluetooth module directory')
# Pure-kernel IOAudio2 driver for iPadOS 27 (no userspace HAL plugin required).
IOA2 = Path(os.environ.get('NATIVE_IOA2_AUDIO_DIR') or
            (ROOT / 'drivers/NativeIOA2Audio' if (ROOT / 'drivers/NativeIOA2Audio').is_dir() else DEVICE / 'drivers/NativeIOA2Audio'))
USE_NATIVE_IOA2_AUDIO = (not MACOS) and (IOA2 / 'include/NativeIOA2Audio.h').is_file()
# Upstream QcomDevAuth (#145) stays gated off while local ShengDevauth owns QTEE/RPMB/cover.
USE_UPSTREAM_QCOM_DEVAUTH = False
board_objects = []
audio_extra = ('-DSHENG_NATIVE_IOA2_AUDIO=1', '-I', str(IOA2 / 'include')) if USE_NATIVE_IOA2_AUDIO else ()
dpu9_extra = ('-I', str(ROOT / 'drivers/GopFramebuffer'), '-I', str(ROOT / 'kits/Sm8550Platform'))
if paired:
    # Compile both translation units against the same optional capabilities.
    dpu9_extra = ('-I', str(frontend), '-DSHENG_DPU_PHYSICAL_DISPLAY=1', *dpu9_extra)
for stem, extra in [('CpuFreqProbe', ()), ('ThermalProbe', ()), ('BoardClock', ()), ('GpuMemoryPool', ()), ('WifiProbe', ('-I', str(WIFI / 'include'))),
                    ('WifiAwdl', ('-I', str(WIFI / 'include'))),
                    ('BluetoothProbe', ('-I', str(BLUETOOTH / 'include'), '-I', str(ROOT / 'kits/Sm8550Platform'))),
                    ('AdspProbe', ()), ('ShengFastRpc', ('-Oz',)), ('AudioProbe', audio_extra),
                    ('BacklightProbe', ()), ('DisplayTimingProbe', ()), ('ShengDisplayStandby', ()), ('ShengPanelPower', ()),
                    ('ShengDpu9Backend', dpu9_extra), ('ShengDp', ('-Oz',)),
                    ('BatteryProbe', ()), ('KeyboardProbe', ()),
                    *((('QcomDevAuth', ()),) if USE_UPSTREAM_QCOM_DEVAUTH else ()),
                    ('ShengPowerPolicy', ()), ('ShengSleep', ()), ('ShengLed', ()), ('FingerprintProbe', ('-Oz',)),
                    # The keyboard cover's token from the devauth application in QTEE (keyboard=1, keyboard-auth): macOS builds only
                    # (on iPadOS 27 the cover still locks after 7 requests), with its three C layers below.
                    *([('ShengDevauthProbe', ())] if (MACOS and not USE_UPSTREAM_QCOM_DEVAUTH) else []),
                    # GPU power, GMU and the Metal accelerator publication (gpu-power, gpu-metal), as on iPadOS 17.
                    ('GpuPowerProbe', tuple(x for d in ('drivers/Adreno740', 'kits/ArmSmmu4K', 'kits/AdrenoFirmware', 'kits/AdrenoPM4',
                                                        'kits/Sm8550Platform') for x in ('-I', str(ROOT / d))))]:
    if stem == 'FingerprintProbe' and HAS_ACM_SYMBOLS:
        extra = (*extra, '-DSHENG_ACM_SYMBOL_BINDINGS=1')
    compile_cpp(KITS / (stem + '.cpp'), board_dir / (stem + '.o'), extra)
    board_objects.append(board_dir / (stem + '.o'))
for stem, extra in [('WifiNet', ('-I', str(WIFI / 'include'))), ('AppleARMBacklight', ()), ('ShengBattery', ('-Oz',)), ('ShengAudioService', ()), ('ThermalLevel', ())]:
    compile_cpp(KITS / (stem + '.cpp'), board_dir / (stem + '.o'), extra)
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', f'--globalize-symbol=__GLOBAL__sub_I_{stem}.cpp',
         board_dir / (stem + '.o'), board_dir / (stem + '.late.o')])
    board_objects.append(board_dir / (stem + '.late.o'))
if USE_NATIVE_IOA2_AUDIO:
    IOA2_OUT = board_dir / 'native-ioa2-audio'
    IOA2_OUT.mkdir(parents=True, exist_ok=True)
    compile_c(IOA2 / 'src/NativeIOA2Core.c', IOA2_OUT / 'NativeIOA2Core.o', extra=('-Oz', '-I', str(IOA2 / 'include')))
    compile_cpp_asm(IOA2 / 'src/NativeIOA2Audio.cpp', IOA2_OUT / 'NativeIOA2Audio.raw.s', ('-Oz', '-I', str(IOA2 / 'include')))
    patch_cmd = ['python3', IOA2 / 'scripts/patch_ioa2_asm.py',
                 '--in', IOA2_OUT / 'NativeIOA2Audio.raw.s', '--out', IOA2_OUT / 'NativeIOA2Audio.s']
    kc_env = os.environ.get('UNIXNU_KERNELCACHE_DECOMPRESSED')
    if kc_env and Path(kc_env).is_file():
        patch_cmd += ['--kernelcache', Path(kc_env)]
    run(patch_cmd)
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', IOA2_OUT / 'NativeIOA2Audio.s', '-o', IOA2_OUT / 'NativeIOA2Audio.late.o'])
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', IOA2 / 'abi/ios27-24A446/IOAudio2Bindings.S', '-o', IOA2_OUT / 'IOAudio2Bindings.o'])
    board_objects += [IOA2_OUT / 'NativeIOA2Core.o', IOA2_OUT / 'NativeIOA2Audio.late.o', IOA2_OUT / 'IOAudio2Bindings.o']
    print('Audio: pure-kernel NativeIOA2Audio bound for iPadOS 27 (24A446)')
for stem in ('QcomMdt', 'FatVolume', 'QcomQrtr', 'ShengQrtr', 'ShengAls', 'ShengTftp', 'QcomSmem', 'QcomSmp2p', 'QcomGlink', 'QcomQmp', 'QcomRpmh', 'ShengBattmgr', 'ShengChargeAuth',
             'ShengGpr', 'ShengAudioReach', 'ShengCs35l43', 'ShengCs35Halo', 'MhiBoot', 'GeniI2c', 'Wn8030', 'ShengScm') + (('QcomTeeMsg', 'ShengRpmb', 'ShengDevauth') if MACOS else ('LegacyDisplaySupport27',)):
    # Cold graph/DSP-init builders shrink dramatically under -Oz (~19.6 KiB saved in __PRELINK_TEXT).
    c_extra = ('-Oz',) if stem in ('ShengAudioReach', 'ShengCs35Halo', 'ShengAls', 'ShengTftp', 'ShengBattmgr') else ()
    compile_c(KITS / (stem + '.c'), board_dir / (stem + '.o'), extra=c_extra)
    board_objects.append(board_dir / (stem + '.o'))
# Local stock tuning is consumed by this existing board builder, never by a
# second packager. An absent manifest emits an explicit empty descriptor.
stock_generator = DEVICE / 'scripts/prepare-sheng-stock-audio.py'
stock_args = ['python3', stock_generator, '--out', board_dir / 'stock-audio']
stock_manifest = os.environ.get('SHENG_STOCK_AUDIO_MANIFEST')
if stock_manifest:
    stock_args += ['--manifest', Path(stock_manifest).resolve()]
run(stock_args)
stock_report = json.loads((board_dir / 'stock-audio/stock-audio.json').read_text())
compile_c(board_dir / 'stock-audio/ShengStockAudioData.c', board_dir / 'stock-audio/ShengStockAudioData.o')
board_objects.append(board_dir / 'stock-audio/ShengStockAudioData.o')
# The keyboard controller's RAM image, the pinned file of proprietary-files.txt (scripts/extract-files.py --section Keyboard), as data.
keyboard_firmware = next((path for path in (DEVICE / '.cache/firmware/nanosic/MCU_Upgrade.bin', ROOT / '.cache/firmware/nanosic/MCU_Upgrade.bin')
                          if path.is_file()), None)
keyboard_placement = '__attribute__((section("__DATA,__firmware"))) ' if MACOS else ''
if keyboard_firmware is not None:
    keyboard_pin = next(line.split('|', 1)[1].strip() for line in (DEVICE / 'proprietary-files.txt').read_text().splitlines()
                        if line.lstrip('-').startswith('nanosic/MCU_Upgrade.bin|'))
    keyboard_bytes = keyboard_firmware.read_bytes()
    require(hashlib.sha256(keyboard_bytes).hexdigest() == keyboard_pin, f'{keyboard_firmware}: not the pinned image')
    # macOS: in __DATA, as the touch image (build-sheng-source-drivers.py).
    (board_dir / 'Wn8030Firmware.c').write_text('/* Generated vendor firmware; build output only. */\n#include <stdint.h>\n'
                                                f'const uint32_t native_keyboard_firmware_size = {len(keyboard_bytes)};\n'
                                                f'{keyboard_placement}const uint8_t native_keyboard_firmware[{len(keyboard_bytes)}] = {{' +
                                                ','.join(str(b) for b in keyboard_bytes) + '};\n')
elif os.environ.get('UNIXNU_ALLOW_MISSING_FIRMWARE') == '1':
    print('Skipped optional keyboard MCU firmware (missing nanosic/MCU_Upgrade.bin; UNIXNU_ALLOW_MISSING_FIRMWARE=1)')
    (board_dir / 'Wn8030Firmware.c').write_text('/* Empty stub when UNIXNU_ALLOW_MISSING_FIRMWARE=1. */\n#include <stdint.h>\n'
                                                'const uint32_t native_keyboard_firmware_size = 0;\n'
                                                f'{keyboard_placement}const uint8_t native_keyboard_firmware[1] = {{0}};\n')
else:
    require(keyboard_firmware, 'nanosic/MCU_Upgrade.bin: run scripts/extract-files.py --section Keyboard in the device repository')
compile_c(board_dir / 'Wn8030Firmware.c', board_dir / 'Wn8030Firmware.o')
board_objects.append(board_dir / 'Wn8030Firmware.o')
# The audio DSP's firmware file reader goes through the VFS: BSD flags.
compile_c(KITS / 'AdspFirmware.c', board_dir / 'AdspFirmware.o', 'bsd/DEVELOPMENT/kern_exec.o.json')
board_objects.append(board_dir / 'AdspFirmware.o')
board_objects += [Path(line.split(' ', 1)[1]) for line in run(['python3', ROOT / 'scripts/build-ath12k-wifi.py', WIFI, board_dir / 'ath12k-wifi'],
                                                                    text=True).splitlines() if line.startswith('OBJ ')]
board_objects += [Path(line.split(' ', 1)[1]) for line in run(['python3', ROOT / 'scripts/build-qca-bluetooth.py', BLUETOOTH,
    board_dir / 'qca-bluetooth', '--tree', ROOT], text=True).splitlines() if line.startswith('OBJ ')]
input_objects += board_objects
# USB device mode: the native SM8550 subclass of the original AppleUSBXDCI of this fileset.
usb_abi = json.loads(Path(__file__).resolve().with_name(f'usb-xdci-{BUILD}.json').read_text())
usb_slots = [(int(t, 16), int(d, 16)) for t, d in usb_abi['slots']]
usb_methods = {int(k): v for k, v in usb_abi['methods'].items()}
usb_pure = {i for i, (t, _) in enumerate(usb_slots) if t == PURE_TARGET}
USB = DEVICE / 'drivers/QcomDwc3'
require((USB / 'QcomDwc3.cpp').exists(), 'QcomDwc3 module directory')
USB_OUT = board_dir / 'qcom-dwc3'
USB_OUT.mkdir(parents=True, exist_ok=True)
usb_names = ({int(k): v for k, v in usb_abi['macros'].items()} if 'macros' in usb_abi else
             {179: 'XDCI_KEEP_CONFIGURATIONS', 227: 'XDCI_DESIRED_POWER', 267: 'XDCI_TRANSPORT_ACTIVE', 268: 'XDCI_POWER_ON',
              269: 'XDCI_POWER_OFF', 270: 'XDCI_PARAMETERS', 275: 'XDCI_CONTROLLER_RESET', 277: 'XDCI_PERIODIC_USAGE',
              278: 'XDCI_PERIODIC_SET'})
usb_header = '''// Generated from the reviewed AppleUSBXDCI fixture; opaque private storage only.
#pragma once
#include <IOKit/IOService.h>
'''
for slot, macro in usb_names.items():
    usb_header += f'#define {macro} {usb_methods[slot]["name"]}\n'
usb_header += f'''class AppleUSBXDCI : public IOService {{
 OSDeclareAbstractStructors(AppleUSBXDCI)
 unsigned char originalPrivate[{usb_abi['instance_size']}-sizeof(IOService)];
public:
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 bool terminate(IOOptionBits options=0) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn callPlatformFunction(const OSSymbol *,bool,void *,void *,void *,void *) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
 unsigned long maxCapabilityForDomainState(IOPMPowerFlags) override;
 unsigned long initialPowerStateForDomainState(IOPMPowerFlags) override;
 IOReturn powerStateWillChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
 IOReturn powerStateDidChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
'''
for i in range(usb_abi.get('base_slots', 168), len(usb_slots)):
    m = usb_methods[i]
    suffix = '=0' if i in usb_pure else ''
    usb_header += f' virtual {m["returns"]} {m["name"]}({m["parameters"]}){suffix};\n'
usb_header += f'}};\nstatic_assert(sizeof(AppleUSBXDCI)=={usb_abi["instance_size"]},"Original controller instance size");\n'
(USB_OUT / 'OriginalUsbXdciABI.h').write_text(usb_header)
# Host mode: the native subclass of the original AppleUSBXHCI, in the same object. IOService slots the original overrides are declared so
# that the native vtable reaches them.
xhci_abi = json.loads(Path(__file__).resolve().with_name(f'usb-xhci-{BUILD}.json').read_text())
xhci_slots = [(int(t, 16), int(d, 16)) for t, d in xhci_abi['slots']]
xhci_methods = {int(k): v for k, v in xhci_abi['methods'].items()}
xhci_names = ({int(k): v for k, v in xhci_abi['macros'].items()} if 'macros' in xhci_abi else
              {188: 'XHCI_DESIRED_POWER', 315: 'XHCI_READ64', 317: 'XHCI_WRITE64'})
# QcomDwc3 services the secondary interrupters itself when the layout names these methods.
xhci_has_intr_hooks = {'isochronousInterrupt', 'ioInterrupt', 'ringDoorbell'} <= {m['name'] for m in xhci_methods.values()}
xhci_header = '''// Generated from the reviewed AppleUSBXHCI fixture; opaque private storage only.
#pragma once
#include <IOKit/IOService.h>
class IOInterruptEventSource;
'''
if xhci_has_intr_hooks:
    xhci_header += '#define QCOM_DWC3_HAS_XHCI_INTR_HOOKS 1\n'
for slot, macro in xhci_names.items():
    xhci_header += f'#define {macro} {xhci_methods[slot]["name"]}\n'
xhci_header += f'''class AppleUSBXHCI : public IOService {{
 OSDeclareAbstractStructors(AppleUSBXHCI)
 unsigned char originalPrivate[{xhci_abi['instance_size']}-sizeof(IOService)];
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
for i in range(xhci_abi.get('base_slots', 168), len(xhci_slots)):
    m = xhci_methods[i]
    xhci_header += f' virtual {m["returns"]} {m["name"]}({m["parameters"]});\n'
xhci_header += f'}};\nstatic_assert(sizeof(AppleUSBXHCI)=={xhci_abi["instance_size"]},"Original controller instance size");\n'
(USB_OUT / 'OriginalUsbXhciABI.h').write_text(xhci_header)
usb_flags = ('-I', str(USB_OUT), '-I', str(USB), '-I', str(KITS))
compile_cpp(USB / 'QcomDwc3.cpp', USB_OUT / 'QcomDwc3.o', usb_flags)
compile_cpp(KITS / 'UsbProbe.cpp', USB_OUT / 'UsbProbe.o', usb_flags)
usb_raw = (USB_OUT / 'QcomDwc3.o').read_bytes()
usb_found = object_symbols(usb_raw)
usb_bindings = {n: int(v, 16) + slide for n, v in usb_abi['bindings'].items()}
usb_vt = '__ZTV12QcomDwc3Xdci'
usb_entries = object_vtable(usb_raw, usb_found, usb_vt, len(usb_slots))
require(all(usb_entries), f'{usb_vt}: at least the {len(usb_slots)} AppleUSBXDCI entries')
for i, (name, word) in enumerate(usb_entries):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == usb_slots[i][1],
            f'{usb_vt} slot {i} ({name}) signed with the original diversity {usb_slots[i][1]:#x}')
    if '12AppleUSBXDCI' in name:
        require(i not in usb_pure, f'{usb_vt} slot {i} ({name}) implements an abstract original slot')
        require(usb_bindings.setdefault(name, usb_slots[i][0] + slide) == usb_slots[i][0] + slide, f'{name}: one original address')
    elif not name.startswith(('__ZN12QcomDwc3Xdci', '__ZNK12QcomDwc3Xdci')):
        require(i < usb_abi.get('base_slots', 168), f'{usb_vt} slot {i} ({name}) is inherited from IOService')
usb_slot_by_diversity = {d: i for i, (_, d) in enumerate(usb_slots)}
for name in sorted({n for n, _, k in usb_found if k == 1 and '12AppleUSBXDCI' in n} - set(usb_bindings)):
    slot = usb_slot_by_diversity.get(discriminator(name[1:]))
    require(slot is not None and slot not in usb_pure, f'{name}: an original concrete AppleUSBXDCI slot')
    usb_bindings[name] = usb_slots[slot][0] + slide
# Every inherited slot must be what the original has: a vtable slot of the base class that the native class leaves to IOService is a bug.
xhci_bindings = {n: int(v, 16) + slide for n, v in xhci_abi['bindings'].items()}
xhci_vt = '__ZTV12QcomDwc3Xhci'
xhci_entries = object_vtable(usb_raw, usb_found, xhci_vt, len(xhci_slots))
require(all(xhci_entries), f'{xhci_vt}: at least the {len(xhci_slots)} AppleUSBXHCI entries')
for i, (name, word) in enumerate(xhci_entries):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == xhci_slots[i][1],
            f'{xhci_vt} slot {i} ({name}) signed with the original diversity {xhci_slots[i][1]:#x}')
    if '12AppleUSBXHCI' in name:
        require(xhci_bindings.setdefault(name, xhci_slots[i][0] + slide) == xhci_slots[i][0] + slide, f'{name}: one original address')
    elif not name.startswith(('__ZN12QcomDwc3Xhci', '__ZNK12QcomDwc3Xhci')):
        require(i < xhci_abi.get('base_slots', 168), f'{xhci_vt} slot {i} ({name}) is inherited from IOService')
# Targets below the kernel's text are the original's overrides in its kexts.
XHCI_BASE = xhci_abi.get('base_slots', 168)
kernel_text = range(*(int(x, 16) for x in xhci_abi['kernel_text'])) if 'kernel_text' in xhci_abi else range(0xfffffe000b000000, 1 << 64)
xhci_io = {i for i, (t, _) in enumerate(xhci_slots[:XHCI_BASE]) if t not in kernel_text and i not in (0, 1, 7)}
for i in sorted(xhci_io):
    require('12AppleUSBXHCI' in xhci_entries[i][0] or 'QcomDwc3Xhci' in xhci_entries[i][0], f'{xhci_vt} slot {i} ({xhci_entries[i][0]}) reaches the original override')
xhci_slot_by_diversity = {d: i for i, (_, d) in enumerate(xhci_slots)}
for name in sorted({n for n, _, k in usb_found if k == 1 and '12AppleUSBXHCI' in n} - set(xhci_bindings)):
    slot = xhci_slot_by_diversity.get(discriminator(name[1:]))
    require(slot is not None, f'{name}: an original concrete AppleUSBXHCI slot')
    xhci_bindings[name] = xhci_slots[slot][0] + slide
usb_bindings.update(xhci_bindings)
USB_DATA = {'__ZN12AppleUSBXDCI10gMetaClassE', '__ZTV12AppleUSBXDCI', '__ZN12AppleUSBXHCI10gMetaClassE', '__ZTV12AppleUSBXHCI'}
usb_text, usb_addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(usb_bindings.items()):
    if name in USB_DATA:
        usb_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        usb_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        usb_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(USB_OUT / 'usb-bindings.S').write_text(usb_text)
(USB_OUT / 'usb-addresses.S').write_text(usb_addresses)
for stem in ('usb-bindings', 'usb-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', USB_OUT / (stem + '.S'), '-o', USB_OUT / (stem + '.o')])
usb_late = USB_OUT / 'QcomDwc3.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_QcomDwc3.cpp',
     USB_OUT / 'QcomDwc3.o', usb_late])
input_objects += [usb_late, USB_OUT / 'usb-bindings.o', USB_OUT / 'usb-addresses.o', USB_OUT / 'UsbProbe.o']
# The VPU: the iris driver's C parts, the SoC's video clock controller and apps SMMU domain, the board platform, the iris decoder as
# a V4L2 decoder device, and VideoToolbox's paravirtualized codec transport and host over it (the transport's classes registered late).
IRIS = Path(os.environ.get('QCOM_IRIS_DIR') or
            (ROOT / 'drivers/QcomIris' if (ROOT / 'drivers/QcomIris').is_dir() else DEVICE / 'drivers/QcomIris'))
require((IRIS / 'include/QcomIrisDevice.h').exists() and (IRIS / 'kernel/VtParavirt.cpp').exists(), 'QcomIris module directory')
IRIS_OUT = board_dir / 'qcom-iris'
IRIS_OUT.mkdir(parents=True, exist_ok=True)
input_objects += [Path(line.split(' ', 1)[1]) for line in run(['python3', ROOT / 'scripts/build-qcom-iris.py', IRIS, IRIS_OUT / 'c',
    '--tree', ROOT], text=True).splitlines() if line.startswith('OBJ ')]
for stem in ('Sm8550VideoCc', 'Sm8550AppsSmmu'):
    compile_c(ROOT / 'kits/Sm8550Platform' / (stem + '.c'), IRIS_OUT / (stem + '.o'))
    input_objects.append(IRIS_OUT / (stem + '.o'))
iris_flags = ('-I', str(IRIS / 'include'), '-I', str(IRIS / 'kernel'), '-I', str(IRIS / 'shim'),
              '-I', str(IRIS / 'deps/linux/drivers/media/platform/qcom/iris'), '-I', str(ROOT / 'kits/Sm8550Platform'), '-I', str(ROOT / 'kits/ArmSmmu4K'))
for src in (KITS / 'VideoProbe.cpp', KITS / 'VideoToolboxProbe.cpp', IRIS / 'kernel/IrisMedia.cpp', IRIS / 'kernel/VtHost.cpp',
            IRIS / 'kernel/VtParavirt.cpp'):
    compile_cpp(src, IRIS_OUT / (src.stem + '.o'), iris_flags + ('-Os',))   # native text is short of room
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_VtParavirt.cpp',
     IRIS_OUT / 'VtParavirt.o', IRIS_OUT / 'VtParavirt.late.o'])
input_objects += [IRIS_OUT / 'VideoProbe.o', IRIS_OUT / 'VideoToolboxProbe.o', IRIS_OUT / 'IrisMedia.o', IRIS_OUT / 'VtHost.o',
                  IRIS_OUT / 'VtParavirt.late.o']
print('Video: the iris decoder device and the VideoToolbox host')
CAM = Path(os.environ.get('QCOM_CAMERA_DIR') or
           (ROOT / 'drivers/QcomCamera' if (ROOT / 'drivers/QcomCamera').is_dir() else DEVICE / 'drivers/QcomCamera'))
HAS_UVC = False
if (CAM / 'include/QcomCamPipeline.h').exists() and (CAM / 'kernel/QcomCameraDarwin.cpp').exists():
    CAM_OUT = board_dir / 'qcom-camera'
    CAM_OUT.mkdir(parents=True, exist_ok=True)
    input_objects += [Path(line.split(' ', 1)[1]) for line in run(['python3', DEVICE / 'scripts/build-qcom-camera.py', CAM, CAM_OUT / 'c',
        '--tree', ROOT], text=True).splitlines() if line.startswith('OBJ ')]
    cam_flags = ('-I', str(CAM / 'include'), '-I', str(CAM / 'kernel'), '-Oz')
    compile_cpp(CAM / 'kernel/QcomCameraDarwin.cpp', CAM_OUT / 'QcomCameraDarwin.o', cam_flags)
    compile_cpp(KITS / 'CameraProbe.cpp', CAM_OUT / 'CameraProbe.o', cam_flags)
    input_objects += [CAM_OUT / 'QcomCameraDarwin.o', CAM_OUT / 'CameraProbe.o']
    if MACOS and BUILD == '26C5035r' and (DEVICE / 'package/ShengVirtualUvc.cpp').exists():
        import importlib.util
        uvc_spec = importlib.util.spec_from_file_location('build_sheng_uvc', DEVICE / 'scripts/build-sheng-uvc.py')
        uvc_mod = importlib.util.module_from_spec(uvc_spec)
        uvc_spec.loader.exec_module(uvc_mod)
        input_objects += uvc_mod.build_virtual_uvc(
            DEVICE, ROOT, CAM, abi['kernelcache_sha256'], compile_cpp,
            TRIPLE, sdk, llvm, slide, object_symbols, object_vtable, discriminator, require
        )
        HAS_UVC = True
        print('Camera: SM8550 Titan 780 CAMSS + pure-kernel Virtual UVC 1.1 (default on; cam=0 disables)')
    else:
        print('Camera: SM8550 Titan 780 CAMSS dual-camera driver (gated by cam=1)')
print(f'USB: {len(usb_bindings)} original bindings, {usb_vt} and {xhci_vt} match the original diversities')
# macOS: the board's Ethernet controller en0 (ShengEthernet.cpp), an IOEthernetController of the original IONetworkingFamily compiled with
# the macOS SDK's public family headers (after the kernel's own, so only IOKit/network comes from there). Its vtable must be the
# collection's slot for slot (net-ether-<build>.json): every entry signed with the original diversity, every inherited entry bound to
# the original target, every family import bound to the collection's symbol.
if MACOS:
    ETH_OUT = board_dir / 'ethernet'
    ETH_OUT.mkdir(parents=True, exist_ok=True)
    eth_abi = json.loads(Path(__file__).resolve().with_name(f'net-ether-{BUILD}.json').read_text())
    require(eth_abi['kernelcache_sha256'] == abi['kernelcache_sha256'], 'Ethernet fixture of the same collection')
    macsdk = run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
    # The SDK declares IONetworkController's reserved slots 2-5 unused; the shipped family uses them (outputStart,
    # setInputPacketPollingEnable, pollInputPackets, networkInterfaceNotification). Apple's published IONetworkingFamily headers
    # declare them under __PRIVATE_SPI__, so those headers, as IOKit/network, come first.
    ionet = ROOT / '.cache/IONetworkingFamily-188'
    if not (ionet / 'IONetworkController.h').is_file():
        subprocess.run(['git', 'clone', '-q', '--depth', '1', '--branch', 'IONetworkingFamily-188',
                        'https://github.com/apple-oss-distributions/IONetworkingFamily.git', str(ionet)], check=True)
    ionet_include = ETH_OUT / 'include/IOKit'
    ionet_include.mkdir(parents=True, exist_ok=True)
    if not (ionet_include / 'network').exists():
        (ionet_include / 'network').symlink_to(ionet)
    # The family's instance sizes as the collection has them: the source asserts the SDK headers give the same.
    compile_cpp(KITS / 'ShengEthernet.cpp', ETH_OUT / 'ShengEthernet.o',
                ('-I', str(ETH_OUT / 'include'), '-idirafter', f'{macsdk}/System/Library/Frameworks/Kernel.framework/Headers',
                 f'-DSHENG_ETHERNET_CONTROLLER_SIZE={eth_abi["instance_size"]}',
                 f'-DSHENG_ETHERNET_INTERFACE_SIZE={eth_abi["interface_instance_size"]}'))
    eth_raw = (ETH_OUT / 'ShengEthernet.o').read_bytes()
    eth_found = object_symbols(eth_raw)
    eth_pure = int(eth_abi['pure_target'], 16)
    eth_bindings = {n: int(v, 16) + slide for n, v in eth_abi['bindings'].items()}
    family = tuple(f'{len(c)}{c}' for c in ('IONetworkController', 'IOEthernetController', 'IONetworkMedium', 'IONetworkInterface',
                                           'IOEthernetInterface', 'IOOutputQueue'))
    eth_used = {n for n, _, k in eth_found if k == 1 and any(c in n for c in family)}

    def family_vtable(cls, base, slots):
        """Check the vtable of cls, a subclass of the family's class base, against base's slots in the collection; the slots cls overrides."""
        vt = f'__ZTV{len(cls)}{cls}'
        own = (f'__ZN{len(cls)}{cls}', f'__ZNK{len(cls)}{cls}')
        entries = object_vtable(eth_raw, eth_found, vt, len(slots) + 1)
        require(all(entries[:len(slots)]) and not entries[len(slots)], f'{vt}: exactly the {len(slots)} {base} entries')
        override_slot = {}
        for i, (name, word) in enumerate(entries[:len(slots)]):
            require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
                    f'{vt} slot {i} ({name}) signed with the original diversity {slots[i][1]:#x}')
            if name.startswith(own):
                override_slot[name[len(own[0]) if name.startswith(own[0]) else len(own[1]):]] = i
            elif any(c in name for c in family):
                require(slots[i][0] != eth_pure, f'{vt} slot {i}: the abstract original slot is implemented')
                require(eth_bindings.setdefault(name, slots[i][0] + slide) == slots[i][0] + slide,
                        f'{vt} slot {i} ({name}) is the original entry')
            else:
                # The kernel's own classes (OSObject, IOService): the kernel defines these, the link resolves them.
                require(i < BASE, f'{vt} slot {i} ({name}) is a kernel method within the IOService slots')
        for name in sorted(eth_used - set(eth_bindings)):
            # A qualified call of a base method the family class does not override itself (IOEthernetController::start is
            # IONetworkController's): the original entry of the slot this class overrides with the same method.
            tail = next((name[len(q):] for q in (f'__ZN{len(base)}{base}', f'__ZNK{len(base)}{base}') if name.startswith(q)), None)
            if tail in override_slot:
                eth_bindings[name] = slots[override_slot[tail]][0] + slide
        eth_used.update(e[0] for e in entries[:len(slots)] if not e[0].startswith(own) and any(c in e[0] for c in family))
        return vt

    eth_slots = [(int(t, 16), int(d, 16)) for t, d in eth_abi['slots']]
    interface_slots = [(int(t, 16), int(d, 16)) for t, d in eth_abi['interface_slots']]
    eth_vt = family_vtable('ShengEthernet', 'IOEthernetController', eth_slots)
    interface_vt = family_vtable('ShengWifiInterface', 'IOEthernetInterface', interface_slots)
    for name in sorted(eth_used - set(eth_bindings)):
        require(False, f'{name}: bound to the collection')
    eth_text, eth_addresses = '.text\n.p2align 2\n', ''
    for name in sorted(eth_used):
        va = eth_bindings[name]
        if name.endswith('10gMetaClassE') or name.startswith('__ZTV'):
            eth_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            eth_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            eth_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    (ETH_OUT / 'eth-bindings.S').write_text(eth_text)
    (ETH_OUT / 'eth-addresses.S').write_text(eth_addresses)
    for stem in ('eth-bindings', 'eth-addresses'):
        run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', ETH_OUT / (stem + '.S'), '-o', ETH_OUT / (stem + '.o')])
    eth_late = ETH_OUT / 'ShengEthernet.late.o'
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_ShengEthernet.cpp',
         ETH_OUT / 'ShengEthernet.o', eth_late])
    input_objects += [eth_late, ETH_OUT / 'eth-bindings.o', ETH_OUT / 'eth-addresses.o']
    print(f'Ethernet: {len(eth_used)} original bindings, {eth_vt} matches the original {len(eth_slots)} diversities, '
          f'{interface_vt} the {len(interface_slots)} of IOEthernetInterface')
# macOS: the software AES-CBC provider (UniXNU drivers/SoftwareAES, NativeAES.cpp), an IOAESAccelerator of the original
# IOCryptoAcceleratorFamily. AppleImage4's start waits for an IOAESAccelerator service without a limit (kmod_expert_finalize), holding its
# expert lock; this board has no AES engine. Its vtable must be the collection's slot for slot (software-aes-<build>.json), as Ethernet's.
if MACOS:
    AES_OUT = board_dir / 'software-aes'
    AES_OUT.mkdir(parents=True, exist_ok=True)
    aes_abi = json.loads(Path(__file__).resolve().with_name(f'software-aes-{BUILD}.json').read_text())
    require(aes_abi['kernelcache_sha256'] == abi['kernelcache_sha256'], 'AES fixture of the same collection')
    require(int(aes_abi['instance_size'], 16) == 0x120, 'IOAESAccelerator instance size of OriginalAESABI.h')
    compile_cpp(ROOT / 'drivers/SoftwareAES/NativeAES.cpp', AES_OUT / 'NativeAES.o', ('-DNATIVE_AES_DARWIN26=1',))
    aes_raw = (AES_OUT / 'NativeAES.o').read_bytes()
    aes_found = object_symbols(aes_raw)
    aes_slots = [(int(t, 16), int(d, 16)) for t, d in aes_abi['slots']]
    aes_pure = int(aes_abi['pure_target'], 16)
    aes_bindings = {n: int(v, 16) + slide for n, v in aes_abi['bindings'].items()}
    aes_vt = '__ZTV9NativeAES'
    aes_family = ('19IOCryptoAccelerator', '16IOAESAccelerator')
    aes_entries = object_vtable(aes_raw, aes_found, aes_vt, len(aes_slots) + 1)
    require(all(aes_entries[:len(aes_slots)]) and not aes_entries[len(aes_slots)], f'{aes_vt}: exactly the {len(aes_slots)} IOAESAccelerator entries')
    aes_own = ('__ZN9NativeAES', '__ZNK9NativeAES')
    for i, (name, word) in enumerate(aes_entries[:len(aes_slots)]):
        require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == aes_slots[i][1],
                f'{aes_vt} slot {i} ({name}) signed with the original diversity {aes_slots[i][1]:#x}')
        if name.startswith(aes_own):
            continue
        if any(c in name for c in aes_family):
            require(aes_slots[i][0] != aes_pure, f'{aes_vt} slot {i}: the abstract original slot is implemented')
            require(aes_bindings.setdefault(name, aes_slots[i][0] + slide) == aes_slots[i][0] + slide,
                    f'{aes_vt} slot {i} ({name}) is the original entry')
        else:
            require(i < BASE, f'{aes_vt} slot {i} ({name}) is a kernel method within the IOService slots')
    aes_used = {n for n, _, k in aes_found if k == 1 and any(c in n for c in aes_family)}
    require(not (aes_used - set(aes_bindings)), f'AES imports bound to the collection: {sorted(aes_used - set(aes_bindings))}')
    aes_used |= {e[0] for e in aes_entries[:len(aes_slots)] if not e[0].startswith(aes_own) and any(c in e[0] for c in aes_family)}
    aes_text, aes_addresses = '.text\n.p2align 2\n', ''
    for name in sorted(aes_used):
        va = aes_bindings[name]
        if name.endswith('10gMetaClassE') or name.startswith('__ZTV'):
            aes_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            aes_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            aes_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    (AES_OUT / 'aes-bindings.S').write_text(aes_text)
    (AES_OUT / 'aes-addresses.S').write_text(aes_addresses)
    for stem in ('aes-bindings', 'aes-addresses'):
        run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', AES_OUT / (stem + '.S'), '-o', AES_OUT / (stem + '.o')])
    aes_late = AES_OUT / 'NativeAES.late.o'
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeAES.cpp',
         AES_OUT / 'NativeAES.o', aes_late])
    compile_cpp(KITS / 'SoftwareAesProbe.cpp', AES_OUT / 'SoftwareAesProbe.o', ())
    # FairPlay-only device identity: answers FairPlayIOKit's lookups of /chosen unique-device-id and the root serial-number
    # through the XNU hook unixnu_dt_property_fallback (iokit-dt-property-miss-report.patch).
    compile_cpp(KITS / 'FairPlayIdentity.cpp', AES_OUT / 'FairPlayIdentity.o', ())
    input_objects += [aes_late, AES_OUT / 'aes-bindings.o', AES_OUT / 'aes-addresses.o', AES_OUT / 'SoftwareAesProbe.o',
                      AES_OUT / 'FairPlayIdentity.o']
    print(f'AES: {len(aes_used)} original bindings, {aes_vt} matches the original {len(aes_slots)} diversities')
    # macOS: external USB-C DP IOMobileFramebufferLegacy subclass (/arm-io/dispext0, gated behind boot-arg dp=3).
    # Shares OriginalLegacyFramebufferABI.h and original-bindings.o with NativeLegacyDisplay; verify exact PAC vtable match.
    ext_obj = OUT / 'ShengExternalDisplay.o'
    compile_cpp(KITS / 'ShengExternalDisplay.cpp', ext_obj,
                ('-Oz', '-I', str(OUT), '-I', str(ROOT / 'drivers/GopFramebuffer'), '-I', str(KITS)))
    ext_raw = ext_obj.read_bytes()
    ext_found = object_symbols(ext_raw)
    ext_vt = '__ZTV20ShengExternalDisplay'
    ext_own = ('__ZN20ShengExternalDisplay', '__ZNK20ShengExternalDisplay')
    ext_entries = object_vtable(ext_raw, ext_found, ext_vt, len(slots) + 1)
    require(all(ext_entries[:len(slots)]) and not ext_entries[len(slots)],
            f'{ext_vt}: exact {len(slots)}-entry IOMobileFramebufferLegacy vtable')
    ext_owned = []
    for i, (name, word) in enumerate(ext_entries[:len(slots)]):
        require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
                f'{ext_vt} slot {i} ({name}) signed with IA, address diversity and original diversity {slots[i][1]:#x}')
        if name.startswith(ext_own):
            ext_owned.append(i)
        elif '25IOMobileFramebufferLegacy' in name:
            require(i not in pure, f'{ext_vt}: unresolved abstract target at slot {i}')
            require(bindings.setdefault(name, slots[i][0] + slide) == slots[i][0] + slide,
                    f'{ext_vt} slot {i} ({name}) one original address per name')
        else:
            require(i < BASE and slots[i][0] not in legacy_family,
                    f'{ext_vt} slot {i} ({name}) inherited unchanged by original family')
    require(pure <= set(ext_owned), f'{ext_vt}: every original abstract slot is implemented')
    ext_undef = {n for n, _, k in ext_found if k == 1 and 'IOMobileFramebufferLegacy' in n}
    require(ext_undef <= set(bindings),
            f'{ext_vt}: every original-class import is bound: ' + ', '.join(sorted(ext_undef - set(bindings))))
    ext_late = OUT / 'ShengExternalDisplay.late.o'
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
         '--globalize-symbol=__GLOBAL__sub_I_ShengExternalDisplay.cpp', ext_obj, ext_late])
    input_objects.append(ext_late)
    print(f'ExternalDisplay: {len(ext_owned)} owned, {ext_vt} matches all {len(slots)} original diversities')
# Emit shared IOMobileFramebufferLegacy stubs after scanning all subclasses (NativeLegacyDisplay and ShengExternalDisplay)
# so any non-pure base slot overridden by one subclass and inherited by another (e.g. setProperties) is bound.
asm = OUT / 'original-bindings.S'
# Absolute symbols get no fixup: a pointer to one is neither signed nor moved. Every original function is therefore reached through
# an owned stub in kernel text (the vtable signs and moves it like any native code), whose branch lands on the original. Data
# symbols are reached through GOT entries, which keep their absolute value.
DATA = {'__ZN25IOMobileFramebufferLegacy10gMetaClassE', '__ZTV25IOMobileFramebufferLegacy'}
text, addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(bindings.items()):
    target = f'{va:#x}'
    if name in DATA:
        # Reached through GOT entries: plain pointers that the emitter does not move.
        addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        # The absolute target lives in the other object, so the branch stays a relocation the linker resolves.
        addresses += f'.globl {name}.original\n.set {name}.original, {target}\n'
        text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
asm.write_text(text)
(OUT / 'original-addresses.S').write_text(addresses)
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', asm, '-o', OUT / 'original-bindings.o'])
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / 'original-addresses.S', '-o', OUT / 'original-addresses.o'])
print(f'Board drivers: {len(board_objects)} objects')
archive = OUT / 'libNativeLegacyDisplay.late.a'
archive.unlink(missing_ok=True)
run(['xcrun', 'ar', 'rcs', archive, late, OUT / 'original-bindings.o', OUT / 'original-addresses.o', OUT / 'LegacyDisplayProbe.o', OUT / 'LegacyDisplaySupport27.o', gop_late,
     OUT / 'KeyStoreProbe.o', keyevents_late, *input_objects])
sources = [ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp', ROOT / 'drivers/GopFramebuffer/NativeLegacyRequest.h',
           ROOT / 'drivers/GopFramebuffer/NativeGOPPresenter.cpp', ROOT / 'drivers/GopFramebuffer/NativeGOPWire.h',
           ROOT / 'drivers/GopFramebuffer/NativeDpuBackend.h',
           ROOT / 'drivers/GopFramebuffer/NativeHalfCodes.h', ROOT / 'drivers/GopFramebuffer/NativeLatchSchedule.h',
           ROOT / 'drivers/GopFramebuffer/NativeScanReturn.h', ROOT / 'drivers/GopFramebuffer/NativeSnapshotPin.h',
           ROOT / 'drivers/GopFramebuffer/NativeTimedPresent.h', source,
           ROOT / 'scripts' / ABI_PATH.name, keystore_source, KITS / 'AksDiagExport.h',
           ROOT / 'drivers/AppleKeyStoreState/NativeKeyStoreEvents.cpp',
           ROOT / 'drivers/AppleKeyStoreState/NativeKeyStoreIdentityFile.h',
           ROOT / f'scripts/hid-device-{BUILD}.json', hid_probe]
sources += [KITS / name for name in ('CpuFreqProbe.cpp', 'CpuFreqSnapshot.h', 'ThermalPolicy.h', 'ThermalProbe.h', 'ThermalProbe.cpp', 'ThermalLevel.h', 'ThermalLevel.cpp', 'GpuPowerProbe.cpp', 'GpuDcvsPolicy.h', 'GpuIfpc.h', 'GpuLlcc.h')]
sources += [KITS / name for name in ('BluetoothProbe.cpp', 'BluetoothFirmware.h', 'BluetoothHciTrace.h', 'WcnPower.h')]
sources += [KITS / name for name in ('AudioProbe.cpp', 'ShengAudioReach.c', 'ShengAudioReach.h', 'ShengGpr.c', 'ShengGpr.h',
            'ShengAudioStream.h', 'ShengAudioOob.h', 'ShengCs35l43.c', 'ShengCs35l43.h', 'ShengStockFallbackEq.h',
            'ShengCs35Halo.c', 'ShengCs35Halo.h', 'ShengStockAudio.h')]
if USE_NATIVE_IOA2_AUDIO:
    sources += [IOA2 / 'include/NativeIOA2Audio.h', IOA2 / 'include/NativeIOA2Core.h', IOA2 / 'include/OriginalIOAudio2ABI.h',
                IOA2 / 'src/NativeIOA2Core.c', IOA2 / 'src/NativeIOA2Audio.cpp', IOA2 / 'abi/ios27-24A446/IOAudio2Bindings.S',
                IOA2 / 'scripts/patch_ioa2_asm.py']
sources += [ROOT / 'scripts/build-qca-bluetooth.py', BLUETOOTH / 'tools/source-lock.json']
sources += [Path(name) for name in json.loads((board_dir / 'qca-bluetooth/report.json').read_text())['source']]
for directory in ('include', 'src', 'shim', 'out/linux'):
    sources += sorted((BLUETOOTH / directory).rglob('*.h'))
sources += [ROOT / 'kits/Sm8550Platform' / name for name in ('Sm8550GeniUart.h', 'Sm8550QupDma.h',
            'dpu/Sm8550Dpu9Catalog.h', 'dpu/Sm8550Dpu9Planes.h', 'dpu/Sm8550Dpu9Color.h', 'dpu/Sm8550Dpu9Sync.h')]
sources += [KITS / 'VideoProbe.cpp', KITS / 'VideoToolboxProbe.cpp', ROOT / 'scripts/build-qcom-iris.py', IRIS / 'tools/source-lock.json',
            ROOT / 'kits/Sm8550Platform/Sm8550VideoCc.c', ROOT / 'kits/Sm8550Platform/Sm8550AppsSmmu.c']
if (CAM / 'include/QcomCamPipeline.h').exists() and (CAM / 'kernel/QcomCameraDarwin.cpp').exists():
    sources += [KITS / 'CameraProbe.cpp', DEVICE / 'scripts/build-qcom-camera.py']
    if HAS_UVC:
        sources += [DEVICE / 'package/ShengVirtualUvc.cpp', DEVICE / 'package/ShengUvcProto.h',
                    DEVICE / 'scripts/build-sheng-uvc.py', DEVICE / 'scripts/usb-uvc-26C5035r.json']
    sources += [Path(name) for name in json.loads((board_dir / 'qcom-camera/c/report.json').read_text())['source']]
    for directory in ('include', 'kernel', 'src'):
        sources += sorted((CAM / directory).rglob('*.h')) + sorted((CAM / directory).glob('*.cpp'))
sources += [Path(name) for name in json.loads((IRIS_OUT / 'c/report.json').read_text())['source']]
for directory in ('include', 'kernel', 'src', 'shim'):
    sources += sorted((IRIS / directory).rglob('*.h')) + sorted((IRIS / directory).glob('*.cpp'))
sources += [KITS / name for name in ('SmmuBypass.h', 'AppsSmmuLock.h', 'UsbProbe.cpp', 'AppleARMBacklight.cpp',
            'ShengDisplayStandby.cpp', 'ShengDisplayStandby.h', 'ShengPanelPower.cpp', 'ShengPanelPower.h',
            'ShengDscPps.h', 'ShengDpu9Backend.cpp', 'ShengDp.cpp', 'ShengDp.h', 'ShengDpCore.h', 'ShengQmpDpTables.h',
            'ShengBattery.cpp', 'ShengBattmgr.c', 'ShengBattmgr.h', 'ShengAdc5Gen3.h', 'ShengChargeThermal.h',
            'QcomQrtr.h', 'QcomQrtr.c', 'ShengQrtr.c', 'QcomQshPb.h', 'QcomQshAls.h', 'ShengAls.c',
            'QcomTftpQrtr.h', 'ShengTftp.c', 'QcomFastrpcProto.h', 'QcomFastrpcListener.h',
            'ShengSensorsVfs.h', 'ShengSensorsRegistryData.h', 'ShengFastRpc.cpp')]
sources += [KITS / name for name in ('ShengAudioService.cpp', 'ShengAudioAbi.h', 'ShengAudioClient.h', 'ShengSpeakerEffects.h')]
# The secure world call lock of AdspProbe, VideoProbe, GpuPowerProbe and ShengDevauthProbe.
sources += [KITS / name for name in ('ShengScm.c', 'ShengScm.h')]
sources += [KITS / name for name in ('KeyboardCover.cpp', 'KeyboardProbe.cpp', 'KeyboardService.h', 'KeyboardTrace.h', 'KeyboardLink.h',
            'TouchLid.h', 'LidClamshell.h', 'ShengPowerPolicy.cpp', 'ShengPowerPolicy.h', 'ShengPowerBus.h',
            'ShengSleep.cpp', 'ShengSleep.h', 'ShengLed.cpp', 'ShengLed.h', 'FingerprintProbe.cpp', 'ShengFingerprint.h',
            'QcomTeeWire.h', 'Wn8030.c', 'Wn8030.h', 'GeniI2c.c', 'GeniI2c.h')]
if USE_UPSTREAM_QCOM_DEVAUTH:
    sources += [KITS / 'QcomDevAuth.cpp']
sources += [KITS / name for name in ('WifiAwdl.cpp', 'WifiAwdl.h', 'WifiAwdlCore.h', 'WifiAwdlIoucRing.h', 'WifiLogExport.h')]
if not MACOS:
    sources += [KITS / 'LegacyDisplaySupport27.c']
if MACOS:
    if not USE_UPSTREAM_QCOM_DEVAUTH:
        sources += [KITS / name for name in ('ShengDevauthProbe.cpp', 'QcomScm.h', 'QcomTeeMsg.c', 'QcomTeeMsg.h', 'ShengRpmb.c', 'ShengRpmb.h',
                                             'ShengDevauth.c', 'ShengDevauth.h')]
    sources += [ROOT / 'drivers/SoftwareAES/NativeAES.cpp', ROOT / 'drivers/SoftwareAES/OriginalAESABI.h',
                KITS / 'SoftwareAesProbe.cpp', KITS / 'FairPlayIdentity.cpp', KITS / 'FairPlayIdentity.h',
                KITS / 'ShengExternalDisplay.cpp',
                Path(__file__).resolve().with_name(f'software-aes-{BUILD}.json')]
    if HAS_ALS_HID:
        sources += [KITS / 'ShengAlsHidCore.h', KITS / 'ShengAlsHidService.cpp', ALS_HID_ABI_PATH]
    if HAS_ACM_SYMBOLS:
        sources += [ROOT / 'scripts/gen-fingerprint-acm-abi.py', ACM_ABI_PATH]
if keyboard_firmware is not None:
    sources += [keyboard_firmware]
sources += [DEVICE / 'scripts' / name for name in ('prepare-sheng-stock-audio.py', 'sheng_stock_audio.py', 'sheng_cs35_firmware.py')]
sources += [Path(item['path']) for item in stock_report['inputs']]
if stock_manifest:
    sources += [Path(stock_manifest).resolve()]
sources += [USB / 'QcomDwc3.cpp', USB / 'QcomEusb2Phy.h', USB / 'QcomQmpUsb3.h', USB / 'QcomUcsi.h', ROOT / f'scripts/usb-xdci-{BUILD}.json', ROOT / f'scripts/usb-xhci-{BUILD}.json']


if paired:
    sources += [ROOT / 'scripts/sheng_dpu9_frontend.py', display / 'GopFramebuffer.patch']
    sources += [frontend / name for name in (*OUTPUTS, *INCLUDES)]


def source_name(path):
    try:
        return str(path.relative_to(ROOT))
    except ValueError:
        return str(path)


(OUT / 'build-report.json').write_text(json.dumps(dict(
    page_size=PAGE_SIZE, sheng_dpu9_frontend=paired,
    source_sha256={source_name(p): sha(p) for p in sources}, generated_abi_sha256=sha(OUT / 'OriginalLegacyFramebufferABI.h'),
    kernelcache_sha256=abi['kernelcache_sha256'], compiled_object_sha256=sha(obj), archive_sha256=sha(archive),
    bindings={n: hex(v) for n, v in bindings.items()}, virtual_entries=len(slots), owned_entries=owned,
    inherited_native_entries=native, original_bindings='fixed-collection-addresses', original_instructions_modified=False), indent=2) + '\n')
print(f'Built the owned Legacy backend on the {BUILD} class: {len(owned)} owned, {len(native)} native, {len(bindings)} original bindings')
