# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build and PAC-verify the sheng pure-kernel Virtual UVC 1.1 camera driver against IOUSBHostFamily."""
import json
import subprocess
from pathlib import Path


def _emit_class_header(abi_cls, iosvc_decls):
    cls = abi_cls["class"]
    base_slots = abi_cls["base_slots"]
    slots = abi_cls["slots"]
    methods = {int(k): v for k, v in abi_cls["methods"].items()}
    macros = {int(k): v for k, v in abi_cls.get("macros", {}).items()}
    lines = []
    for slot, macro in sorted(macros.items()):
        lines.append(f"#define {macro} {methods[slot]['name']}")
    lines.append(f"class {cls} : public IOService {{")
    lines.append(f"    OSDeclareAbstractStructors({cls})")
    lines.append(f"    unsigned char originalPrivate[{abi_cls['instance_size']} - sizeof(IOService)];")
    lines.append("public:")
    for decl in iosvc_decls:
        lines.append(f"    {decl}")
    for i in range(base_slots, len(slots)):
        m = methods[i]
        qual = " const" if m.get("const") else ""
        lines.append(f"    virtual {m['returns']} {m['name']}({m['parameters']}){qual};")
    lines.append("};")
    lines.append(f'static_assert(sizeof({cls}) == {abi_cls["instance_size"]}, "{cls} instance size");')
    return "\n".join(lines) + "\n"


_HC_IOSVC_DECLS = [
    "void free() override;",
    "bool init(OSDictionary *properties = nullptr) override;",
    "IOReturn setProperties(OSObject *properties) override;",
    "bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override;",
    "void systemWillShutdown(IOOptionBits specifier) override;",
    "void registerService(IOOptionBits options = 0) override;",
    "bool start(IOService *provider) override;",
    "void stop(IOService *provider) override;",
    "bool open(IOService *forClient, IOOptionBits options = 0, void *arg = nullptr) override;",
    "void close(IOService *forClient, IOOptionBits options = 0) override;",
    "bool handleOpen(IOService *forClient, IOOptionBits options, void *arg) override;",
    "void handleClose(IOService *forClient, IOOptionBits options) override;",
    "bool handleIsOpen(const IOService *forClient) const override;",
    "bool terminate(IOOptionBits options = 0) override;",
    "bool matchPropertyTable(OSDictionary *table, SInt32 *score) override;",
    "bool attach(IOService *provider) override;",
    "IOWorkLoop *getWorkLoop() const override;",
    "IOReturn message(UInt32 type, IOService *provider, void *argument = nullptr) override;",
    "void PMstop() override;",
    "IOReturn setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) override;",
    "unsigned long maxCapabilityForDomainState(IOPMPowerFlags domainState) override;",
    "unsigned long initialPowerStateForDomainState(IOPMPowerFlags domainState) override;",
    "IOReturn powerStateWillChangeTo(IOPMPowerFlags capabilities, unsigned long stateNumber, IOService *whatDevice) override;",
    "IOReturn powerStateDidChangeTo(IOPMPowerFlags capabilities, unsigned long stateNumber, IOService *whatDevice) override;",
]

_PORT_IOSVC_DECLS = [
    "void free() override;",
    "bool init(OSDictionary *properties = nullptr) override;",
    "IOReturn setProperties(OSObject *properties) override;",
    "bool init(IORegistryEntry *from, const IORegistryPlane *inPlane) override;",
    "bool willTerminate(IOService *provider, IOOptionBits options) override;",
    "bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override;",
    "void systemWillShutdown(IOOptionBits specifier) override;",
    "void registerService(IOOptionBits options = 0) override;",
    "bool start(IOService *provider) override;",
    "void stop(IOService *provider) override;",
    "bool open(IOService *forClient, IOOptionBits options = 0, void *arg = nullptr) override;",
    "void close(IOService *forClient, IOOptionBits options = 0) override;",
    "bool handleOpen(IOService *forClient, IOOptionBits options, void *arg) override;",
    "void handleClose(IOService *forClient, IOOptionBits options) override;",
    "bool handleIsOpen(const IOService *forClient) const override;",
    "IOWorkLoop *getWorkLoop() const override;",
    "IOReturn message(UInt32 type, IOService *provider, void *argument = nullptr) override;",
    "IOReturn setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) override;",
    "unsigned long maxCapabilityForDomainState(IOPMPowerFlags domainState) override;",
    "unsigned long initialPowerStateForDomainState(IOPMPowerFlags domainState) override;",
    "IOReturn powerStateWillChangeTo(IOPMPowerFlags capabilities, unsigned long stateNumber, IOService *whatDevice) override;",
    "IOReturn powerStateDidChangeTo(IOPMPowerFlags capabilities, unsigned long stateNumber, IOService *whatDevice) override;",
]


def emit_uvc_abi_header(fixture, out_path: Path):
    header = (
        "// Generated from scripts/usb-uvc-26C5035r.json; opaque IOUSBHostFamily ABI only.\n"
        "#pragma once\n"
        "#include <IOKit/IOService.h>\n"
        "#include <IOKit/IOMemoryDescriptor.h>\n"
        "#include <stdint.h>\n\n"
        + _emit_class_header(fixture["controller"], _HC_IOSVC_DECLS)
        + "\n"
        + _emit_class_header(fixture["port"], _PORT_IOSVC_DECLS)
        + """
// Direct verified helper bindings into IOUSBHostFamily / AppleUSBCommon
extern "C" {
void *uvc_req_get_pipe(const void *req) __asm__("__ZNK17AppleUSBIORequest7getPipeEv");
IOService *uvc_req_get_device(const void *req) __asm__("__ZNK17AppleUSBIORequest9getDeviceEv");
void uvc_req_complete(void *req) __asm__("__ZN17AppleUSBIORequest8completeEv");
IOMemoryDescriptor *uvc_req_get_buffer(const void *req) __asm__("__ZNK17AppleUSBIORequest9getBufferEv");
uint32_t uvc_req_get_io_length(const void *req) __asm__("__ZNK17AppleUSBIORequest11getIOLengthEv");
const void *uvc_req_get_setup(const void *req) __asm__("__ZNK17AppleUSBIORequest10getRequestEv");
void uvc_req_set_status(void *req, IOReturn status) __asm__("__ZN17AppleUSBIORequest9setStatusEi");
void uvc_req_set_bytes_transferred(void *req, uint32_t bytes) __asm__("__ZN17AppleUSBIORequest19setBytesTransferredEj");
void uvc_req_set_timestamp(void *req, uint64_t ts) __asm__("__ZN17AppleUSBIORequest12setTimeStampEy");
uint16_t uvc_dev_get_address(const IOService *dev) __asm__("__ZNK15IOUSBHostDevice10getAddressEv");
void *uvc_pipe_create(const void *epDesc, const void *cfgDesc, AppleUSBHostController *hc,
                      IOService *dev, IOService *iface, uint8_t speed, uint16_t addr)
    __asm__("__ZN13IOUSBHostPipe24withDescriptorsAndOwnersEPKN11StandardUSB18EndpointDescriptorEPKNS0_23ConfigurationDescriptorEP22AppleUSBHostControllerP15IOUSBHostDeviceP18IOUSBHostInterfaceht");
const void *uvc_pipe_get_ep_desc(void *pipe, uint32_t options)
    __asm__("__ZN13IOUSBHostPipe21getEndpointDescriptorENS_29tGetEndpointDescriptorOptionsE");
IOReturn uvc_port_reset(IOService *port, uint32_t delayMs, uint32_t reason)
    __asm__("__ZN16AppleUSBHostPort5resetEjNS_37AppleUSBHostPortTerminateDeviceReasonE");
}
"""
    )
    out_path.write_text(header)


def verify_uvc_object(fixture, obj_path: Path, slide: int, object_symbols, object_vtable, discriminator, require):
    raw = obj_path.read_bytes()
    found = object_symbols(raw)
    bindings = {sym: int(va_s, 16) + slide for sym, va_s in fixture["helpers"].items()}
    data_syms = set()

    for key, sub_vt, sub_prefixes in (
        ("controller", "__ZTV25ShengVirtualUvcController",
         ("__ZN25ShengVirtualUvcController", "__ZNK25ShengVirtualUvcController")),
        ("port", "__ZTV19ShengVirtualUvcPort",
         ("__ZN19ShengVirtualUvcPort", "__ZNK19ShengVirtualUvcPort")),
    ):
        c = fixture[key]
        base_cls = c["class"]
        base_tag = f"{len(base_cls)}{base_cls}"
        base_slots = c["base_slots"]
        slots = [(int(t, 16), int(d, 16)) for t, d in c["slots"]]
        pure = set(c["pure_slots"])

        for sym, va_s in c["bindings"].items():
            bindings[sym] = int(va_s, 16) + slide
            if sym.endswith("10gMetaClassE") or sym.startswith("__ZTV"):
                data_syms.add(sym)

        entries = object_vtable(raw, found, sub_vt, len(slots))
        require(all(entries), f"{sub_vt}: at least {len(slots)} {base_cls} entries")
        for i, (name, word) in enumerate(entries):
            require(
                word >> 63 and (word >> 48) & 1 and (word >> 49) & 3 == 0 and ((word >> 32) & 0xFFFF) == slots[i][1],
                f"{sub_vt} slot {i} ({name}) signed with original diversity {slots[i][1]:#x}",
            )
            if base_tag in name:
                require(i not in pure, f"{sub_vt} slot {i} ({name}) must implement abstract {base_cls} slot")
                require(bindings.setdefault(name, slots[i][0] + slide) == slots[i][0] + slide,
                        f"{name}: unique original address")
            elif not name.startswith(sub_prefixes):
                require(i < base_slots, f"{sub_vt} slot {i} ({name}) inherited from IOService")

        for idx, _orig_sym in c["ioservice_overrides"]:
            if idx in (0, 1, 7):
                continue
            name = entries[idx][0]
            require(base_tag in name or name.startswith(sub_prefixes),
                    f"{sub_vt} slot {idx} ({name}) must reach {base_cls} override")

        slot_by_div = {d: i for i, (_, d) in enumerate(slots)}
        for name in sorted({n for n, _, k in found if k == 1 and base_tag in n} - set(bindings)):
            slot = slot_by_div.get(discriminator(name[1:]))
            require(slot is not None and slot not in pure, f"{name}: concrete {base_cls} slot")
            bindings[name] = slots[slot][0] + slide

    return bindings, data_syms


def build_virtual_uvc(device, tree, cam_dir, abi_sha256, compile_cpp, triple, sdk, llvm_dir,
                      slide, object_symbols, object_vtable, discriminator, require, build="26C5035r"):
    fixture = json.loads((device / f"scripts/usb-uvc-{build}.json").read_text())
    require(fixture["kernelcache_sha256"] == abi_sha256, "Virtual UVC fixture matches kernelcache SHA-256")

    out = tree / "build/sheng-uvc"
    out.mkdir(parents=True, exist_ok=True)
    emit_uvc_abi_header(fixture, out / "OriginalUsbUvcABI.h")

    obj = out / "ShengVirtualUvc.o"
    compile_cpp(device / "package/ShengVirtualUvc.cpp", obj,
                ("-Oz", "-I", str(out), "-I", str(device / "package"), "-I", str(cam_dir / "kernel"),
                 "-I", str(cam_dir / "include")))

    bindings, data_syms = verify_uvc_object(
        fixture, obj, slide, object_symbols, object_vtable, discriminator, require
    )

    asm_text = ".text\n.p2align 2\n"
    asm_addr = ""
    for name, va in sorted(bindings.items()):
        if name in data_syms:
            asm_addr += f".globl {name}\n.set {name}, {va:#x}\n"
        else:
            asm_addr += f".globl {name}.original\n.set {name}.original, {va:#x}\n"
            asm_text += f".globl {name}\n{name}:\n bti c\n b {name}.original\n"

    (out / "uvc-bindings.S").write_text(asm_text)
    (out / "uvc-addresses.S").write_text(asm_addr)
    for stem in ("uvc-bindings", "uvc-addresses"):
        subprocess.run(
            ["xcrun", "clang", "-target", triple, "-isysroot", str(sdk),
             "-c", str(out / f"{stem}.S"), "-o", str(out / f"{stem}.o")],
            check=True,
        )

    late_obj = out / "ShengVirtualUvc.late.o"
    subprocess.run(
        [str(llvm_dir / "llvm-objcopy"), "--remove-section=__DATA,__mod_init_func",
         "--globalize-symbol=__GLOBAL__sub_I_ShengVirtualUvc.cpp", str(obj), str(late_obj)],
        check=True,
    )
    print(f"Virtual UVC: verified {len(fixture['controller']['slots'])} HC + {len(fixture['port']['slots'])} Port PAC vtable slots")
    return [late_obj, out / "uvc-bindings.o", out / "uvc-addresses.o"]
