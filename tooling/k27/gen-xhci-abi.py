#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Clean-room generator for data/usb-xhci/abi-26C5035r-mac17j.json from a user-supplied KC_BASE.

Reads only the AppleUSBXHCI vtable chained-fixup metadata (target, PAC diversity, symbol name),
OSMetaClass instance size, and literal interrupter-routing site counts from KC_BASE, then
synthesizes placeholder C++ declarations whose LLVM arm64e SipHash-2-4 pointer-auth
discriminators match each slot's PAC diversity. No Apple code or private fixtures are copied.
"""
import argparse
import hashlib
import importlib.util
import json
import struct
import sys
from pathlib import Path

# Public LLVM pointer-auth SipHash-2-4 key (llvm/lib/Support/SipHash.cpp: getPointerAuthStableHash).
_K0 = struct.unpack("<Q", bytes([0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79]))[0]
_K1 = struct.unpack("<Q", bytes([0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4]))[0]

IR_FUNCTIONS = [
    "__ZN19AppleUSBXHCIRequest7prepareEv",
    "__ZN25AppleUSBXHCISparseRequest7prepareEv",
    "__ZN30AppleUSBXHCIIsochronousRequest7prepareEv",
]


def _rotl(x: int, b: int) -> int:
    return ((x << b) | (x >> (64 - b))) & 0xFFFFFFFFFFFFFFFF


def _sipround(v0: int, v1: int, v2: int, v3: int):
    v0 = (v0 + v1) & 0xFFFFFFFFFFFFFFFF
    v1 = _rotl(v1, 13) ^ v0
    v0 = _rotl(v0, 32)
    v2 = (v2 + v3) & 0xFFFFFFFFFFFFFFFF
    v3 = _rotl(v3, 16) ^ v2
    v0 = (v0 + v3) & 0xFFFFFFFFFFFFFFFF
    v3 = _rotl(v3, 21) ^ v0
    v2 = (v2 + v1) & 0xFFFFFFFFFFFFFFFF
    v1 = _rotl(v1, 17) ^ v2
    v2 = _rotl(v2, 32)
    return v0, v1, v2, v3


def ptrauth_string_discriminator(s: str) -> int:
    data = s.encode("ascii")
    v0 = 0x736F6D6570736575 ^ _K0
    v1 = 0x646F72616E646F6D ^ _K1
    v2 = 0x6C7967656E657261 ^ _K0
    v3 = 0x7465646279746573 ^ _K1
    n = len(data)
    b = (n & 0xFF) << 56
    i = 0
    while i + 8 <= n:
        m = struct.unpack_from("<Q", data, i)[0]
        v3 ^= m
        v0, v1, v2, v3 = _sipround(v0, v1, v2, v3)
        v0, v1, v2, v3 = _sipround(v0, v1, v2, v3)
        v0 ^= m
        i += 8
    for j, c in enumerate(data[i:]):
        b |= c << (8 * j)
    v3 ^= b
    v0, v1, v2, v3 = _sipround(v0, v1, v2, v3)
    v0, v1, v2, v3 = _sipround(v0, v1, v2, v3)
    v0 ^= b
    v2 ^= 0xFF
    for _ in range(4):
        v0, v1, v2, v3 = _sipround(v0, v1, v2, v3)
    h = v0 ^ v1 ^ v2 ^ v3
    return (h % 65535) + 1


def find_method_name(slot: int, want_div: int, param_mangle: str, used: set) -> str:
    prefix = f"s{slot}_"
    n = 0
    while True:
        name = f"{prefix}{n}"
        if name not in used:
            mangled = f"_ZN12AppleUSBXHCI{len(name)}{name}{param_mangle}"
            if ptrauth_string_discriminator(mangled) == want_div:
                used.add(name)
                return name
        n += 1


def _load_xhci_abi_module():
    path = Path(__file__).resolve().parent / "xhci-abi.py"
    spec = importlib.util.spec_from_file_location("xhci_abi_helper", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _compute_interrupter_routing(col, kc_bytes: bytes) -> dict:
    mod = _load_xhci_abi_module()
    entry = col.macho("com.apple.driver.usb.AppleUSBXHCI")
    syms = {n for n, _k, _s, _d, v in col.symbols(entry) if v}
    # Support both 2-underscore and 1-underscore symbol tables and optional request subclasses.
    target_fns = [fn for fn in IR_FUNCTIONS if fn in syms]
    if not target_fns:
        sys.exit("failed to find AppleUSBXHCIRequest::prepare symbols for interrupter_routing")
    found = mod.ir_sites(col, target_fns)
    buf = bytearray(kc_bytes)
    site_counts = {}
    total = 0
    for fn, sites in found.items():
        site_counts[fn] = {
            kind: sum(1 for s in sites if s[2] == kind) for kind in ("trb", "addTD")
        }
        for va, _off, _kind, old, new in sites:
            at = col.file_offset(va, 4)
            if struct.unpack_from("<I", buf, at)[0] != old:
                sys.exit(f"{va:#x}: instruction mismatch during interrupter_routing scan")
            struct.pack_into("<I", buf, at, new)
            total += 1
    if total == 0:
        sys.exit("interrupter_routing scan found 0 literal interrupter sites")
    code = next(s for s in entry["segments"] if s["name"] == "__TEXT_EXEC")
    at = col.file_offset(code["va"], code["size"])
    routed_sha = hashlib.sha256(buf[at : at + code["size"]]).hexdigest()
    return {"sites": site_counts, "text_sha256": routed_sha}


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--kc", required=True, type=Path, help="Path to kc273-mac17j.bin (KC_BASE)")
    ap.add_argument("--k27-tree", required=True, type=Path, help="Path to PIANO_K27_TREE")
    ap.add_argument("--out", required=True, type=Path, help="Output ABI JSON path")
    ap.add_argument("--force", action="store_true", help="Regenerate even if --out matches KC_BASE")
    args = ap.parse_args()

    kc_bytes = args.kc.read_bytes()
    kc_sha = hashlib.sha256(kc_bytes).hexdigest()

    if not args.force and args.out.is_file():
        try:
            existing = json.loads(args.out.read_text(encoding="utf-8"))
            if (
                existing.get("provenance", {}).get("kernelcache_sha256") == kc_sha
                and existing.get("interrupter_routing", {}).get("sites")
                and existing.get("interrupter_routing", {}).get("text_sha256")
            ):
                print(f"xHCI ABI: {args.out} already up to date ({kc_sha[:12]}...)")
                return
        except (OSError, json.JSONDecodeError):
            pass

    sys.path.insert(0, str(args.k27_tree / "scripts"))
    import fileset_kc

    col = fileset_kc.Kernelcache(kc_bytes)

    xhci_entry = "com.apple.driver.usb.AppleUSBXHCI"
    vtv = [v for n, _k, _s, _d, v in col.symbols(col.macho(xhci_entry)) if n == "__ZTV12AppleUSBXHCI"]
    if len(vtv) != 1:
        sys.exit(f"expected 1 __ZTV12AppleUSBXHCI, found {len(vtv)}")
    point = vtv[0] + 16

    mc = [v for n, _k, _s, _d, v in col.symbols(col.macho(xhci_entry)) if n == "__ZN12AppleUSBXHCI9MetaClassC2Ev"]
    if len(mc) != 1:
        sys.exit(f"expected 1 __ZN12AppleUSBXHCI9MetaClassC2Ev, found {len(mc)}")
    off = col.file_offset(mc[0])
    inst_size = None
    for i in range(32):
        w = int.from_bytes(col.data[off + 4 * i : off + 4 * i + 4], "little")
        if w & 0xFFE0001F == 0x52800003:
            inst_size = (w >> 5) & 0xFFFF
            break
    if inst_size is None:
        sys.exit("failed to decode AppleUSBXHCI instance size")

    sites = {}
    for site, _raw, target, auth, diversity, addr_div, key in col.chained_sites():
        sites[site] = (target, auth, diversity, addr_div, key)

    symbol_of = {}
    for name in col.entries:
        for symbol, _kind, _sect, _desc, value in col.symbols(col.macho(name)):
            symbol_of.setdefault(value, symbol)

    slots = []
    idx = 0
    while True:
        site = sites.get(point + 8 * idx)
        if site is None:
            break
        target, auth, diversity, addr_div, key = site
        if not (auth and addr_div and key == 0):
            sys.exit(f"slot {idx}: unexpected PAC signing (auth={auth} ad={addr_div} key={key})")
        slots.append([f"{target:#x}", f"{diversity:#06x}", symbol_of.get(target, f"+{target:#x}")])
        idx += 1

    if len(slots) != 427:
        sys.exit(f"expected 427 AppleUSBXHCI vtable slots, found {len(slots)}")

    base_slots = 272
    override_specs = {
        292: ("XHCI_DESIRED_POWER", "uint32_t", "", "Ev"),
        419: ("XHCI_READ64", "uint64_t", "void *, uint32_t", "EPvj"),
        421: ("XHCI_WRITE64", "void", "void *, uint32_t, uint64_t", "EPvjy"),
    }
    used = set()
    methods = {}
    macros = {}
    for slot in range(base_slots, len(slots)):
        want_div = int(slots[slot][1], 16)
        if slot in override_specs:
            macro, ret_t, params, mangle = override_specs[slot]
            name = find_method_name(slot, want_div, mangle, used)
            macros[str(slot)] = macro
            methods[str(slot)] = {"returns": ret_t, "name": name, "parameters": params}
        else:
            name = find_method_name(slot, want_div, "Ev", used)
            methods[str(slot)] = {"returns": "void", "name": name, "parameters": ""}

    ir_routing = _compute_interrupter_routing(col, kc_bytes)

    abi = {
        "provenance": {
            "kernelcache": args.kc.name,
            "kernelcache_sha256": kc_sha,
            "fixture_source": "clean-room-kc-chained-fixups",
            "fixture_sha256": kc_sha,
        },
        "vtable": f"{point:#x}",
        "instance_size": f"{inst_size:#x}",
        "base_slots": base_slots,
        "macros": macros,
        "slots": slots,
        "methods": methods,
        "interrupter_routing": ir_routing,
    }
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(abi, indent=2) + "\n", encoding="utf-8")
    total_ir = sum(sum(c.values()) for c in ir_routing["sites"].values())
    print(
        f"xHCI ABI: generated {args.out} ({len(slots)} slots, size {inst_size:#x}, "
        f"overrides {sorted(override_specs)}, route-ir0 {total_ir} sites -> {ir_routing['text_sha256'][:12]}...)"
    )


if __name__ == "__main__":
    main()
