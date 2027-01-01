#!/usr/bin/env python3
"""Fast pure-Python .swiftinterface -> RMOD2 .rapidmod binary converter.

Converts real Apple SDK and third-party Swift Package `.swiftinterface` files
directly into deterministic, 8-byte aligned, mmap-ready `RMOD2` binaries
compatible with `rapidmod.{h,c}` with zero `swift-frontend` invocations.
"""

from __future__ import annotations

import argparse
import dataclasses
import hashlib
import json
import os
import re
import struct
import sys
import time
from typing import Dict, List, Optional, Sequence, Tuple

# ---------- RMOD1 / RMOD2 constants (must match rapidmod.h) ----------

RMOD2_MAGIC = b"RMOD2"
RMOD2_VERSION = 2
RMOD2_EXT_MAGIC = b"RMX2"
RMOD_EMPTY_SLOT = 0xFFFFFFFF

RMOD_DECL_NONE = 0
RMOD_DECL_STRUCT = 1
RMOD_DECL_ENUM = 2
RMOD_DECL_FUNC = 3
RMOD_DECL_CONST = 4
RMOD_DECL_PROTOCOL = 5
RMOD_DECL_CLASS = 6
RMOD_DECL_EXTENSION = 7

RMOD2_FLAG_STATIC = 1 << 0
RMOD2_FLAG_THROWS = 1 << 1
RMOD2_FLAG_ASYNC = 1 << 2
RMOD2_FLAG_MUTATING = 1 << 3
RMOD2_FLAG_RETHROWS = 1 << 4
RMOD2_FLAG_MAIN_ACTOR = 1 << 5
RMOD2_FLAG_OBSERVABLE = 1 << 6
RMOD2_FLAG_SENDABLE = 1 << 7
RMOD2_FLAG_NONISOLATED = 1 << 8
RMOD2_FLAG_FINAL = 1 << 9
RMOD2_FLAG_OPEN = 1 << 10
RMOD2_FLAG_ACTOR = 1 << 11
RMOD2_FLAG_OVERRIDE = 1 << 12
RMOD2_FLAG_COMPUTED = 1 << 13
RMOD2_FLAG_HAS_GETTER = 1 << 14
RMOD2_FLAG_HAS_SETTER = 1 << 15
RMOD2_FLAG_FROZEN = 1 << 16
RMOD2_FLAG_IS_VIEW = 1 << 17
RMOD2_FLAG_OBJC = 1 << 18
RMOD2_FLAG_CONSUMING = 1 << 19
RMOD2_FLAG_BORROWING = 1 << 20
RMOD2_FLAG_NONCOPYABLE = 1 << 21
RMOD2_FLAG_ANY_OBJECT = 1 << 22
RMOD2_FLAG_CONDITIONAL = 1 << 23
RMOD2_FLAG_INIT_FAILABLE = 1 << 24
RMOD2_FLAG_INIT_CONV = 1 << 25
RMOD2_FLAG_INIT_REQUIRED = 1 << 26
RMOD2_FLAG_TYPED_THROWS = 1 << 27
RMOD2_FLAG_DISCARDABLE = 1 << 28
RMOD2_FLAG_OBSERVATION_TRACKED = 1 << 29
RMOD2_FLAG_OBSERVATION_IGNORED = 1 << 30
RMOD2_FLAG_OPTIONAL = 1 << 31

RMOD2_GPARAM_VARIADIC = 1 << 0
RMOD2_GPARAM_SUPPRESSED_COPYABLE = 1 << 1
RMOD2_GPARAM_SUPPRESSED_ESCAPING = 1 << 2

RMOD2_WT_CONDITIONAL = 1 << 0
RMOD2_WT_EXTENSION = 1 << 1
RMOD2_WT_SYNTHESIZED = 1 << 2

RMOD_ENUM_FLAG_HAS_RAW_TYPE = 1 << 0
RMOD_ENUM_FLAG_INDIRECT = 1 << 1
RMOD_ENUM_FLAG_FROZEN = 1 << 2

RMOD_TAG_NO_PAYLOAD = 0
RMOD_TAG_SINGLE_PYLD = 1
RMOD_TAG_MULTI_PYLD = 2

RMOD2_OWNER_STRUCT = 1
RMOD2_OWNER_ENUM = 2
RMOD2_OWNER_FUNC = 3
RMOD2_OWNER_PROTOCOL = 4
RMOD2_OWNER_PROTO_REQ = 5
RMOD2_OWNER_CLASS = 6
RMOD2_OWNER_VTABLE = 7
RMOD2_OWNER_EXTENSION = 8
RMOD2_OWNER_MEMBER = 9

RMOD2_MEMBER_FUNC = 0
RMOD2_MEMBER_INIT = 1
RMOD2_MEMBER_VAR = 2
RMOD2_MEMBER_LET = 3
RMOD2_MEMBER_SUBSCRIPT = 4
RMOD2_MEMBER_TYPEALIAS = 5
RMOD2_MEMBER_ASSOC_TYPE = 6
RMOD2_MEMBER_DEINIT = 7

RMOD2_WRAP_NONE = 0
RMOD2_WRAP_STATE = 1
RMOD2_WRAP_BINDING = 2
RMOD2_WRAP_ENVIRONMENT = 3
RMOD2_WRAP_ENVIRONMENT_OBJECT = 4
RMOD2_WRAP_STATE_OBJECT = 5
RMOD2_WRAP_OBSERVED_OBJECT = 6
RMOD2_WRAP_FOCUS_STATE = 7
RMOD2_WRAP_APP_STORAGE = 8
RMOD2_WRAP_SCENE_STORAGE = 9
RMOD2_WRAP_BINDABLE = 10
RMOD2_WRAP_NAMESPACE = 11
RMOD2_WRAP_GESTURE_STATE = 12
RMOD2_WRAP_OBSERVATION_TRACKED = 13
RMOD2_WRAP_OBSERVATION_IGNORED = 14
RMOD2_WRAP_PUBLISHED = 15
RMOD2_WRAP_CUSTOM = 16

WRAPPER_KIND_MAP: Dict[str, int] = {
    "State": RMOD2_WRAP_STATE,
    "Binding": RMOD2_WRAP_BINDING,
    "Environment": RMOD2_WRAP_ENVIRONMENT,
    "EnvironmentObject": RMOD2_WRAP_ENVIRONMENT_OBJECT,
    "StateObject": RMOD2_WRAP_STATE_OBJECT,
    "ObservedObject": RMOD2_WRAP_OBSERVED_OBJECT,
    "FocusState": RMOD2_WRAP_FOCUS_STATE,
    "AppStorage": RMOD2_WRAP_APP_STORAGE,
    "SceneStorage": RMOD2_WRAP_SCENE_STORAGE,
    "Bindable": RMOD2_WRAP_BINDABLE,
    "Namespace": RMOD2_WRAP_NAMESPACE,
    "GestureState": RMOD2_WRAP_GESTURE_STATE,
    "ObservationTracked": RMOD2_WRAP_OBSERVATION_TRACKED,
    "ObservationIgnored": RMOD2_WRAP_OBSERVATION_IGNORED,
    "Published": RMOD2_WRAP_PUBLISHED,
}

# Known Apple / stdlib layout estimates (size, align) for 64-bit arm64 targets.
KNOWN_LAYOUTS: Dict[str, Tuple[int, int]] = {
    "Bool": (1, 1),
    "Int8": (1, 1),
    "UInt8": (1, 1),
    "Int16": (2, 2),
    "UInt16": (2, 2),
    "Int32": (4, 4),
    "UInt32": (4, 4),
    "Float": (4, 4),
    "Int": (8, 8),
    "UInt": (8, 8),
    "Int64": (8, 8),
    "UInt64": (8, 8),
    "Double": (8, 8),
    "CGFloat": (8, 8),
    "String": (16, 8),
    "Substring": (32, 8),
    "Date": (8, 8),
    "TimeInterval": (8, 8),
    "UUID": (16, 8),
    "URL": (8, 8),
    "Data": (16, 8),
    "Void": (0, 1),
    "Never": (0, 1),
    "CGPoint": (16, 8),
    "CGSize": (16, 8),
    "CGRect": (32, 8),
    "Color": (8, 8),
    "Font": (8, 8),
    "Image": (16, 8),
    "AnyObject": (8, 8),
    "Any": (32, 8),
    "UnsafeRawPointer": (8, 8),
    "UnsafeMutableRawPointer": (8, 8),
}

WRAPPER_LAYOUTS: Dict[int, Tuple[int, int]] = {
    RMOD2_WRAP_STATE: (24, 8),
    RMOD2_WRAP_BINDING: (24, 8),
    RMOD2_WRAP_ENVIRONMENT: (16, 8),
    RMOD2_WRAP_ENVIRONMENT_OBJECT: (8, 8),
    RMOD2_WRAP_STATE_OBJECT: (16, 8),
    RMOD2_WRAP_OBSERVED_OBJECT: (16, 8),
    RMOD2_WRAP_FOCUS_STATE: (16, 8),
    RMOD2_WRAP_APP_STORAGE: (24, 8),
    RMOD2_WRAP_SCENE_STORAGE: (24, 8),
    RMOD2_WRAP_BINDABLE: (8, 8),
    RMOD2_WRAP_NAMESPACE: (8, 8),
    RMOD2_WRAP_GESTURE_STATE: (24, 8),
    RMOD2_WRAP_PUBLISHED: (16, 8),
}

RAW_TYPE_LAYOUTS: Dict[str, Tuple[int, int]] = {
    "Int": (8, 8),
    "Int8": (1, 1),
    "Int16": (2, 2),
    "Int32": (4, 4),
    "Int64": (8, 8),
    "UInt": (8, 8),
    "UInt8": (1, 1),
    "UInt16": (2, 2),
    "UInt32": (4, 4),
    "UInt64": (8, 8),
    "String": (1, 1),  # Raw enum discriminant layout is tag-sized in Swift
    "Character": (1, 1),
}

FNV_OFFSET = 14695981039346656037
FNV_PRIME = 1099511628211
MASK64 = (1 << 64) - 1


def fnv1a_bytes(h: int, data: bytes) -> int:
    for b in data:
        h = ((h ^ b) * FNV_PRIME) & MASK64
    return h


def hash_u32(h: int, v: int) -> int:
    return fnv1a_bytes(h, struct.pack("<I", v & 0xFFFFFFFF))


def hash_cstr(h: int, s: str) -> int:
    b = (s or "").encode("utf-8")
    h = hash_u32(h, len(b))
    return fnv1a_bytes(h, b)


def hash_name_key(s: str) -> int:
    return fnv1a_bytes(FNV_OFFSET, (s or "").encode("utf-8"))


def align_up(v: int, align: int) -> int:
    if align <= 1:
        return v
    return (v + (align - 1)) & ~(align - 1)


def next_pow2(n: int) -> int:
    cap = 8
    while cap < n * 2:
        if cap >= (1 << 30):
            break
        cap <<= 1
    return cap


# ---------- Intermediate dataclasses ----------

@dataclasses.dataclass
class GenericParamIR:
    name: str
    constraints: str = ""
    flags: int = 0


@dataclasses.dataclass
class ParamIR:
    label: str
    name: str
    type: str
    flags: int = 0


@dataclasses.dataclass
class FieldIR:
    name: str
    type: str
    byte_offset: int
    size: int
    align: int
    is_let: bool


@dataclasses.dataclass
class ViewPropIR:
    name: str
    type: str
    wrapper_name: str
    byte_offset: int
    size: int
    align: int
    wrapper_kind: int
    is_let: bool


@dataclasses.dataclass
class MemberIR:
    kind: int
    name: str
    type_or_ret: str = ""
    signature: str = ""
    mangled_sym: str = ""
    setter_sym: str = ""
    value: str = ""
    flags: int = 0
    generics: List[GenericParamIR] = dataclasses.field(default_factory=list)
    where_clause: str = ""
    params: List[ParamIR] = dataclasses.field(default_factory=list)


@dataclasses.dataclass
class StructIR:
    name: str
    size: int = 0
    align: int = 1
    stride: int = 0
    extra_inhabitants: int = 0
    flags: int = 0
    swift_flags: int = 0
    vwt_sym: str = ""
    nominal_sym: str = ""
    metadata_sym: str = ""
    conformances: str = ""
    generics: List[GenericParamIR] = dataclasses.field(default_factory=list)
    where_clause: str = ""
    fields: List[FieldIR] = dataclasses.field(default_factory=list)
    members: List[MemberIR] = dataclasses.field(default_factory=list)
    view_props: List[ViewPropIR] = dataclasses.field(default_factory=list)


@dataclasses.dataclass
class EnumCaseIR:
    name: str
    payload_type: str = ""
    raw_value: str = ""
    tag: int = 0
    has_payload: bool = False
    payload_size: int = 0


@dataclasses.dataclass
class EnumIR:
    name: str
    raw_type: str = ""
    size: int = 0
    align: int = 1
    stride: int = 0
    extra_inhabitants: int = 0
    tag_kind: int = RMOD_TAG_NO_PAYLOAD
    tag_byte_offset: int = 0
    tag_size: int = 0
    num_payload_cases: int = 0
    num_empty_cases: int = 0
    flags: int = 0
    swift_flags: int = 0
    vwt_sym: str = ""
    nominal_sym: str = ""
    metadata_sym: str = ""
    conformances: str = ""
    generics: List[GenericParamIR] = dataclasses.field(default_factory=list)
    where_clause: str = ""
    cases: List[EnumCaseIR] = dataclasses.field(default_factory=list)
    members: List[MemberIR] = dataclasses.field(default_factory=list)


@dataclasses.dataclass
class FuncIR:
    name: str
    return_type: str = "Swift.Void"
    mangled_sym: str = ""
    flags: int = 0
    swift_flags: int = 0
    throws_type: str = ""
    generics: List[GenericParamIR] = dataclasses.field(default_factory=list)
    where_clause: str = ""
    params: List[ParamIR] = dataclasses.field(default_factory=list)


@dataclasses.dataclass
class ConstIR:
    name: str
    type: str
    value: str = ""
    mangled_sym: str = ""
    flags: int = 0


@dataclasses.dataclass
class ProtoReqIR:
    kind: int
    name: str
    signature: str = ""
    return_type: str = ""
    req_sym: str = ""
    flags: int = 0
    generics: List[GenericParamIR] = dataclasses.field(default_factory=list)
    where_clause: str = ""
    params: List[ParamIR] = dataclasses.field(default_factory=list)


@dataclasses.dataclass
class WitnessTableIR:
    conforming_type: str
    protocol_name: str
    symbol: str
    where_clause: str = ""
    flags: int = 0


@dataclasses.dataclass
class ProtocolIR:
    name: str
    inherited: str = ""
    associated_types: str = ""
    descriptor_sym: str = ""
    where_clause: str = ""
    flags: int = 0
    generics: List[GenericParamIR] = dataclasses.field(default_factory=list)
    reqs: List[ProtoReqIR] = dataclasses.field(default_factory=list)
    witness_tables: List[WitnessTableIR] = dataclasses.field(default_factory=list)


@dataclasses.dataclass
class VTableEntryIR:
    slot_index: int
    kind: int
    name: str
    signature: str = ""
    return_type: str = ""
    mangled_sym: str = ""
    flags: int = 0
    generics: List[GenericParamIR] = dataclasses.field(default_factory=list)
    params: List[ParamIR] = dataclasses.field(default_factory=list)


@dataclasses.dataclass
class ClassIR:
    name: str
    superclass: str = ""
    conformances: str = ""
    nominal_sym: str = ""
    metadata_sym: str = ""
    class_size: int = 0
    class_align: int = 8
    flags: int = 0
    generics: List[GenericParamIR] = dataclasses.field(default_factory=list)
    where_clause: str = ""
    fields: List[FieldIR] = dataclasses.field(default_factory=list)
    vtable: List[VTableEntryIR] = dataclasses.field(default_factory=list)


@dataclasses.dataclass
class ExtensionIR:
    extended_type: str
    conformances: str = ""
    where_clause: str = ""
    flags: int = 0
    generics: List[GenericParamIR] = dataclasses.field(default_factory=list)
    members: List[MemberIR] = dataclasses.field(default_factory=list)


@dataclasses.dataclass
class ModuleIR:
    module_name: str = "Unknown"
    platform: str = "ios-simulator"
    minos: str = "17.0"
    imports: List[str] = dataclasses.field(default_factory=list)
    structs: List[StructIR] = dataclasses.field(default_factory=list)
    enums: List[EnumIR] = dataclasses.field(default_factory=list)
    funcs: List[FuncIR] = dataclasses.field(default_factory=list)
    consts: List[ConstIR] = dataclasses.field(default_factory=list)
    protocols: List[ProtocolIR] = dataclasses.field(default_factory=list)
    classes: List[ClassIR] = dataclasses.field(default_factory=list)
    extensions: List[ExtensionIR] = dataclasses.field(default_factory=list)
    extra_witness_tables: List[WitnessTableIR] = dataclasses.field(default_factory=list)


# ---------- Swift symbol mangling helpers ----------

def _mangle_part(name: str) -> str:
    clean = re.sub(r"[^A-Za-z0-9_]", "_", name)
    if not clean:
        return "1_"
    return f"{len(clean)}{clean}"


def _mangle_type_path(mod: str, name: str) -> str:
    parts = [p for p in name.split(".") if p]
    if parts and parts[0] == mod:
        parts = parts[1:]
    return _mangle_part(mod) + "".join(_mangle_part(p) for p in parts)


def mangle_struct_sym(mod: str, name: str, suffix: str) -> str:
    return f"_$s{_mangle_type_path(mod, name)}V{suffix}"


def mangle_enum_sym(mod: str, name: str, suffix: str) -> str:
    return f"_$s{_mangle_type_path(mod, name)}O{suffix}"


def mangle_class_sym(mod: str, name: str, suffix: str) -> str:
    return f"_$s{_mangle_type_path(mod, name)}C{suffix}"


def mangle_proto_sym(mod: str, name: str, suffix: str = "Mp") -> str:
    return f"_$s{_mangle_type_path(mod, name)}{suffix}"


def mangle_func_sym(mod: str, owner: str, name: str, kind_tag: str = "F") -> str:
    owner_part = "".join(_mangle_part(p) for p in owner.split(".") if p and p != mod)
    if name == "init":
        return f"_$s{_mangle_part(mod)}{owner_part}4init{kind_tag}"
    return f"_$s{_mangle_part(mod)}{owner_part}{_mangle_part(name)}{kind_tag}"


def mangle_witness_sym(mod: str, conforming: str, proto: str) -> str:
    return f"_$s{_mangle_type_path(mod, conforming)}{_mangle_part(proto.split('.')[-1])}AAMc"


# ---------- Text / syntax utilities ----------

_DOUBLE_COLON_RE = re.compile(r"(?<=[A-Za-z0-9_`])(?:::)(?=[A-Za-z_`])")


_STR_OR_QUAL_RE = re.compile(
    r'"(?:\\.|[^"\\])*"|'
    r'\b([A-Za-z_][A-Za-z0-9_]*)::([A-Za-z_][A-Za-z0-9_]*(?:\.(?:\1::)?[A-Za-z_][A-Za-z0-9_]*)+)|'
    r'::'
)


def normalize_qualifiers(text: str) -> str:
    """Normalize Swift 6.4 module qualifiers (`Swift::Int` -> `Swift.Int`) outside strings.

    Also collapses repeated module qualifiers inside nested type paths emitted by Swift 6.4
    (e.g. `Observation::ObservationTracking.Observation::Options` -> `Observation.ObservationTracking.Options`).
    """
    if "::" not in text:
        return text

    def _repl(m: re.Match[str]) -> str:
        mod_name = m.group(1)
        if mod_name is not None:
            return f"{mod_name}.{m.group(2).replace(f'.{mod_name}::', '.')}"
        s = m.group(0)
        if s == "::":
            return "."
        return s

    return _STR_OR_QUAL_RE.sub(_repl, text)


def strip_comments(text: str) -> str:
    """Remove line/block comments while preserving newlines for header scanning."""
    out: List[str] = []
    i = 0
    n = len(text)
    in_str = False
    while i < n:
        ch = text[i]
        if in_str:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                i += 1
                out.append(text[i])
            elif ch == '"':
                in_str = False
            i += 1
            continue
        if ch == '"':
            in_str = True
            out.append(ch)
            i += 1
            continue
        if ch == "/" and i + 1 < n:
            nxt = text[i + 1]
            if nxt == "/":
                end = text.find("\n", i)
                if end == -1:
                    break
                i = end
                continue
            if nxt == "*":
                depth = 1
                i += 2
                while i < n and depth > 0:
                    if text[i] == "/" and i + 1 < n and text[i + 1] == "*":
                        depth += 1
                        i += 2
                    elif text[i] == "*" and i + 1 < n and text[i + 1] == "/":
                        depth -= 1
                        i += 2
                    else:
                        if text[i] == "\n":
                            out.append("\n")
                        i += 1
                continue
        out.append(ch)
        i += 1
    return "".join(out)


def _eval_if_cond(cond: str) -> bool:
    c = cond.strip()
    if c in ("false", "0"):
        return False
    if c in ("true", "1"):
        return True
    # Favor iOS simulator / arm64 Apple OS defaults for SDK .swiftinterface files.
    if re.search(r"\bos\s*\(\s*(macOS|watchOS|tvOS|Linux|Windows)\s*\)", c) and "iOS" not in c:
        return False
    if re.search(r"\barch\s*\(\s*x86_64\s*\)", c) and "arm64" not in c:
        return False
    if "canImport" in c and ("_" in c or "Darwin" in c or "WinSDK" in c or "Glibc" in c):
        return False
    return True


def preprocess_conditionals(text: str) -> str:
    """Resolve `#if / #elseif / #else / #endif` keeping the first active branch."""
    if "#if" not in text:
        return text
    lines = text.splitlines()
    out: List[str] = []
    # Stack entries: [parent_active, branch_taken, cur_active]
    stack: List[List[bool]] = []
    for line in lines:
        s = line.strip()
        if s.startswith("#if ") or s.startswith("#if("):
            parent = all(e[2] for e in stack) if stack else True
            cond = _eval_if_cond(s[3:]) if parent else False
            stack.append([parent, cond, parent and cond])
        elif s.startswith("#elseif "):
            if stack:
                parent, taken, _ = stack[-1]
                cur = parent and (not taken) and _eval_if_cond(s[8:])
                stack[-1] = [parent, taken or cur, cur]
        elif s == "#else":
            if stack:
                parent, taken, _ = stack[-1]
                cur = parent and (not taken)
                stack[-1] = [parent, True, cur]
        elif s == "#endif":
            if stack:
                stack.pop()
        else:
            if not stack or stack[-1][2]:
                out.append(line)
    return "\n".join(out)


def find_matching(text: str, start: int, open_ch: str, close_ch: str) -> int:
    """Find matching close delimiter starting at `start` (where text[start] == open_ch)."""
    depth = 0
    i = start
    n = len(text)
    in_str = False
    while i < n:
        ch = text[i]
        if in_str:
            if ch == "\\" and i + 1 < n:
                i += 2
                continue
            if ch == '"':
                in_str = False
            i += 1
            continue
        if ch == '"':
            in_str = True
            i += 1
            continue
        if ch == open_ch:
            depth += 1
        elif ch == close_ch:
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1


def _is_generic_angle_open(text: str, idx: int) -> bool:
    """Return True if text[idx] == '<' likely opens a generic parameter/arg list (not operator `<`)."""
    if idx + 1 >= len(text):
        return False
    nxt = text[idx + 1]
    if nxt.isspace() or nxt in ("=", "<", ">", "(", ")", ","):
        return False
    if idx > 0 and text[idx - 1].isspace():
        # Check if it's e.g. `func <` or `lhs < rhs`
        return False
    return True


def _is_generic_angle_close(text: str, idx: int) -> bool:
    if idx > 0 and text[idx - 1] == "-":
        return False
    if idx > 0 and text[idx - 1].isspace() and idx + 1 < len(text) and text[idx + 1].isspace():
        return False
    return True


def split_top_level(text: str, sep: str = ",") -> List[str]:
    """Split text on `sep` only when paren/bracket/angle/brace depth == 0."""
    parts: List[str] = []
    cur: List[str] = []
    dp = db = dc = da = 0
    i = 0
    n = len(text)
    in_str = False
    while i < n:
        ch = text[i]
        if in_str:
            cur.append(ch)
            if ch == "\\" and i + 1 < n:
                i += 1
                cur.append(text[i])
            elif ch == '"':
                in_str = False
            i += 1
            continue
        if ch == '"':
            in_str = True
            cur.append(ch)
            i += 1
            continue
        if ch == "(":
            dp += 1
        elif ch == ")" and dp > 0:
            dp -= 1
        elif ch == "[":
            db += 1
        elif ch == "]" and db > 0:
            db -= 1
        elif ch == "{":
            dc += 1
        elif ch == "}" and dc > 0:
            dc -= 1
        elif ch == "<" and _is_generic_angle_open(text, i):
            da += 1
        elif ch == ">" and da > 0 and _is_generic_angle_close(text, i):
            da -= 1
        if ch == sep and dp == 0 and db == 0 and dc == 0 and da == 0:
            p = "".join(cur).strip()
            if p:
                parts.append(p)
            cur = []
        else:
            cur.append(ch)
        i += 1
    p = "".join(cur).strip()
    if p:
        parts.append(p)
    return parts


def parse_attributes_and_modifiers(header: str) -> Tuple[List[Tuple[str, str]], List[str], str]:
    """Extract leading @attributes (name, args) and modifier keywords, returning remainder."""
    attrs: List[Tuple[str, str]] = []
    mods: List[str] = []
    i = 0
    n = len(header)
    mod_keywords = {
        "public", "open", "internal", "fileprivate", "private", "package",
        "final", "static", "class", "override", "required", "convenience",
        "mutating", "nonmutating", "consuming", "borrowing", "nonisolated",
        "indirect", "optional", "lazy", "weak", "unowned", "dynamic",
        "distributed", "prefix", "postfix", "infix", "sending",
    }
    while i < n:
        while i < n and header[i].isspace():
            i += 1
        if i >= n:
            break
        if header[i] == "@":
            j = i + 1
            while j < n and (header[j].isalnum() or header[j] == "_" or header[j] == "."):
                j += 1
            aname = header[i + 1:j]
            args = ""
            k = j
            while k < n and header[k].isspace():
                k += 1
            if k < n and header[k] == "(":
                end = find_matching(header, k, "(", ")")
                if end != -1:
                    args = header[k + 1:end].strip()
                    j = end + 1
            attrs.append((aname, args))
            i = j
            continue
        # Peek word
        m = re.match(r"[A-Za-z_][A-Za-z0-9_]*\b", header[i:])
        if m and m.group(0) in mod_keywords:
            # Don't consume `class` if it starts a class declaration (`class Foo`)
            w = m.group(0)
            after = header[i + len(w):].lstrip()
            if w == "class" and not re.match(r"(func|var|let|subscript|init|deinit)\b", after):
                break
            mods.append(w)
            i += len(w)
            continue
        break
    return attrs, mods, header[i:].strip()


def flags_from_attrs_mods(attrs: Sequence[Tuple[str, str]], mods: Sequence[str]) -> int:
    f = 0
    for aname, _ in attrs:
        short = aname.split(".")[-1]
        if short == "MainActor":
            f |= RMOD2_FLAG_MAIN_ACTOR
        elif short == "Observable":
            f |= RMOD2_FLAG_OBSERVABLE
        elif short == "frozen":
            f |= RMOD2_FLAG_FROZEN
        elif short == "objc":
            f |= RMOD2_FLAG_OBJC
        elif short == "discardableResult":
            f |= RMOD2_FLAG_DISCARDABLE
        elif short == "ObservationTracked":
            f |= RMOD2_FLAG_OBSERVATION_TRACKED
        elif short == "ObservationIgnored":
            f |= RMOD2_FLAG_OBSERVATION_IGNORED
    for w in mods:
        if w in ("static", "class"):
            f |= RMOD2_FLAG_STATIC
        elif w == "final":
            f |= RMOD2_FLAG_FINAL
        elif w == "open":
            f |= RMOD2_FLAG_OPEN
        elif w == "override":
            f |= RMOD2_FLAG_OVERRIDE
        elif w == "mutating":
            f |= RMOD2_FLAG_MUTATING
        elif w == "nonisolated":
            f |= RMOD2_FLAG_NONISOLATED
        elif w == "consuming":
            f |= RMOD2_FLAG_CONSUMING
        elif w == "borrowing":
            f |= RMOD2_FLAG_BORROWING
        elif w == "convenience":
            f |= RMOD2_FLAG_INIT_CONV
        elif w == "required":
            f |= RMOD2_FLAG_INIT_REQUIRED
        elif w == "optional":
            f |= RMOD2_FLAG_OPTIONAL
    return f


def parse_generics_and_where(sig: str) -> Tuple[List[GenericParamIR], str, str]:
    """Parse leading `<T: Equatable, each U>` and trailing `where ...`."""
    generics: List[GenericParamIR] = []
    where_clause = ""
    rest = sig.strip()
    if rest.startswith("<"):
        end = find_matching(rest, 0, "<", ">")
        if end != -1:
            inner = rest[1:end]
            rest = rest[end + 1:].strip()
            for part in split_top_level(inner, ","):
                p = part.strip()
                if not p:
                    continue
                gflags = 0
                if p.startswith("each "):
                    gflags |= RMOD2_GPARAM_VARIADIC
                    p = p[5:].strip()
                if ":" in p:
                    gname, gcons = p.split(":", 1)
                    gname = gname.strip()
                    gcons = gcons.strip()
                    cons_parts = [c.strip() for c in split_top_level(gcons, "&") if c.strip()]
                    for cp in cons_parts:
                        if cp in ("~Copyable", "~Swift.Copyable"):
                            gflags |= RMOD2_GPARAM_SUPPRESSED_COPYABLE
                        elif cp in ("~Escapable", "~Swift.Escapable"):
                            gflags |= RMOD2_GPARAM_SUPPRESSED_ESCAPING
                    generics.append(GenericParamIR(gname, ",".join(cons_parts), gflags))
                else:
                    generics.append(GenericParamIR(p, "", gflags))
    return generics, where_clause, rest


def split_where_clause(text: str) -> Tuple[str, str]:
    """Split trailing top-level `where ...` clause."""
    dp = db = dc = da = 0
    in_str = False
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        if in_str:
            if ch == "\\" and i + 1 < n:
                i += 2
                continue
            if ch == '"':
                in_str = False
            i += 1
            continue
        if ch == '"':
            in_str = True
            i += 1
            continue
        if ch == "(":
            dp += 1
        elif ch == ")" and dp > 0:
            dp -= 1
        elif ch == "[":
            db += 1
        elif ch == "]" and db > 0:
            db -= 1
        elif ch == "{":
            dc += 1
        elif ch == "}" and dc > 0:
            dc -= 1
        elif ch == "<":
            da += 1
        elif ch == ">" and da > 0 and (i == 0 or text[i - 1] != "-"):
            da -= 1
        elif dp == 0 and db == 0 and dc == 0 and da == 0:
            if text[i:i + 5] == "where" and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_")):
                if i + 5 < n and text[i + 5].isspace():
                    return text[:i].strip(), text[i + 5:].strip()
        i += 1
    return text.strip(), ""


def merge_where_into_generics(generics: List[GenericParamIR], where_clause: str) -> None:
    if not where_clause or not generics:
        return
    gmap = {g.name: g for g in generics}
    for cond in split_top_level(where_clause, ","):
        m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)\s*:\s*(.+)$", cond.strip())
        if m and m.group(1) in gmap:
            g = gmap[m.group(1)]
            extra = ",".join(c.strip() for c in split_top_level(m.group(2), "&") if c.strip())
            if extra:
                existing = [c for c in g.constraints.split(",") if c]
                for item in extra.split(","):
                    if item not in existing:
                        existing.append(item)
                g.constraints = ",".join(existing)


def parse_params_list(inner: str) -> List[ParamIR]:
    params: List[ParamIR] = []
    for raw in split_top_level(inner, ","):
        p = raw.strip()
        if not p:
            continue
        pflags = 0
        if "=" in p:
            # Split off top-level default value
            dp = db = da = 0
            eq_idx = -1
            for idx, ch in enumerate(p):
                if ch == "(":
                    dp += 1
                elif ch == ")":
                    dp -= 1
                elif ch == "[":
                    db += 1
                elif ch == "]":
                    db -= 1
                elif ch == "<":
                    da += 1
                elif ch == ">" and (idx == 0 or p[idx - 1] != "-"):
                    da -= 1
                elif ch == "=" and dp == 0 and db == 0 and da == 0:
                    eq_idx = idx
                    break
            if eq_idx != -1:
                p = p[:eq_idx].strip()
                pflags |= 4  # has_default
        colon = -1
        dp = db = da = 0
        for idx, ch in enumerate(p):
            if ch == "(":
                dp += 1
            elif ch == ")":
                dp -= 1
            elif ch == "[":
                db += 1
            elif ch == "]":
                db -= 1
            elif ch == "<":
                da += 1
            elif ch == ">" and (idx == 0 or p[idx - 1] != "-"):
                da -= 1
            elif ch == ":" and dp == 0 and db == 0 and da == 0:
                colon = idx
                break
        if colon == -1:
            params.append(ParamIR("_", "_", p, pflags))
            continue
        names = p[:colon].strip().split()
        # Strip leading attribute on label/name (e.g. `@_inheritActorContext`)
        names = [nm for nm in names if not nm.startswith("@")]
        ptype = p[colon + 1:].strip()
        if "inout " in ptype:
            pflags |= 1
        if "@escaping" in ptype:
            pflags |= 2
        if len(names) >= 2:
            label, internal = names[-2], names[-1]
        elif len(names) == 1:
            label = internal = names[0]
        else:
            label = internal = "_"
        params.append(ParamIR(label, internal, ptype, pflags))
    return params


def estimate_type_layout(type_str: str, wrapper_kind: int = RMOD2_WRAP_NONE) -> Tuple[int, int]:
    if wrapper_kind in WRAPPER_LAYOUTS:
        return WRAPPER_LAYOUTS[wrapper_kind]
    t = type_str.strip()
    short = t.split("<", 1)[0].split(".")[-1].rstrip("?")
    if t.endswith("?"):
        sz, al = estimate_type_layout(t[:-1], RMOD2_WRAP_NONE)
        if short in ("String", "Array", "Dictionary", "Set", "URL", "Data"):
            return sz, al
        return align_up(sz + 1, al), al
    if t.startswith("[") and t.endswith("]"):
        return 8, 8
    if t.startswith("(") and "->" in t:
        return 16, 8
    if short in KNOWN_LAYOUTS:
        return KNOWN_LAYOUTS[short]
    return 8, 8


def detect_wrapper(attrs: Sequence[Tuple[str, str]]) -> Tuple[int, str]:
    for aname, _ in attrs:
        short = aname.split(".")[-1]
        if short in WRAPPER_KIND_MAP:
            return WRAPPER_KIND_MAP[short], short
    return RMOD2_WRAP_NONE, ""


def _parse_conformances(raw: str) -> List[str]:
    out: List[str] = []
    for item in split_top_level(raw, ","):
        for sub in split_top_level(item, "&"):
            s = sub.strip()
            if s:
                out.append(s)
    return out


def _is_sendable(confs: Sequence[str]) -> bool:
    for c in confs:
        if c == "Sendable" or c.endswith(".Sendable"):
            return True
    return False


def _is_view(confs: Sequence[str]) -> bool:
    for c in confs:
        if c == "View" or c.endswith(".View"):
            return True
    return False


def _is_observable(confs: Sequence[str], flags: int) -> bool:
    if flags & RMOD2_FLAG_OBSERVABLE:
        return True
    for c in confs:
        if c == "Observable" or c.endswith(".Observable"):
            return True
    return False


def _looks_like_class_base(name: str, known_classes: set) -> bool:
    short = name.split("<", 1)[0].split(".")[-1]
    if short in known_classes or name in known_classes:
        return True
    if short in ("NSObject", "UIView", "UIViewController", "UIResponder", "UIControl",
                 "UIScrollView", "UITableViewController", "UICollectionViewController",
                 "CALayer", "Operation", "Thread", "Error"):
        return True
    if short.endswith(("Object", "Controller", "Responder", "Layer", "View")):
        if short in ("View", "AnyView", "NSObjectProtocol"):
            return False
        if short.startswith("UI") or short.startswith("NS") or short.startswith("WK") or short.startswith("SK") or short.startswith("MK"):
            return True
    return False


# ---------- Statement & block scanner ----------

def split_top_level_decls(body: str) -> List[Tuple[str, Optional[str]]]:
    """Split a Swift scope body into `(header, brace_body_or_None)` items."""
    items: List[Tuple[str, Optional[str]]] = []
    i = 0
    n = len(body)
    cur_start = 0
    dp = db = da = 0
    in_str = False

    def flush(end_pos: int, block: Optional[str]) -> None:
        hdr = body[cur_start:end_pos].strip()
        if hdr:
            items.append((hdr, block))

    while i < n:
        ch = body[i]
        if in_str:
            if ch == "\\" and i + 1 < n:
                i += 2
                continue
            if ch == '"':
                in_str = False
            i += 1
            continue
        if ch == '"':
            in_str = True
            i += 1
            continue
        if ch == "(":
            dp += 1
        elif ch == ")" and dp > 0:
            dp -= 1
        elif ch == "[":
            db += 1
        elif ch == "]" and db > 0:
            db -= 1
        elif ch == "<" and _is_generic_angle_open(body, i):
            da += 1
        elif ch == ">" and da > 0 and _is_generic_angle_close(body, i):
            da -= 1
        elif dp == 0 and db == 0 and da == 0:
            if ch == "{":
                end = find_matching(body, i, "{", "}")
                if end == -1:
                    break
                flush(i, body[i + 1:end])
                i = end + 1
                cur_start = i
                continue
            if ch == "\n" or ch == ";":
                line = body[cur_start:i].strip()
                # Keep multi-line attributes / continued lines glued to next declaration
                if line and not _is_incomplete_decl_prefix(line):
                    flush(i, None)
                    cur_start = i + 1
                i += 1
                continue
        i += 1
    flush(n, None)
    return items


def _is_incomplete_decl_prefix(line: str) -> bool:
    """Detect lines that are strictly attributes/modifiers preceding a declaration."""
    s = line.strip()
    if not s:
        return True
    if s.startswith("@"):
        _, _, rem = parse_attributes_and_modifiers(s)
        if not rem:
            return True
    return s.endswith((",", "->", ":", "where", "&"))


# ---------- Parser ----------

def _parse_func_sig(after_kw: str, base_flags: int) -> Tuple[str, List[GenericParamIR], List[ParamIR], str, int, str, str]:
    """Parse `<G>(params) async throws(E) -> Ret where ...`."""
    flags = base_flags
    throws_type = ""
    rest = after_kw.strip()
    # Extract function name (can be operator or identifier or `backticked`)
    if rest.startswith("init"):
        name = "init"
        rest = rest[4:]
        if rest.startswith("?"):
            flags |= RMOD2_FLAG_INIT_FAILABLE
            rest = rest[1:]
        elif rest.startswith("!"):
            flags |= RMOD2_FLAG_INIT_FAILABLE
            rest = rest[1:]
        rest = rest.strip()
    else:
        m = re.match(r"^(`[^`]+`|[A-Za-z_][A-Za-z0-9_]*|[=+\-*/<>!&|^~%?.]+)", rest)
        if not m:
            return "", [], [], "Swift.Void", flags, "", ""
        name = m.group(1).strip("`")
        rest = rest[m.end():].strip()

    generics, _, rest = parse_generics_and_where(rest)
    params: List[ParamIR] = []
    if rest.startswith("("):
        pend = find_matching(rest, 0, "(", ")")
        if pend != -1:
            params = parse_params_list(rest[1:pend])
            rest = rest[pend + 1:].strip()

    rest, where_clause = split_where_clause(rest)
    merge_where_into_generics(generics, where_clause)

    ret_type = "Swift.Void" if name != "init" else "Self"
    arrow_idx = -1
    dp = db = da = 0
    for idx in range(len(rest) - 1):
        ch = rest[idx]
        if ch == "(":
            dp += 1
        elif ch == ")":
            dp -= 1
        elif ch == "[":
            db += 1
        elif ch == "]":
            db -= 1
        elif ch == "<":
            da += 1
        elif ch == ">" and (idx == 0 or rest[idx - 1] != "-"):
            da -= 1
        elif ch == "-" and rest[idx + 1] == ">" and dp == 0 and db == 0 and da == 0:
            arrow_idx = idx
            break
    effects = rest[:arrow_idx].strip() if arrow_idx != -1 else rest.strip()
    if arrow_idx != -1:
        ret_type = rest[arrow_idx + 2:].strip()

    if re.search(r"\basync\b", effects):
        flags |= RMOD2_FLAG_ASYNC
    if re.search(r"\brethrows\b", effects):
        flags |= RMOD2_FLAG_RETHROWS | RMOD2_FLAG_THROWS
    tm = re.search(r"\bthrows\s*\(([^)]+)\)", effects)
    if tm:
        flags |= RMOD2_FLAG_THROWS | RMOD2_FLAG_TYPED_THROWS
        throws_type = tm.group(1).strip()
    elif re.search(r"\bthrows\b", effects):
        flags |= RMOD2_FLAG_THROWS

    return name, generics, params, ret_type, flags, where_clause, throws_type


def _format_func_signature(params: Sequence[ParamIR], ret_type: str, flags: int, throws_type: str = "") -> str:
    ps = ", ".join(
        f"{p.label}: {p.type}" if p.label == p.name else f"{p.label} {p.name}: {p.type}"
        for p in params
    )
    eff: List[str] = []
    if flags & RMOD2_FLAG_ASYNC:
        eff.append("async")
    if flags & RMOD2_FLAG_TYPED_THROWS and throws_type:
        eff.append(f"throws({throws_type})")
    elif flags & RMOD2_FLAG_RETHROWS:
        eff.append("rethrows")
    elif flags & RMOD2_FLAG_THROWS:
        eff.append("throws")
    eff_str = (" " + " ".join(eff)) if eff else ""
    return f"({ps}){eff_str} -> {ret_type}"


def _parse_var_decl(after_kw: str, is_let: bool, block: Optional[str], flags: int) -> Tuple[str, str, str, int]:
    """Parse `name: Type [= value]` with optional `{ get set }` block."""
    rest = after_kw.strip()
    m = re.match(r"^(`[^`]+`|[A-Za-z_][A-Za-z0-9_]*)\s*:\s*", rest)
    if not m:
        return "", "", "", flags
    name = m.group(1).strip("`")
    rhs = rest[m.end():].strip()
    value = ""
    if "=" in rhs:
        dp = db = da = 0
        for idx, ch in enumerate(rhs):
            if ch == "(":
                dp += 1
            elif ch == ")":
                dp -= 1
            elif ch == "[":
                db += 1
            elif ch == "]":
                db -= 1
            elif ch == "<":
                da += 1
            elif ch == ">" and (idx == 0 or rhs[idx - 1] != "-"):
                da -= 1
            elif ch == "=" and dp == 0 and db == 0 and da == 0:
                value = rhs[idx + 1:].strip()
                rhs = rhs[:idx].strip()
                break
    vtype = rhs
    if block is not None:
        b = block.strip()
        flags |= RMOD2_FLAG_COMPUTED
        if re.search(r"\bget\b", b):
            flags |= RMOD2_FLAG_HAS_GETTER
        if re.search(r"\bset\b", b):
            flags |= RMOD2_FLAG_HAS_SETTER
        if not b:
            flags |= RMOD2_FLAG_HAS_GETTER
        if re.search(r"\basync\b", b):
            flags |= RMOD2_FLAG_ASYNC
        if re.search(r"\bthrows\b", b):
            flags |= RMOD2_FLAG_THROWS
    elif not is_let:
        flags |= RMOD2_FLAG_HAS_GETTER | RMOD2_FLAG_HAS_SETTER
    else:
        flags |= RMOD2_FLAG_HAS_GETTER
    return name, vtype, value, flags


def _parse_type_header(after_kw: str) -> Tuple[str, List[GenericParamIR], List[str], str]:
    """Parse `Name<T: P> : Base, Proto where ...`."""
    m = re.match(r"^([A-Za-z_][A-Za-z0-9_.]*)", after_kw.strip())
    if not m:
        return "", [], [], ""
    name = m.group(1)
    rest = after_kw.strip()[m.end():].strip()
    generics, _, rest = parse_generics_and_where(rest)
    rest, where_clause = split_where_clause(rest)
    confs: List[str] = []
    if rest.startswith(":"):
        confs = _parse_conformances(rest[1:].strip())
    merge_where_into_generics(generics, where_clause)
    return name, generics, confs, where_clause


def parse_swiftinterface(text: str, module_name: Optional[str] = None,
                         platform: Optional[str] = None,
                         minos: Optional[str] = None) -> ModuleIR:
    mod = ModuleIR()

    # 1. Extract metadata from header comments
    for line in text.splitlines()[:40]:
        s = line.strip()
        if not s.startswith("//"):
            if s:
                break
            continue
        if "swift-module-flags:" in s:
            mn = re.search(r"-module-name\s+([A-Za-z0-9_]+)", s)
            if mn:
                mod.module_name = mn.group(1)
            tg = re.search(r"-target\s+([A-Za-z0-9_.-]+)", s)
            if tg:
                triple = tg.group(1)
                if "simulator" in triple:
                    mod.platform = "ios-simulator"
                elif "ios" in triple:
                    mod.platform = "ios"
                elif "macos" in triple:
                    mod.platform = "macos"
                elif "tvos" in triple:
                    mod.platform = "tvos"
                elif "watchos" in triple:
                    mod.platform = "watchos"
                elif "xros" in triple or "visionos" in triple:
                    mod.platform = "visionos"
                vm = re.search(r"(?:ios|macos|tvos|watchos|xros|visionos)([0-9]+(?:\.[0-9]+)*)", triple)
                if vm:
                    mod.minos = vm.group(1)

    if module_name:
        mod.module_name = module_name
    if platform:
        mod.platform = platform
    if minos:
        mod.minos = minos

    cleaned = preprocess_conditionals(normalize_qualifiers(strip_comments(text)))
    seen_imports: set = set()
    known_classes: set = set()

    def parse_scope(body: str, prefix: str, inherited_flags: int = 0) -> None:
        for raw_hdr, block in split_top_level_decls(body):
            hdr = " ".join(raw_hdr.split())
            if not hdr:
                continue
            attrs, mods, rem = parse_attributes_and_modifiers(hdr)
            if not rem:
                continue
            # Imports
            im = re.match(r"^import\s+([A-Za-z_][A-Za-z0-9_.]*)", rem)
            if im:
                imp = im.group(1)
                if imp not in seen_imports:
                    seen_imports.add(imp)
                    mod.imports.append(imp)
                continue

            flags = inherited_flags | flags_from_attrs_mods(attrs, mods)

            # Skip macros
            if re.match(r"^macro\b", rem):
                continue

            # struct
            if re.match(r"^struct\b", rem):
                sname, generics, confs, where_clause = _parse_type_header(rem[6:])
                if not sname:
                    continue
                fq = f"{prefix}.{sname}" if prefix else sname
                if _is_sendable(confs):
                    flags |= RMOD2_FLAG_SENDABLE
                if _is_view(confs):
                    flags |= RMOD2_FLAG_IS_VIEW
                if _is_observable(confs, flags):
                    flags |= RMOD2_FLAG_OBSERVABLE
                for c in confs:
                    if "Copyable" in c and c.startswith("~"):
                        flags |= RMOD2_FLAG_NONCOPYABLE
                sir = StructIR(
                    name=fq,
                    flags=RMOD_ENUM_FLAG_FROZEN if (flags & RMOD2_FLAG_FROZEN) else 0,
                    swift_flags=flags,
                    vwt_sym=mangle_struct_sym(mod.module_name, fq, "WV"),
                    nominal_sym=mangle_struct_sym(mod.module_name, fq, "Mn"),
                    metadata_sym=mangle_struct_sym(mod.module_name, fq, "N"),
                    conformances=",".join(confs),
                    generics=generics,
                    where_clause=where_clause,
                )
                if block is not None:
                    offset = 0
                    max_align = 1
                    for m_hdr, m_blk in split_top_level_decls(block):
                        m_hdr_clean = " ".join(m_hdr.split())
                        ma, mm, mr = parse_attributes_and_modifiers(m_hdr_clean)
                        mf = flags_from_attrs_mods(ma, mm)
                        if flags & RMOD2_FLAG_MAIN_ACTOR:
                            mf |= RMOD2_FLAG_MAIN_ACTOR
                        if re.match(r"^(struct|enum|class|actor|protocol)\b", mr):
                            parse_scope(m_hdr_clean + (" {" + m_blk + "}" if m_blk is not None else ""), fq, flags & RMOD2_FLAG_MAIN_ACTOR)
                        elif re.match(r"^func\b", mr):
                            fn, fg, fp, fr, ff, fw, fth = _parse_func_sig(mr[4:], mf)
                            if fn:
                                sir.members.append(MemberIR(
                                    kind=RMOD2_MEMBER_FUNC, name=fn, type_or_ret=fr,
                                    signature=_format_func_signature(fp, fr, ff, fth),
                                    mangled_sym=mangle_func_sym(mod.module_name, fq, fn, "F"),
                                    flags=ff, generics=fg, where_clause=fw, params=fp,
                                ))
                        elif re.match(r"^init[?!]?\s*[<(]", mr):
                            fn, fg, fp, fr, ff, fw, fth = _parse_func_sig(mr, mf)
                            sir.members.append(MemberIR(
                                kind=RMOD2_MEMBER_INIT, name="init", type_or_ret=fq,
                                signature=_format_func_signature(fp, fq, ff, fth),
                                mangled_sym=mangle_func_sym(mod.module_name, fq, "init", "C"),
                                flags=ff, generics=fg, where_clause=fw, params=fp,
                            ))
                        elif re.match(r"^(var|let)\b", mr):
                            is_let = mr.startswith("let")
                            vn, vt, vv, vf = _parse_var_decl(mr[3:], is_let, m_blk, mf)
                            if vn:
                                is_computed = bool(vf & RMOD2_FLAG_COMPUTED)
                                is_static = bool(vf & RMOD2_FLAG_STATIC)
                                if not is_computed and not is_static:
                                    wkind, wname = detect_wrapper(ma)
                                    sz, al = estimate_type_layout(vt, wkind)
                                    offset = align_up(offset, al)
                                    sir.fields.append(FieldIR(vn, vt, offset, sz, al, is_let))
                                    if (flags & RMOD2_FLAG_IS_VIEW) or wkind != RMOD2_WRAP_NONE:
                                        sir.view_props.append(ViewPropIR(vn, vt, wname, offset, sz, al, wkind, is_let))
                                    offset += sz
                                    max_align = max(max_align, al)
                                else:
                                    sir.members.append(MemberIR(
                                        kind=RMOD2_MEMBER_LET if is_let else RMOD2_MEMBER_VAR,
                                        name=vn, type_or_ret=vt, signature=vt,
                                        mangled_sym=mangle_func_sym(mod.module_name, fq, vn, "vg" if is_computed else "vpZ"),
                                        setter_sym=mangle_func_sym(mod.module_name, fq, vn, "vs") if (vf & RMOD2_FLAG_HAS_SETTER) else "",
                                        value=vv, flags=vf,
                                    ))
                        elif re.match(r"^typealias\b", mr):
                            tm = re.match(r"^typealias\s+([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.+)$", mr)
                            if tm:
                                sir.members.append(MemberIR(
                                    kind=RMOD2_MEMBER_TYPEALIAS, name=tm.group(1),
                                    type_or_ret=tm.group(2).strip(), signature=tm.group(2).strip(),
                                    flags=mf,
                                ))
                        elif re.match(r"^subscript\b", mr):
                            sir.members.append(MemberIR(
                                kind=RMOD2_MEMBER_SUBSCRIPT, name="subscript",
                                signature=mr, flags=mf | RMOD2_FLAG_COMPUTED,
                            ))
                    sir.size = offset
                    sir.align = max_align
                    sir.stride = align_up(offset, max_align) if offset > 0 else 0
                mod.structs.append(sir)
                for c in confs:
                    if not c.startswith("~") and c != "Sendable":
                        mod.extra_witness_tables.append(WitnessTableIR(
                            conforming_type=f"{mod.module_name}.{fq}",
                            protocol_name=c,
                            symbol=mangle_witness_sym(mod.module_name, fq, c),
                            where_clause=where_clause,
                            flags=RMOD2_WT_CONDITIONAL if where_clause else 0,
                        ))
                continue

            # enum
            if re.match(r"^enum\b", rem):
                ename, generics, confs, where_clause = _parse_type_header(rem[4:])
                if not ename:
                    continue
                fq = f"{prefix}.{ename}" if prefix else ename
                raw_type = ""
                if confs and confs[0].split(".")[-1] in RAW_TYPE_LAYOUTS:
                    raw_type = confs[0]
                if _is_sendable(confs):
                    flags |= RMOD2_FLAG_SENDABLE
                eflags = 0
                if raw_type:
                    eflags |= RMOD_ENUM_FLAG_HAS_RAW_TYPE
                if "indirect" in mods:
                    eflags |= RMOD_ENUM_FLAG_INDIRECT
                if flags & RMOD2_FLAG_FROZEN:
                    eflags |= RMOD_ENUM_FLAG_FROZEN
                eir = EnumIR(
                    name=fq, raw_type=raw_type, flags=eflags, swift_flags=flags,
                    vwt_sym=mangle_enum_sym(mod.module_name, fq, "WV"),
                    nominal_sym=mangle_enum_sym(mod.module_name, fq, "Mn"),
                    metadata_sym=mangle_enum_sym(mod.module_name, fq, "N"),
                    conformances=",".join(confs),
                    generics=generics, where_clause=where_clause,
                )
                if block is not None:
                    tag_idx = 0
                    max_pyld = 0
                    max_align = 1
                    for m_hdr, m_blk in split_top_level_decls(block):
                        m_hdr_clean = " ".join(m_hdr.split())
                        ma, mm, mr = parse_attributes_and_modifiers(m_hdr_clean)
                        mf = flags_from_attrs_mods(ma, mm)
                        if re.match(r"^(struct|enum|class|actor|protocol)\b", mr):
                            parse_scope(m_hdr_clean + (" {" + m_blk + "}" if m_blk is not None else ""), fq, flags & RMOD2_FLAG_MAIN_ACTOR)
                        elif re.match(r"^case\b", mr):
                            for raw_case in split_top_level(mr[4:].strip(), ","):
                                cstr = raw_case.strip()
                                cm = re.match(r"^(`[^`]+`|[A-Za-z_][A-Za-z0-9_]*)", cstr)
                                if not cm:
                                    continue
                                cname = cm.group(1).strip("`")
                                crest = cstr[cm.end():].strip()
                                payload_t = ""
                                has_p = False
                                p_sz = 0
                                raw_v = ""
                                if crest.startswith("("):
                                    pend = find_matching(crest, 0, "(", ")")
                                    if pend != -1:
                                        payload_t = crest[1:pend].strip()
                                        has_p = True
                                        p_sz, p_al = estimate_type_layout(payload_t)
                                        max_pyld = max(max_pyld, p_sz)
                                        max_align = max(max_align, p_al)
                                        crest = crest[pend + 1:].strip()
                                if crest.startswith("="):
                                    raw_v = crest[1:].strip().strip('"')
                                eir.cases.append(EnumCaseIR(cname, payload_t, raw_v, tag_idx, has_p, p_sz))
                                if has_p:
                                    eir.num_payload_cases += 1
                                else:
                                    eir.num_empty_cases += 1
                                tag_idx += 1
                        elif re.match(r"^func\b", mr):
                            fn, fg, fp, fr, ff, fw, fth = _parse_func_sig(mr[4:], mf)
                            if fn:
                                eir.members.append(MemberIR(
                                    kind=RMOD2_MEMBER_FUNC, name=fn, type_or_ret=fr,
                                    signature=_format_func_signature(fp, fr, ff, fth),
                                    mangled_sym=mangle_func_sym(mod.module_name, fq, fn, "F"),
                                    flags=ff, generics=fg, where_clause=fw, params=fp,
                                ))
                        elif re.match(r"^(var|let)\b", mr):
                            is_let = mr.startswith("let")
                            vn, vt, vv, vf = _parse_var_decl(mr[3:], is_let, m_blk, mf)
                            if vn:
                                eir.members.append(MemberIR(
                                    kind=RMOD2_MEMBER_LET if is_let else RMOD2_MEMBER_VAR,
                                    name=vn, type_or_ret=vt, signature=vt,
                                    mangled_sym=mangle_func_sym(mod.module_name, fq, vn, "vg" if (vf & RMOD2_FLAG_COMPUTED) else "vpZ"),
                                    setter_sym=mangle_func_sym(mod.module_name, fq, vn, "vs") if (vf & RMOD2_FLAG_HAS_SETTER) else "",
                                    value=vv, flags=vf,
                                ))
                    if eir.num_payload_cases == 0:
                        eir.tag_kind = RMOD_TAG_NO_PAYLOAD
                        eir.size = 1 if len(eir.cases) <= 256 else 2
                        eir.align = eir.size
                        eir.stride = eir.size
                        eir.tag_byte_offset = 0
                        eir.tag_size = eir.size
                    elif eir.num_payload_cases == 1:
                        eir.tag_kind = RMOD_TAG_SINGLE_PYLD
                        eir.align = max_align
                        eir.size = max_pyld + (1 if eir.num_empty_cases > 0 else 0)
                        eir.stride = align_up(eir.size, eir.align)
                        eir.tag_byte_offset = max_pyld
                        eir.tag_size = 1 if eir.num_empty_cases > 0 else 0
                    else:
                        eir.tag_kind = RMOD_TAG_MULTI_PYLD
                        eir.align = max_align
                        eir.size = max_pyld + 1
                        eir.stride = align_up(eir.size, eir.align)
                        eir.tag_byte_offset = max_pyld
                        eir.tag_size = 1
                mod.enums.append(eir)
                continue

            # protocol
            if re.match(r"^protocol\b", rem):
                pname, generics, confs, where_clause = _parse_type_header(rem[8:])
                if not pname:
                    continue
                fq = f"{prefix}.{pname}" if prefix else pname
                if _is_sendable(confs):
                    flags |= RMOD2_FLAG_SENDABLE
                if any(c in ("AnyObject", "Swift.AnyObject") for c in confs):
                    flags |= RMOD2_FLAG_ANY_OBJECT
                if pname == "Observable":
                    flags |= RMOD2_FLAG_OBSERVABLE
                pir = ProtocolIR(
                    name=fq,
                    inherited=",".join(confs),
                    descriptor_sym=mangle_proto_sym(mod.module_name, fq, "Mp"),
                    where_clause=where_clause,
                    flags=flags,
                    generics=generics,
                )
                assoc_types: List[str] = []
                if block is not None:
                    for m_hdr, m_blk in split_top_level_decls(block):
                        m_hdr_clean = " ".join(m_hdr.split())
                        ma, mm, mr = parse_attributes_and_modifiers(m_hdr_clean)
                        mf = flags_from_attrs_mods(ma, mm)
                        if flags & RMOD2_FLAG_MAIN_ACTOR:
                            mf |= RMOD2_FLAG_MAIN_ACTOR
                        if re.match(r"^associatedtype\b", mr):
                            am = re.match(r"^associatedtype\s+([A-Za-z_][A-Za-z0-9_]*)", mr)
                            if am:
                                an = am.group(1)
                                assoc_types.append(an)
                                pir.reqs.append(ProtoReqIR(
                                    kind=RMOD2_MEMBER_ASSOC_TYPE, name=an,
                                    signature=mr, req_sym=mangle_proto_sym(mod.module_name, fq, f"{len(an)}{an}Tl"),
                                    flags=mf,
                                ))
                        elif re.match(r"^func\b", mr):
                            fn, fg, fp, fr, ff, fw, fth = _parse_func_sig(mr[4:], mf)
                            if fn:
                                pir.reqs.append(ProtoReqIR(
                                    kind=RMOD2_MEMBER_FUNC, name=fn,
                                    signature=_format_func_signature(fp, fr, ff, fth),
                                    return_type=fr,
                                    req_sym=mangle_func_sym(mod.module_name, fq, fn, "FTj"),
                                    flags=ff, generics=fg, where_clause=fw, params=fp,
                                ))
                        elif re.match(r"^init[?!]?\s*[<(]", mr):
                            fn, fg, fp, fr, ff, fw, fth = _parse_func_sig(mr, mf)
                            pir.reqs.append(ProtoReqIR(
                                kind=RMOD2_MEMBER_INIT, name="init",
                                signature=_format_func_signature(fp, "Self", ff, fth),
                                return_type="Self",
                                req_sym=mangle_func_sym(mod.module_name, fq, "init", "CTj"),
                                flags=ff, generics=fg, where_clause=fw, params=fp,
                            ))
                        elif re.match(r"^(var|let)\b", mr):
                            is_let = mr.startswith("let")
                            vn, vt, _, vf = _parse_var_decl(mr[3:], is_let, m_blk, mf)
                            if vn:
                                pir.reqs.append(ProtoReqIR(
                                    kind=RMOD2_MEMBER_LET if is_let else RMOD2_MEMBER_VAR,
                                    name=vn, signature=vt, return_type=vt,
                                    req_sym=mangle_func_sym(mod.module_name, fq, vn, "vgTj"),
                                    flags=vf,
                                ))
                        elif re.match(r"^subscript\b", mr):
                            pir.reqs.append(ProtoReqIR(
                                kind=RMOD2_MEMBER_SUBSCRIPT, name="subscript",
                                signature=mr,
                                req_sym=mangle_func_sym(mod.module_name, fq, "subscript", "igTj"),
                                flags=mf | RMOD2_FLAG_COMPUTED,
                            ))
                pir.associated_types = ",".join(assoc_types)
                mod.protocols.append(pir)
                continue

            # class / actor
            cm_kw = re.match(r"^(class|actor)\b", rem)
            if cm_kw:
                is_actor = cm_kw.group(1) == "actor"
                if is_actor:
                    flags |= RMOD2_FLAG_ACTOR | RMOD2_FLAG_SENDABLE
                cname, generics, confs, where_clause = _parse_type_header(rem[len(cm_kw.group(1)):])
                if not cname:
                    continue
                fq = f"{prefix}.{cname}" if prefix else cname
                known_classes.add(cname)
                known_classes.add(fq)
                superclass = ""
                proto_confs = list(confs)
                if not is_actor and confs:
                    # In Swift, a class's superclass (if any) MUST appear first in the inheritance list.
                    if _looks_like_class_base(confs[0], known_classes) or len(confs) == 1 and confs[0].split(".")[-1] not in ("Sendable", "Observable", "Equatable", "Hashable", "Codable", "Decodable", "Encodable", "Identifiable", "Error", "CustomStringConvertible", "AnyObject"):
                        if not confs[0].split(".")[-1].endswith("able") and not confs[0].split(".")[-1].endswith("Protocol"):
                            superclass = confs[0]
                            proto_confs = confs[1:]
                if _is_sendable(proto_confs):
                    flags |= RMOD2_FLAG_SENDABLE
                if _is_observable(proto_confs, flags):
                    flags |= RMOD2_FLAG_OBSERVABLE
                cir = ClassIR(
                    name=fq,
                    superclass=superclass,
                    conformances=",".join(proto_confs),
                    nominal_sym=mangle_class_sym(mod.module_name, fq, "Mn"),
                    metadata_sym=mangle_class_sym(mod.module_name, fq, "N"),
                    class_size=16,  # isa (8) + refcount (8) header
                    class_align=8,
                    flags=flags,
                    generics=generics,
                    where_clause=where_clause,
                )
                if block is not None:
                    offset = 16
                    slot = 0
                    for m_hdr, m_blk in split_top_level_decls(block):
                        m_hdr_clean = " ".join(m_hdr.split())
                        ma, mm, mr = parse_attributes_and_modifiers(m_hdr_clean)
                        mf = flags_from_attrs_mods(ma, mm)
                        if flags & RMOD2_FLAG_MAIN_ACTOR:
                            mf |= RMOD2_FLAG_MAIN_ACTOR
                        if re.match(r"^(struct|enum|class|actor|protocol)\b", mr):
                            parse_scope(m_hdr_clean + (" {" + m_blk + "}" if m_blk is not None else ""), fq, flags & RMOD2_FLAG_MAIN_ACTOR)
                        elif re.match(r"^func\b", mr):
                            fn, fg, fp, fr, ff, fw, fth = _parse_func_sig(mr[4:], mf)
                            if fn:
                                cir.vtable.append(VTableEntryIR(
                                    slot_index=slot, kind=RMOD2_MEMBER_FUNC, name=fn,
                                    signature=_format_func_signature(fp, fr, ff, fth),
                                    return_type=fr,
                                    mangled_sym=mangle_func_sym(mod.module_name, fq, fn, "FTj" if not (ff & RMOD2_FLAG_FINAL) else "F"),
                                    flags=ff, generics=fg, params=fp,
                                ))
                                slot += 1
                        elif re.match(r"^init[?!]?\s*[<(]", mr):
                            fn, fg, fp, fr, ff, fw, fth = _parse_func_sig(mr, mf)
                            cir.vtable.append(VTableEntryIR(
                                slot_index=slot, kind=RMOD2_MEMBER_INIT, name="init",
                                signature=_format_func_signature(fp, fq, ff, fth),
                                return_type=fq,
                                mangled_sym=mangle_func_sym(mod.module_name, fq, "init", "C"),
                                flags=ff, generics=fg, params=fp,
                            ))
                            slot += 1
                        elif re.match(r"^(var|let)\b", mr):
                            is_let = mr.startswith("let")
                            vn, vt, _, vf = _parse_var_decl(mr[3:], is_let, m_blk, mf)
                            if vn:
                                is_computed = bool(vf & RMOD2_FLAG_COMPUTED)
                                is_static = bool(vf & RMOD2_FLAG_STATIC)
                                if not is_computed and not is_static:
                                    sz, al = estimate_type_layout(vt)
                                    offset = align_up(offset, al)
                                    cir.fields.append(FieldIR(vn, vt, offset, sz, al, is_let))
                                    offset += sz
                                if not is_static and (is_computed or not (flags & RMOD2_FLAG_FINAL)):
                                    cir.vtable.append(VTableEntryIR(
                                        slot_index=slot,
                                        kind=RMOD2_MEMBER_LET if is_let else RMOD2_MEMBER_VAR,
                                        name=vn, signature=vt, return_type=vt,
                                        mangled_sym=mangle_func_sym(mod.module_name, fq, vn, "vgTj"),
                                        flags=vf,
                                    ))
                                    slot += 1
                    cir.class_size = align_up(offset, 8)
                mod.classes.append(cir)
                continue

            # extension
            if re.match(r"^extension\b", rem):
                ext_type, generics, confs, where_clause = _parse_type_header(rem[9:])
                if not ext_type:
                    continue
                if where_clause:
                    flags |= RMOD2_FLAG_CONDITIONAL
                if _is_sendable(confs):
                    flags |= RMOD2_FLAG_SENDABLE
                ext_ir = ExtensionIR(
                    extended_type=ext_type,
                    conformances=",".join(confs),
                    where_clause=where_clause,
                    flags=flags,
                    generics=generics,
                )
                if block is not None:
                    for m_hdr, m_blk in split_top_level_decls(block):
                        m_hdr_clean = " ".join(m_hdr.split())
                        ma, mm, mr = parse_attributes_and_modifiers(m_hdr_clean)
                        mf = flags_from_attrs_mods(ma, mm)
                        if flags & RMOD2_FLAG_MAIN_ACTOR:
                            mf |= RMOD2_FLAG_MAIN_ACTOR
                        if re.match(r"^(struct|enum|class|actor|protocol)\b", mr):
                            parse_scope(m_hdr_clean + (" {" + m_blk + "}" if m_blk is not None else ""), ext_type, flags & RMOD2_FLAG_MAIN_ACTOR)
                        elif re.match(r"^func\b", mr):
                            fn, fg, fp, fr, ff, fw, fth = _parse_func_sig(mr[4:], mf)
                            if fn:
                                ext_ir.members.append(MemberIR(
                                    kind=RMOD2_MEMBER_FUNC, name=fn, type_or_ret=fr,
                                    signature=_format_func_signature(fp, fr, ff, fth),
                                    mangled_sym=mangle_func_sym(mod.module_name, ext_type, fn, "F"),
                                    flags=ff, generics=fg, where_clause=fw, params=fp,
                                ))
                        elif re.match(r"^init[?!]?\s*[<(]", mr):
                            fn, fg, fp, fr, ff, fw, fth = _parse_func_sig(mr, mf)
                            ext_ir.members.append(MemberIR(
                                kind=RMOD2_MEMBER_INIT, name="init", type_or_ret=ext_type,
                                signature=_format_func_signature(fp, ext_type, ff, fth),
                                mangled_sym=mangle_func_sym(mod.module_name, ext_type, "init", "C"),
                                flags=ff, generics=fg, where_clause=fw, params=fp,
                            ))
                        elif re.match(r"^(var|let)\b", mr):
                            is_let = mr.startswith("let")
                            vn, vt, vv, vf = _parse_var_decl(mr[3:], is_let, m_blk, mf)
                            if vn:
                                ext_ir.members.append(MemberIR(
                                    kind=RMOD2_MEMBER_LET if is_let else RMOD2_MEMBER_VAR,
                                    name=vn, type_or_ret=vt, signature=vt,
                                    mangled_sym=mangle_func_sym(mod.module_name, ext_type, vn, "vg" if (vf & RMOD2_FLAG_COMPUTED) else "vpZ"),
                                    setter_sym=mangle_func_sym(mod.module_name, ext_type, vn, "vs") if (vf & RMOD2_FLAG_HAS_SETTER) else "",
                                    value=vv, flags=vf,
                                ))
                        elif re.match(r"^typealias\b", mr):
                            tm = re.match(r"^typealias\s+([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.+)$", mr)
                            if tm:
                                ext_ir.members.append(MemberIR(
                                    kind=RMOD2_MEMBER_TYPEALIAS, name=tm.group(1),
                                    type_or_ret=tm.group(2).strip(), signature=tm.group(2).strip(),
                                    flags=mf,
                                ))
                        elif re.match(r"^subscript\b", mr):
                            ext_ir.members.append(MemberIR(
                                kind=RMOD2_MEMBER_SUBSCRIPT, name="subscript",
                                signature=mr, flags=mf | RMOD2_FLAG_COMPUTED,
                            ))
                mod.extensions.append(ext_ir)
                for c in confs:
                    mod.extra_witness_tables.append(WitnessTableIR(
                        conforming_type=ext_type,
                        protocol_name=c,
                        symbol=mangle_witness_sym(mod.module_name, ext_type, c),
                        where_clause=where_clause,
                        flags=RMOD2_WT_EXTENSION | (RMOD2_WT_CONDITIONAL if where_clause else 0),
                    ))
                continue

            # top-level func
            if re.match(r"^func\b", rem):
                fn, fg, fp, fr, ff, fw, fth = _parse_func_sig(rem[4:], flags)
                if fn:
                    mod.funcs.append(FuncIR(
                        name=fn,
                        return_type=fr,
                        mangled_sym=mangle_func_sym(mod.module_name, prefix, fn, "F"),
                        flags=ff & 0xF,
                        swift_flags=ff,
                        throws_type=fth,
                        generics=fg,
                        where_clause=fw,
                        params=fp,
                    ))
                continue

            # top-level let / var
            if re.match(r"^(let|var)\b", rem):
                is_let = rem.startswith("let")
                vn, vt, vv, vf = _parse_var_decl(rem[3:], is_let, block, flags)
                if vn:
                    mod.consts.append(ConstIR(
                        name=vn,
                        type=vt,
                        value=vv,
                        mangled_sym=mangle_func_sym(mod.module_name, prefix, vn, "vp"),
                        flags=vf & 0xF,
                    ))
                continue

    parse_scope(cleaned, "", 0)

    # Canonical sort of extensions to match rmod2_write() and enable O(log E) binary search.
    mod.extensions.sort(key=lambda e: (e.extended_type, e.conformances, e.where_clause))
    return mod


# ---------- RMOD2 binary serializer (bit-identical with rapidmod.c) ----------

class _StrPool:
    def __init__(self) -> None:
        self._buf = bytearray(b"\x00")
        self._map: Dict[str, int] = {"": 0}

    def intern(self, s: Optional[str]) -> int:
        if not s:
            return 0
        off = self._map.get(s)
        if off is not None:
            return off
        off = len(self._buf)
        self._buf.extend(s.encode("utf-8"))
        self._buf.append(0)
        self._map[s] = off
        return off

    @property
    def data(self) -> bytes:
        return bytes(self._buf)


def compute_rmod2_hash(mod: ModuleIR) -> int:
    h = FNV_OFFSET
    h = hash_cstr(h, "RMOD2")
    h = hash_u32(h, RMOD2_VERSION)
    h = hash_cstr(h, mod.module_name)
    h = hash_cstr(h, mod.platform)
    h = hash_cstr(h, mod.minos)

    h = hash_u32(h, len(mod.imports))
    for imp in mod.imports:
        h = hash_cstr(h, imp)

    h = hash_u32(h, len(mod.structs))
    for s in mod.structs:
        h = hash_cstr(h, s.name)
        for v in (s.size, s.align, s.stride, s.extra_inhabitants, s.flags):
            h = hash_u32(h, v)
        for st in (s.vwt_sym, s.nominal_sym, s.metadata_sym, s.conformances):
            h = hash_cstr(h, st)
        h = hash_u32(h, len(s.fields))
        for f in s.fields:
            h = hash_cstr(h, f.name)
            h = hash_cstr(h, f.type)
            for v in (f.byte_offset, f.size, f.align, 1 if f.is_let else 0):
                h = hash_u32(h, v)

    h = hash_u32(h, len(mod.enums))
    for e in mod.enums:
        h = hash_cstr(h, e.name)
        h = hash_cstr(h, e.raw_type)
        for v in (e.size, e.align, e.stride, e.extra_inhabitants, e.tag_kind,
                  e.tag_byte_offset, e.tag_size, e.num_payload_cases, e.num_empty_cases, e.flags):
            h = hash_u32(h, v)
        for st in (e.vwt_sym, e.nominal_sym, e.metadata_sym, e.conformances):
            h = hash_cstr(h, st)
        h = hash_u32(h, len(e.cases))
        for c in e.cases:
            h = hash_cstr(h, c.name)
            h = hash_cstr(h, c.payload_type)
            h = hash_cstr(h, c.raw_value)
            for v in (c.tag, 1 if c.has_payload else 0, c.payload_size):
                h = hash_u32(h, v)

    h = hash_u32(h, len(mod.funcs))
    for f in mod.funcs:
        h = hash_cstr(h, f.name)
        h = hash_cstr(h, f.return_type)
        h = hash_cstr(h, f.mangled_sym)
        h = hash_u32(h, f.flags)
        h = hash_u32(h, len(f.params))
        for p in f.params:
            h = hash_cstr(h, p.label)
            h = hash_cstr(h, p.name)
            h = hash_cstr(h, p.type)
            h = hash_u32(h, p.flags)

    h = hash_u32(h, len(mod.consts))
    for c in mod.consts:
        h = hash_cstr(h, c.name)
        h = hash_cstr(h, c.type)
        h = hash_cstr(h, c.value)
        h = hash_cstr(h, c.mangled_sym)
        h = hash_u32(h, c.flags)

    def _hg(hh: int, gs: Sequence[GenericParamIR]) -> int:
        hh = hash_u32(hh, len(gs))
        for g in gs:
            hh = hash_cstr(hh, g.name)
            hh = hash_cstr(hh, g.constraints)
            hh = hash_u32(hh, g.flags)
        return hh

    def _hp(hh: int, ps: Sequence[ParamIR]) -> int:
        hh = hash_u32(hh, len(ps))
        for p in ps:
            hh = hash_cstr(hh, p.label)
            hh = hash_cstr(hh, p.name)
            hh = hash_cstr(hh, p.type)
            hh = hash_u32(hh, p.flags)
        return hh

    def _hm(hh: int, ms: Sequence[MemberIR]) -> int:
        hh = hash_u32(hh, len(ms))
        for m in ms:
            hh = hash_u32(hh, m.kind)
            for st in (m.name, m.type_or_ret, m.signature, m.mangled_sym, m.setter_sym, m.value):
                hh = hash_cstr(hh, st)
            hh = hash_u32(hh, m.flags)
            hh = _hg(hh, m.generics)
            hh = hash_cstr(hh, m.where_clause)
            hh = _hp(hh, m.params)
        return hh

    h = hash_u32(h, len(mod.structs))
    for s in mod.structs:
        h = hash_u32(h, s.swift_flags)
        h = _hg(h, s.generics)
        h = hash_cstr(h, s.where_clause)
        h = _hm(h, s.members)
        h = hash_u32(h, len(s.view_props))
        for vp in s.view_props:
            h = hash_cstr(h, vp.name)
            h = hash_cstr(h, vp.type)
            h = hash_cstr(h, vp.wrapper_name)
            for v in (vp.byte_offset, vp.size, vp.align, vp.wrapper_kind, 1 if vp.is_let else 0):
                h = hash_u32(h, v)

    h = hash_u32(h, len(mod.enums))
    for e in mod.enums:
        h = hash_u32(h, e.swift_flags)
        h = _hg(h, e.generics)
        h = hash_cstr(h, e.where_clause)
        h = _hm(h, e.members)

    h = hash_u32(h, len(mod.funcs))
    for f in mod.funcs:
        h = hash_u32(h, f.swift_flags)
        h = _hg(h, f.generics)
        h = hash_cstr(h, f.where_clause)
        h = hash_cstr(h, f.throws_type)

    h = hash_u32(h, len(mod.protocols))
    for p in mod.protocols:
        for st in (p.name, p.inherited, p.associated_types, p.descriptor_sym, p.where_clause):
            h = hash_cstr(h, st)
        h = hash_u32(h, p.flags)
        h = _hg(h, p.generics)
        h = hash_u32(h, len(p.reqs))
        for r in p.reqs:
            h = hash_u32(h, r.kind)
            for st in (r.name, r.signature, r.return_type, r.req_sym):
                h = hash_cstr(h, st)
            h = hash_u32(h, r.flags)
            h = _hg(h, r.generics)
            h = hash_cstr(h, r.where_clause)
            h = _hp(h, r.params)
        h = hash_u32(h, len(p.witness_tables))
        for wt in p.witness_tables:
            for st in (wt.conforming_type, wt.protocol_name, wt.symbol, wt.where_clause):
                h = hash_cstr(h, st)
            h = hash_u32(h, wt.flags)

    h = hash_u32(h, len(mod.classes))
    for c in mod.classes:
        for st in (c.name, c.superclass, c.conformances, c.nominal_sym, c.metadata_sym):
            h = hash_cstr(h, st)
        for v in (c.class_size, c.class_align, c.flags):
            h = hash_u32(h, v)
        h = _hg(h, c.generics)
        h = hash_cstr(h, c.where_clause)
        h = hash_u32(h, len(c.fields))
        for f in c.fields:
            h = hash_cstr(h, f.name)
            h = hash_cstr(h, f.type)
            for v in (f.byte_offset, f.size, f.align, 1 if f.is_let else 0):
                h = hash_u32(h, v)
        h = hash_u32(h, len(c.vtable))
        for v in c.vtable:
            h = hash_u32(h, v.slot_index)
            h = hash_u32(h, v.kind)
            for st in (v.name, v.signature, v.return_type, v.mangled_sym):
                h = hash_cstr(h, st)
            h = hash_u32(h, v.flags)
            h = _hg(h, v.generics)
            h = _hp(h, v.params)

    h = hash_u32(h, len(mod.extensions))
    for e in mod.extensions:
        for st in (e.extended_type, e.conformances, e.where_clause):
            h = hash_cstr(h, st)
        h = hash_u32(h, e.flags)
        h = _hg(h, e.generics)
        h = _hm(h, e.members)

    h = hash_u32(h, len(mod.extra_witness_tables))
    for wt in mod.extra_witness_tables:
        for st in (wt.conforming_type, wt.protocol_name, wt.symbol, wt.where_clause):
            h = hash_cstr(h, st)
        h = hash_u32(h, wt.flags)

    return h


def serialize_rmod2(mod: ModuleIR) -> bytes:
    """Serialize ModuleIR into deterministic, mmap-ready RMOD2 bytes."""
    mod.extensions.sort(key=lambda e: (e.extended_type, e.conformances, e.where_clause))
    sp = _StrPool()
    content_hash = compute_rmod2_hash(mod)

    mod_name_off = sp.intern(mod.module_name)
    platform_off = sp.intern(mod.platform)
    minos_off = sp.intern(mod.minos)

    imports_b = bytearray()
    for imp in mod.imports:
        imports_b.extend(struct.pack("<I", sp.intern(imp)))

    structs_b = bytearray()
    fields_b = bytearray()
    fi = 0
    struct_names: List[int] = []
    for s in mod.structs:
        no = sp.intern(s.name)
        struct_names.append(no)
        structs_b.extend(struct.pack(
            "<12I", no, s.size, s.align, s.stride, s.extra_inhabitants, s.flags,
            sp.intern(s.vwt_sym), sp.intern(s.nominal_sym),
            sp.intern(s.metadata_sym), sp.intern(s.conformances),
            fi, len(s.fields),
        ))
        for f in s.fields:
            fields_b.extend(struct.pack(
                "<6I", sp.intern(f.name), sp.intern(f.type),
                f.byte_offset, f.size, f.align, 1 if f.is_let else 0,
            ))
            fi += 1

    enums_b = bytearray()
    cases_b = bytearray()
    ci = 0
    enum_names: List[int] = []
    for e in mod.enums:
        no = sp.intern(e.name)
        enum_names.append(no)
        enums_b.extend(struct.pack(
            "<18I", no, sp.intern(e.raw_type),
            e.size, e.align, e.stride, e.extra_inhabitants,
            e.tag_kind, e.tag_byte_offset, e.tag_size,
            e.num_payload_cases, e.num_empty_cases, e.flags,
            sp.intern(e.vwt_sym), sp.intern(e.nominal_sym),
            sp.intern(e.metadata_sym), sp.intern(e.conformances),
            ci, len(e.cases),
        ))
        for c in e.cases:
            cases_b.extend(struct.pack(
                "<6I", sp.intern(c.name), sp.intern(c.payload_type),
                sp.intern(c.raw_value), c.tag, 1 if c.has_payload else 0, c.payload_size,
            ))
            ci += 1

    funcs_b = bytearray()
    params_b = bytearray()
    pi = 0
    func_names: List[int] = []
    for f in mod.funcs:
        no = sp.intern(f.name)
        func_names.append(no)
        funcs_b.extend(struct.pack(
            "<6I", no, sp.intern(f.return_type), sp.intern(f.mangled_sym),
            f.flags, pi, len(f.params),
        ))
        for p in f.params:
            params_b.extend(struct.pack(
                "<4I", sp.intern(p.label), sp.intern(p.name), sp.intern(p.type), p.flags,
            ))
            pi += 1

    consts_b = bytearray()
    const_names: List[int] = []
    for c in mod.consts:
        no = sp.intern(c.name)
        const_names.append(no)
        consts_b.extend(struct.pack(
            "<5I", no, sp.intern(c.type), sp.intern(c.value), sp.intern(c.mangled_sym), c.flags,
        ))

    # ---- RMOD2 extension arrays ----
    gparams_b = bytearray()
    g_cur = 0
    smeta_b = bytearray()
    emeta_b = bytearray()
    fmeta_b = bytearray()
    protos_b = bytearray()
    preqs_b = bytearray()
    wts_b = bytearray()
    classes_b = bytearray()
    cfields_b = bytearray()
    vtable_b = bytearray()
    exts_b = bytearray()
    members_b = bytearray()
    eparams_b = bytearray()
    vprops_b = bytearray()

    pr_cur = wt_cur = cf_cur = vt_cur = m_cur = ep_cur = vp_cur = 0

    def emit_generics(owner_kind: int, owner_idx: int, gs: Sequence[GenericParamIR]) -> Tuple[int, int]:
        nonlocal g_cur
        start = g_cur
        for i, g in enumerate(gs):
            gparams_b.extend(struct.pack(
                "<6I", owner_kind, owner_idx, i,
                sp.intern(g.name), sp.intern(g.constraints), g.flags,
            ))
            g_cur += 1
        return start, len(gs)

    def emit_eparams(ps: Sequence[ParamIR]) -> Tuple[int, int]:
        nonlocal ep_cur
        start = ep_cur
        for p in ps:
            eparams_b.extend(struct.pack(
                "<4I", sp.intern(p.label), sp.intern(p.name), sp.intern(p.type), p.flags,
            ))
            ep_cur += 1
        return start, len(ps)

    def emit_members(ms: Sequence[MemberIR]) -> Tuple[int, int]:
        nonlocal m_cur
        start = m_cur
        for m in ms:
            mi = m_cur
            gs, gc = emit_generics(RMOD2_OWNER_MEMBER, mi, m.generics)
            ps, pc = emit_eparams(m.params)
            members_b.extend(struct.pack(
                "<13I", m.kind, sp.intern(m.name), sp.intern(m.type_or_ret),
                sp.intern(m.signature), sp.intern(m.mangled_sym), sp.intern(m.setter_sym),
                sp.intern(m.value), m.flags, gs, gc, sp.intern(m.where_clause), ps, pc,
            ))
            m_cur += 1
        return start, len(ms)

    for i, s in enumerate(mod.structs):
        gs, gc = emit_generics(RMOD2_OWNER_STRUCT, i, s.generics)
        ms, mc = emit_members(s.members)
        vp_start = vp_cur
        for vp in s.view_props:
            vprops_b.extend(struct.pack(
                "<8I", sp.intern(vp.name), sp.intern(vp.type), sp.intern(vp.wrapper_name),
                vp.byte_offset, vp.size, vp.align, vp.wrapper_kind, 1 if vp.is_let else 0,
            ))
            vp_cur += 1
        smeta_b.extend(struct.pack(
            "<9I", s.swift_flags, gs, gc, sp.intern(s.where_clause),
            ms, mc, vp_start, len(s.view_props), 0,
        ))

    for i, e in enumerate(mod.enums):
        gs, gc = emit_generics(RMOD2_OWNER_ENUM, i, e.generics)
        ms, mc = emit_members(e.members)
        emeta_b.extend(struct.pack(
            "<7I", e.swift_flags, gs, gc, sp.intern(e.where_clause), ms, mc, 0,
        ))

    for i, f in enumerate(mod.funcs):
        gs, gc = emit_generics(RMOD2_OWNER_FUNC, i, f.generics)
        fmeta_b.extend(struct.pack(
            "<6I", f.swift_flags, gs, gc, sp.intern(f.where_clause),
            sp.intern(f.throws_type), 0,
        ))

    proto_names: List[int] = []
    for i, p in enumerate(mod.protocols):
        no = sp.intern(p.name)
        proto_names.append(no)
        gs, gc = emit_generics(RMOD2_OWNER_PROTOCOL, i, p.generics)
        rs = pr_cur
        for r in p.reqs:
            pri = pr_cur
            rgs, rgc = emit_generics(RMOD2_OWNER_PROTO_REQ, pri, r.generics)
            rps, rpc = emit_eparams(r.params)
            preqs_b.extend(struct.pack(
                "<11I", r.kind, sp.intern(r.name), sp.intern(r.signature),
                sp.intern(r.return_type), sp.intern(r.req_sym), r.flags,
                rgs, rgc, sp.intern(r.where_clause), rps, rpc,
            ))
            pr_cur += 1
        ws = wt_cur
        for wt in p.witness_tables:
            wts_b.extend(struct.pack(
                "<5I", sp.intern(wt.conforming_type), sp.intern(wt.protocol_name),
                sp.intern(wt.symbol), sp.intern(wt.where_clause), wt.flags,
            ))
            wt_cur += 1
        protos_b.extend(struct.pack(
            "<12I", no, sp.intern(p.inherited), sp.intern(p.associated_types),
            sp.intern(p.descriptor_sym), sp.intern(p.where_clause), p.flags,
            gs, gc, rs, len(p.reqs), ws, len(p.witness_tables),
        ))

    for wt in mod.extra_witness_tables:
        wts_b.extend(struct.pack(
            "<5I", sp.intern(wt.conforming_type), sp.intern(wt.protocol_name),
            sp.intern(wt.symbol), sp.intern(wt.where_clause), wt.flags,
        ))
        wt_cur += 1

    class_names: List[int] = []
    for i, c in enumerate(mod.classes):
        no = sp.intern(c.name)
        class_names.append(no)
        gs, gc = emit_generics(RMOD2_OWNER_CLASS, i, c.generics)
        cfs = cf_cur
        for f in c.fields:
            cfields_b.extend(struct.pack(
                "<6I", sp.intern(f.name), sp.intern(f.type),
                f.byte_offset, f.size, f.align, 1 if f.is_let else 0,
            ))
            cf_cur += 1
        vts = vt_cur
        for v in c.vtable:
            vti = vt_cur
            vgs, vgc = emit_generics(RMOD2_OWNER_VTABLE, vti, v.generics)
            vps, vpc = emit_eparams(v.params)
            vtable_b.extend(struct.pack(
                "<12I", v.slot_index, v.kind, sp.intern(v.name), sp.intern(v.signature),
                sp.intern(v.return_type), sp.intern(v.mangled_sym), v.flags,
                vgs, vgc, vps, vpc, 0,
            ))
            vt_cur += 1
        classes_b.extend(struct.pack(
            "<16I", no, sp.intern(c.superclass), sp.intern(c.conformances),
            sp.intern(c.nominal_sym), sp.intern(c.metadata_sym),
            c.class_size, c.class_align, c.flags,
            gs, gc, sp.intern(c.where_clause),
            cfs, len(c.fields), vts, len(c.vtable), 0,
        ))

    for i, e in enumerate(mod.extensions):
        gs, gc = emit_generics(RMOD2_OWNER_EXTENSION, i, e.generics)
        ms, mc = emit_members(e.members)
        exts_b.extend(struct.pack(
            "<8I", sp.intern(e.extended_type), sp.intern(e.conformances),
            sp.intern(e.where_clause), e.flags, gs, gc, ms, mc,
        ))

    strtab = sp.data

    # ---- Build decl_ht ----
    total_decls = (len(mod.structs) + len(mod.enums) + len(mod.funcs) +
                   len(mod.consts) + len(mod.protocols) + len(mod.classes))
    decl_ht_cap = next_pow2(total_decls)
    ht_slots: List[Tuple[int, int, int, int]] = [(RMOD_EMPTY_SLOT, RMOD_DECL_NONE, 0, 0)] * decl_ht_cap
    mask = decl_ht_cap - 1

    def ht_insert(name_off: int, name_str: str, kind: int, index: int) -> None:
        h = hash_name_key(name_str)
        idx = h & mask
        while ht_slots[idx][0] != RMOD_EMPTY_SLOT:
            idx = (idx + 1) & mask
        ht_slots[idx] = (name_off, kind, index, (h >> 32) & 0xFFFFFFFF)

    for i, s in enumerate(mod.structs):
        ht_insert(struct_names[i], s.name, RMOD_DECL_STRUCT, i)
    for i, e in enumerate(mod.enums):
        ht_insert(enum_names[i], e.name, RMOD_DECL_ENUM, i)
    for i, f in enumerate(mod.funcs):
        ht_insert(func_names[i], f.name, RMOD_DECL_FUNC, i)
    for i, c in enumerate(mod.consts):
        ht_insert(const_names[i], c.name, RMOD_DECL_CONST, i)
    for i, p in enumerate(mod.protocols):
        ht_insert(proto_names[i], p.name, RMOD_DECL_PROTOCOL, i)
    for i, c in enumerate(mod.classes):
        ht_insert(class_names[i], c.name, RMOD_DECL_CLASS, i)

    decl_ht_b = bytearray()
    for slot in ht_slots:
        decl_ht_b.extend(struct.pack("<4I", *slot))

    # ---- Compute 8-byte aligned offsets ----
    off = align_up(120, 8)
    imports_off = off; off = align_up(off + len(imports_b), 8)
    structs_off = off; off = align_up(off + len(structs_b), 8)
    fields_off = off; off = align_up(off + len(fields_b), 8)
    enums_off = off; off = align_up(off + len(enums_b), 8)
    cases_off = off; off = align_up(off + len(cases_b), 8)
    funcs_off = off; off = align_up(off + len(funcs_b), 8)
    params_off = off; off = align_up(off + len(params_b), 8)
    consts_off = off; off = align_up(off + len(consts_b), 8)
    decl_ht_off = off; off = align_up(off + len(decl_ht_b), 8)
    strtab_off = off; off = align_up(off + len(strtab), 8)

    ext_hdr_off = off
    off = align_up(ext_hdr_off + 144, 8)
    generic_params_off = off; off = align_up(off + len(gparams_b), 8)
    struct_meta_off = off; off = align_up(off + len(smeta_b), 8)
    enum_meta_off = off; off = align_up(off + len(emeta_b), 8)
    func_meta_off = off; off = align_up(off + len(fmeta_b), 8)
    protocols_off = off; off = align_up(off + len(protos_b), 8)
    proto_reqs_off = off; off = align_up(off + len(preqs_b), 8)
    witness_tables_off = off; off = align_up(off + len(wts_b), 8)
    classes_off = off; off = align_up(off + len(classes_b), 8)
    class_fields_off = off; off = align_up(off + len(cfields_b), 8)
    vtable_entries_off = off; off = align_up(off + len(vtable_b), 8)
    extensions_off = off; off = align_up(off + len(exts_b), 8)
    members_off = off; off = align_up(off + len(members_b), 8)
    ext_params_off = off; off = align_up(off + len(eparams_b), 8)
    view_props_off = off

    hdr = struct.pack(
        "<5s3sIIQ24I",
        RMOD2_MAGIC, b"\x00\x00\x00", RMOD2_VERSION, 0, content_hash,
        mod_name_off, platform_off, minos_off,
        len(mod.imports), len(mod.structs), fi,
        len(mod.enums), ci, len(mod.funcs), pi, len(mod.consts),
        decl_ht_cap,
        imports_off, structs_off, fields_off, enums_off, cases_off,
        funcs_off, params_off, consts_off, decl_ht_off,
        strtab_off, len(strtab), ext_hdr_off,
    )
    ext_hdr = struct.pack(
        "<4sIIIQ30I",
        RMOD2_EXT_MAGIC, RMOD2_VERSION, 0, 0, content_hash,
        g_cur, len(mod.structs), len(mod.enums), len(mod.funcs),
        len(mod.protocols), pr_cur, wt_cur,
        len(mod.classes), cf_cur, vt_cur,
        len(mod.extensions), m_cur, ep_cur, vp_cur,
        generic_params_off, struct_meta_off, enum_meta_off, func_meta_off,
        protocols_off, proto_reqs_off, witness_tables_off,
        classes_off, class_fields_off, vtable_entries_off,
        extensions_off, members_off, ext_params_off, view_props_off,
        0, 0,
    )

    out = bytearray()

    def emit(target: int, data: bytes) -> None:
        if target > len(out):
            out.extend(b"\x00" * (target - len(out)))
        if data:
            out.extend(data)

    emit(0, hdr)
    emit(imports_off, imports_b)
    emit(structs_off, structs_b)
    emit(fields_off, fields_b)
    emit(enums_off, enums_b)
    emit(cases_off, cases_b)
    emit(funcs_off, funcs_b)
    emit(params_off, params_b)
    emit(consts_off, consts_b)
    emit(decl_ht_off, decl_ht_b)
    emit(strtab_off, strtab)
    emit(ext_hdr_off, ext_hdr)
    emit(generic_params_off, gparams_b)
    emit(struct_meta_off, smeta_b)
    emit(enum_meta_off, emeta_b)
    emit(func_meta_off, fmeta_b)
    emit(protocols_off, protos_b)
    emit(proto_reqs_off, preqs_b)
    emit(witness_tables_off, wts_b)
    emit(classes_off, classes_b)
    emit(class_fields_off, cfields_b)
    emit(vtable_entries_off, vtable_b)
    emit(extensions_off, exts_b)
    emit(members_off, members_b)
    emit(ext_params_off, eparams_b)
    emit(view_props_off, vprops_b)
    return bytes(out)


def convert_swiftinterface(text: str, module_name: Optional[str] = None,
                           platform: Optional[str] = None,
                           minos: Optional[str] = None) -> Tuple[bytes, ModuleIR]:
    mod = parse_swiftinterface(text, module_name=module_name, platform=platform, minos=minos)
    return serialize_rmod2(mod), mod


def convert_file(in_path: str, out_path: str, module_name: Optional[str] = None,
                 platform: Optional[str] = None, minos: Optional[str] = None) -> Dict[str, object]:
    t0 = time.perf_counter()
    with open(in_path, "r", encoding="utf-8") as fp:
        text = fp.read()
    blob, mod = convert_swiftinterface(text, module_name=module_name, platform=platform, minos=minos)
    os.makedirs(os.path.dirname(os.path.abspath(out_path)) or ".", exist_ok=True)
    with open(out_path, "wb") as fp:
        fp.write(blob)
    elapsed_ms = (time.perf_counter() - t0) * 1000.0
    return {
        "module": mod.module_name,
        "platform": mod.platform,
        "minos": mod.minos,
        "bytes": len(blob),
        "sha256": hashlib.sha256(blob).hexdigest(),
        "content_hash": f"0x{compute_rmod2_hash(mod):016x}",
        "elapsed_ms": round(elapsed_ms, 3),
        "imports": len(mod.imports),
        "structs": len(mod.structs),
        "enums": len(mod.enums),
        "funcs": len(mod.funcs),
        "consts": len(mod.consts),
        "protocols": len(mod.protocols),
        "classes": len(mod.classes),
        "extensions": len(mod.extensions),
        "witness_tables": sum(len(p.witness_tables) for p in mod.protocols) + len(mod.extra_witness_tables),
        "view_props": sum(len(s.view_props) for s in mod.structs),
    }


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Convert .swiftinterface to deterministic RMOD2 .rapidmod")
    ap.add_argument("input", help="Input .swiftinterface file")
    ap.add_argument("-o", "--output", required=True, help="Output .rapidmod file")
    ap.add_argument("--module-name", default=None, help="Override module name")
    ap.add_argument("--platform", default=None, help="Override platform")
    ap.add_argument("--minos", default=None, help="Override min OS version")
    ap.add_argument("--json", action="store_true", help="Print JSON summary")
    args = ap.parse_args(argv)
    stats = convert_file(args.input, args.output, module_name=args.module_name,
                         platform=args.platform, minos=args.minos)
    if args.json:
        print(json.dumps(stats))
    else:
        print(
            f"RMOD2 {stats['module']} -> {args.output} "
            f"({stats['bytes']} bytes, {stats['elapsed_ms']} ms, sha256={stats['sha256'][:16]}) "
            f"structs={stats['structs']} enums={stats['enums']} funcs={stats['funcs']} "
            f"protocols={stats['protocols']} classes={stats['classes']} exts={stats['extensions']} "
            f"wt={stats['witness_tables']} view_props={stats['view_props']}"
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())
