#!/usr/bin/env python3
"""
Anti-Overfitting Apple Official `swiftlang/swift` Conformance Scoreboard.

Re-runnable after every compiler wave:
  python3 conformance_scoreboard.py \
      --compiler <path-to-rapidc_v6> \
      --parse-audit <path-to-parse_audit> \
      --swift-tests <path-to-apple_swift_tests> \
      --out <path-to-scoreboard.json>

STRICT ANTI-OVERFITTING PROTOCOL:
  Every Apple test file is deterministically partitioned by:
      sha256(relpath.encode("utf-8")).digest()[0] < 179   (~70% Dev, ~30% Blind Holdout)
  - Dev split: exact passed/total (%) per dir + top 15 generic failure buckets.
  - Blind Holdout split: ONLY aggregate passed/total (%) and integer stage counts!
    ZERO holdout filenames, paths, source snippets, or error strings are ever
    printed, logged, or serialized into scoreboard.json.

Compatible with Python 3.9+.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from collections import Counter
from typing import Any, Dict, List, Optional, Tuple

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

import fuzz_diff  # noqa: E402

TIER1_DIRS = [
    "Parse", "Interpreter", "expr", "stmt", "decl", "type", "Generics", "Concurrency",
]

DEFAULT_RAPID_LD = os.environ.get(
    "RAPID_LD", os.path.expanduser("~/.cache/rapid/rapid-ld/rapid-ld")
)
DEFAULT_MACOS_SYMMAP = os.environ.get(
    "RAPID_MACOS_SYMMAP",
    os.path.expanduser("~/.cache/rapid/legacy_macos_symmap.bin"),
)


def rel_sha256(relpath: str) -> bytes:
    return hashlib.sha256(relpath.encode("utf-8")).digest()


def split_for(relpath: str) -> str:
    return "dev" if rel_sha256(relpath)[0] < 179 else "holdout"


def pct(num: int, den: int) -> float:
    return round(100.0 * num / den, 2) if den > 0 else 0.0


def normalize_parse_error(raw: str) -> str:
    s = raw.strip()
    s = re.sub(r"^\d+\s+x\s+", "", s)
    s = re.sub(r"^parse error at line \d+:\s*", "", s)
    # Strip quoted tokens only if very long to avoid leaking identifiers; keep short grammar tokens.
    def _shorten_tok(m: re.Match) -> str:
        tok = m.group(1)
        if len(tok) > 12 or re.match(r"^[A-Za-z_][A-Za-z0-9_]{8,}$", tok):
            return "(got '<ident>')"
        return m.group(0)
    s = re.sub(r"\(got '([^']*)'\)", _shorten_tok, s)
    if len(s) > 100:
        s = s[:100]
    return s or "unknown parse error"


def normalize_compiler_reason(raw: str) -> str:
    s = raw.strip()
    if "\t" in s:
        parts = s.split("\t")
        s = parts[-1] if len(parts) >= 3 else s
    if s.startswith("parse error"):
        return "parse error"
    s = re.sub(r"'[^']{16,}'", "'<sym>'", s)
    s = re.sub(r"\b(in|on)\s+[A-Za-z_][A-Za-z0-9_\.]*$", r"\1 <decl>", s)
    s = re.sub(r":\s*line \d+", "", s)
    if len(s) > 110:
        s = s[:110]
    return s or "unknown"


# ---------------------------------------------------------------------------
# Tier 1: Apple Official Parser Conformance
# ---------------------------------------------------------------------------

def classify_tier1_file(directory: str, txt: str) -> str:
    """
    Returns one of: 'pos', 'neg_parse', 'skip'.
    Positive: no expected-error, no expected-(warning|note|remark), no RUN: not, no verify-syntax.
    Negative parser tests: inside test/Parse with expected-error OR RUN: not / verify-syntax.
    """
    has_exp_err = bool(re.search(r"expected-error\b|expected-error@", txt))
    has_exp_other = bool(re.search(r"expected-(warning|note|remark)\b|expected-(warning|note|remark)@", txt))
    has_diag_braces = bool(re.search(r"expected-\w+.*\{\{", txt))
    has_run_not = bool(re.search(r"^//\s*RUN:.*\bnot\b\s", txt, re.M))
    has_verify_syntax = bool(re.search(r"^//\s*RUN:.*verify-syntax", txt, re.M))

    if directory == "Parse" and (has_exp_err or has_run_not or has_verify_syntax):
        return "neg_parse"
    if has_exp_err or has_exp_other or has_diag_braces or has_run_not or has_verify_syntax:
        return "skip"
    return "pos"


def run_parse_audit_single(
    parse_audit: str,
    full_path: str,
    td_parent: str,
    idx: int,
    timeout: int = 5,
) -> Tuple[str, str]:
    """
    Runs parse_audit on a 1-file symlink dir.
    Returns (status, raw_error_msg) where status in {'pass', 'fail', 'crash', 'timeout'}.
    """
    sub = os.path.join(td_parent, f"t1_{idx}")
    os.makedirs(sub, exist_ok=True)
    link_path = os.path.join(sub, "f.swift")
    try:
        os.symlink(full_path, link_path)
        proc = subprocess.run(
            [parse_audit, "--top", "1", sub],
            text=True, capture_output=True, timeout=timeout,
        )
        if proc.returncode != 0:
            return "crash", f"exit_rc={proc.returncode}"
        out = proc.stdout
        if re.search(r"files:\s+1\s*/\s*1\b", out):
            return "pass", ""
        if re.search(r"files:\s+0\s*/\s*1\b", out):
            m = re.search(r"^\s*1\s+x\s+(.+)$", out, re.M)
            return "fail", (m.group(1).strip() if m else "parse failure")
        return "crash", "unexpected parse_audit output"
    except subprocess.TimeoutExpired:
        return "timeout", "timeout"
    finally:
        shutil.rmtree(sub, ignore_errors=True)


def run_tier1(
    parse_audit: str,
    swift_tests_root: str,
    jobs: int,
) -> Tuple[Dict[str, Any], List[str], set]:
    """
    Returns (tier1_report, holdout_relpaths, dev_basenames).
    Holdout relpaths are returned ONLY for the final zero-leak self-check.
    """
    t0 = time.monotonic()
    test_root = os.path.join(swift_tests_root, "test")
    tasks: List[Tuple[int, str, str, str, str, str]] = []
    holdout_relpaths: List[str] = []
    dev_basenames: set = set()
    idx = 0

    for d in TIER1_DIRS:
        base = os.path.join(test_root, d)
        if not os.path.isdir(base):
            continue
        for dp, _, fns in os.walk(base):
            for fn in sorted(fns):
                if not fn.endswith(".swift"):
                    continue
                full = os.path.join(dp, fn)
                rel = os.path.relpath(full, swift_tests_root).replace(os.sep, "/")
                sp = split_for(rel)
                if sp == "holdout":
                    holdout_relpaths.append(rel)
                else:
                    dev_basenames.add(fn)
                with open(full, "r", encoding="utf-8", errors="replace") as f:
                    txt = f.read()
                kind = classify_tier1_file(d, txt)
                if kind == "skip":
                    continue
                tasks.append((idx, d, sp, kind, full, rel))
                idx += 1

    per_dir: Dict[str, Dict[str, Dict[str, int]]] = {
        d: {
            "dev": {"passed": 0, "total": 0, "crash": 0, "timeout": 0},
            "holdout": {"passed": 0, "total": 0, "crash": 0, "timeout": 0},
        }
        for d in TIER1_DIRS
    }
    neg_parse: Dict[str, Dict[str, int]] = {
        "dev": {"rejected": 0, "total": 0, "accepted": 0, "crash": 0, "timeout": 0},
        "holdout": {"rejected": 0, "total": 0, "accepted": 0, "crash": 0, "timeout": 0},
    }
    dev_pos_errors: Counter = Counter()

    with tempfile.TemporaryDirectory(prefix="w5f_t1_") as td:
        with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, jobs)) as ex:
            fut_map = {
                ex.submit(run_parse_audit_single, parse_audit, full, td, i): (d, sp, kind)
                for i, d, sp, kind, full, _rel in tasks
            }
            for fut in concurrent.futures.as_completed(fut_map):
                d, sp, kind = fut_map[fut]
                status, raw_err = fut.result()
                if kind == "pos":
                    bucket = per_dir[d][sp]
                    bucket["total"] += 1
                    if status == "pass":
                        bucket["passed"] += 1
                    elif status == "crash":
                        bucket["crash"] += 1
                    elif status == "timeout":
                        bucket["timeout"] += 1
                    if sp == "dev" and status != "pass":
                        dev_pos_errors[normalize_parse_error(raw_err)] += 1
                elif kind == "neg_parse":
                    nb = neg_parse[sp]
                    nb["total"] += 1
                    if status == "fail":
                        nb["rejected"] += 1
                    elif status == "pass":
                        nb["accepted"] += 1
                    elif status == "crash":
                        nb["crash"] += 1
                    elif status == "timeout":
                        nb["timeout"] += 1

    dir_summary: Dict[str, Any] = {}
    tot_dev_p = tot_dev_t = tot_hold_p = tot_hold_t = 0
    tot_dev_c = tot_hold_c = tot_dev_to = tot_hold_to = 0
    for d in TIER1_DIRS:
        dv = per_dir[d]["dev"]
        hv = per_dir[d]["holdout"]
        tot_dev_p += dv["passed"]
        tot_dev_t += dv["total"]
        tot_dev_c += dv["crash"]
        tot_dev_to += dv["timeout"]
        tot_hold_p += hv["passed"]
        tot_hold_t += hv["total"]
        tot_hold_c += hv["crash"]
        tot_hold_to += hv["timeout"]
        dir_summary[d] = {
            "dev": {
                "passed": dv["passed"], "total": dv["total"],
                "pct": pct(dv["passed"], dv["total"]),
                "crash": dv["crash"], "timeout": dv["timeout"],
            },
            "holdout": {
                "passed": hv["passed"], "total": hv["total"],
                "pct": pct(hv["passed"], hv["total"]),
                "crash": hv["crash"], "timeout": hv["timeout"],
            },
        }

    report = {
        "elapsed_s": round(time.monotonic() - t0, 2),
        "positive_by_dir": dir_summary,
        "positive_overall": {
            "dev": {
                "passed": tot_dev_p, "total": tot_dev_t,
                "pct": pct(tot_dev_p, tot_dev_t),
                "crash": tot_dev_c, "timeout": tot_dev_to,
            },
            "holdout": {
                "passed": tot_hold_p, "total": tot_hold_t,
                "pct": pct(tot_hold_p, tot_hold_t),
                "crash": tot_hold_c, "timeout": tot_hold_to,
            },
        },
        "negative_parse_rejection": {
            "dev": {
                "rejected": neg_parse["dev"]["rejected"],
                "total": neg_parse["dev"]["total"],
                "pct": pct(neg_parse["dev"]["rejected"], neg_parse["dev"]["total"]),
                "falsely_accepted": neg_parse["dev"]["accepted"],
                "crash": neg_parse["dev"]["crash"],
                "timeout": neg_parse["dev"]["timeout"],
            },
            "holdout": {
                "rejected": neg_parse["holdout"]["rejected"],
                "total": neg_parse["holdout"]["total"],
                "pct": pct(neg_parse["holdout"]["rejected"], neg_parse["holdout"]["total"]),
                "falsely_accepted": neg_parse["holdout"]["accepted"],
                "crash": neg_parse["holdout"]["crash"],
                "timeout": neg_parse["holdout"]["timeout"],
            },
        },
        "dev_top_failure_patterns": [
            {"count": c, "pattern": p} for p, c in dev_pos_errors.most_common(15)
        ],
    }
    return report, holdout_relpaths, dev_basenames


# ---------------------------------------------------------------------------
# Tier 2: Apple Official test/Interpreter End-to-End Execution Conformance
# ---------------------------------------------------------------------------

def is_interpreter_eligible(txt: str, rel: str) -> bool:
    if "/Inputs/" in "/" + rel:
        return False
    if re.search(r"expected-(error|warning)\b|expected-(error|warning)@", txt):
        return False
    if re.search(r"^//\s*XFAIL:", txt, re.M):
        return False
    if re.search(r"^//\s*UNSUPPORTED:.*(OS=macosx|DARWIN|darwin|objc_interop)", txt, re.M):
        return False
    for r in re.findall(r"^//\s*REQUIRES:(.*)$", txt, re.M):
        if any(
            tok in r
            for tok in [
                "OS=linux", "OS=windows", "OS=android", "OS=freebsd", "OS=openbsd",
                "OS=wasi", "OS=tvos", "OS=watchos", "OS=ios", "OS=xros", "OS=visionos",
                "linux-gnu", "stdlib_runtime_test", "swift_test_mode_optimize",
                "asan", "tsan", "ubsan", "msan", "no_objc_interop",
                "CPU=x86_64", "CPU=i386", "CPU=s390x", "CPU=powerpc",
                "distributed", "embedded", "wasm",
            ]
        ):
            return False
    if re.search(
        r"-import-objc-header|-enable-experimental-cxx-interop|-cxx-interoperability-mode|"
        r"swift-test\b|ObjC|objc-bridging|bridging-header|%S/Inputs|%t/.*\.o|%t/.*\.dylib|"
        r"build-script|SwiftShims|StdlibUnittest|StdlibCollectionUnittest|split-file",
        txt,
    ):
        return False
    if re.search(r"^//\s*RUN:.*(\bnot\b\s|-emit-library|parse-as-library.*-emit-module)", txt, re.M):
        return False
    if not re.search(r"\bprint\s*\(", txt):
        return False
    return True


def obj_has_main(obj_path: str) -> bool:
    r = subprocess.run(["nm", "-g", "-U", "-j", obj_path], text=True, capture_output=True)
    if r.returncode != 0:
        return False
    return "_main" in r.stdout.splitlines()


def run_tier2_one(
    idx: int,
    full_path: str,
    split: str,
    compiler: str,
    parse_audit: str,
    sf_cmd: List[str],
    sdk_path: str,
    tc_lib: str,
    rapid_ld: Optional[str],
    macos_symmap: Optional[str],
    wd: str,
    timeout: int,
) -> Tuple[str, str, str]:
    """
    Returns (split, status, dev_reason).
    dev_reason is ALWAYS "" when split == "holdout".
    """
    td = os.path.join(wd, f"t2_{idx}")
    os.makedirs(td, exist_ok=True)
    swift_lib = os.path.join(sdk_path, "usr/lib/swift")
    try:
        apple_o = os.path.join(td, "apple.o")
        apple_exe = os.path.join(td, "apple_exe")
        rapid_o = os.path.join(td, "rapid.o")
        rapid_exe = os.path.join(td, "rapid_exe")

        # 1. Apple oracle compile, link, execute
        try:
            ac = subprocess.run(
                sf_cmd + ["-c", "-Onone", "-sdk", sdk_path, "-module-name", "Main", "-o", apple_o, full_path],
                text=True, capture_output=True, timeout=timeout * 3,
            )
        except subprocess.TimeoutExpired:
            return split, "oracle_skip", ""
        if ac.returncode != 0 or not os.path.exists(apple_o):
            return split, "oracle_skip", ""

        al = subprocess.run(
            [
                "clang", "-arch", "arm64", "-isysroot", sdk_path,
                "-L", tc_lib, "-L", swift_lib, "-Wl,-rpath,/usr/lib/swift",
                "-framework", "Foundation", "-framework", "CoreGraphics",
                apple_o, "-lswiftCore", "-lswiftSwiftOnoneSupport", "-lswift_Concurrency",
                "-o", apple_exe,
            ],
            text=True, capture_output=True, timeout=timeout * 3,
        )
        if al.returncode != 0 or not os.path.exists(apple_exe):
            return split, "oracle_skip", ""

        try:
            ar = subprocess.run([apple_exe], text=True, capture_output=True, timeout=timeout)
        except subprocess.TimeoutExpired:
            return split, "oracle_skip", ""
        if ar.returncode != 0:
            return split, "oracle_skip", ""

        # 2. Check parse_audit first to distinguish parse_fail vs sema_fallback
        pa_status, pa_err = run_parse_audit_single(parse_audit, full_path, td, idx, timeout=timeout)
        if pa_status == "timeout":
            return split, "timeout", ("parse timeout" if split == "dev" else "")
        if pa_status == "crash":
            return split, "parse_fail", ("parse_audit crash" if split == "dev" else "")
        if pa_status == "fail":
            return split, "parse_fail", (normalize_parse_error(pa_err) if split == "dev" else "")

        # 3. rapidc_v6 compile
        try:
            rc = subprocess.run(
                [compiler, "-c", full_path, "-o", rapid_o, "--target", "macos", "--module-name", "Main"],
                text=True, capture_output=True, timeout=timeout * 2,
            )
        except subprocess.TimeoutExpired:
            return split, "timeout", ("compile timeout" if split == "dev" else "")

        out_msg = (rc.stdout + "\n" + rc.stderr).strip()
        if rc.returncode < 0 or rc.returncode >= 128:
            return split, "compiler_crash", (f"crash rc={rc.returncode}" if split == "dev" else "")
        if rc.returncode != 0 or not os.path.exists(rapid_o):
            first_line = out_msg.splitlines()[0] if out_msg else f"rc={rc.returncode}"
            if "parse error" in first_line.lower():
                return split, "parse_fail", (normalize_compiler_reason(first_line) if split == "dev" else "")
            return split, "sema_fallback", (normalize_compiler_reason(first_line) if split == "dev" else "")

        # 4. Check for _main entry symbol (script mode)
        if not obj_has_main(rapid_o):
            return split, "no_main_entry", ("no _main emitted (library-only object)" if split == "dev" else "")

        # 5. Link (rapid-ld primary, clang fallback)
        linked = False
        if rapid_ld and macos_symmap and os.path.exists(rapid_ld) and os.path.exists(macos_symmap):
            rld = subprocess.run(
                [rapid_ld, "--platform", "macos", "--symmap", macos_symmap, "-o", rapid_exe, rapid_o],
                text=True, capture_output=True, timeout=timeout * 2,
            )
            linked = (rld.returncode == 0 and os.path.exists(rapid_exe))
        if not linked:
            rl = subprocess.run(
                [
                    "clang", "-arch", "arm64", "-isysroot", sdk_path,
                    "-L", tc_lib, "-L", swift_lib, "-Wl,-rpath,/usr/lib/swift",
                    "-framework", "Foundation", "-framework", "CoreGraphics",
                    rapid_o, "-lswiftCore", "-lswiftSwiftOnoneSupport", "-lswift_Concurrency",
                    "-o", rapid_exe,
                ],
                text=True, capture_output=True, timeout=timeout * 2,
            )
            if rl.returncode != 0 or not os.path.exists(rapid_exe):
                return split, "link_fail", ("link failed" if split == "dev" else "")

        # 6. Execute & compare
        try:
            rr = subprocess.run([rapid_exe], text=True, capture_output=True, timeout=timeout)
        except subprocess.TimeoutExpired:
            return split, "timeout", ("runtime timeout" if split == "dev" else "")

        if rr.returncode == ar.returncode and rr.stdout == ar.stdout:
            return split, "pass", ""
        return split, "runtime_mismatch", (f"rc {rr.returncode} vs {ar.returncode}" if split == "dev" else "")
    finally:
        shutil.rmtree(td, ignore_errors=True)


def run_tier2(
    compiler: str,
    parse_audit: str,
    swift_tests_root: str,
    sf_cmd: List[str],
    sdk_path: str,
    tc_lib: str,
    rapid_ld: Optional[str],
    macos_symmap: Optional[str],
    jobs: int,
    sample_cap: int,
    timeout: int,
) -> Dict[str, Any]:
    t0 = time.monotonic()
    interp_dir = os.path.join(swift_tests_root, "test", "Interpreter")
    eligible: List[Tuple[bytes, str, str, str]] = []
    if os.path.isdir(interp_dir):
        for dp, _, fns in os.walk(interp_dir):
            for fn in sorted(fns):
                if not fn.endswith(".swift"):
                    continue
                full = os.path.join(dp, fn)
                rel = os.path.relpath(full, swift_tests_root).replace(os.sep, "/")
                with open(full, "r", encoding="utf-8", errors="replace") as f:
                    txt = f.read()
                if is_interpreter_eligible(txt, rel):
                    h = rel_sha256(rel)
                    sp = "dev" if h[0] < 179 else "holdout"
                    eligible.append((h, full, sp, rel))

    eligible.sort(key=lambda x: x[0])
    sampled = eligible[:sample_cap]

    counts: Dict[str, Counter] = {"dev": Counter(), "holdout": Counter()}
    dev_reasons: Counter = Counter()

    with tempfile.TemporaryDirectory(prefix="w5f_t2_") as wd:
        with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, jobs)) as ex:
            futs = [
                ex.submit(
                    run_tier2_one, i, full, sp, compiler, parse_audit,
                    sf_cmd, sdk_path, tc_lib, rapid_ld, macos_symmap, wd, timeout,
                )
                for i, (_h, full, sp, _rel) in enumerate(sampled)
            ]
            for fut in concurrent.futures.as_completed(futs):
                sp, st, reason = fut.result()
                counts[sp][st] += 1
                if sp == "dev" and st not in ("pass", "oracle_skip") and reason:
                    dev_reasons[reason] += 1

    def _summarize(c: Counter) -> Dict[str, Any]:
        oracle_ok = sum(v for k, v in c.items() if k != "oracle_skip")
        return {
            "passed": c["pass"],
            "oracle_ok": oracle_ok,
            "oracle_skip": c["oracle_skip"],
            "pct": pct(c["pass"], oracle_ok),
            "breakdown": {
                "pass": c["pass"],
                "parse_fail": c["parse_fail"],
                "sema_fallback": c["sema_fallback"],
                "no_main_entry": c["no_main_entry"],
                "link_fail": c["link_fail"],
                "runtime_mismatch": c["runtime_mismatch"],
                "compiler_crash": c["compiler_crash"],
                "timeout": c["timeout"],
            },
        }

    return {
        "elapsed_s": round(time.monotonic() - t0, 2),
        "eligible": len(eligible),
        "sampled": len(sampled),
        "sample_cap": sample_cap,
        "dev": _summarize(counts["dev"]),
        "holdout": _summarize(counts["holdout"]),
        "dev_top_failure_buckets": [
            {"count": cnt, "reason": r} for r, cnt in dev_reasons.most_common(15)
        ],
    }


# ---------------------------------------------------------------------------
# Tier 3: Curated 100-Program Valid (70) & Invalid (30) Differential Suite
# ---------------------------------------------------------------------------

CURATED_VALID: List[Tuple[str, str, str, str]] = [
    # (id, category, return_type, swift_source)
    # 1. Arithmetic (6)
    ("arith_add_sub_mul", "arithmetic", "Int",
     "public func runTest() -> Int { let a = 17; let b = 5; return (a + b) * (a - b) }\n"),
    ("arith_div_mod", "arithmetic", "Int",
     "public func runTest() -> Int { return (123 / 7) * 10 + (123 % 7) }\n"),
    ("arith_neg", "arithmetic", "Int",
     "public func runTest() -> Int { let x = -14; let y = 9; return (-x) - y * (-2) }\n"),
    ("arith_precedence", "arithmetic", "Int",
     "public func runTest() -> Int { return 2 + 3 * 4 - 10 / 2 + 7 % 4 }\n"),
    ("arith_wrapping", "arithmetic", "Int",
     "public func runTest() -> Int { let a = 1000; let b = 250; return (a &+ b) &* 2 &- 500 }\n"),
    ("arith_bitwise", "arithmetic", "Int",
     "public func runTest() -> Int { return ((0b1101 & 0b1011) | 0b0010) ^ (1 << 3) }\n"),

    # 2. Control flow (6)
    ("cf_if_else_chain", "control_flow", "Int",
     "public func runTest() -> Int { let x = 42; if x < 10 { return 1 } else if x < 50 { return 2 } else { return 3 } }\n"),
    ("cf_while", "control_flow", "Int",
     "public func runTest() -> Int { var i = 1; var s = 0; while i <= 10 { s += i; i += 1 }; return s }\n"),
    ("cf_repeat_while", "control_flow", "Int",
     "public func runTest() -> Int { var i = 0; var s = 1; repeat { s *= 2; i += 1 } while i < 5; return s }\n"),
    ("cf_for_closed", "control_flow", "Int",
     "public func runTest() -> Int { var s = 0; for i in 1...6 { s += i * i }; return s }\n"),
    ("cf_for_break_continue", "control_flow", "Int",
     "public func runTest() -> Int { var s = 0; for i in 0..<20 { if i % 2 == 0 { continue }; if i > 11 { break }; s += i }; return s }\n"),
    ("cf_nested_loops", "control_flow", "Int",
     "public func runTest() -> Int { var s = 0; for i in 1...4 { for j in 1...3 { s += i * j } }; return s }\n"),

    # 3. Structs (5)
    ("struct_basic", "structs", "Int",
     "public struct Pt { public var x: Int; public var y: Int; public func sum() -> Int { return x + y } }\n"
     "public func runTest() -> Int { let p = Pt(x: 11, y: 31); return p.sum() }\n"),
    ("struct_mutating", "structs", "Int",
     "public struct Acc { public var v: Int; public mutating func add(_ d: Int) { v += d } }\n"
     "public func runTest() -> Int { var a = Acc(v: 10); a.add(5); a.add(7); return a.v }\n"),
    ("struct_computed", "structs", "Int",
     "public struct Rect { public var w: Int; public var h: Int; public var area: Int { return w * h } }\n"
     "public func runTest() -> Int { let r = Rect(w: 6, h: 9); return r.area }\n"),
    ("struct_nested", "structs", "Int",
     "public struct Inner { public var k: Int }\n"
     "public struct Outer { public var a: Inner; public var b: Int }\n"
     "public func runTest() -> Int { let o = Outer(a: Inner(k: 21), b: 4); return o.a.k + o.b }\n"),
    ("struct_static_factory", "structs", "Int",
     "public struct Pair { public var x: Int; public var y: Int; public static func make(_ n: Int) -> Pair { return Pair(x: n, y: n * 2) } }\n"
     "public func runTest() -> Int { let p = Pair.make(8); return p.x + p.y }\n"),

    # 4. Enums (5)
    ("enum_unit", "enums", "Int",
     "public enum Dir { case n; case s; case e; case w }\n"
     "public func runTest() -> Int { let d = Dir.e; switch d { case .n: return 1; case .s: return 2; case .e: return 3; case .w: return 4 } }\n"),
    ("enum_payload_int", "enums", "Int",
     "public enum Val { case num(Int); case empty }\n"
     "public func runTest() -> Int { let v = Val.num(99); switch v { case .num(let x): return x; case .empty: return 0 } }\n"),
    ("enum_payload_string", "enums", "String",
     "public enum Msg { case text(String); case none }\n"
     "public func runTest() -> String { let m = Msg.text(\"ok\"); switch m { case .text(let s): return s; case .none: return \"\" } }\n"),
    ("enum_multi_payload", "enums", "Int",
     "public enum Op { case add(Int, Int); case neg(Int); case zero }\n"
     "public func runTest() -> Int { let o = Op.add(14, 28); switch o { case .add(let a, let b): return a + b; case .neg(let a): return -a; case .zero: return 0 } }\n"),
    ("enum_raw_int", "enums", "Int",
     "public enum Code: Int { case ok = 200; case notFound = 404 }\n"
     "public func runTest() -> Int { return Code.notFound.rawValue - Code.ok.rawValue }\n"),

    # 5. Functions (5)
    ("fn_recursion_fib", "functions", "Int",
     "func fib(_ n: Int) -> Int { if n <= 1 { return n }; return fib(n - 1) + fib(n - 2) }\n"
     "public func runTest() -> Int { return fib(8) }\n"),
    ("fn_mutual_helpers", "functions", "Int",
     "func sq(_ x: Int) -> Int { return x * x }\n"
     "func hyp2(_ a: Int, _ b: Int) -> Int { return sq(a) + sq(b) }\n"
     "public func runTest() -> Int { return hyp2(3, 4) }\n"),
    ("fn_default_param", "functions", "Int",
     "func scale(_ x: Int, by factor: Int = 3) -> Int { return x * factor }\n"
     "public func runTest() -> Int { return scale(5) + scale(5, by: 2) }\n"),
    ("fn_labeled_params", "functions", "Int",
     "func mix(first a: Int, second b: Int, third c: Int) -> Int { return a * 100 + b * 10 + c }\n"
     "public func runTest() -> Int { return mix(first: 1, second: 2, third: 3) }\n"),
    ("fn_tuple_return", "functions", "Int",
     "func divmod(_ a: Int, _ b: Int) -> (Int, Int) { return (a / b, a % b) }\n"
     "public func runTest() -> Int { let r = divmod(23, 5); return r.0 * 10 + r.1 }\n"),

    # 6. Closures (4)
    ("closure_simple", "closures", "Int",
     "public func runTest() -> Int { let f = { (x: Int) -> Int in return x * 3 + 1 }; return f(4) }\n"),
    ("closure_hof", "closures", "Int",
     "func apply(_ x: Int, _ f: (Int) -> Int) -> Int { return f(f(x)) }\n"
     "public func runTest() -> Int { return apply(2, { $0 + 5 }) }\n"),
    ("closure_capture", "closures", "Int",
     "public func runTest() -> Int { let k = 10; let f = { (x: Int) -> Int in return x + k }; return f(7) }\n"),
    ("closure_trailing", "closures", "Int",
     "func combine(_ a: Int, _ b: Int, using op: (Int, Int) -> Int) -> Int { return op(a, b) }\n"
     "public func runTest() -> Int { return combine(6, 7) { $0 * $1 } }\n"),

    # 7. Optionals (4)
    ("opt_if_let", "optionals", "Int",
     "public func runTest() -> Int { let x: Int? = 27; if let v = x { return v + 3 }; return 0 }\n"),
    ("opt_coalesce", "optionals", "Int",
     "public func runTest() -> Int { let a: Int? = nil; let b: Int? = 12; return (a ?? 5) + (b ?? 0) }\n"),
    ("opt_guard_let", "optionals", "Int",
     "func unwrap(_ x: Int?) -> Int { guard let v = x else { return -1 }; return v * 2 }\n"
     "public func runTest() -> Int { return unwrap(9) + unwrap(nil) }\n"),
    ("opt_chaining", "optionals", "Int",
     "public struct Box { public var n: Int }\n"
     "public func runTest() -> Int { let b: Box? = Box(n: 44); return b?.n ?? 0 }\n"),

    # 8. Arrays (4)
    ("arr_literal_subscript", "arrays", "Int",
     "public func runTest() -> Int { let a: [Int] = [10, 20, 30, 40]; return a.count + a[2] }\n"),
    ("arr_for_in", "arrays", "Int",
     "public func runTest() -> Int { let a = [3, 5, 7, 9]; var s = 0; for x in a { s += x }; return s }\n"),
    ("arr_append", "arrays", "Int",
     "public func runTest() -> Int { var a: [Int] = []; a.append(4); a.append(8); a.append(12); return a[0] + a[2] }\n"),
    ("arr_map_filter", "arrays", "Int",
     "public func runTest() -> Int { let a = [1, 2, 3, 4, 5, 6]; return a.filter { $0 % 2 == 0 }.map { $0 * 10 }.reduce(0, +) }\n"),

    # 9. Strings (4)
    ("str_literal", "strings", "String",
     'public func runTest() -> String { return "hello" }\n'),
    ("str_concat", "strings", "String",
     'public func runTest() -> String { return "ab" + "cd" }\n'),
    ("str_interp", "strings", "String",
     'public func runTest() -> String { let n = 42; return "n=\\(n)" }\n'),
    ("str_props", "strings", "Bool",
     'public func runTest() -> Bool { let s = "swift"; return !s.isEmpty && s.count == 5 }\n'),

    # 10. Classes (3)
    ("class_final", "classes", "Int",
     "public final class C { public var v: Int; public init(v: Int) { self.v = v }; public func inc() -> Int { v += 1; return v } }\n"
     "public func runTest() -> Int { let c = C(v: 9); return c.inc() }\n"),
    ("class_aliasing", "classes", "Int",
     "public final class Cell { public var v: Int; public init(_ v: Int) { self.v = v } }\n"
     "public func runTest() -> Int { let a = Cell(1); let b = a; b.v = 77; return a.v }\n"),
    ("class_inherit", "classes", "Int",
     "public class Base { public func val() -> Int { return 10 } }\n"
     "public class Sub: Base { public override func val() -> Int { return super.val() + 5 } }\n"
     "public func runTest() -> Int { let s: Base = Sub(); return s.val() }\n"),

    # 11. Protocols (3)
    ("proto_basic", "protocols", "Int",
     "public protocol Scorable { func score() -> Int }\n"
     "public struct Card: Scorable { public var pts: Int; public func score() -> Int { return pts * 2 } }\n"
     "public func runTest() -> Int { return Card(pts: 8).score() }\n"),
    ("proto_assoc", "protocols", "Int",
     "public protocol Holder { associatedtype Item; func get() -> Item }\n"
     "public struct IntHold: Holder { public var v: Int; public func get() -> Int { return v } }\n"
     "public func runTest() -> Int { return IntHold(v: 33).get() }\n"),
    ("proto_existential", "protocols", "Int",
     "public protocol Val { func n() -> Int }\n"
     "public struct A: Val { public func n() -> Int { return 4 } }\n"
     "public struct B: Val { public func n() -> Int { return 6 } }\n"
     "func read(_ x: any Val) -> Int { return x.n() }\n"
     "public func runTest() -> Int { return read(A()) + read(B()) }\n"),

    # 12. Generics (3)
    ("gen_identity", "generics", "Int",
     "func id<T>(_ x: T) -> T { return x }\n"
     "public func runTest() -> Int { return id(55) }\n"),
    ("gen_struct", "generics", "Int",
     "public struct Wrap<T> { public var value: T }\n"
     "public func runTest() -> Int { let w = Wrap(value: 19); return w.value }\n"),
    ("gen_constrained", "generics", "Bool",
     "func same<T: Equatable>(_ a: T, _ b: T) -> Bool { return a == b }\n"
     "public func runTest() -> Bool { return same(3, 3) && !same(3, 4) }\n"),

    # 13. Error handling (3)
    ("err_do_catch", "error_handling", "Int",
     "enum E: Error { case bad }\n"
     "func f(_ x: Int) throws -> Int { if x < 0 { throw E.bad }; return x * 2 }\n"
     "public func runTest() -> Int { do { return try f(-1) } catch { return 99 } }\n"),
    ("err_try_opt", "error_handling", "Int",
     "enum E: Error { case fail }\n"
     "func g(_ ok: Bool) throws -> Int { if !ok { throw E.fail }; return 7 }\n"
     "public func runTest() -> Int { return ((try? g(true)) ?? 0) + ((try? g(false)) ?? 10) }\n"),
    ("err_typed_throws", "error_handling", "Int",
     "enum MyErr: Error { case neg }\n"
     "func checked(_ x: Int) throws(MyErr) -> Int { if x < 0 { throw .neg }; return x }\n"
     "public func runTest() -> Int { do { return try checked(12) } catch { return -1 } }\n"),

    # 14. Async (2)
    ("async_basic", "async", "Int",
     "import Foundation\n"
     "func compute() async -> Int { return 21 }\n"
     "public func runTest() -> Int {\n"
     "    let sem = DispatchSemaphore(value: 0)\n"
     "    var out = 0\n"
     "    Task { out = await compute() * 2; sem.signal() }\n"
     "    sem.wait()\n"
     "    return out\n"
     "}\n"),
    ("async_chain", "async", "Int",
     "import Foundation\n"
     "func a() async -> Int { return 10 }\n"
     "func b() async -> Int { return await a() + 15 }\n"
     "public func runTest() -> Int {\n"
     "    let sem = DispatchSemaphore(value: 0)\n"
     "    var out = 0\n"
     "    Task { out = await b(); sem.signal() }\n"
     "    sem.wait()\n"
     "    return out\n"
     "}\n"),

    # 15. Codable (2)
    ("codable_roundtrip_int", "codable", "Int",
     "import Foundation\n"
     "struct Item: Codable { var id: Int; var qty: Int }\n"
     "public func runTest() -> Int {\n"
     "    let data = try! JSONEncoder().encode(Item(id: 7, qty: 3))\n"
     "    let dec = try! JSONDecoder().decode(Item.self, from: data)\n"
     "    return dec.id * 10 + dec.qty\n"
     "}\n"),
    ("codable_decode_str", "codable", "String",
     "import Foundation\n"
     "struct User: Codable { var name: String }\n"
     "public func runTest() -> String {\n"
     '    let raw = Data(#"{"name":"ada"}"#.utf8)\n'
     "    let u = try! JSONDecoder().decode(User.self, from: raw)\n"
     "    return u.name\n"
     "}\n"),

    # 16. KeyPath (2)
    ("kp_read", "keypath", "Int",
     "struct S { var a: Int; var b: Int }\n"
     "public func runTest() -> Int { let s = S(a: 4, b: 9); let kp = \\S.b; return s[keyPath: kp] }\n"),
    ("kp_write", "keypath", "Int",
     "struct S { var a: Int }\n"
     "public func runTest() -> Int { var s = S(a: 1); let kp = \\S.a; s[keyPath: kp] = 88; return s.a }\n"),

    # 17. Inout (3)
    ("inout_swap", "inout", "Int",
     "func sw(_ a: inout Int, _ b: inout Int) { let t = a; a = b; b = t }\n"
     "public func runTest() -> Int { var x = 3; var y = 9; sw(&x, &y); return x * 10 + y }\n"),
    ("inout_struct", "inout", "Int",
     "struct C { var v: Int }\n"
     "func bump(_ c: inout C) { c.v += 5 }\n"
     "public func runTest() -> Int { var c = C(v: 10); bump(&c); return c.v }\n"),
    ("inout_multi", "inout", "Int",
     "func accum(_ sum: inout Int, _ prod: inout Int, _ n: Int) { sum += n; prod *= n }\n"
     "public func runTest() -> Int { var s = 0; var p = 1; accum(&s, &p, 3); accum(&s, &p, 4); return s + p }\n"),

    # 18. Casts (2)
    ("cast_as_opt", "casts", "Int",
     "public func runTest() -> Int { let x: Any = 42; if let v = x as? Int { return v }; return 0 }\n"),
    ("cast_is", "casts", "Bool",
     "public func runTest() -> Bool { let x: Any = 123; return (x is Int) && !(x is String) }\n"),

    # 19. Switch / If expressions (2)
    ("expr_switch", "switch_if_expr", "Int",
     "public func runTest() -> Int { let k = 2; let v: Int = switch k { case 1: 10; case 2: 20; default: 30 }; return v }\n"),
    ("expr_if", "switch_if_expr", "Int",
     "public func runTest() -> Int { let flag = true; let v: Int = if flag { 100 } else { 200 }; return v }\n"),

    # 20. Mixed integration (2)
    ("mix_state_machine", "integration", "Int",
     "public enum State { case idle; case running(Int); case done(Int) }\n"
     "func step(_ s: State, _ n: Int) -> State {\n"
     "    switch s {\n"
     "    case .idle: return State.running(n)\n"
     "    case .running(let acc): return State.running(acc + n)\n"
     "    case .done(let f): return State.done(f)\n"
     "    }\n"
     "}\n"
     "public func runTest() -> Int {\n"
     "    var st = State.idle\n"
     "    for i in 1...4 { st = step(st, i * 2) }\n"
     "    switch st {\n"
     "    case .running(let acc): return acc\n"
     "    case .done(let f): return f\n"
     "    case .idle: return 0\n"
     "    }\n"
     "}\n"),
    ("mix_struct_switch_while", "integration", "Int",
     "public struct Acc { public var v: Int; public func doubled() -> Int { return v * 2 } }\n"
     "public func runTest() -> Int {\n"
     "    var i = 0; var total = 0\n"
     "    while i < 6 {\n"
     "        let r = i % 3\n"
     "        switch r {\n"
     "        case 0: total += 2\n"
     "        case 1: total += 5\n"
     "        default: total += 9\n"
     "        }\n"
     "        i += 1\n"
     "    }\n"
     "    let a = Acc(v: total)\n"
     "    return a.doubled()\n"
     "}\n"),
]

CURATED_INVALID: List[Tuple[str, str, str]] = [
    # (id, category, swift_source)
    # Syntax errors (8)
    ("inv_syn_unclosed_brace", "syntax", "public func f() -> Int { return 1\n"),
    ("inv_syn_missing_operand", "syntax", "public func f() -> Int { return 1 + }\n"),
    ("inv_syn_missing_body", "syntax", "public func f() -> Int\n"),
    ("inv_syn_if_else", "syntax", "public func f() { if true else {} }\n"),
    ("inv_syn_bad_for", "syntax", "public func f() { for var i = 0; i < 10; i += 1 {} }\n"),
    ("inv_syn_unclosed_str", "syntax", 'public func f() -> String { return "oops }\n'),
    ("inv_syn_double_op", "syntax", "public func f() -> Int { return 1 + * 2 }\n"),
    ("inv_syn_missing_colon", "syntax", "public func f() -> Int { let x Int = 5; return x }\n"),

    # Type mismatches (6)
    ("inv_ty_int_str", "type_mismatch", 'public func f() -> Int { let x: Int = "hi"; return x }\n'),
    ("inv_ty_ret_bool", "type_mismatch", "public func f() -> Int { return true }\n"),
    ("inv_ty_add_bool", "type_mismatch", "public func f() -> Int { return 1 + true }\n"),
    ("inv_ty_cmp_str_int", "type_mismatch", 'public func f() -> Bool { return "a" < 1 }\n'),
    ("inv_ty_param", "type_mismatch", 'func g(_ x: Int) -> Int { return x }\npublic func f() -> Int { return g("x") }\n'),
    ("inv_ty_ternary", "type_mismatch", 'public func f() -> Int { return true ? 1 : "no" }\n'),

    # Undeclared identifiers (4)
    ("inv_und_var", "undeclared", "public func f() -> Int { return nope + 1 }\n"),
    ("inv_und_func", "undeclared", "public func f() -> Int { return missingFunc(3) }\n"),
    ("inv_und_type", "undeclared", "public func f() -> Int { let x: NoSuchType = 1; return 0 }\n"),
    ("inv_und_field", "undeclared", "public struct P { public var x: Int }\npublic func f() -> Int { let p = P(x: 1); return p.z }\n"),

    # Immutable mutation (4)
    ("inv_imm_let_int", "immutable_mutation", "public func f() -> Int { let x = 1; x = 2; return x }\n"),
    ("inv_imm_let_field", "immutable_mutation", "public struct P { public var x: Int }\npublic func f() -> Int { let p = P(x: 1); p.x = 2; return p.x }\n"),
    ("inv_imm_inout_let", "immutable_mutation", "func b(_ x: inout Int) { x += 1 }\npublic func f() -> Int { let y = 1; b(&y); return y }\n"),
    ("inv_imm_mutating_let", "immutable_mutation", "public struct P { public var x: Int; public mutating func inc() { x += 1 } }\npublic func f() -> Int { let p = P(x: 1); p.inc(); return p.x }\n"),

    # Missing return (3)
    ("inv_ret_empty", "missing_return", "public func f() -> Int {}\n"),
    ("inv_ret_if", "missing_return", "public func f(_ c: Bool) -> Int { if c { return 1 } }\n"),
    ("inv_ret_switch", "missing_return", "public func f(_ x: Int) -> Int { switch x { case 1: return 1; default: break } }\n"),

    # Wrong arity (3)
    ("inv_arity_few", "wrong_arity", "func g(_ a: Int, _ b: Int) -> Int { return a + b }\npublic func f() -> Int { return g(1) }\n"),
    ("inv_arity_many", "wrong_arity", "func g(_ a: Int) -> Int { return a }\npublic func f() -> Int { return g(1, 2) }\n"),
    ("inv_arity_label", "wrong_arity", "func g(x: Int) -> Int { return x }\npublic func f() -> Int { return g(y: 1) }\n"),

    # Bad pattern match (2)
    ("inv_pat_nonexhaustive", "bad_pattern", "public enum E { case a; case b; case c }\npublic func f(_ e: E) -> Int { switch e { case .a: return 1; case .b: return 2 } }\n"),
    ("inv_pat_payload_arity", "bad_pattern", "public enum E { case a(Int, Int) }\npublic func f(_ e: E) -> Int { switch e { case .a(let x): return x } }\n"),
]


def build_tier3_drivers(workdir: str, sdk_path: str, sf_cmd: List[str]) -> Dict[str, str]:
    drivers: Dict[str, str] = {}
    stub_dir = os.path.join(workdir, "_t3_stubs")
    os.makedirs(stub_dir, exist_ok=True)
    specs = {
        "Int": "public func runTest() -> Int { return 0 }\n",
        "Bool": "public func runTest() -> Bool { return false }\n",
        "String": 'public func runTest() -> String { return "" }\n',
    }
    for ret_ty, code in specs.items():
        stub_src = os.path.join(stub_dir, f"s_{ret_ty}.swift")
        mod_dir = os.path.join(stub_dir, f"m_{ret_ty}")
        os.makedirs(mod_dir, exist_ok=True)
        mod_path = os.path.join(mod_dir, "T3Mod.swiftmodule")
        stub_o = os.path.join(stub_dir, f"s_{ret_ty}.o")
        drv_src = os.path.join(stub_dir, f"d_{ret_ty}.swift")
        drv_o = os.path.join(stub_dir, f"d_{ret_ty}.o")
        with open(stub_src, "w", encoding="utf-8") as f:
            f.write(code)
        with open(drv_src, "w", encoding="utf-8") as f:
            f.write("import T3Mod\nprint(runTest())\n")
        subprocess.run(
            sf_cmd + [
                "-c", "-Onone", "-parse-as-library",
                "-emit-module", "-emit-module-path", mod_path,
                "-sdk", sdk_path, "-module-name", "T3Mod",
                "-o", stub_o, stub_src,
            ],
            check=True, text=True, capture_output=True,
        )
        subprocess.run(
            sf_cmd + [
                "-c", "-Onone", "-sdk", sdk_path, "-I", mod_dir,
                "-module-name", f"T3Drv_{ret_ty}", "-o", drv_o, drv_src,
            ],
            check=True, text=True, capture_output=True,
        )
        drivers[ret_ty] = drv_o
    return drivers


def run_tier3(
    compiler: str,
    parse_audit: str,
    sf_cmd: List[str],
    sdk_path: str,
    tc_lib: str,
    rapid_ld: Optional[str],
    macos_symmap: Optional[str],
    timeout: int,
) -> Dict[str, Any]:
    t0 = time.monotonic()
    assert len(CURATED_VALID) == 70, f"Expected 70 valid tests, got {len(CURATED_VALID)}"
    assert len(CURATED_INVALID) == 30, f"Expected 30 invalid tests, got {len(CURATED_INVALID)}"

    valid_results: List[Dict[str, Any]] = []
    valid_cat_pass: Counter = Counter()
    valid_cat_tot: Counter = Counter()
    valid_status: Counter = Counter()
    valid_linkers: Counter = Counter()
    oracle_valid_fail: List[str] = []

    invalid_results: List[Dict[str, Any]] = []
    inv_cat_rej: Counter = Counter()
    inv_cat_tot: Counter = Counter()
    inv_status: Counter = Counter()
    inv_syn_parse_audit = 0
    inv_syn_total = 0
    oracle_invalid_accepted: List[str] = []

    with tempfile.TemporaryDirectory(prefix="w5f_t3_") as wd:
        drivers = build_tier3_drivers(wd, sdk_path, sf_cmd)

        # Valid 70
        for idx, (cid, cat, ret_ty, code) in enumerate(CURATED_VALID):
            valid_cat_tot[cat] += 1
            td = os.path.join(wd, f"v_{idx}")
            os.makedirs(td, exist_ok=True)
            src = os.path.join(td, "T3Mod.swift")
            ao = os.path.join(td, "apple.o")
            ae = os.path.join(td, "apple_exe")
            ro = os.path.join(td, "rapid.o")
            rexe = os.path.join(td, "rapid_exe")
            with open(src, "w", encoding="utf-8") as f:
                f.write(code)

            ac = subprocess.run(
                sf_cmd + [
                    "-c", "-Onone", "-parse-as-library",
                    "-sdk", sdk_path, "-module-name", "T3Mod", "-o", ao, src,
                ],
                text=True, capture_output=True, timeout=timeout * 3,
            )
            if ac.returncode != 0:
                oracle_valid_fail.append(f"{cid}: {ac.stderr.strip()[:120]}")
                valid_status["oracle_fail"] += 1
                continue
            ok_a, _, err_a = fuzz_diff.link_macos(ae, drivers[ret_ty], ao, sdk_path, tc_lib, use_rapid_ld=False)
            if not ok_a:
                oracle_valid_fail.append(f"{cid}: link {err_a[:100]}")
                valid_status["oracle_fail"] += 1
                continue
            ar = subprocess.run([ae], text=True, capture_output=True, timeout=timeout)
            if ar.returncode != 0:
                oracle_valid_fail.append(f"{cid}: runtime rc={ar.returncode}")
                valid_status["oracle_fail"] += 1
                continue

            try:
                rc = subprocess.run(
                    [compiler, "-c", src, "-o", ro, "--target", "macos", "--module-name", "T3Mod"],
                    text=True, capture_output=True, timeout=timeout * 2,
                )
            except subprocess.TimeoutExpired:
                valid_status["timeout"] += 1
                valid_results.append({"id": cid, "category": cat, "status": "timeout"})
                continue

            r_msg = (rc.stdout + "\n" + rc.stderr).strip()
            if rc.returncode != 0 or not os.path.exists(ro):
                st = fuzz_diff.classify_rapid_failure(rc.returncode, r_msg)
                valid_status[st] += 1
                valid_results.append({
                    "id": cid, "category": cat, "status": st,
                    "reason": normalize_compiler_reason(r_msg.splitlines()[0] if r_msg else ""),
                })
                continue

            ok_r, linker_used, link_err = fuzz_diff.link_macos(
                rexe, drivers[ret_ty], ro, sdk_path, tc_lib,
                rapid_ld=rapid_ld, macos_symmap=macos_symmap,
                use_rapid_ld=bool(rapid_ld and macos_symmap),
            )
            valid_linkers[linker_used] += 1
            if not ok_r:
                valid_status["link_fail"] += 1
                valid_results.append({"id": cid, "category": cat, "status": "link_fail", "reason": link_err[:120]})
                continue

            try:
                rr = subprocess.run([rexe], text=True, capture_output=True, timeout=timeout)
            except subprocess.TimeoutExpired:
                valid_status["timeout"] += 1
                valid_results.append({"id": cid, "category": cat, "status": "timeout"})
                continue

            if rr.returncode == ar.returncode and rr.stdout == ar.stdout:
                valid_status["match"] += 1
                valid_cat_pass[cat] += 1
                valid_results.append({"id": cid, "category": cat, "status": "match", "linker": linker_used})
            else:
                st = "compiled_crash" if (rr.returncode < 0 or rr.returncode >= 128) else "runtime_mismatch"
                valid_status[st] += 1
                valid_results.append({
                    "id": cid, "category": cat, "status": st, "linker": linker_used,
                    "apple_rc": ar.returncode, "apple_out": ar.stdout.strip()[:80],
                    "rapid_rc": rr.returncode, "rapid_out": rr.stdout.strip()[:80],
                })

        # Invalid 30
        for idx, (cid, cat, code) in enumerate(CURATED_INVALID):
            inv_cat_tot[cat] += 1
            td = os.path.join(wd, f"i_{idx}")
            os.makedirs(td, exist_ok=True)
            src = os.path.join(td, "Bad.swift")
            ao = os.path.join(td, "bad_apple.o")
            ro = os.path.join(td, "bad_rapid.o")
            with open(src, "w", encoding="utf-8") as f:
                f.write(code)

            ac = subprocess.run(
                sf_cmd + [
                    "-c", "-Onone", "-parse-as-library",
                    "-sdk", sdk_path, "-module-name", "Bad", "-o", ao, src,
                ],
                text=True, capture_output=True, timeout=timeout * 3,
            )
            if ac.returncode == 0:
                oracle_invalid_accepted.append(cid)

            pa_st = None
            if cat == "syntax":
                inv_syn_total += 1
                pa_st, _ = run_parse_audit_single(parse_audit, src, td, idx, timeout=timeout)
                if pa_st == "fail":
                    inv_syn_parse_audit += 1

            rc = subprocess.run(
                [compiler, "-c", src, "-o", ro, "--target", "macos", "--module-name", "Bad"],
                text=True, capture_output=True, timeout=timeout * 2,
            )
            r_msg = (rc.stdout + "\n" + rc.stderr).strip()
            if rc.returncode != 0:
                if rc.returncode < 0 or rc.returncode >= 128:
                    st = "compiler_crash"
                elif "parse error" in r_msg.lower():
                    st = "rejected_parse_error"
                else:
                    st = "rejected_fallback"
                inv_cat_rej[cat] += 1
            else:
                st = "falsely_accepted"
            inv_status[st] += 1
            item = {"id": cid, "category": cat, "status": st}
            if pa_st is not None:
                item["parse_audit"] = pa_st
            invalid_results.append(item)

    valid_matched = valid_status["match"]
    inv_rejected = inv_status["rejected_parse_error"] + inv_status["rejected_fallback"] + inv_status["compiler_crash"]
    return {
        "elapsed_s": round(time.monotonic() - t0, 2),
        "valid": {
            "matched": valid_matched,
            "total": len(CURATED_VALID),
            "pct": pct(valid_matched, len(CURATED_VALID)),
            "status_counts": dict(valid_status),
            "linker_counts": dict(valid_linkers),
            "oracle_failures": oracle_valid_fail,
            "by_category": {
                cat: {
                    "matched": valid_cat_pass[cat],
                    "total": valid_cat_tot[cat],
                    "pct": pct(valid_cat_pass[cat], valid_cat_tot[cat]),
                }
                for cat in sorted(valid_cat_tot.keys())
            },
            "failures": [r for r in valid_results if r["status"] != "match"],
        },
        "invalid": {
            "rejected": inv_rejected,
            "total": len(CURATED_INVALID),
            "pct": pct(inv_rejected, len(CURATED_INVALID)),
            "rejected_parse_error": inv_status["rejected_parse_error"],
            "rejected_fallback": inv_status["rejected_fallback"],
            "compiler_crash": inv_status["compiler_crash"],
            "falsely_accepted": inv_status["falsely_accepted"],
            "syntax_caught_by_parse_audit": f"{inv_syn_parse_audit}/{inv_syn_total}",
            "oracle_unexpectedly_accepted": oracle_invalid_accepted,
            "by_category": {
                cat: {
                    "rejected": inv_cat_rej[cat],
                    "total": inv_cat_tot[cat],
                    "pct": pct(inv_cat_rej[cat], inv_cat_tot[cat]),
                }
                for cat in sorted(inv_cat_tot.keys())
            },
            "falsely_accepted_ids": [r["id"] for r in invalid_results if r["status"] == "falsely_accepted"],
        },
    }


# ---------------------------------------------------------------------------
# Leak check & printing
# ---------------------------------------------------------------------------

def assert_no_holdout_leak(json_text: str, holdout_relpaths: List[str], dev_basenames: set) -> None:
    leaks: List[str] = []
    for rel in holdout_relpaths:
        if rel in json_text:
            leaks.append("full_relpath")
            break
        base = os.path.basename(rel)
        if len(base) >= 12 and base not in dev_basenames and base in json_text:
            leaks.append("unique_basename")
            break
    if leaks:
        raise RuntimeError(f"HOLDOUT LEAK CHECK FAILED: {leaks}")


def main() -> int:
    ap = argparse.ArgumentParser(description="Anti-overfitting Swift conformance scoreboard")
    ap.add_argument("--compiler", required=True, help="Path to rapidc_v6 binary")
    ap.add_argument("--parse-audit", required=True, help="Path to parse_audit binary")
    ap.add_argument("--swift-tests", required=True, help="Path to apple_swift_tests checkout")
    ap.add_argument("--out", required=True, help="Output scoreboard JSON path")
    ap.add_argument("--rapid-ld", default=DEFAULT_RAPID_LD, help="Path to rapid-ld binary")
    ap.add_argument("--macos-symmap", default=DEFAULT_MACOS_SYMMAP, help="Path to legacy_macos_symmap.bin")
    ap.add_argument("--repro-dir", default=os.environ.get("RAPID_REPRO_DIR", "~/.cache/rapid/repro"), help="Directory for Tier 4 repro_*.swift files")
    ap.add_argument("--jobs", type=int, default=18, help="Parallel worker count")
    ap.add_argument("--tier2-sample", type=int, default=250, help="Max sampled Interpreter tests")
    ap.add_argument("--tier2-timeout", type=int, default=5, help="Per-test timeout (seconds)")
    ap.add_argument("--fuzz-count", type=int, default=200, help="Number of Tier 4 fuzz programs")
    ap.add_argument("--fuzz-seed", type=int, default=None, help="Optional fixed RNG seed for Tier 4")
    ap.add_argument("--fuzz-ext-prob", type=float, default=0.20, help="Tier 4 extended feature probability")
    ap.add_argument("--skip-tier4", action="store_true", help="Skip Tier 4 fuzzer")
    args = ap.parse_args()

    sdk_path = fuzz_diff.detect_sdk_path()
    sf_cmd = fuzz_diff.detect_swift_frontend()
    tc_lib = fuzz_diff.DEFAULT_TCLIB
    rapid_ld = args.rapid_ld if (args.rapid_ld and os.path.exists(args.rapid_ld)) else None
    symmap = args.macos_symmap if (args.macos_symmap and os.path.exists(args.macos_symmap)) else None

    print("[Tier 1] Running Apple Official Parser Conformance...")
    t1, holdout_rels, dev_bases = run_tier1(args.parse_audit, args.swift_tests, jobs=args.jobs)
    print(
        f"  Positive overall: Dev {t1['positive_overall']['dev']['passed']}/{t1['positive_overall']['dev']['total']} "
        f"({t1['positive_overall']['dev']['pct']:.2f}%) | "
        f"Holdout {t1['positive_overall']['holdout']['passed']}/{t1['positive_overall']['holdout']['total']} "
        f"({t1['positive_overall']['holdout']['pct']:.2f}%)"
    )
    print(
        f"  Negative test/Parse rejection: Dev {t1['negative_parse_rejection']['dev']['rejected']}/{t1['negative_parse_rejection']['dev']['total']} "
        f"({t1['negative_parse_rejection']['dev']['pct']:.2f}%) | "
        f"Holdout {t1['negative_parse_rejection']['holdout']['rejected']}/{t1['negative_parse_rejection']['holdout']['total']} "
        f"({t1['negative_parse_rejection']['holdout']['pct']:.2f}%)"
    )

    print("[Tier 2] Running Apple Official test/Interpreter Conformance...")
    t2 = run_tier2(
        compiler=args.compiler, parse_audit=args.parse_audit, swift_tests_root=args.swift_tests,
        sf_cmd=sf_cmd, sdk_path=sdk_path, tc_lib=tc_lib, rapid_ld=rapid_ld, macos_symmap=symmap,
        jobs=min(args.jobs, 12), sample_cap=args.tier2_sample, timeout=args.tier2_timeout,
    )
    print(
        f"  Sampled {t2['sampled']}/{t2['eligible']} eligible | "
        f"Dev {t2['dev']['passed']}/{t2['dev']['oracle_ok']} ({t2['dev']['pct']:.2f}%) | "
        f"Holdout {t2['holdout']['passed']}/{t2['holdout']['oracle_ok']} ({t2['holdout']['pct']:.2f}%)"
    )

    print("[Tier 3] Running Curated 100-Program Valid/Invalid Differential Suite...")
    t3 = run_tier3(
        compiler=args.compiler, parse_audit=args.parse_audit,
        sf_cmd=sf_cmd, sdk_path=sdk_path, tc_lib=tc_lib, rapid_ld=rapid_ld, macos_symmap=symmap,
        timeout=args.tier2_timeout,
    )
    print(
        f"  Valid: {t3['valid']['matched']}/{t3['valid']['total']} ({t3['valid']['pct']:.2f}%) | "
        f"Invalid rejected: {t3['invalid']['rejected']}/{t3['invalid']['total']} ({t3['invalid']['pct']:.2f}%) "
        f"(falsely_accepted={t3['invalid']['falsely_accepted']})"
    )

    t4 = None
    if not args.skip_tier4:
        print(f"[Tier 4] Running Differential Fuzzer ({args.fuzz_count} programs)...")
        t4 = fuzz_diff.run_fuzzer(
            compiler=args.compiler, count=args.fuzz_count, seed=args.fuzz_seed,
            ext_prob=args.fuzz_ext_prob, rapid_ld=rapid_ld, macos_symmap=symmap,
            repro_dir=args.repro_dir, jobs=min(args.jobs, 10), timeout=args.tier2_timeout,
        )
        print(
            f"  seed={t4['seed']} | matched {t4['matched']}/{t4['compiled_and_executed']} compiled "
            f"({t4['match_rate_of_compiled_pct']:.2f}%), {t4['match_rate_of_oracle_pct']:.2f}% of {t4['oracle_ok']} oracle_ok | "
            f"repros={t4['total_reproducers_saved']}"
        )

    du_bytes = 0
    for dp, _, fns in os.walk(args.swift_tests):
        for fn in fns:
            try:
                du_bytes += os.path.getsize(os.path.join(dp, fn))
            except OSError:
                pass

    scoreboard = {
        "schema_version": 1,
        "generated_at_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "compiler": args.compiler,
        "parse_audit": args.parse_audit,
        "rapid_ld": rapid_ld,
        "swift_tests_bytes": du_bytes,
        "split_rule": "sha256(relpath.encode('utf-8')).digest()[0] < 179 (dev ~70%, holdout ~30%)",
        "holdout_redaction": "aggregate passed/total (%) and integer stage counts only; zero paths/snippets/errors",
        "tier1_parser": t1,
        "tier2_interpreter": t2,
        "tier3_curated": t3,
        "tier4_fuzzer": t4,
    }

    serialized = json.dumps(scoreboard, indent=2)
    assert_no_holdout_leak(serialized, holdout_rels, dev_bases)

    out_abs = os.path.abspath(args.out)
    os.makedirs(os.path.dirname(out_abs), exist_ok=True)
    with open(out_abs, "w", encoding="utf-8") as f:
        f.write(serialized + "\n")
    print(f"Saved scoreboard (holdout leak check PASSED) -> {out_abs}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
