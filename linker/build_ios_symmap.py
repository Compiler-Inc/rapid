#!/usr/bin/env python3
"""Build a memory-mappable iOS Simulator (arm64-ios-simulator) SDK symbol -> dylib map.

Output format (RSM2, little-endian, mmap-ready with prebuilt FNV-1a open-addressing hash table):
  Header (32 bytes):
    char[4] magic = b"RSM2"
    u32     version = 2
    u32     ndylibs
    u32     nsyms
    u32     ht_cap       (power of 2)
    u32     dylibs_off   (offset to dylib records)
    u32     ht_off       (offset to hash table slots: ht_cap * 8 bytes)
    u32     strtab_off   (offset to NUL-terminated string arena)

  Dylib table (at dylibs_off, ndylibs * 12 bytes):
    u32 name_off         (offset inside strtab)
    u32 current_version  (packed Mach-O X.Y.Z)
    u32 compat_version   (packed Mach-O X.Y.Z)

  Hash table (at ht_off, ht_cap * 8 bytes):
    u32 str_off          (offset inside strtab; 0xFFFFFFFF = empty slot)
    u16 dylib_idx
    u16 hash16           ((fnv1a(sym) >> 48) & 0xFFFF)

  String arena (at strtab_off):
    byte 0 = 0x00, followed by NUL-terminated UTF-8 strings.
"""
import argparse
import re
import struct
import subprocess
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent

RE_DOC_SPLIT = re.compile(r"(?m)^--- !tapi-tbd\b")
RE_INSTALL = re.compile(r"(?m)^install-name:\s*'?([^'\n]+)'?")
RE_CURVER = re.compile(r"(?m)^current-version:\s*([0-9.]+)")
RE_COMPVER = re.compile(r"(?m)^compatibility-version:\s*([0-9.]+)")
RE_SECTION = re.compile(r"(?ms)^(reexported-libraries|exports|reexports):\n(.*?)(?=^[a-z]|\.\.\.|\Z)")
RE_BLOCK_SPLIT = re.compile(r"(?m)^  - targets:")
RE_LIST = re.compile(r"(?ms)\b(libraries|symbols|weak-symbols|objc-classes|objc-eh-types|objc-ivars|thread-local-symbols):\s*\[(.*?)\]")
RE_TARGETS = re.compile(r"(?s)\[(.*?)\]")
RE_TOK = re.compile(r"'((?:[^']|'')*)'|([^,\s\]]+)")
RE_ARM64_SIM = re.compile(r"\barm64e?-ios-simulator\b")
RE_ARM64_MAC = re.compile(r"\barm64e?-macos\b")


def pack_ver(s: str) -> int:
    if not s:
        return 0
    parts = [int(x) for x in s.split(".")[:3] if x.isdigit()]
    while len(parts) < 3:
        parts.append(0)
    return ((parts[0] & 0xFFFF) << 16) | ((parts[1] & 0xFF) << 8) | (parts[2] & 0xFF)


def fnv1a_64(b: bytes) -> int:
    h = 14695981039346656037
    for c in b:
        h ^= c
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def parse_tbd_docs(text: str):
    """Parse TBD v4 multi-document YAML into (install_name, cur_ver, compat_ver, reexports, syms, host_syms)."""
    out = []
    for doc in RE_DOC_SPLIT.split(text)[1:]:
        m_in = RE_INSTALL.search(doc)
        if not m_in:
            continue
        iname = m_in.group(1).strip()
        m_cv = RE_CURVER.search(doc)
        m_cp = RE_COMPVER.search(doc)
        cur_ver = pack_ver(m_cv.group(1)) if m_cv else 0
        compat_ver = pack_ver(m_cp.group(1)) if m_cp else 0x00010000

        reexports = []
        syms = []
        host_syms = []
        for sec_match in RE_SECTION.finditer(doc):
            sec_name = sec_match.group(1)
            sec_body = sec_match.group(2)
            for blk in RE_BLOCK_SPLIT.split(sec_body)[1:]:
                mt = RE_TARGETS.search(blk)
                hdr = mt.group(1) if mt else blk.split("\n", 1)[0]
                is_sim = bool(RE_ARM64_SIM.search(hdr))
                is_mac = bool(RE_ARM64_MAC.search(hdr))
                if not is_sim and not is_mac:
                    continue
                for lm in RE_LIST.finditer(blk):
                    kind = lm.group(1)
                    body = lm.group(2)
                    if sec_name == "reexported-libraries" and kind != "libraries":
                        continue
                    for q, u in RE_TOK.findall(body):
                        name = q.replace("''", "'") if q else u
                        name = name.strip()
                        if not name or name.startswith("$ld$"):
                            continue
                        if kind == "libraries":
                            if is_sim:
                                reexports.append(name)
                        else:
                            if kind == "objc-classes":
                                expanded = ("_OBJC_CLASS_$_" + name, "_OBJC_METACLASS_$_" + name)
                            elif kind == "objc-eh-types":
                                expanded = ("_OBJC_EHTYPE_$_" + name,)
                            elif kind == "objc-ivars":
                                expanded = ("_OBJC_IVAR_$_" + name,)
                            else:
                                expanded = (name,)
                            if is_sim:
                                syms.extend(expanded)
                            elif is_mac:
                                host_syms.extend(expanded)
        out.append((iname, cur_ver, compat_ver, reexports, syms, host_syms))
    return out


# Priority order for canonical public umbrella install names.
# Lower-level frameworks MUST precede umbrellas that re-export them (e.g. UIKit before SwiftUI,
# CoreFoundation before Foundation) so symbols resolve to their true defining public library.
PRIORITY_INAMES = [
    "/usr/lib/libSystem.B.dylib",
    "/usr/lib/libobjc.A.dylib",
    "/usr/lib/libc++.1.dylib",
    "/usr/lib/libz.1.dylib",
    "/usr/lib/libiconv.2.dylib",
    "/usr/lib/libsqlite3.dylib",
    "/usr/lib/swift/libswiftCore.dylib",
    "/usr/lib/swift/libswift_Concurrency.dylib",
    "/usr/lib/swift/libswift_StringProcessing.dylib",
    "/usr/lib/swift/libswift_Builtin_float.dylib",
    "/usr/lib/swift/libswiftObjectiveC.dylib",
    "/usr/lib/swift/libswiftCoreFoundation.dylib",
    "/usr/lib/swift/libswiftDispatch.dylib",
    "/usr/lib/swift/libswiftXPC.dylib",
    "/usr/lib/swift/libswiftos.dylib",
    "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation",
    "/System/Library/Frameworks/Security.framework/Security",
    "/System/Library/Frameworks/CFNetwork.framework/CFNetwork",
    "/System/Library/Frameworks/Foundation.framework/Foundation",
    "/System/Library/Frameworks/Combine.framework/Combine",
    "/System/Library/Frameworks/Observation.framework/Observation",
    "/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics",
    "/System/Library/Frameworks/CoreText.framework/CoreText",
    "/System/Library/Frameworks/ImageIO.framework/ImageIO",
    "/System/Library/Frameworks/CoreImage.framework/CoreImage",
    "/System/Library/Frameworks/Metal.framework/Metal",
    "/System/Library/Frameworks/QuartzCore.framework/QuartzCore",
    "/System/Library/Frameworks/CoreAudio.framework/CoreAudio",
    "/System/Library/Frameworks/CoreVideo.framework/CoreVideo",
    "/System/Library/Frameworks/CoreMedia.framework/CoreMedia",
    "/System/Library/Frameworks/AVFoundation.framework/AVFoundation",
    "/System/Library/Frameworks/CoreLocation.framework/CoreLocation",
    "/System/Library/Frameworks/UniformTypeIdentifiers.framework/UniformTypeIdentifiers",
    "/System/Library/Frameworks/UIKit.framework/UIKit",
    "/System/Library/Frameworks/SwiftUI.framework/SwiftUI",
]

# Private sub-libraries that should NOT become public root install names unless nothing else re-exports them.
SKIP_AS_ROOT_PREFIXES = (
    "/usr/lib/system/",
    "/System/Library/PrivateFrameworks/",
)
SKIP_AS_ROOT_EXACT = {
    "/System/Library/Frameworks/SwiftUICore.framework/SwiftUICore",
    "/System/Library/Frameworks/CoreTransferable.framework/CoreTransferable",
    "/System/Library/Frameworks/DeveloperToolsSupport.framework/DeveloperToolsSupport",
    "/usr/lib/swift/libswiftFoundation.dylib",
    "/usr/lib/swift/libswiftUIKit.dylib",
    "/usr/lib/swift/libswiftSwiftOnoneSupport.dylib",
}


def is_public_root(iname: str) -> bool:
    if iname in SKIP_AS_ROOT_EXACT:
        return False
    if any(iname.startswith(p) for p in SKIP_AS_ROOT_PREFIXES):
        return False
    # Prefer /System/Library/Frameworks/*, /usr/lib/*.dylib, /usr/lib/swift/*.dylib
    return True


def build_symmap(sdk: Path, out_path: Path, include_toolchain_dylibs: bool = False):
    t0 = time.perf_counter_ns()
    scan_files = []
    scan_files.extend(sorted((sdk / "usr/lib").glob("*.tbd")))
    scan_files.extend(sorted((sdk / "usr/lib/swift").glob("*.tbd")))
    fw_dir = sdk / "System/Library/Frameworks"
    if fw_dir.exists():
        for fw in sorted(fw_dir.glob("*.framework")):
            tbd = fw / (fw.stem + ".tbd")
            if tbd.exists():
                scan_files.append(tbd)
            else:
                scan_files.extend(sorted(fw.glob("*.tbd")))

    # Parse every TBD document into install_name -> [cur_ver, compat_ver, reexports, syms]
    by_iname = {}
    seen_paths = set()
    for p in scan_files:
        if p in seen_paths or not p.exists():
            continue
        seen_paths.add(p)
        try:
            text = p.read_text(errors="ignore")
        except OSError:
            continue
        for iname, cv, cpv, reex, syms, host_syms in parse_tbd_docs(text):
            if iname in by_iname:
                entry = by_iname[iname]
                if entry[0] == 0 and cv:
                    entry[0] = cv
                entry[2].extend(reex)
                entry[3].extend(syms)
                entry[4].extend(host_syms)
            else:
                by_iname[iname] = [cv, cpv, reex, syms, host_syms]

    # Optional: toolchain swift runtime dylibs (only if requested)
    if include_toolchain_dylibs:
        dev = Path(subprocess.check_output(["xcode-select", "-p"], text=True).strip())
        tc_dir = dev / "Toolchains/XcodeDefault.xctoolchain/usr/lib/swift/iphonesimulator"
        if tc_dir.exists():
            for dylib in sorted(tc_dir.glob("*.dylib")):
                iname = f"@rpath/{dylib.name}"
                if iname in by_iname:
                    continue
                try:
                    nm_out = subprocess.check_output(
                        ["nm", "-arch", "arm64", "-gU", "-j", str(dylib)],
                        text=True,
                        stderr=subprocess.DEVNULL,
                    )
                    syms = [line.strip() for line in nm_out.splitlines() if line.strip()]
                    if syms:
                        by_iname[iname] = [0, 0, [], syms, []]
                except Exception:
                    pass

    # Build ordered list of root public install names
    ordered_roots = []
    added_roots = set()
    for iname in PRIORITY_INAMES:
        if iname in by_iname and iname not in added_roots:
            ordered_roots.append(iname)
            added_roots.add(iname)
    # Remaining public frameworks & usr/lib/swift & usr/lib
    for iname in sorted(by_iname.keys()):
        if iname not in added_roots and is_public_root(iname):
            ordered_roots.append(iname)
            added_roots.add(iname)
    # Finally anything left (so SwiftUICore/etc. only catch symbols not re-exported by a public root)
    for iname in sorted(by_iname.keys()):
        if iname not in added_roots:
            ordered_roots.append(iname)
            added_roots.add(iname)

    # For each root, DFS reexports and assign unmapped symbols to that root's dylib index
    dylib_list = []  # (iname, cur_ver, compat_ver)
    sym_to_idx = {}
    for root_iname in ordered_roots:
        cv, cpv, _, _, _ = by_iname[root_iname]
        didx = len(dylib_list)
        if didx >= 65535:
            break
        dylib_list.append((root_iname, cv, cpv))
        visited = set()
        stack = [(root_iname, False)]
        while stack:
            cur, via_reexport = stack.pop()
            if cur in visited or cur not in by_iname:
                continue
            visited.add(cur)
            _, _, reex, syms, host_syms = by_iname[cur]
            use_syms = syms if (syms or not via_reexport) else host_syms
            for s in use_syms:
                if s not in sym_to_idx:
                    sym_to_idx[s] = didx
            for r in reex:
                if r not in visited:
                    stack.append((r, True))

    # Prune dylibs that didn't end up owning any symbols (keeps table super compact)
    used_counts = [0] * len(dylib_list)
    for didx in sym_to_idx.values():
        used_counts[didx] += 1
    remap = {}
    compact_dylibs = []
    for old_idx, dinfo in enumerate(dylib_list):
        if used_counts[old_idx] > 0:
            remap[old_idx] = len(compact_dylibs)
            compact_dylibs.append(dinfo)

    # Build string arena & prebuilt FNV-1a open-addressing hash table
    strtab = bytearray(b"\x00")
    dylib_records = bytearray()
    for iname, cv, cpv in compact_dylibs:
        b = iname.encode("utf-8") + b"\x00"
        off = len(strtab)
        strtab += b
        dylib_records += struct.pack("<III", off, cv, cpv)

    nsyms = len(sym_to_idx)
    ht_cap = 1
    while ht_cap < nsyms * 2:
        ht_cap <<= 1
    ht_mask = ht_cap - 1
    # Initialize slots to (0xFFFFFFFF, 0, 0)
    ht = bytearray(b"\xFF\xFF\xFF\xFF\x00\x00\x00\x00" * ht_cap)
    pack_slot = struct.Struct("<IHH").pack_into
    unpack_off = struct.Struct("<I").unpack_from

    for sym, old_idx in sym_to_idx.items():
        b = sym.encode("utf-8")
        if len(b) > 65534:
            continue
        soff = len(strtab)
        strtab += b + b"\x00"
        h = fnv1a_64(b)
        slot = h & ht_mask
        h16 = (h >> 48) & 0xFFFF
        new_idx = remap[old_idx]
        while unpack_off(ht, slot * 8)[0] != 0xFFFFFFFF:
            slot = (slot + 1) & ht_mask
        pack_slot(ht, slot * 8, soff, new_idx, h16)

    # Assemble final file aligned to 8 bytes
    dylibs_off = 32
    ht_off = (dylibs_off + len(dylib_records) + 7) & ~7
    strtab_off = (ht_off + len(ht) + 7) & ~7

    header = struct.pack(
        "<4sIIIIIII",
        b"RSM2",
        2,
        len(compact_dylibs),
        nsyms,
        ht_cap,
        dylibs_off,
        ht_off,
        strtab_off,
    )
    out = bytearray(strtab_off + len(strtab))
    out[0:32] = header
    out[dylibs_off : dylibs_off + len(dylib_records)] = dylib_records
    out[ht_off : ht_off + len(ht)] = ht
    out[strtab_off : strtab_off + len(strtab)] = strtab

    out_path.write_bytes(out)
    ms = (time.perf_counter_ns() - t0) / 1e6
    print(
        f"[OK] Built {out_path.name}: {ms:.1f} ms, {len(out)/1e6:.2f} MB, "
        f"{len(scan_files)} TBDs scanned, {len(compact_dylibs)} dylibs, "
        f"{nsyms:,} symbols, ht_cap={ht_cap:,}"
    )


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sdk", default="iphonesimulator", help="SDK name (default: iphonesimulator)")
    ap.add_argument("-o", "--output", default=str(HERE / "ios_sim_symmap.bin"))
    ap.add_argument("--include-toolchain-dylibs", action="store_true")
    args = ap.parse_args()

    sdk = Path(subprocess.check_output(["xcrun", "--sdk", args.sdk, "--show-sdk-path"], text=True).strip())
    sdk_ver = subprocess.check_output(["xcrun", "--sdk", args.sdk, "--show-sdk-version"], text=True).strip()
    print(f"Building symmap from {args.sdk} SDK {sdk_ver}: {sdk}")
    build_symmap(sdk, Path(args.output), include_toolchain_dylibs=args.include_toolchain_dylibs)


if __name__ == "__main__":
    main()
