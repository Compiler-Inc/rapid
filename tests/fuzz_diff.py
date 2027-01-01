#!/usr/bin/env python3
"""
Property-based differential fuzzer for rapidc_v6 vs Apple swift-frontend.

Generates random well-typed Swift library modules (`public func fuzzEntry() -> T`),
compiles and executes each under BOTH:
  1. Apple swift-frontend (oracle) + clang
  2. rapidc_v6 + rapid-ld (with clang fallback if rapid-ld is missing/unsupported)

Compares (exit_code, exact stdout). Saves any mismatch or rapidc_v6 runtime crash
as a reproducer in `--repro-dir` (default: ~/.cache/rapid/repro).

Compatible with Python 3.9+.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import json
import os
import random
import shutil
import subprocess
import sys
import tempfile
import time
from collections import Counter
from typing import Any, Dict, List, Optional, Tuple


DEFAULT_TCLIB = (
    "/Applications/Xcode.app/Contents/Developer/Toolchains/"
    "XcodeDefault.xctoolchain/usr/lib/swift/macosx"
)


def detect_sdk_path() -> str:
    try:
        out = subprocess.check_output(["xcrun", "--show-sdk-path"], text=True).strip()
        if out:
            return out
    except Exception:
        pass
    return "/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"


def detect_swift_frontend() -> List[str]:
    found = shutil.which("swift-frontend")
    if found:
        return [found]
    return ["xcrun", "swift-frontend"]


def build_drivers(workdir: str, sdk_path: str, sf_cmd: List[str], module_name: str = "FuzzMod") -> Dict[str, str]:
    """Precompile tiny immutable Driver_<Ret>.o files for Int, Bool, String."""
    drivers: Dict[str, str] = {}
    stub_dir = os.path.join(workdir, "_stubs")
    os.makedirs(stub_dir, exist_ok=True)
    specs = {
        "Int": "public func fuzzEntry() -> Int { return 0 }\n",
        "Bool": "public func fuzzEntry() -> Bool { return false }\n",
        "String": 'public func fuzzEntry() -> String { return "" }\n',
    }
    for ret_ty, stub_code in specs.items():
        stub_src = os.path.join(stub_dir, f"stub_{ret_ty}.swift")
        stub_mod_dir = os.path.join(stub_dir, f"mod_{ret_ty}")
        os.makedirs(stub_mod_dir, exist_ok=True)
        stub_mod = os.path.join(stub_mod_dir, f"{module_name}.swiftmodule")
        stub_obj = os.path.join(stub_dir, f"stub_{ret_ty}.o")
        drv_src = os.path.join(stub_dir, f"drv_{ret_ty}.swift")
        drv_obj = os.path.join(stub_dir, f"drv_{ret_ty}.o")

        with open(stub_src, "w", encoding="utf-8") as f:
            f.write(stub_code)
        with open(drv_src, "w", encoding="utf-8") as f:
            f.write(f"import {module_name}\nprint(fuzzEntry())\n")

        r1 = subprocess.run(
            sf_cmd + [
                "-c", "-Onone", "-parse-as-library",
                "-emit-module", "-emit-module-path", stub_mod,
                "-sdk", sdk_path, "-module-name", module_name,
                "-o", stub_obj, stub_src,
            ],
            text=True, capture_output=True,
        )
        if r1.returncode != 0:
            raise RuntimeError(f"Failed building stub module for {ret_ty}: {r1.stderr}")

        r2 = subprocess.run(
            sf_cmd + [
                "-c", "-Onone",
                "-sdk", sdk_path, "-I", stub_mod_dir,
                "-module-name", f"Driver_{ret_ty}",
                "-o", drv_obj, drv_src,
            ],
            text=True, capture_output=True,
        )
        if r2.returncode != 0:
            raise RuntimeError(f"Failed building driver for {ret_ty}: {r2.stderr}")
        drivers[ret_ty] = drv_obj
    return drivers


def link_macos(
    exe_path: str,
    drv_obj: str,
    mod_obj: str,
    sdk_path: str,
    tc_lib: str,
    rapid_ld: Optional[str] = None,
    macos_symmap: Optional[str] = None,
    use_rapid_ld: bool = False,
) -> Tuple[bool, str, str]:
    """Returns (ok, linker_used, err_msg)."""
    if use_rapid_ld and rapid_ld and macos_symmap and os.path.exists(rapid_ld) and os.path.exists(macos_symmap):
        rld = subprocess.run(
            [rapid_ld, "--platform", "macos", "--symmap", macos_symmap, "-o", exe_path, drv_obj, mod_obj],
            text=True, capture_output=True,
        )
        if rld.returncode == 0 and os.path.exists(exe_path):
            return True, "rapid-ld", ""
        rld_err = (rld.stderr or rld.stdout).strip()[:200]
        # Fallback to clang so we separate rapid-ld issues from rapidc codegen bugs.
        swift_lib = os.path.join(sdk_path, "usr/lib/swift")
        cl = subprocess.run(
            [
                "clang", "-arch", "arm64", "-isysroot", sdk_path,
                "-L", tc_lib, "-L", swift_lib,
                "-Wl,-rpath,/usr/lib/swift",
                "-framework", "Foundation",
                drv_obj, mod_obj,
                "-lswiftCore", "-lswiftSwiftOnoneSupport",
                "-o", exe_path,
            ],
            text=True, capture_output=True,
        )
        if cl.returncode == 0 and os.path.exists(exe_path):
            return True, "clang_fallback", rld_err
        return False, "both_failed", f"rapid-ld: {rld_err} | clang: {(cl.stderr or cl.stdout).strip()[:200]}"

    swift_lib = os.path.join(sdk_path, "usr/lib/swift")
    cl = subprocess.run(
        [
            "clang", "-arch", "arm64", "-isysroot", sdk_path,
            "-L", tc_lib, "-L", swift_lib,
            "-Wl,-rpath,/usr/lib/swift",
            "-framework", "Foundation",
            drv_obj, mod_obj,
            "-lswiftCore", "-lswiftSwiftOnoneSupport",
            "-o", exe_path,
        ],
        text=True, capture_output=True,
    )
    if cl.returncode == 0 and os.path.exists(exe_path):
        return True, "clang", ""
    return False, "clang_failed", (cl.stderr or cl.stdout).strip()[:250]


# ---------------------------------------------------------------------------
# Random Well-Typed Overflow-Safe Swift Program Generator
# ---------------------------------------------------------------------------

def _gen_int_expr(rng: random.Random, vars_int: List[str], depth: int) -> str:
    if depth <= 0 or (vars_int and rng.random() < 0.35):
        if vars_int and rng.random() < 0.7:
            return rng.choice(vars_int)
        return str(rng.randint(-40, 40))

    choice = rng.random()
    if choice < 0.25:
        a = _gen_int_expr(rng, vars_int, depth - 1)
        b = _gen_int_expr(rng, vars_int, depth - 1)
        return f"(({a}) + ({b}))"
    elif choice < 0.48:
        a = _gen_int_expr(rng, vars_int, depth - 1)
        b = _gen_int_expr(rng, vars_int, depth - 1)
        return f"(({a}) - ({b}))"
    elif choice < 0.68:
        # Overflow-safe small multiplier
        a = _gen_int_expr(rng, vars_int, depth - 1)
        k = rng.choice([-5, -3, -2, 2, 3, 4, 5])
        return f"(({a}) * ({k}))"
    elif choice < 0.80:
        # Division by guaranteed non-zero small positive divisor
        a = _gen_int_expr(rng, vars_int, depth - 1)
        d = rng.randint(2, 7)
        return f"(({a}) / {d})"
    elif choice < 0.92:
        # Modulo by guaranteed non-zero small positive divisor
        a = _gen_int_expr(rng, vars_int, depth - 1)
        d = rng.randint(2, 9)
        return f"(({a}) % {d})"
    else:
        a = _gen_int_expr(rng, vars_int, depth - 1)
        return f"(-({a}))"


def _gen_bool_expr(rng: random.Random, vars_int: List[str], vars_bool: List[str], depth: int) -> str:
    if depth <= 0:
        if vars_bool and rng.random() < 0.45:
            return rng.choice(vars_bool)
        if vars_int:
            op = rng.choice(["<", "<=", ">", ">=", "==", "!="])
            lhs = _gen_int_expr(rng, vars_int, 1)
            rhs = str(rng.randint(-30, 30)) if rng.random() < 0.5 else rng.choice(vars_int)
            return f"(({lhs}) {op} ({rhs}))"
        return rng.choice(["true", "false"])

    c = rng.random()
    if c < 0.35:
        op = rng.choice(["&&", "||"])
        a = _gen_bool_expr(rng, vars_int, vars_bool, depth - 1)
        b = _gen_bool_expr(rng, vars_int, vars_bool, depth - 1)
        return f"(({a}) {op} ({b}))"
    elif c < 0.55:
        a = _gen_bool_expr(rng, vars_int, vars_bool, depth - 1)
        return f"(!({a}))"
    else:
        op = rng.choice(["<", "<=", ">", ">=", "==", "!="])
        a = _gen_int_expr(rng, vars_int, 1)
        b = _gen_int_expr(rng, vars_int, 1)
        return f"(({a}) {op} ({b}))"


def generate_program(rng: random.Random, idx: int, ext_prob: float = 0.20) -> Tuple[str, str, List[str]]:
    """
    Returns (swift_source, return_type, features_used).
    Guarantees well-typed Swift and overflow-safe/div-by-zero-safe Int math.
    """
    features: List[str] = ["int_expr", "bool_logic"]
    use_ext = rng.random() < ext_prob
    lines: List[str] = []

    # Decide return type: mostly Int (deep arithmetic/control-flow fuzzing),
    # sometimes String or Bool.
    r_roll = rng.random()
    if r_roll < 0.72:
        ret_ty = "Int"
    elif r_roll < 0.86:
        ret_ty = "Bool"
    else:
        ret_ty = "String"

    # Optionally emit struct
    has_struct = rng.random() < 0.65
    if has_struct:
        features.append("struct")
        k1 = rng.randint(1, 5)
        k2 = rng.randint(-5, 5)
        if k2 == 0:
            k2 = 1
        lines.append("public struct FBox {")
        lines.append("    public var a: Int")
        lines.append("    public var b: Int")
        lines.append("    public var flag: Bool")
        lines.append("    public func score() -> Int {")
        lines.append(f"        if flag {{ return ((a * {k1}) + b) % 1009 }} else {{ return ((b * {k2}) - a) % 1009 }}")
        lines.append("    }")
        lines.append("}")
        lines.append("")

    # Optionally emit enum (simple or payload)
    has_enum = rng.random() < 0.60
    enum_payload = False
    if has_enum:
        enum_payload = rng.random() < 0.55
        if enum_payload:
            features.append("enum_payload")
            lines.append("public enum FTag {")
            lines.append("    case num(Int)")
            lines.append("    case alt(Int)")
            lines.append("    case none")
            lines.append("}")
        else:
            features.append("enum_unit")
            lines.append("public enum FTag {")
            lines.append("    case low")
            lines.append("    case mid")
            lines.append("    case high")
            lines.append("}")
        lines.append("")

    # Emit 1-2 helper functions
    has_helper = rng.random() < 0.75
    if has_helper:
        features.append("func_helper")
        a_init = rng.randint(1, 4)
        b_init = rng.randint(-10, 10)
        lines.append("func fHelper(_ p: Int, _ q: Int) -> Int {")
        lines.append(f"    let r = (p % 97) * {a_init} + (q % 53) + ({b_init})")
        if rng.random() < 0.5:
            features.append("switch")
            lines.append("    let m = ((r % 4) + 4) % 4")
            lines.append("    switch m {")
            lines.append(f"    case 0: return r + {rng.randint(1, 9)}")
            lines.append(f"    case 1: return r - {rng.randint(1, 9)}")
            lines.append(f"    case 2: return (r * 2) % 1009")
            lines.append("    default: return -r")
            lines.append("    }")
        else:
            lines.append("    return r % 1009")
        lines.append("}")
        lines.append("")

    # Optional small recursive helper with guaranteed bounded depth
    if rng.random() < 0.30:
        features.append("recursion")
        lines.append("func fRec(_ n: Int) -> Int {")
        lines.append("    if n <= 0 { return 1 }")
        lines.append(f"    return (fRec(n - 1) + n * {rng.randint(1, 3)}) % 1009")
        lines.append("}")
        lines.append("")
        has_rec = True
    else:
        has_rec = False

    # Entry function
    lines.append(f"public func fuzzEntry() -> {ret_ty} {{")
    v_int: List[str] = ["acc", "x", "y"]
    v_bool: List[str] = ["cond"]
    lines.append(f"    var acc: Int = {rng.randint(-20, 20)}")
    lines.append(f"    var x: Int = {rng.randint(-30, 30)}")
    lines.append(f"    let y: Int = {rng.randint(-30, 30)}")
    lines.append(f"    var cond: Bool = {_gen_bool_expr(rng, ['x', 'y'], [], 1)}")

    # Generate 3-6 statements
    n_stmts = rng.randint(3, 6)
    for si in range(n_stmts):
        # Always keep acc and x bounded so no 64-bit overflow can ever occur.
        if si > 0 and si % 2 == 0:
            lines.append("    acc = acc % 1009")
            lines.append("    x = x % 503")
        kind = rng.choice(["assign", "if", "while", "for_in", "switch"])
        if kind == "assign":
            expr = _gen_int_expr(rng, v_int, rng.randint(1, 2))
            lines.append(f"    acc = (acc + ({expr})) % 1009")
            if rng.random() < 0.5:
                bexpr = _gen_bool_expr(rng, v_int, v_bool, 1)
                lines.append(f"    cond = {bexpr}")
        elif kind == "if":
            features.append("if_else")
            bexpr = _gen_bool_expr(rng, v_int, v_bool, 1)
            e1 = _gen_int_expr(rng, v_int, 1)
            e2 = _gen_int_expr(rng, v_int, 1)
            lines.append(f"    if {bexpr} {{")
            lines.append(f"        acc = (acc + ({e1})) % 1009")
            lines.append("    } else {")
            lines.append(f"        acc = (acc - ({e2})) % 1009")
            lines.append("    }")
        elif kind == "while":
            features.append("while")
            wvar = f"wi{si}"
            limit = rng.randint(2, 6)
            step = rng.randint(1, 2)
            lines.append(f"    var {wvar}: Int = 0")
            lines.append(f"    while {wvar} < {limit} {{")
            lines.append(f"        acc = (acc + {wvar} * {rng.randint(1, 4)} + (x % 7)) % 1009")
            lines.append(f"        {wvar} += {step}")
            lines.append("    }")
        elif kind == "for_in":
            features.append("for_in")
            fvar = f"fi{si}"
            hi = rng.randint(2, 6)
            op = "..<" if rng.random() < 0.6 else "..."
            lines.append(f"    for {fvar} in 0{op}{hi} {{")
            lines.append(f"        acc = (acc + {fvar} + (y % 5)) % 1009")
            lines.append("    }")
        elif kind == "switch":
            features.append("switch")
            swvar = f"swk{si}"
            lines.append(f"    let {swvar} = ((acc % 3) + 3) % 3")
            lines.append(f"    switch {swvar} {{")
            lines.append(f"    case 0: acc = (acc + {rng.randint(1, 17)}) % 1009")
            lines.append(f"    case 1: x = (x + {rng.randint(1, 13)}) % 503")
            lines.append(f"    default: acc = (acc - x) % 1009")
            lines.append("    }")

    # Integrate struct
    if has_struct:
        lines.append(f"    let bx = FBox(a: x % 101, b: y % 101, flag: cond)")
        lines.append("    acc = (acc + bx.score()) % 1009")

    # Integrate enum
    if has_enum:
        if enum_payload:
            lines.append("    var tg: FTag = FTag.none")
            lines.append("    if cond { tg = FTag.num(x % 50) } else { tg = FTag.alt(y % 50) }")
            lines.append("    switch tg {")
            lines.append("    case .num(let v): acc = (acc + v) % 1009")
            lines.append("    case .alt(let v): acc = (acc - v) % 1009")
            lines.append("    case .none: acc = (acc + 7) % 1009")
            lines.append("    }")
        else:
            lines.append("    var tg: FTag = FTag.mid")
            lines.append("    if acc > 0 { tg = FTag.high } else { tg = FTag.low }")
            lines.append("    switch tg {")
            lines.append("    case .low: acc = (acc - 3) % 1009")
            lines.append("    case .mid: acc = (acc + 5) % 1009")
            lines.append("    case .high: acc = (acc + 11) % 1009")
            lines.append("    }")

    # Integrate helpers
    if has_helper:
        lines.append("    acc = (acc + fHelper(acc, x)) % 1009")
    if has_rec:
        lines.append(f"    acc = (acc + fRec({rng.randint(1, 5)})) % 1009")

    # Optional extended constructs (Optionals, [Int], closures, String interpolation)
    ext_choice = None
    if use_ext:
        ext_choice = rng.choice(["optional", "array", "closure", "string_interp"])
        features.append(f"ext:{ext_choice}")
        if ext_choice == "optional":
            lines.append("    var optVal: Int? = nil")
            lines.append("    if cond { optVal = acc % 31 }")
            lines.append("    acc = (acc + (optVal ?? 13)) % 1009")
        elif ext_choice == "array":
            elems = [str(rng.randint(-15, 15)) for _ in range(rng.randint(3, 5))]
            lines.append(f"    let arr: [Int] = [{', '.join(elems)}]")
            lines.append("    for item in arr { acc = (acc + item) % 1009 }")
        elif ext_choice == "closure":
            ck = rng.randint(1, 4)
            lines.append(f"    let fn = {{ (z: Int) -> Int in return (z * {ck} + 1) % 1009 }}")
            lines.append("    acc = (acc + fn(x % 41)) % 1009")
        elif ext_choice == "string_interp" and ret_ty == "String":
            lines.append('    return "r=\\(acc):\\(cond)"')
            lines.append("}")
            return "\n".join(lines) + "\n", ret_ty, sorted(set(features))
        elif ext_choice == "string_interp":
            lines.append('    let lbl: String = "v=\\(acc)"')
            lines.append("    if lbl.count > 0 { acc = (acc + 1) % 1009 }")

    # Final return
    if ret_ty == "Int":
        lines.append("    return acc")
    elif ret_ty == "Bool":
        lines.append("    return (acc > 0) && (cond || (x >= y))")
    else:
        features.append("string_ops")
        words = ["alpha", "beta", "gamma", "delta", "zero", "pos", "neg"]
        w1 = rng.choice(words)
        w2 = rng.choice(words)
        if rng.random() < 0.55:
            lines.append(f'    if acc >= 0 {{ return "{w1}" + "_" + "{w2}" }} else {{ return "{w2}" + "!" }}')
        else:
            lines.append(f'    let s1 = "{w1}"')
            lines.append(f'    let s2 = "{w2}"')
            lines.append("    if cond { return s1 } else { return s2 }")
    lines.append("}")
    return "\n".join(lines) + "\n", ret_ty, sorted(set(features))


def classify_rapid_failure(rc: int, out: str) -> str:
    if rc < 0 or rc >= 128:
        return "compiler_crash"
    lo = out.lower()
    if "parse error" in lo:
        return "parse_fail"
    if "fallback" in lo or "unsupported" in lo or "unresolved" in lo:
        return "sema_fallback"
    return "compile_fail"


def save_repro(
    repro_dir: str,
    seed: int,
    idx: int,
    code: str,
    reason: str,
    apple_rc: int,
    apple_out: str,
    rapid_rc: Optional[int],
    rapid_out: Optional[str],
) -> str:
    os.makedirs(repro_dir, exist_ok=True)
    path = os.path.join(repro_dir, f"repro_{seed}_{idx:04d}.swift")
    header = [
        f"// REPRO seed={seed} idx={idx} status={reason}",
        f"// apple: rc={apple_rc} stdout={apple_out.strip()!r}",
        f"// rapid: rc={rapid_rc} stdout={(rapid_out or '').strip()!r}",
        "",
    ]
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(header) + code)
    return path


def run_one_fuzz(
    idx: int,
    seed: int,
    code: str,
    ret_ty: str,
    features: List[str],
    compiler: str,
    sf_cmd: List[str],
    sdk_path: str,
    tc_lib: str,
    drv_obj: str,
    workdir: str,
    repro_dir: str,
    rapid_ld: Optional[str],
    macos_symmap: Optional[str],
    timeout: int,
    sdk_image: Optional[str] = None,
) -> Dict[str, Any]:
    td = os.path.join(workdir, f"p_{idx:04d}")
    os.makedirs(td, exist_ok=True)
    try:
        src = os.path.join(td, "FuzzMod.swift")
        apple_o = os.path.join(td, "FuzzMod_apple.o")
        apple_exe = os.path.join(td, "apple_exe")
        rapid_o = os.path.join(td, "FuzzMod_rapid.o")
        rapid_exe = os.path.join(td, "rapid_exe")
        with open(src, "w", encoding="utf-8") as f:
            f.write(code)

        # 1. Compile with Apple oracle
        a_comp = subprocess.run(
            sf_cmd + [
                "-c", "-Onone", "-parse-as-library",
                "-sdk", sdk_path, "-module-name", "FuzzMod",
                "-o", apple_o, src,
            ],
            text=True, capture_output=True, timeout=timeout * 3,
        )
        if a_comp.returncode != 0:
            return {"idx": idx, "status": "oracle_compile_fail", "features": features, "detail": a_comp.stderr[:200]}

        ok_a, _, err_a = link_macos(apple_exe, drv_obj, apple_o, sdk_path, tc_lib, use_rapid_ld=False)
        if not ok_a:
            return {"idx": idx, "status": "oracle_link_fail", "features": features, "detail": err_a}

        try:
            a_run = subprocess.run([apple_exe], text=True, capture_output=True, timeout=timeout)
        except subprocess.TimeoutExpired:
            return {"idx": idx, "status": "oracle_timeout", "features": features}
        if a_run.returncode != 0:
            return {
                "idx": idx, "status": "oracle_trap", "features": features,
                "detail": f"rc={a_run.returncode} {(a_run.stderr or '').strip()[:150]}",
            }

        # 2. Compile with rapid / rapidc_v6
        try:
            comp_cmd = [compiler, "compile"] if os.path.basename(compiler) == "rapid" else [compiler]
            comp_cmd += ["-c", src, "-o", rapid_o, "--target", "macos", "--module-name", "FuzzMod", "-parse-as-library", "-sdk", sdk_path]
            if sdk_image and os.path.exists(sdk_image):
                comp_cmd += ["--sdk-image", sdk_image]
            r_comp = subprocess.run(
                comp_cmd,
                text=True, capture_output=True, timeout=timeout * 2,
            )
        except subprocess.TimeoutExpired:
            return {"idx": idx, "status": "timeout", "features": features, "stage": "compile"}

        r_msg = (r_comp.stdout + "\n" + r_comp.stderr).strip()
        if r_comp.returncode != 0 or not os.path.exists(rapid_o):
            st = classify_rapid_failure(r_comp.returncode, r_msg)
            repro = None
            if st == "compiler_crash":
                repro = save_repro(repro_dir, seed, idx, code, st, a_run.returncode, a_run.stdout, r_comp.returncode, r_msg)
            # Extract concise reason
            reason = r_msg.splitlines()[0] if r_msg else f"rc={r_comp.returncode}"
            if "\t" in reason:
                parts = reason.split("\t")
                reason = parts[-1] if len(parts) >= 3 else reason
            return {"idx": idx, "status": st, "features": features, "reason": reason[:140], "repro": repro}

        # 3. Link with rapid-ld (fallback to clang to isolate linker vs codegen)
        ok_r, linker_used, link_err = link_macos(
            rapid_exe, drv_obj, rapid_o, sdk_path, tc_lib,
            rapid_ld=rapid_ld, macos_symmap=macos_symmap,
            use_rapid_ld=bool(rapid_ld and macos_symmap),
        )
        if not ok_r:
            return {"idx": idx, "status": "link_fail", "features": features, "reason": link_err[:140], "linker": linker_used}

        # 4. Run rapidc_v6 binary
        try:
            r_run = subprocess.run([rapid_exe], text=True, capture_output=True, timeout=timeout)
        except subprocess.TimeoutExpired:
            repro = save_repro(repro_dir, seed, idx, code, "runtime_timeout", a_run.returncode, a_run.stdout, None, "TIMEOUT")
            return {"idx": idx, "status": "timeout", "features": features, "stage": "run", "linker": linker_used, "repro": repro}

        if r_run.returncode == a_run.returncode and r_run.stdout == a_run.stdout:
            return {"idx": idx, "status": "match", "features": features, "linker": linker_used, "ret_ty": ret_ty}

        st = "compiled_crash" if (r_run.returncode < 0 or r_run.returncode >= 128) else "mismatch"
        repro = save_repro(repro_dir, seed, idx, code, st, a_run.returncode, a_run.stdout, r_run.returncode, r_run.stdout)
        return {
            "idx": idx,
            "status": st,
            "features": features,
            "ret_ty": ret_ty,
            "linker": linker_used,
            "apple_rc": a_run.returncode,
            "apple_out": a_run.stdout.strip()[:100],
            "rapid_rc": r_run.returncode,
            "rapid_out": r_run.stdout.strip()[:100],
            "repro": repro,
        }
    finally:
        shutil.rmtree(td, ignore_errors=True)


def run_fuzzer(
    compiler: str,
    count: int = 200,
    seed: Optional[int] = None,
    ext_prob: float = 0.20,
    rapid_ld: Optional[str] = None,
    macos_symmap: Optional[str] = None,
    repro_dir: str = os.environ.get("RAPID_REPRO_DIR", "~/.cache/rapid/repro"),
    jobs: int = 8,
    timeout: int = 5,
    sdk_image: Optional[str] = None,
) -> Dict[str, Any]:
    t0 = time.monotonic()
    if seed is None:
        seed = int.from_bytes(os.urandom(8), "big") & 0x7FFFFFFFFFFFFFFF
    rng = random.Random(seed)
    repro_dir = os.path.expanduser(repro_dir)
    sdk_path = detect_sdk_path()
    sf_cmd = detect_swift_frontend()
    tc_lib = DEFAULT_TCLIB

    # Generate all programs deterministically from seed BEFORE parallel execution.
    programs: List[Tuple[int, str, str, List[str]]] = []
    for i in range(count):
        code, ret_ty, feats = generate_program(rng, i, ext_prob=ext_prob)
        programs.append((i, code, ret_ty, feats))

    with tempfile.TemporaryDirectory(prefix="w5f_fuzz_") as wd:
        drivers = build_drivers(wd, sdk_path, sf_cmd, module_name="FuzzMod")
        results: List[Dict[str, Any]] = []
        with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, jobs)) as ex:
            futs = [
                ex.submit(
                    run_one_fuzz,
                    idx, seed, code, ret_ty, feats,
                    compiler, sf_cmd, sdk_path, tc_lib, drivers[ret_ty],
                    wd, repro_dir, rapid_ld, macos_symmap, timeout, sdk_image,
                )
                for idx, code, ret_ty, feats in programs
            ]
            for fut in concurrent.futures.as_completed(futs):
                results.append(fut.result())

    results.sort(key=lambda r: r["idx"])
    status_counts = Counter(r["status"] for r in results)
    linker_counts = Counter(r.get("linker", "none") for r in results if "linker" in r)
    reason_counts = Counter(r["reason"] for r in results if "reason" in r and r["status"] != "match")
    repros = [
        {
            "idx": r["idx"],
            "status": r["status"],
            "ret_ty": r.get("ret_ty"),
            "apple_rc": r.get("apple_rc"),
            "apple_out": r.get("apple_out"),
            "rapid_rc": r.get("rapid_rc"),
            "rapid_out": r.get("rapid_out"),
            "repro_path": r.get("repro"),
        }
        for r in results
        if r.get("repro")
    ]

    compiled = status_counts["match"] + status_counts["mismatch"] + status_counts["compiled_crash"]
    oracle_ok = sum(
        v for k, v in status_counts.items()
        if k not in ("oracle_compile_fail", "oracle_link_fail", "oracle_timeout", "oracle_trap")
    )
    elapsed_s = round(time.monotonic() - t0, 2)
    return {
        "seed": seed,
        "count": count,
        "ext_prob": ext_prob,
        "elapsed_s": elapsed_s,
        "oracle_ok": oracle_ok,
        "compiled_and_executed": compiled,
        "matched": status_counts["match"],
        "match_rate_of_compiled_pct": round(100.0 * status_counts["match"] / compiled, 2) if compiled else 0.0,
        "match_rate_of_oracle_pct": round(100.0 * status_counts["match"] / oracle_ok, 2) if oracle_ok else 0.0,
        "status_counts": dict(status_counts),
        "linker_counts": dict(linker_counts),
        "top_reasons": [{"count": c, "reason": k} for k, c in reason_counts.most_common(12)],
        "reproducers": repros[:25],
        "total_reproducers_saved": len(repros),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Property-based differential fuzzer for rapidc_v6")
    ap.add_argument("--compiler", required=True, help="Path to rapidc_v6 binary")
    ap.add_argument("--count", type=int, default=200, help="Number of random programs to generate (default 200)")
    ap.add_argument("--seed", type=int, default=None, help="Optional fixed RNG seed for regression repro")
    ap.add_argument("--ext-prob", type=float, default=0.20, help="Probability of extended features (Optional/Array/Closure/Interp)")
    ap.add_argument("--rapid-ld", default=None, help="Path to rapid-ld binary")
    ap.add_argument("--macos-symmap", default=None, help="Path to legacy_macos_symmap.bin")
    default_img = os.path.expanduser("~/.cache/rapid/sdk-macos-format6.img")
    ap.add_argument("--sdk-image", default=default_img if os.path.exists(default_img) else None, help="Path to sdk-macos-format6.img")
    ap.add_argument("--repro-dir", default=os.environ.get("RAPID_REPRO_DIR", "~/.cache/rapid/repro"), help="Directory to save repro_*.swift files")
    ap.add_argument("--jobs", type=int, default=8, help="Parallel worker count")
    ap.add_argument("--timeout", type=int, default=5, help="Per-program execution timeout (seconds)")
    ap.add_argument("--json-out", default=None, help="Optional JSON report output path")
    args = ap.parse_args()

    res = run_fuzzer(
        compiler=args.compiler,
        count=args.count,
        seed=args.seed,
        ext_prob=args.ext_prob,
        rapid_ld=args.rapid_ld,
        macos_symmap=args.macos_symmap,
        repro_dir=args.repro_dir,
        jobs=args.jobs,
        timeout=args.timeout,
        sdk_image=args.sdk_image,
    )

    print(f"=== Tier 4: Differential Fuzzer (seed={res['seed']}) ===")
    print(f"  programs: {res['count']} (oracle_ok={res['oracle_ok']}, elapsed={res['elapsed_s']}s)")
    print(f"  compiled & executed: {res['compiled_and_executed']} / {res['oracle_ok']}")
    print(
        f"  matched: {res['matched']} / {res['compiled_and_executed']} "
        f"({res['match_rate_of_compiled_pct']:.2f}% of compiled, "
        f"{res['match_rate_of_oracle_pct']:.2f}% of oracle_ok)"
    )
    print(f"  status_counts: {res['status_counts']}")
    print(f"  linker_counts: {res['linker_counts']}")
    if res["top_reasons"]:
        print("  top non-match reasons:")
        for item in res["top_reasons"][:8]:
            print(f"    {item['count']:4d} x {item['reason']}")
    if res["reproducers"]:
        print(f"  reproducers saved ({res['total_reproducers_saved']} total):")
        for rp in res["reproducers"][:10]:
            print(
                f"    idx={rp['idx']} {rp['status']} ({rp['ret_ty']}): "
                f"apple=({rp['apple_rc']}, {rp['apple_out']!r}) "
                f"rapid=({rp['rapid_rc']}, {rp['rapid_out']!r}) -> {rp['repro_path']}"
            )

    if args.json_out:
        os.makedirs(os.path.dirname(os.path.abspath(args.json_out)), exist_ok=True)
        with open(args.json_out, "w", encoding="utf-8") as f:
            json.dump(res, f, indent=2)
    return 0


if __name__ == "__main__":
    sys.exit(main())
