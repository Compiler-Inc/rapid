#!/usr/bin/env python3
"""Wave-8C differential test suite: C11 typechecker (RSWK2 + multi-file + Wave-7 fixes)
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

# (name, code, use_ios_sdk)
SINGLE_VALID: List[Tuple[str, str, bool]] = [
    # 1. Wrapping & bitwise operators
    ("wrap_arith_int", """
let a = 1000
let b = 250
let r: Int = (a &+ b) &* 2 &- 500
""", False),
    ("wrap_arith_int64", """
let a: Int64 = 100
let b: Int64 = 20
let r: Int64 = (a &+ b) &- (a &* 2)
""", False),
    ("wrap_arith_uint64", """
let a: UInt64 = 10
let b: UInt64 = 3
let r: UInt64 = (a &* b) &+ (a &- b)
""", False),
    ("bitwise_and_shifts", """
let a = 0b1101
let b = 0b1011
let r: Int = ((a & b) | 0b0010) ^ (1 << 3)
let s: Int = (~a) >> 1
""", False),
    ("bitwise_mixed_shift_width", """
let x: UInt64 = 1
let shift: Int = 5
let r: UInt64 = x << shift
""", False),
    ("wrapping_compound_assign", """
var x = 10
x &+= 5
x &-= 2
x &*= 3
x <<= 1
x >>= 1
x |= 4
x &= 0xFF
x ^= 1
""", False),

    # 2. Universal KeyPath subscript
    ("kp_read_struct", """
struct S { var a: Int; let b: String }
let s = S(a: 4, b: "ok")
let kp = \\S.b
let r: String = s[keyPath: kp]
""", False),
    ("kp_write_struct_var", """
struct S { var a: Int }
var s = S(a: 1)
let kp = \\S.a
s[keyPath: kp] = 88
let r: Int = s.a
""", False),
    ("kp_inline_contextual_read", """
struct Point { var x: Double; var y: Double }
let p = Point(x: 1.5, y: 2.5)
let v: Double = p[keyPath: \\.y]
""", False),
    ("kp_class_ref_writable_on_let", """
class Box { var count: Int = 0 }
let b = Box()
let kp = \\Box.count
b[keyPath: kp] = 42
""", False),
    ("kp_nested_and_read_on_let", """
struct Inner { var n: Int }
struct Outer { var inner: Inner }
let o = Outer(inner: Inner(n: 7))
let kp: WritableKeyPath<Outer, Int> = \\Outer.inner.n
let v: Int = o[keyPath: kp]
""", False),
    ("kp_upcast_to_readonly", """
struct S { var a: Int }
let kp: KeyPath<S, Int> = \\S.a
let pkp: PartialKeyPath<S> = kp
let akp: AnyKeyPath = pkp
let s = S(a: 5)
let v: Int = s[keyPath: kp]
""", False),

    # 3. Subclass init resolution & super
    ("subclass_inherit_default_init", """
class Base { func val() -> Int { return 10 } }
class Sub: Base { override func val() -> Int { return super.val() + 5 } }
let s: Base = Sub()
let r: Int = s.val()
""", False),
    ("subclass_inherit_param_init", """
class Base {
    let x: Int
    init(x: Int) { self.x = x }
}
class Sub: Base {
    var tag: String = "sub"
}
let s = Sub(x: 42)
let r: Int = s.x
""", False),
    ("subclass_override_init_super", """
class Base {
    let x: Int
    init(x: Int) { self.x = x }
}
class Sub: Base {
    let y: Int
    init(x: Int, y: Int) {
        self.y = y
        super.init(x: x)
    }
}
let s = Sub(x: 1, y: 2)
let r: Int = s.x + s.y
""", False),
    ("subclass_three_levels", """
class A { func f() -> Int { return 1 } }
class B: A {}
class C: B { override func f() -> Int { return super.f() + 2 } }
let c = C()
let r: Int = c.f()
""", False),

    # 4. Closure HOF inference, bare operators, Any upcast & casts
    ("hof_filter_map_reduce_op", """
let a = [1, 2, 3, 4, 5, 6]
let r: Int = a.filter { $0 % 2 == 0 }.map { $0 * 10 }.reduce(0, +)
""", False),
    ("hof_sorted_bare_op", """
let nums = [3, 1, 4, 1, 5]
let desc: [Int] = nums.sorted(by: >)
let prod: Int = nums.reduce(1, *)
""", False),
    ("hof_keypath_as_func", """
let words = ["a", "bb", "ccc"]
let lens: [Int] = words.map(\\.count)
""", False),
    ("hof_trailing_multi_stmt", """
let xs = [1, 2, 3, 4]
let out: [String] = xs.map { n in
    if n % 2 == 0 {
        return "even"
    }
    return "odd"
}
""", False),
    ("any_upcast_print_and_casts", """
let x: Any = 42
let s: Any = "hello"
let arr: [Any] = [1, "two", true]
let ok: Bool = x is Int
let maybe: Int? = x as? Int
let forced: Int = x as! Int
print(x, s, arr, ok, maybe as Any, forced)
""", False),

    # 5. RSWK2 53-framework lookups (iOS simulator SDK)
    ("rswk2_mapkit_corelocation", """
import MapKit
import CoreLocation
let m = MKMapView()
let coord: CLLocationCoordinate2D = m.centerCoordinate
let v: UIView = m
let o: NSObject = m
let _ = (coord, v, o)
""", True),
    ("rswk2_avfoundation_player", """
import AVFoundation
let p = AVPlayer()
p.play()
p.pause()
let o: NSObject = p
let _ = o
""", True),
    ("rswk2_uikit_uiview", """
import UIKit
let v = UIView()
let r: UIResponder = v
let _ = r
""", True),
    ("rswk2_swiftui_types", """
import SwiftUI
let c: Color = .blue
let a: Alignment = .center
let f: Font = .system(size: 16)
let _ = (c, a, f)
""", True),
]

SINGLE_INVALID: List[Tuple[str, str, bool]] = [
    # 1. Wrapping & bitwise invalid
    ("inv_wrap_add_string", 'let x = "a" &+ "b"\n', False),
    ("inv_wrap_mul_double", 'let a: Double = 1.0\nlet b: Double = 2.0\nlet x = a &* b\n', False),
    ("inv_shift_double", 'let a: Double = 1.5\nlet x = a << 2\n', False),
    ("inv_bitwise_and_bool", 'let x = true & false\n', False),
    ("inv_bitwise_not_string", 'let x = ~"hi"\n', False),
    ("inv_wrap_compound_string", 'var s = "a"\ns &+= "b"\n', False),

    # 2. KeyPath invalid
    ("inv_kp_write_readonly_let_prop", """
struct S { let a: Int }
var s = S(a: 1)
let kp = \\S.a
s[keyPath: kp] = 88
""", False),
    ("inv_kp_write_upcast_readonly", """
struct S { var a: Int }
var s = S(a: 1)
let kp: KeyPath<S, Int> = \\S.a
s[keyPath: kp] = 88
""", False),
    ("inv_kp_write_let_base", """
struct S { var a: Int }
let s = S(a: 1)
let kp = \\S.a
s[keyPath: kp] = 88
""", False),
    ("inv_kp_bad_member", """
struct S { var a: Int }
let kp = \\S.noSuchField
""", False),
    ("inv_kp_wrong_root", """
struct A { var x: Int }
struct B { var x: Int }
let b = B(x: 1)
let kp = \\A.x
let v = b[keyPath: kp]
""", False),
    ("inv_kp_write_wrong_val_type", """
struct S { var a: Int }
var s = S(a: 1)
s[keyPath: \\S.a] = "oops"
""", False),
    ("inv_kp_writable_from_readonly", """
struct S { let a: Int }
let kp: WritableKeyPath<S, Int> = \\S.a
""", False),

    # 3. Subclass init invalid
    ("inv_subclass_missing_param_init", """
class Base {
    let x: Int
    init(x: Int) { self.x = x }
}
class Sub: Base {
    var y: Int = 0
}
let s = Sub()
""", False),
    ("inv_subclass_uninit_prop_inherit", """
class Base { init() {} }
class Sub: Base { let z: Int }
let s = Sub()
""", False),

    # 4. Closure HOF & bare op invalid
    ("inv_hof_map_bad_ret_annot", """
let nums = [1, 2, 3]
let bad: [String] = nums.map { $0 * 2 }
""", False),
    ("inv_hof_reduce_bad_op_type", """
let words = ["a", "b"]
let bad = words.reduce(0, +)
""", False),
    ("inv_hof_filter_non_bool", """
let nums = [1, 2, 3]
let bad = nums.filter { $0 * 2 }
""", False),

    # 5. RSWK2 invalid
    ("inv_rswk2_bad_subclass", """
import MapKit
import AVFoundation
let m = MKMapView()
let bad: AVPlayer = m
""", True),
    ("inv_rswk2_bad_color_member", """
import SwiftUI
let c: Color = .notARealColorXYZ99
""", True),
]

MULTI_VALID: List[Tuple[str, List[Tuple[str, str]]]] = [
    ("multi_cross_file_types_and_ext", [
        ("consumer.swift", """
func greet(_ u: User) -> String {
    return u.shout()
}
let msg: String = greet(User(name: "swift"))
let total: Int = kBase + 5
"""),
        ("model.swift", """
struct User {
    let name: String
}
let kBase = 10
"""),
        ("ext.swift", """
extension User {
    func shout() -> String {
        return name.uppercased()
    }
}
"""),
    ]),
    ("multi_cross_file_class_hier", [
        ("leaf.swift", """
class Sub: Base {
    override func score() -> Int { return super.score() + 7 }
}
let val: Int = Sub().score()
"""),
        ("base.swift", """
class Base {
    func score() -> Int { return 3 }
}
"""),
    ]),
]

MULTI_INVALID: List[Tuple[str, List[Tuple[str, str]]]] = [
    ("inv_multi_cross_file_ret_mismatch", [
        ("caller.swift", """
func use() -> Int {
    return makeUser()
}
"""),
        ("callee.swift", """
struct User { let name: String }
func makeUser() -> User { return User(name: "a") }
"""),
    ]),
    ("inv_multi_cross_file_arg_mismatch", [
        ("caller.swift", """
let r = addNums("bad", 2)
"""),
        ("defs.swift", """
func addNums(_ a: Int, _ b: Int) -> Int { return a + b }
"""),
    ]),
]

_MAC_SDK: str | None = None
_IOS_SDK: str | None = None


def get_sdk(ios: bool) -> str:
    global _MAC_SDK, _IOS_SDK
    if ios:
        if _IOS_SDK is None:
            _IOS_SDK = subprocess.check_output(
                ["xcrun", "--sdk", "iphonesimulator", "--show-sdk-path"], text=True
            ).strip()
        return _IOS_SDK
    if _MAC_SDK is None:
        _MAC_SDK = subprocess.check_output(["xcrun", "--show-sdk-path"], text=True).strip()
    return _MAC_SDK


def run_swift_frontend(paths: List[str], ios: bool) -> Tuple[bool, float, str]:
    sdk = get_sdk(ios)
    cmd = ["xcrun", "swift-frontend", "-typecheck", "-sdk", sdk]
    if ios:
        cmd += ["-target", "arm64-apple-ios18.0-simulator"]
    cmd += paths
    t0 = time.perf_counter()
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    ms = (time.perf_counter() - t0) * 1000.0
    return (p.returncode == 0, ms, p.stderr.strip())


def run_rapid_tc(bin_path: str, sdk_v2_path: str | None, paths: List[str]) -> Tuple[bool, float, float, dict]:
    cmd = [bin_path]
    if sdk_v2_path:
        cmd += ["--sdk-v2", sdk_v2_path]
    cmd += ["--json"]
    if len(paths) == 1:
        cmd += ["--check", paths[0]]
    else:
        cmd += ["--check-multi"] + paths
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
    bin_path = os.environ.get("TEST_WAVE8C_BIN", str(root / "tests" / "test_wave8c"))
    sdk_v2_path = os.environ.get("TEST_WAVE8C_SDK_V2", str(root / "sdk" / "ios_sim_swift_sdk_full.bin"))
    if not Path(sdk_v2_path).exists():
        sdk_v2_path = None
    skip_sf = os.environ.get("SKIP_SWIFT_FRONTEND", "0") == "1"

    print(f"Binary: {bin_path}")
    print(f"RSWK2:  {sdk_v2_path or '(none)'}")
    tot_v = len(SINGLE_VALID) + len(MULTI_VALID)
    tot_i = len(SINGLE_INVALID) + len(MULTI_INVALID)
    print(f"Cases:  {tot_v} valid ({len(MULTI_VALID)} multi-file), {tot_i} invalid ({len(MULTI_INVALID)} multi-file)\n")

    rc_tc_ms: List[float] = []
    rc_wall_ms: List[float] = []
    sf_wall_ms: List[float] = []
    valid_ok_rc = valid_ok_sf = valid_agree = 0
    invalid_rej_rc = invalid_rej_sf = invalid_agree = 0
    mismatches: List[str] = []

    with tempfile.TemporaryDirectory(prefix="wave8c_") as td:
        for group_name, entries, expect_valid in [
            ("VALID SINGLE", [(n, [(f"{n}.swift", c)], ios) for n, c, ios in SINGLE_VALID], True),
            ("VALID MULTI", [(n, files, False) for n, files in MULTI_VALID], True),
            ("INVALID SINGLE", [(n, [(f"{n}.swift", c)], ios) for n, c, ios in SINGLE_INVALID], False),
            ("INVALID MULTI", [(n, files, False) for n, files in MULTI_INVALID], False),
        ]:
            print(f"=== {group_name} ({len(entries)}) ===")
            for name, files, ios in entries:
                case_dir = Path(td) / name
                case_dir.mkdir(parents=True, exist_ok=True)
                paths: List[str] = []
                for fname, code in files:
                    fp = case_dir / fname
                    fp.write_text(code)
                    paths.append(str(fp))

                rc_ok, tc_ms, wall_ms, info = run_rapid_tc(bin_path, sdk_v2_path, paths)
                rc_tc_ms.append(tc_ms)
                rc_wall_ms.append(wall_ms)

                if skip_sf:
                    sf_ok, sf_ms, sf_err = expect_valid, 0.0, ""
                else:
                    sf_ok, sf_ms, sf_err = run_swift_frontend(paths, ios)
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
                    print(f"  [DIFF] {name:<36} rapid={int(rc_ok)} sf={int(sf_ok)} | {diag or sf_short}")
                    mismatches.append(f"{name}: rapid={int(rc_ok)} sf={int(sf_ok)} diag={diag!r} sf={sf_short!r}")

    print("\n=== SUMMARY ===")
    print(f"Valid accepted:   rapid={valid_ok_rc}/{tot_v} ({100.0*valid_ok_rc/tot_v:.1f}%) | "
          f"swift-frontend={valid_ok_sf}/{tot_v} ({100.0*valid_ok_sf/tot_v:.1f}%) | "
          f"agree={valid_agree}/{tot_v} ({100.0*valid_agree/tot_v:.1f}%)")
    print(f"Invalid rejected: rapid={invalid_rej_rc}/{tot_i} ({100.0*invalid_rej_rc/tot_i:.1f}%) | "
          f"swift-frontend={invalid_rej_sf}/{tot_i} ({100.0*invalid_rej_sf/tot_i:.1f}%) | "
          f"agree={invalid_agree}/{tot_i} ({100.0*invalid_agree/tot_i:.1f}%)")
    tot = tot_v + tot_i
    tot_agree = valid_agree + invalid_agree
    print(f"Overall agree:    {tot_agree}/{tot} ({100.0*tot_agree/tot:.1f}%)")

    med_tc = statistics.median(rc_tc_ms)
    mean_tc = statistics.mean(rc_tc_ms)
    med_rc_wall = statistics.median(rc_wall_ms)
    print(f"rapidc typecheck latency: median={med_tc:.4f} ms, mean={mean_tc:.4f} ms")
    print(f"rapidc process wall:      median={med_rc_wall:.2f} ms")
    if sf_wall_ms:
        med_sf = statistics.median(sf_wall_ms)
        print(f"swift-frontend wall:      median={med_sf:.2f} ms")
        print(f"Speedup vs swift-frontend: {med_sf/med_tc:.0f}x (in-process tc) | {med_sf/med_rc_wall:.1f}x (full CLI)")

    return 1 if mismatches else 0


if __name__ == "__main__":
    raise SystemExit(main())
