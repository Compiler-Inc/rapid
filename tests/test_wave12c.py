#!/usr/bin/env python3
"""Wave-12C differential test suite:
1. Bidirectional contextual .case/.member inference (==, !=, ??, ?:, switch, dict, default params)
2. Full Result<T, E>, Set<T>, Dictionary<K, V> stdlib methods + synthesized conformance checks
3. Transitive multi-module .rapidmod (RMOD1) type resolution (--test-rmod)
vs xcrun swift-frontend -typecheck."""

from __future__ import annotations

import json
import os
import statistics
import subprocess
import tempfile
import time
from pathlib import Path
from typing import List, Tuple

VALID_CASES: List[Tuple[str, str]] = [
    # 1. Contextual .case/.member in binary comparisons (both directions!)
    ("cmp_enum_eq_rhs", """
enum Color { case red, green, blue }
let c: Color = .red
let b1: Bool = c == .green
let b2: Bool = c != .red
"""),
    ("cmp_enum_eq_lhs", """
enum Color { case red, green, blue }
let c: Color = .red
let b1: Bool = .green == c
let b2: Bool = .red != c
"""),
    ("cmp_enum_eq_paren", """
enum Color { case red, green, blue }
let c: Color = .blue
let b: Bool = (.green) == c
"""),
    ("cmp_opt_enum_eq_both", """
enum Color { case red, green, blue }
let c: Color? = .red
let b1: Bool = c == .green
let b2: Bool = .green == c
let b3: Bool = c == .none
let b4: Bool = .none == c
let b5: Bool = c == .some(.blue)
let b6: Bool = .some(.blue) == c
"""),
    ("cmp_static_chain_eq", """
struct Shade {
    let level: Int
    static let dark = Shade(level: 10)
    func lighter() -> Shade { return Shade(level: self.level - 2) }
    static func == (lhs: Shade, rhs: Shade) -> Bool { return lhs.level == rhs.level }
}
let s: Shade = .dark
let b1: Bool = s == .dark.lighter()
let b2: Bool = .dark.lighter() == s
"""),
    ("cmp_comparable_enum_dot", """
enum Priority: Comparable { case low, medium, high }
let p: Priority = .medium
let b1: Bool = p < .high
let b2: Bool = .low <= p
let b3: Bool = p > .low
let b4: Bool = .high >= p
"""),
    # 2. Nil-coalescing ?? with contextual .case
    ("nil_coalesce_rhs_dot", """
enum Color { case red, green, blue }
let opt: Color? = nil
let c1: Color = opt ?? .blue
let c2 = opt ?? .green
let c3: Color? = opt ?? .none
let c4: Color? = opt ?? .some(.red)
"""),
    ("nil_coalesce_lhs_dot", """
enum Color { case red, green, blue }
let fb: Color = .red
let c1: Color = .none ?? fb
let c2: Color = .some(.green) ?? fb
"""),
    ("nil_coalesce_chain_dot", """
struct Theme {
    let id: Int
    static let base = Theme(id: 1)
    func muted() -> Theme { return Theme(id: self.id + 1) }
}
let opt: Theme? = nil
let t: Theme = opt ?? .base.muted()
"""),
    # 3. Ternary ? : contextual .case
    ("ternary_expected_both_dot", """
enum Color { case red, green, blue }
func pick(_ flag: Bool) -> Color {
    return flag ? .red : .blue
}
let c: Color = true ? .green : .red
"""),
    ("ternary_no_expected_rhs_concrete", """
enum Color { case red, green, blue }
let fallback: Color = .blue
let c = true ? .red : fallback
"""),
    ("ternary_no_expected_lhs_concrete", """
enum Color { case red, green, blue }
let primary: Color = .red
let c = false ? primary : .green
"""),
    ("ternary_optional_dot", """
enum Color { case red, green, blue }
let c1: Color? = true ? .red : nil
let c2: Color? = false ? Color.blue : .none
"""),
    # 4. Switch & if-case contextual .case
    ("switch_enum_and_opt", """
enum Color { case red, green, blue }
func score(_ c: Color) -> Int {
    switch c {
    case .red: return 1
    case .green, .blue: return 2
    }
}
func scoreOpt(_ c: Color?) -> Int {
    switch c {
    case .red: return 10
    case .none: return 0
    default: return 5
    }
}
let s1 = score(.green)
let s2 = scoreOpt(.red)
"""),
    ("switch_assoc_and_if_case", """
enum Event {
    case tap(Int)
    case reset
}
func handle(_ e: Event) -> Int {
    if case .tap(let n) = e { return n }
    switch e {
    case .tap(let x): return x
    case .reset: return 0
    }
}
"""),
    # 5. Dictionary & array contextual .case (with & without annotation)
    ("dict_and_array_contextual_dot", """
enum Color { case red, green, blue }
let m1: [String: Color] = ["a": .red, "b": .green]
let m2 = ["a": Color.red, "b": .blue]
let m3 = ["a": .green, "b": Color.blue]
let m4: [Color: Int] = [.red: 1, .green: 2]
let a1 = [.blue, Color.red]
"""),
    # 6. Default parameter values contextual .case
    ("default_param_contextual_dot", """
enum Align { case left, center, right }
func layout(_ align: Align = .center, pad: Int = 8) -> Int { return pad }
struct Box {
    let align: Align
    init(align: Align = .left) { self.align = align }
}
let n = layout()
let b = Box()
"""),
    # 7. Full Result<T, E> methods
    ("result_full_methods", """
enum MyErr: Error { case fail(String) }
enum OtherErr: Error { case wrapped }
func parse(_ ok: Bool) -> Result<Int, MyErr> {
    return ok ? .success(21) : .failure(.fail("no"))
}
let r = parse(true)
let r2: Result<Int, MyErr> = r.map { $0 * 2 }
let r3: Result<String, MyErr> = r2.flatMap { .success("\\($0)") }
let r4: Result<String, OtherErr> = r3.mapError { _ in OtherErr.wrapped }
let r5: Result<Int, OtherErr> = r2.mapError { _ in OtherErr.wrapped }.flatMapError { _ in .success(0) }
func readVal() throws -> Int {
    return try r2.get()
}
"""),
    # 8. Full Set<T> methods
    ("set_full_methods", """
var a: Set<Int> = [1, 2, 3]
let b = Set([3, 4, 5])
let ins = a.insert(6)
let wasIns: Bool = ins.inserted
let mem: Int = ins.memberAfterInsert
let has: Bool = a.contains(2)
let rem: Int? = a.remove(1)
let u: Set<Int> = a.union(b)
let inter: Set<Int> = a.intersection(b)
let diff: Set<Int> = a.subtracting(b)
let sym: Set<Int> = a.symmetricDifference(b)
let sub: Bool = inter.isSubset(of: u)
let sup: Bool = u.isSuperset(of: inter)
let dis: Bool = diff.isDisjoint(with: inter)
let uArr: Set<Int> = a.union([7, 8])
var m: Set<Int> = [1]
m.formUnion(b)
m.formIntersection(u)
m.subtract(diff)
let cnt: Int = u.count
let emp: Bool = u.isEmpty
"""),
    # 9. Full Dictionary<K, V> methods
    ("dict_full_methods", """
var d: [String: Int] = ["a": 1, "b": 2]
let old: Int? = d.updateValue(10, forKey: "a")
let rm: Int? = d.removeValue(forKey: "b")
let ks = d.keys
let vs = d.values
let kc: Int = ks.count
let vc: Int = vs.count
let mv: [String: String] = d.mapValues { "\\($0)" }
let cmv: [String: Int] = mv.compactMapValues { Int($0) }
let other: [String: Int] = ["a": 5, "c": 3]
let merged: [String: Int] = d.merging(other) { cur, nxt in cur + nxt }
let mergedOp: [String: Int] = d.merging(other, uniquingKeysWith: +)
d.merge(other, uniquingKeysWith: +)
let defVal: Int = d["missing", default: 99]
d["hits", default: 0] += 1
let cnt: Int = d.count
let emp: Bool = d.isEmpty
"""),
    ("dict_default_subscript_dot", """
enum Color { case red, green, blue }
let palette: [String: Color] = ["bg": .red]
let c: Color = palette["fg", default: .green]
"""),
    # 10. Synthesized conformances (Equatable, Hashable, Comparable, Codable, CaseIterable)
    ("synth_conformances_valid", """
struct Point: Equatable, Hashable, Codable {
    let x: Int
    let y: Int
}
let p1 = Point(x: 1, y: 2)
let p2 = Point(x: 1, y: 2)
let eq: Bool = p1 == p2
let ps: Set<Point> = [p1, p2]
let pm: [Point: String] = [p1: "origin"]

enum Dir: CaseIterable, Comparable {
    case north, south, east, west
}
let allD: [Dir] = Dir.allCases
let dc: Int = Dir.allCases.count
let ord: Bool = Dir.north < .east

enum Plain { case a, b }
let peq: Bool = Plain.a == .b
let pset: Set<Plain> = [.a]

struct ExtBox { let v: Int }
extension ExtBox: Equatable {}
let eeq: Bool = ExtBox(v: 1) == ExtBox(v: 2)

struct CustomEq {
    let x: Int
    static func == (lhs: CustomEq, rhs: CustomEq) -> Bool { return lhs.x == rhs.x }
}
let ceq: Bool = CustomEq(x: 1) == CustomEq(x: 1)

struct CustomComp: Comparable {
    let rank: Int
    static func < (lhs: CustomComp, rhs: CustomComp) -> Bool { return lhs.rank < rhs.rank }
}
let ccmp: Bool = CustomComp(rank: 1) < CustomComp(rank: 2)
"""),
    ("synth_enum_assoc_eq_hash", """
enum Value: Equatable, Hashable {
    case int(Int)
    case text(String)
}
let v1: Value = .int(1)
let eq: Bool = v1 == .int(1)
let vs: Set<Value> = [v1]
"""),
]

INVALID_CASES: List[Tuple[str, str]] = [
    # 1. Invalid contextual .case/.member
    ("inv_cmp_eq_rhs_nope", """
enum Color { case red, green }
let c: Color = .red
let b = c == .nope
"""),
    ("inv_cmp_eq_lhs_nope", """
enum Color { case red, green }
let c: Color = .red
let b = .nope == c
"""),
    ("inv_cmp_neq_nope", """
enum Color { case red, green }
let c: Color = .red
let b = c != .nope
"""),
    ("inv_opt_cmp_nope", """
enum Color { case red, green }
let c: Color? = .red
let b = c == .nope
"""),
    ("inv_nil_coalesce_nope", """
enum Color { case red, green }
let c: Color? = nil
let x = c ?? .nope
"""),
    ("inv_ternary_rhs_nope", """
enum Color { case red, green }
let c: Color = .red
let x = true ? c : .nope
"""),
    ("inv_ternary_lhs_nope", """
enum Color { case red, green }
let c: Color = .red
let x = true ? .nope : c
"""),
    ("inv_ternary_both_dot_no_ctx", """
enum Color { case red, green }
let x = true ? .red : .green
"""),
    ("inv_eq_both_dot_no_ctx", """
enum Color { case red, green }
let x = .red == .green
"""),
    ("inv_switch_case_nope", """
enum Color { case red, green }
let c: Color = .red
switch c {
case .nope: break
default: break
}
"""),
    ("inv_switch_int_dot_nope", """
let n = 5
switch n {
case .nope: break
default: break
}
"""),
    ("inv_dict_value_nope", """
enum Color { case red, green }
let d: [String: Color] = ["a": .nope]
"""),
    ("inv_default_param_nope", """
enum Color { case red, green }
func paint(_ c: Color = .nope) {}
"""),
    ("inv_default_param_wrong_type", """
func paint(_ x: Int = "oops") {}
"""),
    # 2. Invalid Result / Set / Dictionary calls
    ("inv_result_map_mismatch", """
enum E: Error { case bad }
let r: Result<Int, E> = .success(1)
let x: Result<String, E> = r.map { $0 + 1 }
"""),
    ("inv_result_flatmap_non_result", """
enum E: Error { case bad }
let r: Result<Int, E> = .success(1)
let x = r.flatMap { $0 + 1 }
"""),
    ("inv_set_insert_wrong_type", """
var s: Set<Int> = []
s.insert("nope")
"""),
    ("inv_set_insert_on_let", """
let s: Set<Int> = [1]
s.insert(2)
"""),
    ("inv_set_union_wrong_elem", """
let a: Set<Int> = [1]
let b: Set<String> = ["x"]
let c = a.union(b)
"""),
    ("inv_dict_update_on_let", """
let d: [String: Int] = ["a": 1]
d.updateValue(2, forKey: "a")
"""),
    ("inv_dict_update_wrong_val", """
var d: [String: Int] = ["a": 1]
d.updateValue("oops", forKey: "a")
"""),
    ("inv_dict_merging_wrong_type", """
let a: [String: Int] = ["a": 1]
let b: [String: String] = ["b": "x"]
let c = a.merging(b) { x, y in x }
"""),
    ("inv_dict_default_wrong_type", """
let d: [String: Int] = ["a": 1]
let v = d["a", default: "nope"]
"""),
    # 3. Invalid synthesized conformances
    ("inv_eq_struct_without_conformance", """
struct Plain { let x: Int }
let a = Plain(x: 1)
let b = Plain(x: 2)
let c = a == b
"""),
    ("inv_cmp_struct_without_conformance", """
struct Plain { let x: Int }
let a = Plain(x: 1)
let b = Plain(x: 2)
let c = a < b
"""),
    ("inv_bad_eq_closure_prop", """
struct Bad: Equatable { let f: () -> Void }
"""),
    ("inv_bad_hash_nonhash_prop", """
struct Plain { let x: Int }
struct Bad: Hashable { let p: Plain }
"""),
    ("inv_bad_codable_noncodable_prop", """
struct Plain { let x: Int }
struct Bad: Codable { let p: Plain }
"""),
    ("inv_bad_comparable_struct", """
struct Bad: Comparable { let x: Int }
"""),
    ("inv_bad_caseiterable_assoc", """
enum Bad: CaseIterable { case a(Int), b }
"""),
    ("inv_set_nonhashable", """
struct Plain { let x: Int }
let s: Set<Plain> = []
"""),
    ("inv_dict_nonhashable_key", """
struct Plain { let x: Int }
let d: [Plain: Int] = [:]
"""),
    ("inv_cmp_enum_without_comparable", """
enum Rank { case low, high }
let b = Rank.low < .high
"""),
]


_MACOS_SDK: str | None = None


def get_macos_sdk() -> str:
    global _MACOS_SDK
    if _MACOS_SDK is None:
        _MACOS_SDK = subprocess.check_output(["xcrun", "--show-sdk-path"], text=True).strip()
    return _MACOS_SDK


def run_swift_frontend(path: str) -> Tuple[bool, float, str]:
    sdk = get_macos_sdk()
    t0 = time.perf_counter()
    p = subprocess.run(
        ["xcrun", "swift-frontend", "-typecheck", "-swift-version", "6", "-sdk", sdk, path],
        capture_output=True, text=True, timeout=10,
    )
    ms = (time.perf_counter() - t0) * 1000.0
    return (p.returncode == 0, ms, p.stderr.strip())


def run_rapid_tc(bin_path: str, path: str) -> Tuple[bool, float, float, dict]:
    t0 = time.perf_counter()
    p = subprocess.run([bin_path, "--json", path], capture_output=True, text=True, timeout=5)
    wall_ms = (time.perf_counter() - t0) * 1000.0
    try:
        info = json.loads(p.stdout.strip())
    except Exception:
        info = {"ok": False, "parse_ok": False, "tc_ms": wall_ms, "diags": [p.stderr.strip()]}
    return (bool(info.get("ok")), float(info.get("tc_ms", 0.0)), wall_ms, info)


def main() -> int:
    here = Path(__file__).resolve().parent
    root = here.parent
    bin_path = os.environ.get("TEST_WAVE12C_BIN", str(root / "tests" / "test_wave12c"))
    skip_sf = os.environ.get("SKIP_SWIFT_FRONTEND", "0") == "1"

    print(f"Binary: {bin_path}")
    print(f"Cases:  {len(VALID_CASES)} valid, {len(INVALID_CASES)} invalid + RMOD suite\n")

    rc_tc_ms: List[float] = []
    rc_wall_ms: List[float] = []
    sf_wall_ms: List[float] = []
    valid_ok_rc = valid_ok_sf = valid_agree = 0
    invalid_rej_rc = invalid_rej_sf = invalid_agree = 0
    mismatches: List[str] = []

    with tempfile.TemporaryDirectory(prefix="wave12c_") as td:
        for group_name, cases, expect_valid in [
            ("VALID", VALID_CASES, True),
            ("INVALID", INVALID_CASES, False),
        ]:
            print(f"=== {group_name} ({len(cases)} cases) ===")
            for name, code in cases:
                fp = Path(td) / f"{name}.swift"
                fp.write_text(code)

                rc_ok, tc_ms, wall_ms, info = run_rapid_tc(bin_path, str(fp))
                rc_tc_ms.append(tc_ms)
                rc_wall_ms.append(wall_ms)

                if skip_sf:
                    sf_ok, sf_ms, sf_err = expect_valid, 0.0, ""
                else:
                    sf_ok, sf_ms, sf_err = run_swift_frontend(str(fp))
                    sf_wall_ms.append(sf_ms)

                agree = (rc_ok == sf_ok)
                if expect_valid:
                    if rc_ok: valid_ok_rc += 1
                    if sf_ok: valid_ok_sf += 1
                    if agree: valid_agree += 1
                else:
                    if not rc_ok: invalid_rej_rc += 1
                    if not sf_ok: invalid_rej_sf += 1
                    if agree: invalid_agree += 1

                if not agree or (expect_valid and not rc_ok) or (not expect_valid and rc_ok):
                    diag = "; ".join(info.get("diags", [])[:2])
                    sf_short = sf_err.splitlines()[0] if sf_err else ""
                    tag = "DIFF" if not agree else "NOTE"
                    print(f"  [{tag}] {name:<36} rapid={int(rc_ok)} sf={int(sf_ok)} | {diag or sf_short}")
                    if not agree:
                        mismatches.append(f"{name}: rapid={int(rc_ok)} sf={int(sf_ok)} diag={diag!r} sf={sf_short!r}")

    print("\n=== RMOD TRANSITIVE SUITE ===")
    rp = subprocess.run([bin_path, "--test-rmod"], capture_output=True, text=True, timeout=5)
    print(rp.stdout.strip())
    if rp.stderr.strip():
        print(rp.stderr.strip())
    rmod_ok = (rp.returncode == 0)

    print("\n=== SUMMARY ===")
    nv = len(VALID_CASES)
    ni = len(INVALID_CASES)
    print(f"Valid accepted:   rapid={valid_ok_rc}/{nv} ({100.0*valid_ok_rc/nv:.1f}%) | "
          f"swift-frontend={valid_ok_sf}/{nv} ({100.0*valid_ok_sf/nv:.1f}%) | "
          f"agree={valid_agree}/{nv} ({100.0*valid_agree/nv:.1f}%)")
    print(f"Invalid rejected: rapid={invalid_rej_rc}/{ni} ({100.0*invalid_rej_rc/ni:.1f}%) | "
          f"swift-frontend={invalid_rej_sf}/{ni} ({100.0*invalid_rej_sf/ni:.1f}%) | "
          f"agree={invalid_agree}/{ni} ({100.0*invalid_agree/ni:.1f}%)")
    tot = nv + ni
    tot_agree = valid_agree + invalid_agree
    print(f"Overall agree:    {tot_agree}/{tot} ({100.0*tot_agree/tot:.1f}%)")
    print(f"RMOD suite:       {'PASS' if rmod_ok else 'FAIL'}")

    med_tc = statistics.median(rc_tc_ms)
    mean_tc = statistics.mean(rc_tc_ms)
    med_rc_wall = statistics.median(rc_wall_ms)
    print(f"rapidc typecheck latency: median={med_tc:.4f} ms, mean={mean_tc:.4f} ms")
    print(f"rapidc process wall:      median={med_rc_wall:.2f} ms")
    if sf_wall_ms:
        med_sf = statistics.median(sf_wall_ms)
        print(f"swift-frontend wall:      median={med_sf:.2f} ms")
        print(f"Speedup vs swift-frontend: {med_sf/med_tc:.0f}x (in-process tc) | {med_sf/med_rc_wall:.1f}x (full CLI)")

    if mismatches or not rmod_ok:
        print(f"\nDifferential mismatches: {len(mismatches)}, rmod_ok={rmod_ok}")
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
