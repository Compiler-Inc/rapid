#!/usr/bin/env python3
"""Wave-6B differential test suite: C11 bidirectional type checker vs swift-frontend -typecheck."""

from __future__ import annotations

import json
import os
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import List, Tuple

VALID_CASES: List[Tuple[str, str]] = [
    # 1. Primitives & literal inference
    ("prim_literals", """
let a = 42
let b = 3.14
let c = true
let d = "hello"
let e: Double = 5
let f: Float = 2.5
let g: Int64 = 100
let h: Int? = 7
let i: String? = nil
let j: [Int] = []
let k: [String: Int] = [:]
"""),
    ("prim_arith_and_concat", """
let x = 1 + 2 * 3 - 4 / 2
let y = 1 + 2.5
let z = "foo" + "bar"
let w = [1, 2] + [3, 4]
let flag = x > 0 && y < 10.0 || !false
"""),
    ("prim_string_interp", """
let name = "world"
let n = 42
let msg = "hello \\(name), count=\\(n + 1)"
"""),
    ("prim_ternary_and_range", """
let a = true ? 1 : 2
let b = false ? 1 : 2.5
let r1 = 0..<10
let r2 = 1...5
let has = r2.contains(3)
"""),
    ("prim_typealias_and_bool", """
typealias Score = Int
let s: Score = 99
var active = false
active.toggle()
"""),
    # 2. Contextual dot syntax
    ("dot_enum_basic", """
enum Color { case red, green, blue }
let c: Color = .blue
func paint(_ color: Color) -> Bool { return true }
let ok = paint(.red)
"""),
    ("dot_enum_assoc", """
enum Payload {
    case empty
    case value(Int)
    case pair(label: String, count: Int)
}
let p1: Payload = .empty
let p2: Payload = .value(42)
let p3: Payload = .pair(label: "hi", count: 3)
"""),
    ("dot_enum_optional_context", """
enum Direction { case north, south, east, west }
let d: Direction? = .north
let n: Direction? = .none
let s: Int? = .some(12)
"""),
    ("dot_static_factory_chain", """
struct Style {
    static let plain = Style(weight: 1)
    static func bold(size: Double) -> Style { return Style(weight: size) }
    func dimmed() -> Style { return Style(weight: self.weight * 0.5) }
    let weight: Double
}
let s1: Style = .plain
let s2: Style = .bold(size: 16)
let s3: Style = .bold(size: 18).dimmed()
"""),
    ("dot_in_array_and_dict", """
enum Tag { case a, b, c }
let tags: [Tag] = [.a, .b, .c]
let map: [String: Tag] = ["first": .a, "second": .b]
"""),
    ("dot_in_return_and_ternary", """
enum Status { case ok, fail }
func check(_ flag: Bool) -> Status {
    return flag ? .ok : .fail
}
let st = check(true)
"""),
    ("dot_init_contextual", """
struct Point {
    let x: Double
    let y: Double
}
let p: Point = .init(x: 1, y: 2.5)
"""),
    ("dot_raw_enum", """
enum HttpCode: Int {
    case ok = 200
    case notFound = 404
}
let code: HttpCode = .ok
let raw = code.rawValue
let parsed = HttpCode(rawValue: 200)
"""),
    ("dot_sdk_color_blue", """
import SwiftUI
let c: Color = .blue
let c2: Color = .red
"""),
    ("dot_sdk_alignment_center", """
import SwiftUI
let a: Alignment = .center
let a2: Alignment = .leading
"""),
    ("dot_sdk_font_system", """
import SwiftUI
let f: Font = .system(size: 16)
let f2: Font = .title
"""),
    # 3. Overload resolution & default arguments
    ("overload_by_type", """
func describe(_ x: Int) -> String { return "int" }
func describe(_ x: Double) -> String { return "double" }
func describe(_ x: String) -> Int { return x.count }
let a: String = describe(42)
let b: String = describe(3.14)
let c: Int = describe("hi")
"""),
    ("overload_by_label", """
func move(to x: Int) -> Int { return x }
func move(by delta: Int) -> Int { return delta }
let a = move(to: 10)
let b = move(by: -5)
"""),
    ("overload_by_arity", """
func sum(_ a: Int) -> Int { return a }
func sum(_ a: Int, _ b: Int) -> Int { return a + b }
func sum(_ a: Int, _ b: Int, _ c: Int) -> Int { return a + b + c }
let r = sum(1) + sum(1, 2) + sum(1, 2, 3)
"""),
    ("overload_exact_beats_optional", """
func handle(_ x: Int) -> Int { return x }
func handle(_ x: Int?) -> String { return "opt" }
let r: Int = handle(5)
"""),
    ("overload_exact_beats_generic", """
func wrap(_ x: Int) -> String { return "int" }
func wrap<T>(_ x: T) -> Int { return 0 }
let a: String = wrap(42)
let b: Int = wrap("hello")
"""),
    ("overload_default_args", """
func greet(name: String, punctuation: String = "!", excited: Bool = true) -> String {
    return excited ? name + punctuation : name
}
let g1 = greet(name: "A")
let g2 = greet(name: "B", punctuation: "?")
let g3 = greet(name: "C", excited: false)
"""),
    ("overload_methods", """
struct Accum {
    var total: Int = 0
    mutating func add(_ x: Int) { total += x }
    mutating func add(text: String) { total += text.count }
}
var a = Accum()
a.add(5)
a.add(text: "abc")
"""),
    ("overload_init", """
struct Vec {
    let x: Double
    let y: Double
    init(_ v: Double) { self.x = v; self.y = v }
    init(x: Double, y: Double) { self.x = x; self.y = y }
}
let v1 = Vec(3.0)
let v2 = Vec(x: 1, y: 2)
"""),
    ("overload_by_return_context", """
func parse(_ s: String) -> Int { return 0 }
func parse(_ s: String) -> Double { return 0.0 }
let a: Int = parse("1")
let b: Double = parse("1")
"""),
    # 4. Generics
    ("generic_identity", """
func identity<T>(_ x: T) -> T { return x }
let a: Int = identity(42)
let b: String = identity("ok")
let c: Bool = identity(true)
"""),
    ("generic_swap_pair", """
func swapPair<A, B>(_ a: A, _ b: B) -> (B, A) {
    return (b, a)
}
let p = swapPair(1, "two")
let s: String = p.0
let n: Int = p.1
"""),
    ("generic_struct_box", """
struct Box<T> {
    var value: T
    func map<U>(_ transform: (T) -> U) -> Box<U> {
        return Box<U>(value: transform(value))
    }
}
let b1 = Box(value: 10)
let b2 = b1.map { $0 * 2 }
let b3 = b1.map { String($0) }
"""),
    ("generic_nested_containers", """
struct Pair<A, B> {
    let first: A
    let second: B
}
let nested: [String: [Pair<Int, Bool>]] = [
    "k": [Pair(first: 1, second: true), Pair(first: 2, second: false)]
]
"""),
    ("generic_result_enum", """
func divide(_ a: Int, by b: Int) -> Result<Int, Error> {
    struct DivErr: Error {}
    if b == 0 { return .failure(DivErr()) }
    return .success(a / b)
}
"""),
    ("generic_forward_types_and_funcs", """
func outer(_ x: Int) -> Int { return inner(x) + 1 }
func inner(_ x: Int) -> Int { return x * 2 }
struct Node {
    let val: Int
    let next: Edge?
}
class Edge {
    let to: Node
    init(to: Node) { self.to = to }
}
let out = outer(5)
"""),
    ("generic_std_min_max_abs", """
let lo = min(3, 7)
let hi = max(1.5, 2.5)
let a = abs(-42)
let b = abs(-3.5)
"""),
    # 5. Closures & trailing closures & $0/$1
    ("closure_shorthand_single", """
let apply: (Int) -> Int = { $0 * 3 + 1 }
let r = apply(4)
"""),
    ("closure_shorthand_two_args", """
let combine: (Int, Int) -> Int = { $0 + $1 }
let r = combine(10, 20)
"""),
    ("closure_explicit_params", """
let fn: (Int, String) -> Bool = { a, b in a == b.count }
let ok = fn(3, "abc")
"""),
    ("closure_annotated_params", """
let fn = { (x: Int, y: Int) -> Int in
    return x + y
}
let r: Int = fn(2, 3)
"""),
    ("closure_trailing_custom", """
func runTwice(_ f: (Int) -> Int) -> Int {
    return f(f(1))
}
let r = runTwice { $0 + 10 }
"""),
    ("closure_multi_stmt_return", """
func transform(_ xs: [Int], _ f: (Int) -> String) -> [String] {
    return xs.map(f)
}
let out = transform([1, 2, 3]) { n in
    if n > 1 {
        return "big"
    }
    return "small"
}
"""),
    ("closure_void_body_ignores_expr", """
var acc = 0
let items = [1, 2, 3]
items.forEach { acc += $0 }
let strs = ["a", "b"]
var out: [String] = []
strs.forEach { out.append($0) }
"""),
    # 6. Collection HOFs
    ("hof_map_filter_reduce", """
let nums = [1, 2, 3, 4, 5, 6]
let doubled = nums.map { $0 * 2 }
let evens = nums.filter { $0 % 2 == 0 }
let total = nums.reduce(0) { $0 + $1 }
let text = nums.map { String($0) }.joined(separator: ",")
"""),
    ("hof_compactmap_flatmap", """
let raw = ["1", "bad", "3", "4"]
let parsed = raw.compactMap { Int($0) }
let expanded = parsed.flatMap { [$0, $0 * 10] }
let total = expanded.reduce(0) { $0 + $1 }
"""),
    ("hof_chained_pipeline", """
let result = [10, 20, 30, 5, 15]
    .filter { $0 >= 10 }
    .map { $0 + 1 }
    .sorted()
    .prefix(3)
    .reduce(0) { $0 + $1 }
"""),
    ("hof_sorted_and_predicates", """
let nums = [3, 1, 4, 1, 5]
let desc = nums.sorted { $0 > $1 }
let anyBig = nums.contains { $0 > 4 }
let allPos = nums.allSatisfy { $0 > 0 }
let firstEven = nums.first { $0 % 2 == 0 }
"""),
    ("hof_dict_map_values_filter", """
let scores = ["alice": 90, "bob": 75, "carol": 95]
let curved = scores.mapValues { $0 + 5 }
let top = scores.filter { $0.value >= 90 }
let names = scores.map { k, v in "\\(k):\\(v)" }
"""),
    # 7. Optionals, chaining, classes, inheritance, extensions, control flow
    ("optional_chaining_and_coalesce", """
struct Address { let city: String }
struct Person { let address: Address? }
let p: Person? = Person(address: Address(city: "NYC"))
let city: String? = p?.address?.city
let name = city ?? "Unknown"
let len = p?.address?.city.count ?? 0
"""),
    ("optional_if_let_and_guard", """
func readLength(_ opt: String?) -> Int {
    guard let s = opt else { return 0 }
    if let parsed = Int(s) {
        return parsed
    }
    return s.count
}
let l = readLength("42")
"""),
    ("class_inheritance_and_cast", """
class Animal {
    var name: String
    init(name: String) { self.name = name }
    func speak() -> String { return name }
}
class Dog: Animal {
    func bark() -> String { return "woof" }
}
let a: Animal = Dog(name: "Rex")
let isDog: Bool = a is Dog
let maybeDog: Dog? = a as? Dog
let dogName: String? = maybeDog?.bark()
"""),
    ("extension_on_builtin_and_user", """
extension Int {
    func squared() -> Int { return self * self }
}
struct Counter {
    var value: Int = 0
}
extension Counter {
    mutating func inc() { value += 1 }
}
let sq = 5.squared()
var ctr = Counter()
ctr.inc()
"""),
    ("switch_exhaustive_and_for_in", """
enum Op { case add(Int), reset }
func step(_ cur: Int, _ op: Op) -> Int {
    switch op {
    case .add(let n):
        return cur + n
    case .reset:
        return 0
    }
}
var sum = 0
for i in 1...4 {
    sum = step(sum, .add(i))
}
"""),
    ("implicit_single_expr_return_and_nested", """
struct Outer {
    let items: [Int]
    var doubledCount: Int { items.count * 2 }
    func firstDouble() -> Int? { items.first.map { $0 * 2 } }
}
let o = Outer(items: [1, 2, 3])
let c = o.doubledCount
let fd = o.firstDouble()
"""),
    ("set_and_tuple_destructure", """
var tags: Set<String> = []
tags.insert("swift")
let has = tags.contains("swift")
let coords = (lat: 37.7, lon: -122.4)
let lat = coords.lat
let lon = coords.1
"""),
    ("variadic_and_inout", """
func bump(_ x: inout Int) { x += 1 }
var n = 10
bump(&n)
func show(_ items: Int...) -> Int { return items.count }
let cnt = show(1, 2, 3)
"""),
]

INVALID_CASES: List[Tuple[str, str]] = [
    ("inv_let_to_string_from_int", 'let x: String = 42\n'),
    ("inv_let_to_int_from_float", 'let x: Int = 3.14\n'),
    ("inv_let_to_int_from_string", 'let x: Int = "oops"\n'),
    ("inv_no_implicit_int_to_double", 'let a: Int = 3\nlet b: Double = a\n'),
    ("inv_nil_non_optional", 'let x: Int = nil\n'),
    ("inv_nil_no_context", 'let x = nil\n'),
    ("inv_empty_array_no_context", 'let x = []\n'),
    ("inv_empty_dict_no_context", 'let x = [:]\n'),
    ("inv_opt_to_non_opt", 'let o: Int? = 5\nlet x: Int = o\n'),
    ("inv_undeclared_var", 'let x = missingVar + 1\n'),
    ("inv_undeclared_func", 'let x = noSuchFunc(1)\n'),
    ("inv_undeclared_type", 'let x: GhostType = 1\n'),
    ("inv_let_mutation", 'let x = 1\nx = 2\n'),
    ("inv_mutating_on_let_struct", """
struct S {
    var v: Int = 0
    mutating func bump() { v += 1 }
}
let s = S()
s.bump()
"""),
    ("inv_let_struct_field_mutation", """
struct S { var v: Int = 0 }
let s = S()
s.v = 5
"""),
    ("inv_bad_dot_member", """
enum Kind { case a, b }
let k: Kind = .nonexistent
"""),
    ("inv_dot_no_context", 'let x = .unknown\n'),
    ("inv_bad_closure_arg_type", """
let nums = [1, 2, 3]
let bad = nums.map { $0 + "str" }
"""),
    ("inv_bad_closure_too_many_shorthand", """
let nums = [1, 2, 3]
let bad = nums.map { $0 + $1 }
"""),
    ("inv_bad_closure_filter_non_bool", """
let nums = [1, 2, 3]
let bad = nums.filter { $0 + 1 }
"""),
    ("inv_missing_return", """
func compute(_ x: Int) -> Int {
    let y = x * 2
}
"""),
    ("inv_wrong_return_type", """
func compute(_ x: Int) -> Int {
    return "wrong"
}
"""),
    ("inv_missing_return_branch", """
func pick(_ b: Bool) -> Int {
    if b {
        return 1
    }
}
"""),
    ("inv_wrong_arity_too_few", """
func pair(_ a: Int, _ b: Int) -> Int { return a + b }
let r = pair(1)
"""),
    ("inv_wrong_arity_too_many", """
func one(_ a: Int) -> Int { return a }
let r = one(1, 2)
"""),
    ("inv_wrong_arg_label", """
func move(to x: Int) -> Int { return x }
let r = move(by: 5)
"""),
    ("inv_binary_int_plus_string", 'let x = 1 + "a"\n'),
    ("inv_binary_int_plus_double_vars", 'let a: Int = 1\nlet b: Double = 2.0\nlet c = a + b\n'),
    ("inv_heterogeneous_array", 'let arr = [1, "two"]\n'),
    ("inv_force_unwrap_non_opt", 'let x = 5\nlet y = x!\n'),
    ("inv_opt_chain_non_opt", 'let s = "abc"\nlet n = s?.count\n'),
    ("inv_if_let_non_opt", 'let x = 5\nif let y = x { print(y) }\n'),
    ("inv_if_non_bool", 'if 42 { print("no") }\n'),
    ("inv_for_in_non_sequence", 'for i in 42 { print(i) }\n'),
    ("inv_bad_subscript_index", 'let a = [1, 2, 3]\nlet x = a["bad"]\n'),
    ("inv_bad_dict_value", 'let d: [String: Int] = ["a": "oops"]\n'),
    ("inv_bad_member_on_prim", 'let x = 42\nlet y = x.noSuchProp\n'),
    ("inv_bad_generic_arity", 'struct Box<T> { let v: T }\nlet b: Box<Int, String> = Box(v: 1)\n'),
    ("inv_sdk_bad_color_member", 'import SwiftUI\nlet c: Color = .definitelyNotAColorXYZ\n'),
    ("inv_recursive_value_type", """
struct Node {
    let val: Int
    let next: Edge?
}
struct Edge {
    let to: Node
}
"""),
    ("inv_ambiguous_overload", """
func f(_ x: Int?) -> Int { return 1 }
func f(_ x: String?) -> Int { return 2 }
let r = f(nil)
"""),
]


_MACOS_SDK: str | None = None


def get_macos_sdk() -> str:
    global _MACOS_SDK
    if _MACOS_SDK is None:
        _MACOS_SDK = subprocess.check_output(["xcrun", "--show-sdk-path"], text=True).strip()
    return _MACOS_SDK


def run_swift_frontend(path: str, emit_sil: bool = False) -> Tuple[bool, float, str]:
    sdk = get_macos_sdk()
    mode = "-emit-sil" if emit_sil else "-typecheck"
    t0 = time.perf_counter()
    p = subprocess.run(
        ["xcrun", "swift-frontend", mode, "-sdk", sdk, path],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    ms = (time.perf_counter() - t0) * 1000.0
    return (p.returncode == 0, ms, p.stderr.strip())


def run_rapid_tc(bin_path: str, sdk_path: str | None, path: str) -> Tuple[bool, float, float, dict]:
    cmd = [bin_path]
    if sdk_path:
        cmd += ["--sdk", sdk_path]
    cmd += ["--json", "--check", path]
    t0 = time.perf_counter()
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    wall_ms = (time.perf_counter() - t0) * 1000.0
    try:
        info = json.loads(p.stdout.strip())
    except Exception:
        info = {"ok": False, "parse_ok": False, "tc_ms": wall_ms, "diags": [p.stderr.strip()]}
    return (bool(info.get("ok")), float(info.get("tc_ms", 0.0)), wall_ms, info)


def main() -> int:
    here = Path(__file__).resolve().parent
    root = here.parent
    bin_path = os.environ.get("TEST_WAVE6B_BIN", str(root / "tests" / "test_wave6b"))
    sdk_path = os.environ.get("TEST_WAVE6B_SDK", str(root / "sdk" / "ios_sim_swift_sdk.bin"))
    if not Path(sdk_path).exists():
        sdk_path = None
    skip_sf = os.environ.get("SKIP_SWIFT_FRONTEND", "0") == "1"

    print(f"Binary: {bin_path}")
    print(f"SDK:    {sdk_path or '(none)'}")
    print(f"Cases:  {len(VALID_CASES)} valid, {len(INVALID_CASES)} invalid\n")

    valid_ok_rc = 0
    valid_ok_sf = 0
    valid_agree = 0
    invalid_rej_rc = 0
    invalid_rej_sf = 0
    invalid_agree = 0
    rc_tc_ms: List[float] = []
    rc_wall_ms: List[float] = []
    sf_wall_ms: List[float] = []
    mismatches: List[str] = []

    with tempfile.TemporaryDirectory(prefix="wave6b_") as td:
        for group_name, cases, expect_valid in [
            ("VALID", VALID_CASES, True),
            ("INVALID", INVALID_CASES, False),
        ]:
            print(f"=== {group_name} ({len(cases)} cases) ===")
            for name, code in cases:
                fp = Path(td) / f"{name}.swift"
                fp.write_text(code)

                rc_ok, tc_ms, wall_ms, info = run_rapid_tc(bin_path, sdk_path, str(fp))
                rc_tc_ms.append(tc_ms)
                rc_wall_ms.append(wall_ms)

                if skip_sf:
                    sf_ok, sf_ms, sf_err = expect_valid, 0.0, ""
                else:
                    sf_ok, sf_ms, sf_err = run_swift_frontend(str(fp))
                    sf_wall_ms.append(sf_ms)
                    if not expect_valid and sf_ok and "missing_return" in name:
                        sf_sil_ok, _, sf_sil_err = run_swift_frontend(str(fp), emit_sil=True)
                        if not sf_sil_ok:
                            print(f"  [SIL ] {name:<36} -typecheck=1 -emit-sil=0 | {sf_sil_err.splitlines()[-1][:80]}")

                agree = (rc_ok == sf_ok)
                if expect_valid:
                    if rc_ok:
                        valid_ok_rc += 1
                    if sf_ok:
                        valid_ok_sf += 1
                    if agree:
                        valid_agree += 1
                else:
                    if not rc_ok:
                        invalid_rej_rc += 1
                    if not sf_ok:
                        invalid_rej_sf += 1
                    if agree:
                        invalid_agree += 1

                if not agree or (expect_valid and not rc_ok) or (not expect_valid and rc_ok):
                    diag = "; ".join(info.get("diags", [])[:2])
                    sf_short = sf_err.splitlines()[0] if sf_err else ""
                    tag = "DIFF" if not agree else "NOTE"
                    print(f"  [{tag}] {name:<36} rapid={int(rc_ok)} sf={int(sf_ok)} | {diag or sf_short}")
                    if not agree:
                        mismatches.append(f"{name}: rapid={int(rc_ok)} sf={int(sf_ok)} diag={diag!r} sf={sf_short!r}")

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

    med_tc = statistics.median(rc_tc_ms)
    mean_tc = statistics.mean(rc_tc_ms)
    med_rc_wall = statistics.median(rc_wall_ms)
    print(f"rapidc typecheck latency: median={med_tc:.4f} ms, mean={mean_tc:.4f} ms (in-process tc_check_file)")
    print(f"rapidc process wall:      median={med_rc_wall:.2f} ms (includes mmap + parse + spawn)")
    if sf_wall_ms:
        med_sf = statistics.median(sf_wall_ms)
        mean_sf = statistics.mean(sf_wall_ms)
        print(f"swift-frontend wall:      median={med_sf:.2f} ms, mean={mean_sf:.2f} ms")
        print(f"Speedup vs swift-frontend: {med_sf/med_tc:.0f}x (in-process tc) | {med_sf/med_rc_wall:.1f}x (full CLI process)")

    if mismatches:
        print(f"\nDifferential mismatches: {len(mismatches)}")
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
