#!/usr/bin/env python3
"""Build prebuilt mmap'd iOS Simulator Swift SDK interface table (ios_sim_swift_sdk.bin).

Emits RSWK1 little-endian binary format matching sdk_swift.h:
  - Header (112 bytes)
  - Module table (32 bytes each) + re-export uint32 table
  - Type table (48 bytes each)
  - Member table (40 bytes each, sorted contiguously by (type_idx, name))
  - Free function table (36 bytes each, sorted contiguously by (mod_idx, name))
  - Verified Swift 6.4.4 ABI table (20 bytes each)
  - FNV-1a 64-bit open-addressing hash tables for O(1) lookup:
      type_ht   : (mod_name, full_name) -> type_idx
      member_ht : (type_idx, member_name) -> (start, count)
      func_ht   : (mod_name, func_name) -> (start, count)
      abi_ht    : key_str -> abi_idx
  - Interned NUL-terminated UTF-8 string arena (byte 0 = 0x00)
"""
from __future__ import annotations

import argparse
import mmap
import re
import struct
import subprocess
import time
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Set, Tuple

HERE = Path(__file__).resolve().parent
DEFAULT_OUT = HERE / "ios_sim_swift_sdk.bin"
DEFAULT_SYMMAP = HERE.parent.parent / "rapid-ld" / "ios_sim_symmap.bin"

CORE_MODULES = [
    "Swift",
    "SwiftOnoneSupport",
    "_Concurrency",
    "Dispatch",
    "CoreFoundation",
    "CoreGraphics",
    "Observation",
    "UniformTypeIdentifiers",
    "Foundation",
    "Combine",
    "SwiftUICore",
    "SwiftUI",
    "UIKit",
]

# Type kinds (must match sdk_swift.h)
TYPE_STRUCT = 1
TYPE_ENUM = 2
TYPE_CLASS = 3
TYPE_PROTOCOL = 4
TYPE_TYPEALIAS = 5
TYPE_ACTOR = 6

TYPE_KIND_MAP = {
    "struct": TYPE_STRUCT,
    "enum": TYPE_ENUM,
    "class": TYPE_CLASS,
    "protocol": TYPE_PROTOCOL,
    "typealias": TYPE_TYPEALIAS,
    "actor": TYPE_ACTOR,
}

# Type flags
TFLAG_FROZEN = 1 << 0
TFLAG_GENERIC = 1 << 1
TFLAG_MAIN_ACTOR = 1 << 2
TFLAG_PROPERTY_WRAPPER = 1 << 3
TFLAG_OBJC = 1 << 4
TFLAG_SENDABLE = 1 << 5
TFLAG_NONCOPYABLE = 1 << 6
TFLAG_HAS_ORIG_MOD = 1 << 7
TFLAG_FINAL = 1 << 8
TFLAG_OPEN = 1 << 9

# Member kinds
MEM_INIT = 1
MEM_FUNC = 2
MEM_VAR = 3
MEM_LET = 4
MEM_SUBSCRIPT = 5
MEM_CASE = 6
MEM_TYPEALIAS = 7
MEM_OPERATOR = 8

# Member flags
MFLAG_STATIC = 1 << 0
MFLAG_MUTATING = 1 << 1
MFLAG_THROWING = 1 << 2
MFLAG_ASYNC = 1 << 3
MFLAG_INLINABLE = 1 << 4
MFLAG_MAIN_ACTOR = 1 << 5
MFLAG_DISFAVORED = 1 << 6
MFLAG_NONMUTATING_SET = 1 << 7
MFLAG_HAS_SETTER = 1 << 8
MFLAG_OPTIONAL_INIT = 1 << 9
MFLAG_CLASS_MEMBER = 1 << 10
MFLAG_RETHROWS = 1 << 11

# ABI kinds
ABI_NOMINAL = 1
ABI_DESCRIPTOR = 2
ABI_ACCESSOR = 3
ABI_INIT = 4
ABI_FUNC = 5
ABI_GETTER = 6
ABI_SETTER = 7
ABI_PROTO_DESC = 8
ABI_PROTO_WITNESS = 9
ABI_CONFORMANCE = 10
ABI_METHOD_DESC = 11
ABI_DISPATCH_THUNK = 12
ABI_OPAQUE_DESC = 13
ABI_PROTO_BASE = 14
ABI_ASSOC_TYPE = 15

EMPTY_SLOT = 0xFFFFFFFF

# Verified key Swift / SwiftUI / CoreGraphics ABI entries to cross-check against ios_sim_symmap.bin
CURATED_ABI_ENTRIES: List[Tuple[str, str, int]] = [
    # SwiftUI.Text
    ("SwiftUI.Text.init", "_$s7SwiftUI4TextVyACxcSyRzlufC", ABI_INIT),
    ("SwiftUI.Text.init(_:)", "_$s7SwiftUI4TextVyACxcSyRzlufC", ABI_INIT),
    ("SwiftUI.Text.init(verbatim:)", "_$s7SwiftUI4TextV8verbatimACSS_tcfC", ABI_INIT),
    ("SwiftUI.Text.init(_:tableName:bundle:comment:)", "_$s7SwiftUI4TextV_9tableName6bundle7commentAcA18LocalizedStringKeyV_SSSgSo8NSBundleCSgs06StaticI0VSgtcfC", ABI_INIT),
    ("SwiftUI.Text.init(attributed:)", "_$s7SwiftUI4TextVyAC10Foundation16AttributedStringVcfC", ABI_INIT),
    ("SwiftUI.Text.metadata", "_$s7SwiftUI4TextVN", ABI_NOMINAL),
    ("SwiftUI.Text.descriptor", "_$s7SwiftUI4TextVMn", ABI_DESCRIPTOR),
    ("SwiftUI.Text.accessor", "_$s7SwiftUI4TextVMa", ABI_ACCESSOR),
    ("SwiftUI.Text.View.conformance", "_$s7SwiftUI4TextVAA4ViewAAMc", ABI_CONFORMANCE),
    ("SwiftUI.Text.View.witness", "_$s7SwiftUI4TextVAA4ViewAAWP", ABI_PROTO_WITNESS),
    # SwiftUI.Button
    ("SwiftUI.Button.init", "_$s7SwiftUI6ButtonV6action5labelACyxGyyc_xyXEtcfC", ABI_INIT),
    ("SwiftUI.Button.init(action:label:)", "_$s7SwiftUI6ButtonV6action5labelACyxGyyc_xyXEtcfC", ABI_INIT),
    ("SwiftUI.Button.init(_:action:)", "_$s7SwiftUI6ButtonVA2A4TextVRszrlE_6actionACyAEGAA18LocalizedStringKeyV_yyctcfC", ABI_INIT),
    ("SwiftUI.Button.init(string:action:)", "_$s7SwiftUI6ButtonVA2A4TextVRszrlE_6actionACyAEGqd___yyctcSyRd__lufC", ABI_INIT),
    ("SwiftUI.Button.init(role:action:label:)", "_$s7SwiftUI6ButtonV4role6action5labelACyxGAA0C4RoleVSg_yycxyXEtcfC", ABI_INIT),
    ("SwiftUI.Button.body.get", "_$s7SwiftUI6ButtonV4bodyQrvg", ABI_GETTER),
    ("SwiftUI.Button.body.opaque", "_$s7SwiftUI6ButtonV4bodyQrvpQOMQ", ABI_OPAQUE_DESC),
    ("SwiftUI.Button.descriptor", "_$s7SwiftUI6ButtonVMn", ABI_DESCRIPTOR),
    ("SwiftUI.Button.accessor", "_$s7SwiftUI6ButtonVMa", ABI_ACCESSOR),
    ("SwiftUI.Button.View.conformance", "_$s7SwiftUI6ButtonVyxGAA4ViewAAMc", ABI_CONFORMANCE),
    ("SwiftUI.Button.View.witness", "_$s7SwiftUI6ButtonVyxGAA4ViewAAWP", ABI_PROTO_WITNESS),
    # SwiftUI.VStack
    ("SwiftUI.VStack.init", "_$s7SwiftUI6VStackV9alignment7spacing7contentACyxGAA19HorizontalAlignmentV_12CoreGraphics7CGFloatVSgxyXEtcfC", ABI_INIT),
    ("SwiftUI.VStack.init(alignment:spacing:content:)", "_$s7SwiftUI6VStackV9alignment7spacing7contentACyxGAA19HorizontalAlignmentV_12CoreGraphics7CGFloatVSgxyXEtcfC", ABI_INIT),
    ("SwiftUI.VStack.descriptor", "_$s7SwiftUI6VStackVMn", ABI_DESCRIPTOR),
    ("SwiftUI.VStack.accessor", "_$s7SwiftUI6VStackVMa", ABI_ACCESSOR),
    ("SwiftUI.VStack.View.conformance", "_$s7SwiftUI6VStackVyxGAA4ViewAAMc", ABI_CONFORMANCE),
    ("SwiftUI.VStack.View.witness", "_$s7SwiftUI6VStackVyxGAA4ViewAAWP", ABI_PROTO_WITNESS),
    # SwiftUI.WindowGroup
    ("SwiftUI.WindowGroup.init", "_$s7SwiftUI11WindowGroupV7contentACyxGxyXE_tcfC", ABI_INIT),
    ("SwiftUI.WindowGroup.init(content:)", "_$s7SwiftUI11WindowGroupV7contentACyxGxyXE_tcfC", ABI_INIT),
    ("SwiftUI.WindowGroup.init(id:content:)", "_$s7SwiftUI11WindowGroupV2id7contentACyxGSS_xyXEtcfC", ABI_INIT),
    ("SwiftUI.WindowGroup.body.get", "_$s7SwiftUI11WindowGroupV4bodyQrvg", ABI_GETTER),
    ("SwiftUI.WindowGroup.descriptor", "_$s7SwiftUI11WindowGroupVMn", ABI_DESCRIPTOR),
    ("SwiftUI.WindowGroup.accessor", "_$s7SwiftUI11WindowGroupVMa", ABI_ACCESSOR),
    ("SwiftUI.WindowGroup.Scene.conformance", "_$s7SwiftUI11WindowGroupVyxGAA5SceneAAMc", ABI_CONFORMANCE),
    ("SwiftUI.WindowGroup.Scene.witness", "_$s7SwiftUI11WindowGroupVyxGAA5SceneAAWP", ABI_PROTO_WITNESS),
    # SwiftUI.State
    ("SwiftUI.State.init", "_$s7SwiftUI5StateV12wrappedValueACyxGx_tcfC", ABI_INIT),
    ("SwiftUI.State.init(wrappedValue:)", "_$s7SwiftUI5StateV12wrappedValueACyxGx_tcfC", ABI_INIT),
    ("SwiftUI.State.wrappedValue.get", "_$s7SwiftUI5StateV12wrappedValuexvg", ABI_GETTER),
    ("SwiftUI.State.wrappedValue.set", "_$s7SwiftUI5StateV12wrappedValuexvs", ABI_SETTER),
    ("SwiftUI.State.wrappedValue.modify", "_$s7SwiftUI5StateV12wrappedValuexvM", ABI_ACCESSOR),
    ("SwiftUI.State.projectedValue.get", "_$s7SwiftUI5StateV14projectedValueAA7BindingVyxGvg", ABI_GETTER),
    ("SwiftUI.State.descriptor", "_$s7SwiftUI5StateVMn", ABI_DESCRIPTOR),
    ("SwiftUI.State.accessor", "_$s7SwiftUI5StateVMa", ABI_ACCESSOR),
    # SwiftUI.View
    ("SwiftUI.View.descriptor", "_$s7SwiftUI4ViewMp", ABI_PROTO_DESC),
    ("SwiftUI.View.base", "_$s7SwiftUI4ViewTL", ABI_PROTO_BASE),
    ("SwiftUI.View.Body", "_$s7SwiftUI4ViewP4BodyAC_AaBTn", ABI_ASSOC_TYPE),
    ("SwiftUI.View.body.thunk", "_$s7SwiftUI4ViewP4body4BodyQzvgTj", ABI_DISPATCH_THUNK),
    ("SwiftUI.View.body.desc", "_$s7SwiftUI4ViewP4body4BodyQzvgTq", ABI_METHOD_DESC),
    # SwiftUI.App
    ("SwiftUI.App.descriptor", "_$s7SwiftUI3AppMp", ABI_PROTO_DESC),
    ("SwiftUI.App.base", "_$s7SwiftUI3AppTL", ABI_PROTO_BASE),
    ("SwiftUI.App.Body", "_$s7SwiftUI3AppP4BodyAC_AA5SceneTn", ABI_ASSOC_TYPE),
    ("SwiftUI.App.body.thunk", "_$s7SwiftUI3AppP4body4BodyQzvgTj", ABI_DISPATCH_THUNK),
    ("SwiftUI.App.body.desc", "_$s7SwiftUI3AppP4body4BodyQzvgTq", ABI_METHOD_DESC),
    ("SwiftUI.App.main", "_$s7SwiftUI3AppPAAE4mainyyFZ", ABI_FUNC),
    ("SwiftUI.App.init.desc", "_$s7SwiftUI3AppPxycfCTq", ABI_METHOD_DESC),
    ("SwiftUI.App.init.thunk", "_$s7SwiftUI3AppPxycfCTj", ABI_DISPATCH_THUNK),
    # Swift.String
    ("Swift.String.metadata", "_$sSSN", ABI_NOMINAL),
    ("Swift.String.descriptor", "_$sSSMn", ABI_DESCRIPTOR),
    ("Swift.String.accessor", "_$sSSMa", ABI_ACCESSOR),
    ("Swift.String.init(builtinLiteral:)", "_$sSS21_builtinStringLiteral17utf8CodeUnitCount7isASCIISSBp_BwBi1_tcfC", ABI_INIT),
    ("Swift.String.init(describing:)", "_$sSS10describingSSx_tclufC", ABI_INIT),
    ("Swift.String.append", "_$sSS6appendyySSF", ABI_FUNC),
    # Swift.Int
    ("Swift.Int.metadata", "_$sSiN", ABI_NOMINAL),
    ("Swift.Int.descriptor", "_$sSiMn", ABI_DESCRIPTOR),
    ("Swift.Int.accessor", "_$sSiMa", ABI_ACCESSOR),
    ("Swift.Int.init(builtinIntegerLiteral:)", "_$sSi22_builtinIntegerLiteralSiBI_tcfC", ABI_INIT),
    # CoreGraphics.CGFloat
    ("CoreGraphics.CGFloat.metadata", "_$s12CoreGraphics7CGFloatVN", ABI_NOMINAL),
    ("CoreGraphics.CGFloat.descriptor", "_$s12CoreGraphics7CGFloatVMn", ABI_DESCRIPTOR),
    ("CoreGraphics.CGFloat.accessor", "_$s12CoreGraphics7CGFloatVMa", ABI_ACCESSOR),
    ("CoreGraphics.CGFloat.init(floatLiteral:)", "_$s12CoreGraphics7CGFloatV12floatLiteralACSd_tcfC", ABI_INIT),
    ("CoreGraphics.CGFloat.init(integerLiteral:)", "_$s12CoreGraphics7CGFloatV14integerLiteralACSi_tcfC", ABI_INIT),
]


def fnv1a_bytes(data: bytes, h: int = 14695981039346656037) -> int:
    for b in data:
        h ^= b
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def hash_str(s: str) -> int:
    return fnv1a_bytes(s.encode("utf-8"))


def hash_mod_name(mod: str, name: str) -> int:
    h = fnv1a_bytes(mod.encode("utf-8"))
    h = fnv1a_bytes(b"\x00", h)
    return fnv1a_bytes(name.encode("utf-8"), h)


def hash_type_member(type_idx: int, member_name: str) -> int:
    h = fnv1a_bytes(struct.pack("<I", type_idx))
    h = fnv1a_bytes(b"\x00", h)
    return fnv1a_bytes(member_name.encode("utf-8"), h)


def next_pow2(n: int) -> int:
    cap = 16
    while cap < n * 2:
        cap <<= 1
    return cap


def align_up(v: int, align: int = 8) -> int:
    return (v + align - 1) & ~(align - 1)


class StrTab:
    def __init__(self) -> None:
        self.buf = bytearray(b"\x00")
        self.map: Dict[str, int] = {"": 0}

    def intern(self, s: str) -> int:
        if not s:
            return 0
        off = self.map.get(s)
        if off is not None:
            return off
        off = len(self.buf)
        self.buf.extend(s.encode("utf-8"))
        self.buf.append(0)
        self.map[s] = off
        return off


@dataclass
class TypeRec:
    mod: str
    name: str
    full_name: str
    kind: int
    flags: int = 0
    orig_mod: str = ""
    generic_params: str = ""
    conformances: List[str] = field(default_factory=list)
    underlying_type: str = ""
    avail_ios: str = ""
    members: List["MemberRec"] = field(default_factory=list)
    _member_dedup: Set[Tuple] = field(default_factory=set)

    def add_conformance(self, c: str) -> None:
        c = c.strip()
        if not c or c.startswith("~") or c.startswith("@"):
            return
        if c not in self.conformances:
            self.conformances.append(c)

    def add_member(self, m: "MemberRec") -> None:
        key = (m.name, m.kind, m.flags & (MFLAG_STATIC | MFLAG_CLASS_MEMBER), m.param_labels, m.param_types, m.return_type)
        if key in self._member_dedup:
            return
        self._member_dedup.add(key)
        self.members.append(m)


@dataclass
class MemberRec:
    mod: str
    name: str
    kind: int
    flags: int = 0
    param_labels: str = ""
    param_types: str = ""
    return_type: str = ""
    generic_params: str = ""
    avail_ios: str = ""


@dataclass
class FuncRec:
    mod: str
    name: str
    flags: int = 0
    param_labels: str = ""
    param_types: str = ""
    return_type: str = ""
    generic_params: str = ""
    avail_ios: str = ""
    mangled_sym: str = ""


@dataclass
class ModuleRec:
    name: str
    reexports: List[str] = field(default_factory=list)


RE_MOD_SELECTOR = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)::")
RE_EXPORTED_IMPORT = re.compile(r"^\s*@_exported\s+(?:public\s+)?import\s+([A-Za-z_][A-Za-z0-9_]*)")
RE_AVAIL_IOS = re.compile(r"iOS\s+(\d+(?:\.\d+)*)")
RE_ORIG_DEF = re.compile(r'@_originallyDefinedIn\s*\(\s*module\s*:\s*"([^"]+)"([^)]*)\)')
RE_TYPE_DECL = re.compile(
    r"\b(?:(open|public|internal|package|fileprivate|private)\s+)?(struct|enum|class|protocol|actor|typealias)\s+"
    r"(`?[A-Za-z_][A-Za-z0-9_]*`?)\s*"
)
RE_EXT_DECL = re.compile(r"^\s*extension\s+([A-Za-z_][A-Za-z0-9_.]*)")
RE_INIT_DECL = re.compile(r"\binit([?!])?\s*(<[^>]*>)?\s*\(")
RE_FUNC_DECL = re.compile(
    r"\bfunc\s+(`?[A-Za-z_][A-Za-z0-9_]*`?|[^\s<(]+)\s*"
)
RE_VAR_DECL = re.compile(
    r"\b(var|let)\s+(`?[A-Za-z_][A-Za-z0-9_]*`?)\s*:\s*(.+)$"
)
RE_SUBSCRIPT_DECL = re.compile(r"\bsubscript\s*(<[^>]*>)?\s*\(")
RE_CASE_DECL = re.compile(r"^\s*(?:indirect\s+)?case\s+(.+)$")
RE_OBJC_INTERFACE = re.compile(r"^\s*@interface\s+([A-Za-z_][A-Za-z0-9_]*)\s*(?::\s*([A-Za-z_][A-Za-z0-9_]*))?(?:\s*<([^>]+)>)?" )
RE_OBJC_PROTOCOL = re.compile(r"^\s*@protocol\s+([A-Za-z_][A-Za-z0-9_]*)(?:\s*<([^>]+)>)?" )
RE_C_TYPEDEF_SCALAR = re.compile(r"^\s*typedef\s+[A-Za-z0-9_\s\*]+\s+(CG[A-Za-z0-9_]+|CF[A-Za-z0-9_]+)\s*;")
RE_C_STRUCT = re.compile(r"^\s*struct\s+(CG[A-Za-z0-9_]+)\s*\{")
RE_C_ENUM = re.compile(r"^\s*typedef\s+(?:CF_ENUM|CF_OPTIONS|NS_ENUM|NS_OPTIONS)\s*\([^,]+,\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)")


def norm_selectors(s: str) -> str:
    return RE_MOD_SELECTOR.sub(r"\1.", s)


def strip_backticks(s: str) -> str:
    return s.strip("`")


def extract_balanced(text: str, start: int, open_ch: str, close_ch: str) -> Tuple[str, int]:
    """Return substring inside balanced delimiters starting at text[start] == open_ch."""
    if start >= len(text) or text[start] != open_ch:
        return "", start
    depth = 0
    i = start
    n = len(text)
    while i < n:
        c = text[i]
        if c == open_ch:
            depth += 1
        elif c == close_ch:
            depth -= 1
            if depth == 0:
                return text[start + 1:i], i + 1
        i += 1
    return text[start + 1:], n


def split_top_level(s: str, sep: str = ",") -> List[str]:
    parts: List[str] = []
    depth = 0
    cur: List[str] = []
    for c in s:
        if c in "(<[{":
            depth += 1
        elif c in ")>]}":
            if depth > 0:
                depth -= 1
        elif c == sep and depth == 0:
            parts.append("".join(cur).strip())
            cur = []
            continue
        cur.append(c)
    tail = "".join(cur).strip()
    if tail:
        parts.append(tail)
    return parts


def parse_params(params_str: str) -> Tuple[str, str]:
    """Parse Swift parameter list into (colon-joined labels, semicolon-joined types)."""
    if not params_str.strip():
        return "", ""
    labels: List[str] = []
    types: List[str] = []
    for p in split_top_level(params_str, ","):
        p = p.strip()
        if not p:
            continue
        # Strip leading parameter attributes (@ContentBuilder, @autoclosure, etc.)
        _, p = strip_attributes_prefix(p)
        if not p:
            continue
        # Strip default value outside nested delimiters
        depth = 0
        eq_pos = -1
        for i, c in enumerate(p):
            if c in "(<[{":
                depth += 1
            elif c in ")>]}":
                if depth > 0:
                    depth -= 1
            elif c == "=" and depth == 0:
                eq_pos = i
                break
        if eq_pos != -1:
            p = p[:eq_pos].strip()
        # Split on first top-level ':'
        depth = 0
        col_pos = -1
        for i, c in enumerate(p):
            if c in "(<[{":
                depth += 1
            elif c in ")>]}":
                if depth > 0:
                    depth -= 1
            elif c == ":" and depth == 0:
                col_pos = i
                break
        if col_pos == -1:
            continue
        lhs = p[:col_pos].strip().split()
        label = strip_backticks(lhs[0]) if lhs else "_"
        rhs = p[col_pos + 1:].strip()
        labels.append(label + ":")
        types.append(rhs)
    return "".join(labels), ";".join(types)


def strip_attributes_prefix(line: str) -> Tuple[str, str]:
    """Strip leading @attr(...) tokens from a declaration line. Returns (attrs_text, rest)."""
    attrs = []
    i = 0
    n = len(line)
    while i < n:
        while i < n and line[i].isspace():
            i += 1
        if i < n and line[i] == "@":
            start = i
            i += 1
            while i < n and (line[i].isalnum() or line[i] in "_."):
                i += 1
            if i < n and line[i] == "(":
                _, i = extract_balanced(line, i, "(", ")")
            attrs.append(line[start:i])
        else:
            break
    return " ".join(attrs), line[i:].strip()


def extract_avail_ios(attr_text: str) -> str:
    # Prefer @available(iOS ...) entries
    for m in re.finditer(r"@available\s*\(([^)]+)\)", attr_text):
        body = m.group(1)
        mi = RE_AVAIL_IOS.search(body)
        if mi:
            return mi.group(1)
    return ""


def extract_orig_mod(attr_text: str) -> str:
    best = ""
    for m in RE_ORIG_DEF.finditer(attr_text):
        mod, rest = m.group(1), m.group(2)
        if "iOS" in rest or ("macOS" not in rest and "tvOS" not in rest and "watchOS" not in rest):
            return mod
        if not best:
            best = mod
    return best


def eval_if_cond(cond: str) -> Optional[bool]:
    """Conservative evaluator for arm64-apple-ios-simulator Swift 6.4.4 #if guards."""
    c = cond.strip()
    if c == "false":
        return False
    if c == "true":
        return True
    # Explicitly exclude non-iOS-simulator platforms/archs
    for bad in (
        "os(macOS)", "os(Linux)", "os(Windows)", "os(tvOS)", "os(watchOS)",
        "os(visionOS)", "os(FreeBSD)", "os(Android)", "os(WASI)",
        "arch(x86_64)", "arch(i386)", "arch(arm)", "arch(wasm32)",
    ):
        if bad in c and "||" not in c:
            return False
    if re.search(r"\bcompiler\s*\(<\s*(?:[0-5]\.|6\.[0-3])\)", c) and "||" not in c:
        return False
    if re.search(r"\bswift\s*\(<\s*(?:[0-4]\.|5\.[0-9])\)", c) and "||" not in c:
        return False
    return None  # unknown -> take first valid branch, skip later #else/#elseif


def count_braces_delta(line: str) -> int:
    """Count net { minus } outside string literals and line comments."""
    delta = 0
    in_str = False
    esc = False
    i = 0
    n = len(line)
    while i < n:
        c = line[i]
        if in_str:
            if esc:
                esc = False
            elif c == "\\":
                esc = True
            elif c == '"':
                in_str = False
        else:
            if c == "/" and i + 1 < n and line[i + 1] == "/":
                break
            if c == '"':
                in_str = True
            elif c == "{":
                delta += 1
            elif c == "}":
                delta -= 1
        i += 1
    return delta


class SdkBuilder:
    def __init__(self, sdk_path: Path, sdk_ver: str, swift_ver: str) -> None:
        self.sdk_path = sdk_path
        self.sdk_ver = sdk_ver
        self.swift_ver = swift_ver
        self.modules: Dict[str, ModuleRec] = {}
        self.types: Dict[Tuple[str, str], TypeRec] = {}
        self.funcs: List[FuncRec] = []
        self._func_dedup: Set[Tuple] = set()

    def ensure_module(self, name: str) -> ModuleRec:
        m = self.modules.get(name)
        if m is None:
            m = ModuleRec(name=name)
            self.modules[name] = m
        return m

    def get_or_create_type(self, mod: str, full_name: str, kind: int = TYPE_STRUCT,
                           flags: int = 0, orig_mod: str = "") -> TypeRec:
        key = (mod, full_name)
        t = self.types.get(key)
        if t is None:
            short = full_name.rsplit(".", 1)[-1]
            t = TypeRec(mod=mod, name=short, full_name=full_name, kind=kind,
                        flags=flags, orig_mod=orig_mod)
            self.types[key] = t
        else:
            if kind and t.kind == TYPE_STRUCT and kind != TYPE_STRUCT:
                t.kind = kind
            t.flags |= flags
            if orig_mod and not t.orig_mod:
                t.orig_mod = orig_mod
        return t

    def resolve_extension_target(self, cur_mod: str, raw_target: str) -> Tuple[str, str]:
        """Resolve extension target like 'SwiftUICore.View' or 'UIView' to (mod, full_name)."""
        target = norm_selectors(raw_target.strip())
        parts = target.split(".")
        # If first component is a known loaded module, strip it as module qualifier
        if len(parts) >= 2 and parts[0] in self.modules:
            return parts[0], ".".join(parts[1:])
        # Otherwise check cur_mod then its re-exports
        if (cur_mod, target) in self.types:
            return cur_mod, target
        m = self.modules.get(cur_mod)
        if m:
            for rx in m.reexports:
                if (rx, target) in self.types:
                    return rx, target
        # External or ObjC type not yet declared: attach under cur_mod
        if len(parts) >= 2 and parts[0] in CORE_MODULES:
            return parts[0], ".".join(parts[1:])
        return cur_mod, target

    def add_func(self, f: FuncRec) -> None:
        key = (f.mod, f.name, f.param_labels, f.param_types, f.return_type)
        if key in self._func_dedup:
            return
        self._func_dedup.add(key)
        self.funcs.append(f)

    def harvest_c_objc_headers(self) -> None:
        """Harvest key C/ObjC types from CoreFoundation/CoreGraphics/UIKit headers."""
        cf_cg = self.sdk_path / "System/Library/Frameworks/CoreFoundation.framework/Headers/CFCGTypes.h"
        if cf_cg.is_file():
            self.ensure_module("CoreFoundation")
            self.ensure_module("CoreGraphics")
            text = cf_cg.read_text(errors="replace")
            for line in text.splitlines():
                m = RE_C_TYPEDEF_SCALAR.match(line)
                if m:
                    name = m.group(1)
                    if name == "CGFloat":
                        t = self.get_or_create_type("CoreFoundation", "CGFloat", TYPE_STRUCT, TFLAG_FROZEN, orig_mod="CoreGraphics")
                        t.avail_ios = "2.0"
                    else:
                        self.get_or_create_type("CoreFoundation", name, TYPE_STRUCT, TFLAG_FROZEN)
                ms = RE_C_STRUCT.match(line)
                if ms:
                    name = ms.group(1)
                    self.get_or_create_type("CoreFoundation", name, TYPE_STRUCT, TFLAG_FROZEN)

        cg_headers = self.sdk_path / "System/Library/Frameworks/CoreGraphics.framework/Headers"
        if cg_headers.is_dir():
            for hdr in sorted(cg_headers.glob("CG*.h")):
                for line in hdr.read_text(errors="replace").splitlines():
                    m = RE_C_TYPEDEF_SCALAR.match(line)
                    if m:
                        if ("CoreFoundation", m.group(1)) not in self.types:
                            self.get_or_create_type("CoreGraphics", m.group(1), TYPE_STRUCT, 0)
                    ms = RE_C_STRUCT.match(line)
                    if ms:
                        if ("CoreFoundation", ms.group(1)) not in self.types:
                            self.get_or_create_type("CoreGraphics", ms.group(1), TYPE_STRUCT, 0)
                    me = RE_C_ENUM.match(line)
                    if me:
                        self.get_or_create_type("CoreGraphics", me.group(1), TYPE_ENUM, 0)

        uikit_headers = self.sdk_path / "System/Library/Frameworks/UIKit.framework/Headers"
        if uikit_headers.is_dir():
            self.ensure_module("UIKit")
            for hdr in sorted(uikit_headers.glob("UI*.h")):
                for line in hdr.read_text(errors="replace").splitlines():
                    mi = RE_OBJC_INTERFACE.match(line)
                    if mi:
                        cls_name, super_name, protos = mi.group(1), mi.group(2), mi.group(3)
                        if "(" in line[:mi.end() + 4]:
                            continue  # skip ObjC categories
                        t = self.get_or_create_type("UIKit", cls_name, TYPE_CLASS, TFLAG_OBJC)
                        if super_name:
                            t.add_conformance(super_name)
                        if protos:
                            for p in protos.split(","):
                                t.add_conformance(p.strip())
                        continue
                    mp = RE_OBJC_PROTOCOL.match(line)
                    if mp:
                        pname, protos = mp.group(1), mp.group(2)
                        if line.rstrip().endswith(";"):
                            continue  # forward decl
                        t = self.get_or_create_type("UIKit", pname, TYPE_PROTOCOL, TFLAG_OBJC)
                        if protos:
                            for p in protos.split(","):
                                t.add_conformance(p.strip())
                        continue
                    me = RE_C_ENUM.match(line)
                    if me:
                        self.get_or_create_type("UIKit", me.group(1), TYPE_ENUM, TFLAG_OBJC)

    def find_swiftinterface(self, mod: str) -> Optional[Path]:
        cands = [
            self.sdk_path / f"usr/lib/swift/{mod}.swiftmodule/arm64-apple-ios-simulator.swiftinterface",
            self.sdk_path / f"System/Library/Frameworks/{mod}.framework/Modules/{mod}.swiftmodule/arm64-apple-ios-simulator.swiftinterface",
        ]
        for c in cands:
            if c.is_file():
                return c
        return None

    def parse_swiftinterface(self, mod: str, path: Path) -> None:
        mrec = self.ensure_module(mod)
        text = path.read_text(errors="replace")
        lines = text.splitlines()

        # Conditional compilation stack: list of [parent_active, cur_active, took_any]
        if_stack: List[List[bool]] = []
        # Scope stack: list of (depth, kind, TypeRec_or_None, is_public_or_proto)
        # kind in ("type", "ext", "proto", "skip")
        scope_stack: List[Tuple[int, str, Optional[TypeRec], bool]] = []
        brace_depth = 0
        pending_attrs: List[str] = []
        in_block_comment = False
        in_accessor_body = False
        accessor_depth = 0

        for raw in lines:
            # Strip block comments quickly
            if in_block_comment:
                end_bc = raw.find("*/")
                if end_bc == -1:
                    continue
                raw = raw[end_bc + 2:]
                in_block_comment = False
            while "/*" in raw:
                st = raw.find("/*")
                en = raw.find("*/", st + 2)
                if en == -1:
                    raw = raw[:st]
                    in_block_comment = True
                    break
                raw = raw[:st] + raw[en + 2:]

            line = raw.strip()
            if not line or line.startswith("//"):
                continue

            # Handle #if / #elseif / #else / #endif
            if line.startswith("#if "):
                parent_act = all(frame[1] for frame in if_stack) if if_stack else True
                ev = eval_if_cond(line[4:])
                cur_act = parent_act and (ev is not False)
                if_stack.append([parent_act, cur_act, cur_act])
                pending_attrs.clear()
                continue
            if line.startswith("#elseif "):
                if if_stack:
                    fr = if_stack[-1]
                    if fr[2]:
                        fr[1] = False
                    else:
                        ev = eval_if_cond(line[8:])
                        fr[1] = fr[0] and (ev is not False)
                        if fr[1]:
                            fr[2] = True
                pending_attrs.clear()
                continue
            if line == "#else":
                if if_stack:
                    fr = if_stack[-1]
                    fr[1] = fr[0] and (not fr[2])
                    fr[2] = True
                pending_attrs.clear()
                continue
            if line == "#endif":
                if if_stack:
                    if_stack.pop()
                pending_attrs.clear()
                continue

            if if_stack and not all(fr[1] for fr in if_stack):
                continue

            # Handle @_exported imports
            mi = RE_EXPORTED_IMPORT.match(line)
            if mi:
                dep = mi.group(1)
                if dep != mod and dep not in mrec.reexports:
                    mrec.reexports.append(dep)
                pending_attrs.clear()
                continue
            if line.startswith("import ") or line.startswith("public import "):
                pending_attrs.clear()
                continue

            # Skip function/computed-property bodies inside @inlinable / @export(implementation)
            if in_accessor_body:
                brace_depth += count_braces_delta(line)
                if brace_depth <= accessor_depth:
                    in_accessor_body = False
                while scope_stack and brace_depth < scope_stack[-1][0]:
                    scope_stack.pop()
                continue

            # Normalize Swift 6.3+ module selectors (Mod::Type -> Mod.Type)
            nline = norm_selectors(line)

            # Buffer standalone attribute lines (@available(...), @_originallyDefinedIn(...))
            attrs_here, rest = strip_attributes_prefix(nline)
            if attrs_here:
                pending_attrs.append(attrs_here)
            if not rest:
                continue

            # Pure closing brace
            if rest.startswith("}"):
                brace_depth += count_braces_delta(rest)
                while scope_stack and brace_depth < scope_stack[-1][0]:
                    scope_stack.pop()
                pending_attrs.clear()
                continue

            all_attrs = " ".join(pending_attrs)
            pending_attrs.clear()
            avail_ios = extract_avail_ios(all_attrs)
            orig_mod = extract_orig_mod(all_attrs)

            delta = count_braces_delta(rest)
            cur_scope = scope_stack[-1] if scope_stack else None
            in_proto = (cur_scope is not None and cur_scope[1] == "proto")
            cur_type = cur_scope[2] if cur_scope is not None else None
            in_skip = (cur_scope is not None and cur_scope[1] == "skip")

            if in_skip:
                brace_depth += delta
                while scope_stack and brace_depth < scope_stack[-1][0]:
                    scope_stack.pop()
                continue

            # Detect visibility & modifiers
            is_public = in_proto or bool(re.search(r"\b(public|open)\b", rest.split("{", 1)[0].split("(", 1)[0]))
            is_internal_only = bool(re.search(r"\b(private|fileprivate|internal|package)\b", rest.split("{", 1)[0].split("(", 1)[0]))
            if is_internal_only and not re.search(r"\b(public|open)\b", rest.split("{", 1)[0].split("(", 1)[0]):
                is_public = False

            # Extension declaration
            mext = RE_EXT_DECL.match(rest)
            if mext:
                raw_target = mext.group(1)
                tmod, tname = self.resolve_extension_target(mod, raw_target)
                trec = self.get_or_create_type(tmod, tname, TYPE_STRUCT, 0)
                # Extract conformances before 'where' / '{'
                after = rest[mext.end():].strip()
                if after.startswith(":"):
                    conf_part = after[1:]
                    conf_part = re.split(r"\bwhere\b|\{", conf_part, maxsplit=1)[0]
                    for c in split_top_level(conf_part, ","):
                        c = c.strip()
                        if c and not c.startswith("@") and not c.startswith("~"):
                            trec.add_conformance(c)
                if delta > 0:
                    scope_stack.append((brace_depth + delta, "ext", trec, True))
                    brace_depth += delta
                continue

            # Nominal type declaration
            # Guard against 'var ...' or 'func ...' containing keyword 'struct'/'class' in a type or param
            hdr_prefix = rest.split("(", 1)[0].split(":", 1)[0].split("=", 1)[0].split("{", 1)[0]
            if not re.search(r"\b(func|init|var|let|subscript|case|deinit|macro)\b", hdr_prefix):
                mt = RE_TYPE_DECL.search(hdr_prefix)
                if mt:
                    vis, kw, raw_name = mt.group(1), mt.group(2), mt.group(3)
                    tname = strip_backticks(raw_name)
                    if not is_public and vis in ("internal", "private", "fileprivate", "package"):
                        if delta > 0:
                            scope_stack.append((brace_depth + delta, "skip", None, False))
                            brace_depth += delta
                        continue
                    if vis in ("public", "open") or in_proto or cur_type is None:
                        if vis not in ("public", "open") and not in_proto:
                            if delta > 0:
                                scope_stack.append((brace_depth + delta, "skip", None, False))
                                brace_depth += delta
                            continue

                        kind = TYPE_KIND_MAP[kw]
                        tflags = 0
                        if "@frozen" in all_attrs:
                            tflags |= TFLAG_FROZEN
                        if "@propertyWrapper" in all_attrs:
                            tflags |= TFLAG_PROPERTY_WRAPPER
                        if "MainActor" in all_attrs:
                            tflags |= TFLAG_MAIN_ACTOR
                        if "@objc" in all_attrs:
                            tflags |= TFLAG_OBJC
                        if re.search(r"\bfinal\b", hdr_prefix):
                            tflags |= TFLAG_FINAL
                        if vis == "open":
                            tflags |= TFLAG_OPEN
                        if orig_mod and orig_mod != mod:
                            tflags |= TFLAG_HAS_ORIG_MOD

                        # Parse generic params immediately after name
                        after_pos = rest.find(raw_name) + len(raw_name)
                        after = rest[after_pos:].lstrip()
                        gparams = ""
                        if after.startswith("<"):
                            gp_inner, gp_end = extract_balanced(after, 0, "<", ">")
                            gparams = "<" + gp_inner + ">"
                            tflags |= TFLAG_GENERIC
                            after = after[gp_end:].lstrip()

                        if kw == "typealias" and cur_type is not None:
                            # Record nested typealias as member too
                            under = ""
                            if "=" in after:
                                under = after.split("=", 1)[1].split("{", 1)[0].strip()
                            cur_type.add_member(MemberRec(
                                mod=mod, name=tname, kind=MEM_TYPEALIAS,
                                return_type=under, generic_params=gparams, avail_ios=avail_ios,
                            ))
                            brace_depth += delta
                            continue

                        if cur_type is not None and not in_proto:
                            full_name = cur_type.full_name + "." + tname
                            tmod = cur_type.mod
                        else:
                            full_name = tname
                            tmod = mod

                        trec = self.get_or_create_type(tmod, full_name, kind, tflags, orig_mod=orig_mod)
                        if gparams and not trec.generic_params:
                            trec.generic_params = gparams
                        if avail_ios and not trec.avail_ios:
                            trec.avail_ios = avail_ios

                        if kw == "typealias":
                            if "=" in after:
                                trec.underlying_type = after.split("=", 1)[1].split("{", 1)[0].strip()
                        else:
                            if after.startswith(":"):
                                conf_part = re.split(r"\bwhere\b|\{", after[1:], maxsplit=1)[0]
                                for c in split_top_level(conf_part, ","):
                                    c = c.strip()
                                    if "Sendable" in c and not c.startswith("~"):
                                        trec.flags |= TFLAG_SENDABLE
                                    if c.startswith("~"):
                                        trec.flags |= TFLAG_NONCOPYABLE
                                    trec.add_conformance(c)

                        if delta > 0:
                            sk = "proto" if kw == "protocol" else "type"
                            scope_stack.append((brace_depth + delta, sk, trec, True))
                            brace_depth += delta
                        continue

            # Ignore non-public members (except protocol requirements)
            if not is_public:
                if delta > 0:
                    in_accessor_body = True
                    accessor_depth = brace_depth
                    brace_depth += delta
                continue

            # Common member flags
            mflags = 0
            if re.search(r"\bstatic\b", hdr_prefix):
                mflags |= MFLAG_STATIC
            if re.search(r"\bclass\b", hdr_prefix) and not re.search(r"\bclass\s+[A-Z]", hdr_prefix):
                mflags |= MFLAG_CLASS_MEMBER | MFLAG_STATIC
            if re.search(r"\bmutating\b", hdr_prefix):
                mflags |= MFLAG_MUTATING
            if "@inlinable" in all_attrs or "@_alwaysEmitIntoClient" in all_attrs:
                mflags |= MFLAG_INLINABLE
            if "MainActor" in all_attrs:
                mflags |= MFLAG_MAIN_ACTOR
            if "@_disfavoredOverload" in all_attrs:
                mflags |= MFLAG_DISFAVORED

            # init declaration
            if cur_type is not None and re.search(r"\binit([?!])?\s*(?:<|\()", rest):
                mi_d = RE_INIT_DECL.search(rest)
                if mi_d:
                    if mi_d.group(1) == "?":
                        mflags |= MFLAG_OPTIONAL_INIT
                    gp = mi_d.group(2) or ""
                    p_start = rest.find("(", mi_d.end() - 1)
                    if p_start != -1:
                        p_inner, p_end = extract_balanced(rest, p_start, "(", ")")
                        labels, ptypes = parse_params(p_inner)
                        tail = rest[p_end:]
                        tail_sig = tail.split("{", 1)[0].split("where", 1)[0]
                        if re.search(r"\basync\b", tail_sig):
                            mflags |= MFLAG_ASYNC
                        if re.search(r"\brethrows\b", tail_sig):
                            mflags |= MFLAG_RETHROWS
                        elif re.search(r"\bthrows\b", tail_sig):
                            mflags |= MFLAG_THROWING
                        cur_type.add_member(MemberRec(
                            mod=mod, name="init", kind=MEM_INIT, flags=mflags,
                            param_labels=labels, param_types=ptypes,
                            return_type=cur_type.full_name, generic_params=gp,
                            avail_ios=avail_ios,
                        ))
                    if delta > 0:
                        in_accessor_body = True
                        accessor_depth = brace_depth
                        brace_depth += delta
                    continue

            # func declaration
            if re.search(r"\bfunc\s+", rest):
                mf = RE_FUNC_DECL.search(rest)
                if mf:
                    fname = strip_backticks(mf.group(1))
                    is_op = bool(re.search(r"\b(prefix|infix|postfix)\s+func\b", rest)) or (not fname[0].isalpha() and fname[0] != "_")
                    after_pos = mf.end()
                    after = rest[after_pos:].lstrip()
                    gp = ""
                    if after.startswith("<"):
                        gp_inner, gp_end = extract_balanced(after, 0, "<", ">")
                        gp = "<" + gp_inner + ">"
                        after = after[gp_end:].lstrip()
                    labels, ptypes, rtype = "", "", "Void"
                    if after.startswith("("):
                        p_inner, p_end = extract_balanced(after, 0, "(", ")")
                        labels, ptypes = parse_params(p_inner)
                        tail = after[p_end:].split("{", 1)[0].split(" where ", 1)[0]
                        if re.search(r"\basync\b", tail):
                            mflags |= MFLAG_ASYNC
                        if re.search(r"\brethrows\b", tail):
                            mflags |= MFLAG_RETHROWS
                        elif re.search(r"\bthrows\b", tail):
                            mflags |= MFLAG_THROWING
                        if "->" in tail:
                            rtype = tail.split("->", 1)[1].strip()
                    if cur_type is not None:
                        cur_type.add_member(MemberRec(
                            mod=mod, name=fname,
                            kind=MEM_OPERATOR if is_op else MEM_FUNC,
                            flags=mflags, param_labels=labels, param_types=ptypes,
                            return_type=rtype, generic_params=gp, avail_ios=avail_ios,
                        ))
                    else:
                        self.add_func(FuncRec(
                            mod=mod, name=fname, flags=mflags,
                            param_labels=labels, param_types=ptypes,
                            return_type=rtype, generic_params=gp, avail_ios=avail_ios,
                        ))
                    if delta > 0:
                        in_accessor_body = True
                        accessor_depth = brace_depth
                        brace_depth += delta
                    continue

            # subscript declaration
            if cur_type is not None and re.search(r"\bsubscript\s*(?:<|\()", rest):
                ms = RE_SUBSCRIPT_DECL.search(rest)
                if ms:
                    gp = ms.group(1) or ""
                    p_start = rest.find("(", ms.end() - 1)
                    labels, ptypes, rtype = "", "", ""
                    if p_start != -1:
                        p_inner, p_end = extract_balanced(rest, p_start, "(", ")")
                        labels, ptypes = parse_params(p_inner)
                        tail = rest[p_end:].split("{", 1)[0]
                        if "->" in tail:
                            rtype = tail.split("->", 1)[1].strip()
                    if "{" in rest and re.search(r"\bset\b", rest.split("{", 1)[1]):
                        mflags |= MFLAG_HAS_SETTER
                    cur_type.add_member(MemberRec(
                        mod=mod, name="subscript", kind=MEM_SUBSCRIPT,
                        flags=mflags, param_labels=labels, param_types=ptypes,
                        return_type=rtype, generic_params=gp, avail_ios=avail_ios,
                    ))
                    if delta > 0:
                        in_accessor_body = True
                        accessor_depth = brace_depth
                        brace_depth += delta
                    continue

            # var / let declaration
            if cur_type is not None:
                mv = RE_VAR_DECL.search(rest)
                if mv:
                    kw, vname, vrest = mv.group(1), strip_backticks(mv.group(2)), mv.group(3)
                    vtype = vrest.split("{", 1)[0].split("=", 1)[0].strip()
                    acc_part = vrest.split("{", 1)[1] if "{" in vrest else ""
                    if "nonmutating set" in acc_part:
                        mflags |= MFLAG_NONMUTATING_SET | MFLAG_HAS_SETTER
                    elif re.search(r"\bset\b", acc_part):
                        mflags |= MFLAG_HAS_SETTER
                    cur_type.add_member(MemberRec(
                        mod=mod, name=vname,
                        kind=MEM_LET if kw == "let" else MEM_VAR,
                        flags=mflags, return_type=vtype, avail_ios=avail_ios,
                    ))
                    if delta > 0:
                        # Remember accessor block depth, skip body lines cleanly
                        in_accessor_body = True
                        accessor_depth = brace_depth
                        brace_depth += delta
                    continue

            # enum case declaration
            if cur_type is not None and cur_type.kind == TYPE_ENUM:
                mc = RE_CASE_DECL.match(rest)
                if mc:
                    body = mc.group(1).strip()
                    for cpart in split_top_level(body, ","):
                        cpart = cpart.strip()
                        if not cpart:
                            continue
                        eq_val = ""
                        if "=" in cpart:
                            cpart, eq_val = cpart.split("=", 1)
                            cpart = cpart.strip()
                        if "(" in cpart:
                            cname = strip_backticks(cpart.split("(", 1)[0].strip())
                            p_inner, _ = extract_balanced(cpart, cpart.find("("), "(", ")")
                            labels, ptypes = parse_params(p_inner)
                            if not ptypes:
                                ptypes = p_inner.strip()
                            cur_type.add_member(MemberRec(
                                mod=mod, name=cname, kind=MEM_CASE,
                                param_labels=labels, param_types=ptypes,
                                return_type=cur_type.full_name, avail_ios=avail_ios,
                            ))
                        else:
                            cname = strip_backticks(cpart)
                            cur_type.add_member(MemberRec(
                                mod=mod, name=cname, kind=MEM_CASE,
                                return_type=cur_type.full_name, avail_ios=avail_ios,
                            ))
                    brace_depth += delta
                    continue

            # Fallthrough brace tracking
            if delta > 0:
                in_accessor_body = True
                accessor_depth = brace_depth
            brace_depth += delta
            while scope_stack and brace_depth < scope_stack[-1][0]:
                scope_stack.pop()


def load_symmap_lookup(symmap_path: Path):
    """Return lookup(sym) -> dylib_install_name | None using rapid-ld's ios_sim_symmap.bin."""
    if not symmap_path.is_file():
        return lambda _sym: None
    f = open(symmap_path, "rb")
    mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
    magic, ver, ndylibs, nsyms, ht_cap, dylibs_off, ht_off, strtab_off = struct.unpack_from("<4s7I", mm, 0)
    if magic != b"RSM2" or ver != 2:
        mm.close()
        f.close()
        return lambda _sym: None

    def get_str(off: int) -> str:
        s = strtab_off + off
        e = mm.find(b"\x00", s)
        return mm[s:e].decode("utf-8", "replace")

    mask = ht_cap - 1

    def lookup(sym: str) -> Optional[str]:
        b = sym.encode("utf-8")
        h = fnv1a_bytes(b)
        idx = h & mask
        h16 = (h >> 48) & 0xFFFF
        while True:
            off = ht_off + idx * 8
            str_off, dylib_idx, slot_h16 = struct.unpack_from("<IHH", mm, off)
            if str_off == EMPTY_SLOT:
                return None
            if slot_h16 == h16 and get_str(str_off) == sym:
                name_off = struct.unpack_from("<I", mm, dylibs_off + dylib_idx * 12)[0]
                return get_str(name_off)
            idx = (idx + 1) & mask

    lookup._handle = (mm, f)  # type: ignore[attr-defined]
    return lookup


def write_rswk1(builder: SdkBuilder, out_path: Path, symmap_path: Path) -> dict:
    st = StrTab()

    mod_names = sorted(builder.modules.keys())
    mod_idx_map = {name: i for i, name in enumerate(mod_names)}

    # Group types by module (sorted by (mod_idx, full_name))
    types_list = sorted(builder.types.values(), key=lambda t: (mod_idx_map[t.mod], t.full_name))
    type_idx_map = {(t.mod, t.full_name): i for i, t in enumerate(types_list)}

    # Build module records and reexport array
    reexports_arr: List[int] = []
    mod_type_ranges: Dict[int, List[int]] = defaultdict(list)
    for ti, t in enumerate(types_list):
        mod_type_ranges[mod_idx_map[t.mod]].append(ti)

    # Sort free funcs by (mod_idx, name)
    funcs_list = sorted(builder.funcs, key=lambda f: (mod_idx_map[f.mod], f.name))
    mod_func_ranges: Dict[int, List[int]] = defaultdict(list)
    for fi, fn in enumerate(funcs_list):
        mod_func_ranges[mod_idx_map[fn.mod]].append(fi)

    modules_bin = bytearray()
    for mi, mname in enumerate(mod_names):
        mrec = builder.modules[mname]
        rx_start = len(reexports_arr)
        for rx in mrec.reexports:
            if rx in mod_idx_map:
                reexports_arr.append(mod_idx_map[rx])
        rx_count = len(reexports_arr) - rx_start
        t_idxs = mod_type_ranges.get(mi, [])
        t_start = t_idxs[0] if t_idxs else 0
        t_count = len(t_idxs)
        f_idxs = mod_func_ranges.get(mi, [])
        f_start = f_idxs[0] if f_idxs else 0
        f_count = len(f_idxs)
        modules_bin.extend(struct.pack(
            "<8I",
            st.intern(mname),
            rx_start, rx_count,
            t_start, t_count,
            f_start, f_count,
            0,
        ))

    reexports_bin = struct.pack(f"<{len(reexports_arr)}I", *reexports_arr) if reexports_arr else b""

    # Build members (contiguous by (type_idx, name)) and member_ht entries
    types_bin = bytearray()
    members_bin = bytearray()
    member_ht_entries: List[Tuple[int, str, int, int]] = []  # (type_idx, name, start, count)
    total_members = 0

    for ti, t in enumerate(types_list):
        sorted_mems = sorted(t.members, key=lambda m: m.name)
        m_start = total_members
        m_count = len(sorted_mems)
        # Emit contiguous runs for member_ht
        i = 0
        while i < m_count:
            j = i + 1
            while j < m_count and sorted_mems[j].name == sorted_mems[i].name:
                j += 1
            member_ht_entries.append((ti, sorted_mems[i].name, m_start + i, j - i))
            i = j

        for m in sorted_mems:
            m_mod_idx = mod_idx_map.get(m.mod, mod_idx_map[t.mod])
            members_bin.extend(struct.pack(
                "<10I",
                ti,
                m_mod_idx,
                st.intern(m.name),
                m.kind,
                m.flags,
                st.intern(m.param_labels),
                st.intern(m.param_types),
                st.intern(m.return_type),
                st.intern(m.generic_params),
                st.intern(m.avail_ios),
            ))
        total_members += m_count

        orig_mod_off = st.intern(t.orig_mod) if (t.orig_mod and t.orig_mod != t.mod) else 0
        if orig_mod_off:
            t.flags |= TFLAG_HAS_ORIG_MOD
        types_bin.extend(struct.pack(
            "<12I",
            mod_idx_map[t.mod],
            orig_mod_off,
            st.intern(t.name),
            st.intern(t.full_name),
            t.kind,
            t.flags,
            st.intern(t.generic_params),
            st.intern(",".join(t.conformances)),
            st.intern(t.underlying_type),
            st.intern(t.avail_ios),
            m_start,
            m_count,
        ))

    # Build free funcs and func_ht entries
    funcs_bin = bytearray()
    func_ht_entries: List[Tuple[str, str, int, int]] = []
    i = 0
    nf = len(funcs_list)
    while i < nf:
        j = i + 1
        while j < nf and funcs_list[j].mod == funcs_list[i].mod and funcs_list[j].name == funcs_list[i].name:
            j += 1
        func_ht_entries.append((funcs_list[i].mod, funcs_list[i].name, i, j - i))
        i = j

    for fn in funcs_list:
        funcs_bin.extend(struct.pack(
            "<9I",
            mod_idx_map[fn.mod],
            st.intern(fn.name),
            fn.flags,
            st.intern(fn.param_labels),
            st.intern(fn.param_types),
            st.intern(fn.return_type),
            st.intern(fn.generic_params),
            st.intern(fn.avail_ios),
            st.intern(fn.mangled_sym),
        ))

    # Cross-check verified ABI symbols against ios_sim_symmap.bin
    sym_lookup = load_symmap_lookup(symmap_path)
    abi_bin = bytearray()
    abi_verified = 0
    abi_entries_keys: List[str] = []
    for key, sym, kind in CURATED_ABI_ENTRIES:
        dylib = sym_lookup(sym)
        verified = 1 if dylib is not None else 0
        if verified:
            abi_verified += 1
        abi_entries_keys.append(key)
        abi_bin.extend(struct.pack(
            "<5I",
            st.intern(key),
            st.intern(sym),
            st.intern(dylib or ""),
            kind,
            verified,
        ))

    # Build hash tables
    type_ht_cap = next_pow2(len(types_list))
    type_ht = [(EMPTY_SLOT, 0)] * type_ht_cap
    mask = type_ht_cap - 1
    for ti, t in enumerate(types_list):
        h = hash_mod_name(t.mod, t.full_name)
        idx = h & mask
        while type_ht[idx][0] != EMPTY_SLOT:
            idx = (idx + 1) & mask
        type_ht[idx] = (ti, (h >> 32) & 0xFFFFFFFF)
    type_ht_bin = b"".join(struct.pack("<2I", a, b) for a, b in type_ht)

    member_ht_cap = next_pow2(len(member_ht_entries))
    member_ht = [(EMPTY_SLOT, 0, 0)] * member_ht_cap
    mask = member_ht_cap - 1
    for ti, mname, start, count in member_ht_entries:
        h = hash_type_member(ti, mname)
        idx = h & mask
        while member_ht[idx][0] != EMPTY_SLOT:
            idx = (idx + 1) & mask
        member_ht[idx] = (start, count, (h >> 32) & 0xFFFFFFFF)
    member_ht_bin = b"".join(struct.pack("<3I", a, b, c) for a, b, c in member_ht)

    func_ht_cap = next_pow2(len(func_ht_entries))
    func_ht = [(EMPTY_SLOT, 0, 0)] * func_ht_cap
    mask = func_ht_cap - 1
    for mname, fname, start, count in func_ht_entries:
        h = hash_mod_name(mname, fname)
        idx = h & mask
        while func_ht[idx][0] != EMPTY_SLOT:
            idx = (idx + 1) & mask
        func_ht[idx] = (start, count, (h >> 32) & 0xFFFFFFFF)
    func_ht_bin = b"".join(struct.pack("<3I", a, b, c) for a, b, c in func_ht)

    abi_ht_cap = next_pow2(len(abi_entries_keys))
    abi_ht = [(EMPTY_SLOT, 0)] * abi_ht_cap
    mask = abi_ht_cap - 1
    for ai, key in enumerate(abi_entries_keys):
        h = hash_str(key)
        idx = h & mask
        while abi_ht[idx][0] != EMPTY_SLOT:
            idx = (idx + 1) & mask
        abi_ht[idx] = (ai, (h >> 32) & 0xFFFFFFFF)
    abi_ht_bin = b"".join(struct.pack("<2I", a, b) for a, b in abi_ht)

    sdk_ver_off = st.intern(builder.sdk_ver)
    swift_ver_off = st.intern(builder.swift_ver)
    target_off = st.intern("arm64-apple-ios-simulator")
    strtab_bytes = bytes(st.buf)

    # Compute 8-byte aligned offsets (header = 120 bytes)
    off = 120
    modules_off = off; off = align_up(off + len(modules_bin))
    reexports_off = off; off = align_up(off + len(reexports_bin))
    types_off = off; off = align_up(off + len(types_bin))
    members_off = off; off = align_up(off + len(members_bin))
    funcs_off = off; off = align_up(off + len(funcs_bin))
    abi_off = off; off = align_up(off + len(abi_bin))
    type_ht_off = off; off = align_up(off + len(type_ht_bin))
    member_ht_off = off; off = align_up(off + len(member_ht_bin))
    func_ht_off = off; off = align_up(off + len(func_ht_bin))
    abi_ht_off = off; off = align_up(off + len(abi_ht_bin))
    strtab_off = off

    hdr = struct.pack(
        "<5s3x28I",
        b"RSWK1",
        1,  # version
        0,  # flags
        sdk_ver_off,
        swift_ver_off,
        target_off,
        len(mod_names),
        len(reexports_arr),
        len(types_list),
        total_members,
        len(funcs_list),
        len(CURATED_ABI_ENTRIES),
        type_ht_cap,
        member_ht_cap,
        func_ht_cap,
        abi_ht_cap,
        modules_off,
        reexports_off,
        types_off,
        members_off,
        funcs_off,
        abi_off,
        type_ht_off,
        member_ht_off,
        func_ht_off,
        abi_ht_off,
        strtab_off,
        len(strtab_bytes),
        0,  # reserved
    )
    assert len(hdr) == 120, f"unexpected header size {len(hdr)}"

    out = bytearray(hdr)

    def append_at(target_off: int, data: bytes) -> None:
        if len(out) < target_off:
            out.extend(b"\x00" * (target_off - len(out)))
        out.extend(data)

    append_at(modules_off, bytes(modules_bin))
    append_at(reexports_off, reexports_bin)
    append_at(types_off, bytes(types_bin))
    append_at(members_off, bytes(members_bin))
    append_at(funcs_off, bytes(funcs_bin))
    append_at(abi_off, bytes(abi_bin))
    append_at(type_ht_off, type_ht_bin)
    append_at(member_ht_off, member_ht_bin)
    append_at(func_ht_off, func_ht_bin)
    append_at(abi_ht_off, abi_ht_bin)
    append_at(strtab_off, strtab_bytes)

    out_path.write_bytes(out)
    return {
        "modules": len(mod_names),
        "reexports": len(reexports_arr),
        "types": len(types_list),
        "members": total_members,
        "funcs": len(funcs_list),
        "abi_total": len(CURATED_ABI_ENTRIES),
        "abi_verified": abi_verified,
        "bytes": len(out),
        "strtab_bytes": len(strtab_bytes),
    }


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("-o", "--out", type=Path, default=DEFAULT_OUT)
    ap.add_argument("--symmap", type=Path, default=DEFAULT_SYMMAP)
    args = ap.parse_args()

    t0 = time.perf_counter()
    sdk_path = Path(subprocess.check_output(
        ["xcrun", "--sdk", "iphonesimulator", "--show-sdk-path"], text=True
    ).strip())
    sdk_ver = subprocess.check_output(
        ["xcrun", "--sdk", "iphonesimulator", "--show-sdk-version"], text=True
    ).strip()
    swift_ver_raw = subprocess.check_output(
        ["swiftc", "--version"], text=True, stderr=subprocess.DEVNULL
    )
    msw = re.search(r"Apple Swift version ([0-9.]+)", swift_ver_raw)
    swift_ver = msw.group(1) if msw else "unknown"

    builder = SdkBuilder(sdk_path, sdk_ver, swift_ver)
    builder.harvest_c_objc_headers()

    for mod in CORE_MODULES:
        si = builder.find_swiftinterface(mod)
        if si is not None:
            builder.parse_swiftinterface(mod, si)
        else:
            print(f"[warn] missing swiftinterface for {mod}")

    stats = write_rswk1(builder, args.out, args.symmap)
    elapsed = (time.perf_counter() - t0) * 1000.0
    print(f"Built {args.out}")
    print(f"  SDK:     iPhoneSimulator {sdk_ver} (Swift {swift_ver}, arm64-apple-ios-simulator)")
    print(f"  Modules: {stats['modules']} (reexports: {stats['reexports']})")
    print(f"  Types:   {stats['types']}")
    print(f"  Members: {stats['members']}")
    print(f"  Funcs:   {stats['funcs']}")
    print(f"  ABI:     {stats['abi_verified']}/{stats['abi_total']} verified against symmap")
    print(f"  Size:    {stats['bytes']:,} bytes ({stats['bytes'] / (1024*1024):.2f} MiB), strtab {stats['strtab_bytes']:,} B")
    print(f"  Time:    {elapsed:.1f} ms")


if __name__ == "__main__":
    main()
