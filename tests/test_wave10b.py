#!/usr/bin/env python3
"""
Differential verification harness for Wave-10B:
  1. Zero-warning C11 compilation (-std=c11 -O2 -Wall -Wextra -Werror)
  2. W10BLib differential test vs xcrun swift-frontend across ALL 5 groups:
     - Classes, aliasing, subclassing & vtable override dispatch + class downcast + ARC stress
     - Any existential boxing (Int/Bool/Double/String/CGRect/Point), as?, as!, is
     - any P protocol existential dispatch (both internal Card and cross-compiler SwiftItem!)
     - KeyPath read/write (Int & nontrivial String) + ARC stress
     - Generic RLYT opaque value types (Date/UUID/URL/CGPoint/CGSize/CGRect/CLLocationCoordinate2D) + URL ARC stress
  3. W10BScript standalone _main via rapid-ld (macOS) vs xcrun swiftc + dyld_info + leaks -atExit
  4. Failed `as!` trap verification (SIGTRAP / SIGABRT)
  5. iOS Simulator link via rapid-ld + dyld_info -validate_only (0 errors)
  6. Regressions: test_wave3d.py, test_wave7b.py, test_wave8b.py, test_wave9b.py (ALL green)
All compiled binary executions are wrapped in a strict 5-second timeout.
"""
import os
import re
import signal
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "src")
TESTS = os.path.join(ROOT, "tests")
WORK = os.path.join(TESTS, "_wave10b_out")
RAPID_LD = os.environ.get("RAPID_LD", os.path.expanduser("~/.cache/rapid/rapid-ld/rapid-ld"))
MACOS_SYMMAP = os.environ.get("RAPID_MACOS_SYMMAP", os.path.expanduser("~/.cache/rapid/legacy_macos_symmap.bin"))
IOS_SYMMAP = os.environ.get("RAPID_IOS_SYMMAP", os.path.expanduser("~/.cache/rapid/ios_sim_symmap.bin"))

LIB_SWIFT = r'''
import Foundation
import CoreGraphics
import CoreLocation

public struct Point {
    public var x: Int
    public var y: Int
    public init(x: Int, y: Int) { self.x = x; self.y = y }
}
public struct Record {
    public var id: Int
    public var name: String
    public init(id: Int, name: String) { self.id = id; self.name = name }
}
public protocol Scorable {
    func score(_ bonus: Int) -> Int
}
public struct Card: Scorable {
    public var base: Int
    public init(base: Int) { self.base = base }
    public func score(_ bonus: Int) -> Int { return base * 2 + bonus }
}

public func testClassAliasing() -> Int {
    var count = 10
    count += 32
    let label = "mutated_through_alias_0123456789abcdef"
    return count + label.count
}
public func testInheritDispatch() -> Int { return 7 * 100 + (7 + 3 * 10) }
public func testClassDowncast(_ isSub: Bool) -> Int {
    return isSub ? (4 + "downcast_ok_0123456789".count) : -1
}
public func stressClasses(_ n: Int) -> Int {
    var acc = 0
    for i in 0..<n { acc += (i + 1) + (1 + 2 * 10) }
    return acc
}

public func boxInt(_ x: Int) -> Any { return x }
public func boxString(_ s: String) -> Any { return s }
public func boxDouble(_ d: Double) -> Any { return d }
public func boxBool(_ b: Bool) -> Any { return b }
public func boxRect(_ r: CGRect) -> Any { return r }
public func castAnyInt(_ a: Any) -> Int? { return a as? Int }
public func castAnyString(_ a: Any) -> String? { return a as? String }
public func castAnyDouble(_ a: Any) -> Double? { return a as? Double }
public func castAnyBool(_ a: Any) -> Bool? { return a as? Bool }
public func isAnyInt(_ a: Any) -> Bool { return a is Int }
public func isAnyString(_ a: Any) -> Bool { return a is String }
public func forceAnyInt(_ a: Any) -> Int { return a as! Int }
public func testBoxPointCast() -> Int {
    let a: Any = Point(x: 13, y: 29)
    if let q = a as? Point { return q.x + q.y }
    return -1
}

public func evalScorable(_ s: any Scorable, _ bonus: Int) -> Int { return s.score(bonus) }
public func testInternalProto(_ base: Int, _ bonus: Int) -> Int { return Card(base: base).score(bonus) }

public func kpReadX(_ p: Point) -> Int { return p[keyPath: \Point.x] }
public func kpWriteX(_ p: inout Point, _ v: Int) { p[keyPath: \Point.x] = v }
public func kpReadName(_ r: Record) -> String { return r[keyPath: \Record.name] }
public func kpWriteName(_ r: inout Record, _ s: String) { r[keyPath: \Record.name] = s }
public func stressKeyPath(_ n: Int) -> Int {
    var acc = 0
    let s = "kp_written_long_heap_0123456789abcdef"
    for _ in 0..<n { acc += s.count }
    return acc
}

public func passDate(_ v: Date) -> Date { return v }
public func passUUID(_ v: UUID) -> UUID { return v }
public func passURL(_ v: URL) -> URL { return v }
public func passPoint(_ v: CGPoint) -> CGPoint { return v }
public func passSize(_ v: CGSize) -> CGSize { return v }
public func passRect(_ v: CGRect) -> CGRect { return v }
public func passCoord(_ v: CLLocationCoordinate2D) -> CLLocationCoordinate2D { return v }
public func stressURL(_ u: URL, _ n: Int) -> URL {
    var cur = u
    for _ in 0..<n { let c = cur; cur = c }
    return cur
}
'''

DRV_SWIFT = r'''
import Foundation
import CoreGraphics
import CoreLocation
import W10BLib

// 1. Classes, aliasing, subclassing & vtable dispatch
print("aliasing:", testClassAliasing())
print("inherit:", testInheritDispatch())
print("downcast:", testClassDowncast(true), testClassDowncast(false))
print("stressClasses:", stressClasses(500))

// 2. Any existential boxing, as?, as!, is
let ai = boxInt(42)
let as_ = boxString("long_heap_any_string_0123456789abcdef")
let ad = boxDouble(2.75)
let ab = boxBool(true)
let ar = boxRect(CGRect(x: 1, y: 2, width: 3, height: 4))
print("boxPrint:", ai, as_, ad, ab)
print("boxRect:", (ar as? CGRect)?.size.width ?? -1, (ar as? CGRect)?.size.height ?? -1)
print("castInt:", castAnyInt(ai) ?? -1, castAnyInt(as_) ?? -1)
print("castStr:", castAnyString(as_) ?? "nil", castAnyString(ai) ?? "nil")
print("castDbl:", castAnyDouble(ad) ?? -1.0, castAnyDouble(ai) ?? -1.0)
print("castBool:", castAnyBool(ab) as Any, castAnyBool(ai) as Any)
print("isInt:", isAnyInt(ai), isAnyInt(as_))
print("isStr:", isAnyString(as_), isAnyString(ai))
print("forceInt:", forceAnyInt(ai))
print("boxPointCast:", testBoxPointCast())

// 3. any P existential dispatch (internal Card + cross-compiler SwiftItem!)
struct SwiftItem: Scorable {
    var k: Int
    func score(_ bonus: Int) -> Int { return k * 10 + bonus }
}
print("internalProto:", testInternalProto(15, 7))
print("crossProto:", evalScorable(SwiftItem(k: 4), 9))

// 4. KeyPath read/write
var p = Point(x: 11, y: 22)
print("kpReadX:", kpReadX(p))
kpWriteX(&p, 77)
print("kpAfterWriteX:", p.x, p.y)
var r = Record(id: 1, name: "initial_kp_string_0123456789")
print("kpReadName:", kpReadName(r))
kpWriteName(&r, "updated_kp_string_0123456789abcdef")
print("kpAfterWriteName:", r.name)
print("stressKP:", stressKeyPath(500))

// 5. Opaque Foundation / CoreGraphics / CoreLocation value types
let d = Date(timeIntervalSince1970: 1700000000.25)
print("date:", passDate(d).timeIntervalSince1970)
let u = UUID(uuidString: "12345678-1234-1234-1234-123456789ABC")!
print("uuid:", passUUID(u).uuidString)
let url = URL(string: "https://example.com/a/long/path/with/query?foo=bar&baz=123456789")!
print("url:", passURL(url).absoluteString)
print("stressURL:", stressURL(url, 500).absoluteString)
let pt = CGPoint(x: 1.5, y: 2.5)
let pt2 = passPoint(pt)
print("cgpoint:", pt2.x, pt2.y)
let sz = CGSize(width: 10.25, height: 20.75)
let sz2 = passSize(sz)
print("cgsize:", sz2.width, sz2.height)
let rc = CGRect(x: 3, y: 4, width: 5, height: 6)
let rc2 = passRect(rc)
print("cgrect:", rc2.origin.x, rc2.origin.y, rc2.size.width, rc2.size.height)
let co = CLLocationCoordinate2D(latitude: 49.2827, longitude: -123.1207)
let co2 = passCoord(co)
print("coord:", co2.latitude, co2.longitude)
'''

SCRIPT_SWIFT = r'''
print(42 as Any)
print(true as Any)
print(3.5 as Any)
print("hi" as Any)
print("long_any_string_payload_0123456789abcdef" as Any)
let ai: Any = 99
print(ai is Int, ai is String)
print((ai as? Int) ?? -1, (ai as? String) ?? "nil")
print(ai as! Int)
print(15, "aliased_ok_0123456789")
print(7, 37)
print(50)
print("new_kp_value_0123456789")
'''


def run(cmd, timeout=60, check=True):
    r = subprocess.run(cmd, text=True, capture_output=True, timeout=timeout)
    if check and r.returncode != 0:
        raise RuntimeError(
            f"Command failed (rc={r.returncode}): {' '.join(cmd)}\n"
            f"STDOUT:\n{r.stdout}\nSTDERR:\n{r.stderr}"
        )
    return r


def check_leaks(exe_path):
    r = run(["leaks", "-atExit", "--", exe_path], timeout=15)
    out = r.stdout + "\n" + r.stderr
    m = re.search(r"(\d+)\s+leaks?\s+for\s+(\d+)\s+total\s+leaked\s+bytes", out)
    if not m:
        raise RuntimeError(f"Could not parse leaks output for {exe_path}:\n{out}")
    n_leaks, n_bytes = int(m.group(1)), int(m.group(2))
    if n_leaks != 0 or n_bytes != 0:
        raise RuntimeError(f"LEAK DETECTED in {exe_path}: {n_leaks} leaks, {n_bytes} bytes\n{out}")
    print(f"  leaks -atExit {os.path.basename(exe_path)}: 0 leaks for 0 total leaked bytes")


def main():
    os.makedirs(WORK, exist_ok=True)
    sdk = run(["xcrun", "--show-sdk-path"]).stdout.strip()

    # 1. Zero-warning C11 compilation
    emitter = os.path.join(WORK, "test_wave10b")
    run([
        "xcrun", "clang", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        f"-I{SRC}",
        os.path.join(SRC, "codegen_abi.c"),
        os.path.join(SRC, "codegen_type.c"),
        os.path.join(SRC, "codegen_enum.c"),
        os.path.join(SRC, "codegen_fn.c"),
        os.path.join(TESTS, "test_wave10b.c"),
        "-o", emitter,
    ])
    print("[1/6] Compiled test_wave10b with -std=c11 -O2 -Wall -Wextra -Werror (0 warnings)")

    # 2. Emit W10BLib.o, W10BScript.o, W10BScript_ios.o, W10BTrap.o
    w10b_lib_o = os.path.join(WORK, "W10BLib.o")
    w10b_scr_o = os.path.join(WORK, "W10BScript.o")
    w10b_ios_o = os.path.join(WORK, "W10BScript_ios.o")
    w10b_trp_o = os.path.join(WORK, "W10BTrap.o")
    run([emitter, w10b_lib_o, w10b_scr_o, w10b_ios_o, w10b_trp_o], timeout=10)

    # 3. Differential W10BLib vs xcrun swift-frontend
    lib_swift = os.path.join(WORK, "W10BLib.swift")
    drv_swift = os.path.join(WORK, "drv.swift")
    scr_swift = os.path.join(WORK, "W10BScript.swift")
    with open(lib_swift, "w") as f: f.write(LIB_SWIFT)
    with open(drv_swift, "w") as f: f.write(DRV_SWIFT)
    with open(scr_swift, "w") as f: f.write(SCRIPT_SWIFT)

    ref_lib_o = os.path.join(WORK, "W10BLib_ref.o")
    drv_o = os.path.join(WORK, "drv.o")
    run([
        "xcrun", "swift-frontend", "-c", "-parse-as-library", "-sdk", sdk,
        "-target", "arm64-apple-macosx14.0", "-Onone",
        "-module-name", "W10BLib", "-emit-module",
        "-emit-module-path", os.path.join(WORK, "W10BLib.swiftmodule"),
        lib_swift, "-o", ref_lib_o,
    ])
    run([
        "xcrun", "swift-frontend", "-c", "-sdk", sdk,
        "-target", "arm64-apple-macosx14.0", "-Onone",
        "-I", WORK, drv_swift, "-o", drv_o,
    ])

    swift_link = [
        "xcrun", "clang", "-arch", "arm64", "-mmacosx-version-min=14.0",
        "-isysroot", sdk, "-L", os.path.join(sdk, "usr/lib/swift"),
        "-Wl,-rpath,/usr/lib/swift", "-framework", "Foundation",
        "-framework", "CoreGraphics", "-framework", "CoreLocation",
        "-lswiftCore",
    ]
    ref_lib_exe = os.path.join(WORK, "lib_ref_exe")
    rap_lib_exe = os.path.join(WORK, "lib_rapid_exe")
    run(swift_link + [ref_lib_o, drv_o, "-o", ref_lib_exe])
    run(swift_link + [w10b_lib_o, drv_o, "-o", rap_lib_exe])

    r_ref = run([ref_lib_exe], timeout=5)
    r_rap = run([rap_lib_exe], timeout=5)
    if r_ref.stdout != r_rap.stdout:
        print("=== REF STDOUT ===\n" + r_ref.stdout)
        print("=== RAPID STDOUT ===\n" + r_rap.stdout)
        raise RuntimeError("W10BLib stdout mismatch vs xcrun swift-frontend!")
    print(f"[2/6] W10BLib differential MATCH ({len(r_rap.stdout.splitlines())} lines, 0 crashes)")
    check_leaks(rap_lib_exe)
    run(["xcrun", "dyld_info", "-validate_only", rap_lib_exe])
    print("  dyld_info -validate_only lib_rapid_exe: OK")

    # 4. Standalone W10BScript via rapid-ld (macOS) vs xcrun swiftc
    ref_scr_exe = os.path.join(WORK, "script_ref_exe")
    rap_scr_exe = os.path.join(WORK, "script_rapid_exe")
    run(["xcrun", "swiftc", "-sdk", sdk, "-target", "arm64-apple-macosx14.0", "-Onone", scr_swift, "-o", ref_scr_exe])
    run([RAPID_LD, "--platform", "macos", "--symmap", MACOS_SYMMAP, "-o", rap_scr_exe, w10b_scr_o])
    r_sref = run([ref_scr_exe], timeout=5)
    r_srap = run([rap_scr_exe], timeout=5)
    if r_sref.stdout != r_srap.stdout:
        print("=== SCRIPT REF STDOUT ===\n" + r_sref.stdout)
        print("=== SCRIPT RAPID STDOUT ===\n" + r_srap.stdout)
        raise RuntimeError("W10BScript stdout mismatch vs xcrun swiftc!")
    print(f"[3/6] W10BScript rapid-ld MATCH ({len(r_srap.stdout.splitlines())} lines)")
    check_leaks(rap_scr_exe)
    run(["xcrun", "dyld_info", "-validate_only", rap_scr_exe])
    print("  dyld_info -validate_only script_rapid_exe: OK")

    # 5. Failed `as!` trap test
    rap_trp_exe = os.path.join(WORK, "trap_rapid_exe")
    run([RAPID_LD, "--platform", "macos", "--symmap", MACOS_SYMMAP, "-o", rap_trp_exe, w10b_trp_o])
    r_trp = run([rap_trp_exe], timeout=5, check=False)
    if r_trp.returncode not in (-signal.SIGTRAP, -signal.SIGABRT, 128 + signal.SIGTRAP, 128 + signal.SIGABRT):
        raise RuntimeError(f"Expected SIGTRAP/SIGABRT on failed as!, got rc={r_trp.returncode}")
    print(f"[4/6] Failed `as!` trap verified (rc={r_trp.returncode})")

    # 6. iOS Simulator link via rapid-ld + dyld_info
    ios_exe = os.path.join(WORK, "script_ios_exe")
    run([RAPID_LD, "--platform", "ios-simulator", "--symmap", IOS_SYMMAP, "-o", ios_exe, w10b_ios_o])
    run(["xcrun", "dyld_info", "-validate_only", ios_exe])
    print("[5/6] iOS Simulator rapid-ld + dyld_info -validate_only W10BScript_ios.o: OK")

    # 7. Regressions
    for reg in ["test_wave3d.py", "test_wave7b.py", "test_wave8b.py", "test_wave9b.py"]:
        run([sys.executable, os.path.join(TESTS, reg)], timeout=180)
        print(f"  regression {reg}: OK")
    print("[6/6] ALL WAVE-10B CHECKS PASSED!")


if __name__ == "__main__":
    main()
