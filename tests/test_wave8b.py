#!/usr/bin/env python3
"""
Differential verification harness for Wave-8B:
  1. Zero-warning C11 compilation (-std=c11 -O2 -Wall -Wextra -Werror)
  2. Regressions: test_wave3d.py AND test_wave7b.py (100% green)
  3. W8BLib differential test vs xcrun swift-frontend across all 5 feature groups:
     - Wrapping (&+, &-, &*), bitwise (&, |, ^, ~), smart shifts (<<, >>), repeat-while
     - inout parameters (Int, Bool, Double, String, Struct, forwarding, swaps)
     - Optionals (Int?, Bool?, Double?, String?, ??, short-circuit, !, if let, guard let)
     - Arrays ([Int], [String]: lit, empty, count, get, set, append, for-in, CoW, ARC stress)
     - Closures (0-cap, Int+String capture, escaping/noescape, map/filter HOF),
       multi-part String interpolation, 2- & 3-element tuple returns
     + leaks -atExit == 0 leaks for 0 total leaked bytes
  4. W8BScript standalone _main linked via rapid-ld (macOS) vs xcrun swiftc
     + leaks -atExit == 0 leaks + dyld_info -validate_only OK
  5. Traps: W8BTrapOpt (force_unwrap(nil)) AND W8BTrapArr (arr_oob)
  6. iOS Simulator link via rapid-ld + dyld_info -validate_only (0 errors)
All compiled test binary executions are wrapped in a strict 5-second timeout.
"""
import os
import re
import signal
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "src")
TESTS = os.path.join(ROOT, "tests")
WORK = os.path.join(TESTS, "_wave8b_out")
RAPID_LD = os.environ.get("RAPID_LD", os.path.expanduser("~/.cache/rapid/rapid-ld/rapid-ld"))
MACOS_SYMMAP = os.environ.get("RAPID_MACOS_SYMMAP", os.path.expanduser("~/.cache/rapid/legacy_macos_symmap.bin"))
IOS_SYMMAP = os.environ.get("RAPID_IOS_SYMMAP", os.path.expanduser("~/.cache/rapid/ios_sim_symmap.bin"))

LIB_SWIFT = r'''
public struct Box {
    public var x: Int
    public var d: Double
    public var b: Bool
    public var s: String
    public init(x: Int, d: Double, b: Bool, s: String) {
        self.x = x; self.d = d; self.b = b; self.s = s
    }
}

public func wrapAdd(_ a: Int, _ b: Int) -> Int { return a &+ b }
public func wrapSub(_ a: Int, _ b: Int) -> Int { return a &- b }
public func wrapMul(_ a: Int, _ b: Int) -> Int { return a &* b }
public func bitwiseOps(_ a: Int, _ b: Int) -> Int { return ((a & b) ^ (a | b)) ^ (~a) }
public func smartShift(_ a: Int, _ b: Int) -> Int { return (a << b) ^ (a >> b) }

public func repeatWhileSum(_ n: Int) -> Int {
    var i = 0
    var sum = 0
    repeat {
        i += 1
        if i == 3 { continue }
        sum += i
        if i >= 7 { break }
    } while i < n
    return sum
}

public func inoutInt(_ x: inout Int) { x += 10 }
public func inoutBool(_ b: inout Bool) { b = !b }
public func inoutDouble(_ d: inout Double) { d *= 2.5 }
public func inoutString(_ s: inout String) { s += "_0123456789abcdef" }
public func inoutBox(_ b: inout Box) {
    b.x += 5
    b.d += 1.5
    b.b = !b.b
    b.s = b.s + "_box"
}
public func swapInts(_ a: inout Int, _ b: inout Int) {
    let tmp = a; a = b; b = tmp
}
public func swapStrings(_ a: inout String, _ b: inout String) {
    let tmp = a; a = b; b = tmp
}
public func inoutFwd(_ x: inout Int) {
    inoutInt(&x)
    inoutInt(&x)
}

public func optIntId(_ x: Int?) -> Int? { return x }
public func optBoolId(_ x: Bool?) -> Bool? { return x }
public func optDoubleId(_ x: Double?) -> Double? { return x }
public func optStringId(_ x: String?) -> String? { return x }
public func makeOptInt(_ v: Int) -> Int? { return v < 0 ? nil : v }
public func makeOptStr(_ s: String) -> String? { return s.count == 0 ? nil : s }
public func optCoalesceInt(_ x: Int?, _ d: Int) -> Int { return x ?? d }
public func optCoalesceStr(_ x: String?, _ d: String) -> String { return x ?? d }
public func optCoalesceShortCircuit(_ x: Int?) -> Int {
    return x ?? (nil as Int?)!
}
public func optForceInt(_ x: Int?) -> Int { return x! }
public func optForceStr(_ x: String?) -> String { return x! }
public func optIfLetInt(_ x: Int?) -> Int {
    if let v = x { return v + 100 } else { return -1 }
}
public func optIfLetStr(_ x: String?) -> String {
    if let v = x { return "got:" + v } else { return "was_nil" }
}
public func optIfLetBool(_ x: Bool?) -> Int {
    if let v = x { return v ? 1 : 0 } else { return -1 }
}
public func optGuardLetInt(_ x: Int?) -> Int {
    guard let v = x else { return -99 }
    return v * 3
}
public func optGuardLetStr(_ x: String?) -> String {
    guard let v = x else { return "missing" }
    return v + "!"
}

public func arrIntMake() -> [Int] { return [10, 20, 30, 40] }
public func arrIntEmpty() -> [Int] { return [] }
public func arrIntCount(_ a: [Int]) -> Int { return a.count }
public func arrIntGet(_ a: [Int], _ i: Int) -> Int { return a[i] }
public func arrIntMutate(_ a: inout [Int]) {
    a[0] = 999
    a.append(50)
}
public func arrIntSumForIn(_ a: [Int]) -> Int {
    var acc = 0
    for el in a {
        if el == 20 { continue }
        acc += el
        if el == 40 { break }
    }
    return acc
}
public func arrStrMake() -> [String] {
    return ["hi", "alpha_0123456789abcdef", "end"]
}
public func arrStrMutate(_ a: inout [String]) {
    a[0] = "replaced_0123456789abcdef"
    a.append("appended_9876543210abcdef")
}
public func arrStrGet(_ a: [String], _ i: Int) -> String { return a[i] }
public func arrStrTotalLen(_ a: [String]) -> Int {
    var total = 0
    for s in a { total += s.count }
    return total
}
public func arrStress(_ n: Int) -> Int {
    var hits = 0
    for _ in 0..<n {
        var arr = ["x_0123456789abcdef", "y"]
        arr.append("z_0123456789abcdef")
        arr[1] = "w_9876543210abcdef"
        hits += arr.count
    }
    return hits
}

public func makeAdder(_ k: Int) -> (Int) -> Int {
    return { v in v + k }
}
public func makeStrAdder(_ k: Int, _ s: String) -> (Int) -> Int {
    return { v in v + k + s.count }
}
public func makeZeroCap() -> (Int, Int) -> Int {
    return { a, b in a * b + 1 }
}
public func applyEsc(_ x: Int, _ f: @escaping (Int) -> Int) -> Int { return f(x) }
public func applyNoEsc(_ x: Int, _ f: (Int) -> Int) -> Int { return f(x) }
public func applyBinary(_ a: Int, _ b: Int, _ f: @escaping (Int, Int) -> Int) -> Int { return f(a, b) }
public func mapInts(_ a: [Int], _ f: (Int) -> Int) -> [Int] {
    var out: [Int] = []
    for el in a { out.append(f(el)) }
    return out
}
public func filterInts(_ a: [Int], _ pred: (Int) -> Bool) -> [Int] {
    var out: [Int] = []
    for el in a {
        if pred(el) { out.append(el) }
    }
    return out
}
public func closureStress(_ n: Int) -> Int {
    var acc = 0
    for _ in 0..<n {
        let fn = makeStrAdder(7, "heap_capture_0123456789")
        acc += fn(3)
    }
    return acc
}

public func interpMulti(_ i: Int, _ b: Bool, _ d: Double, _ s: String) -> String {
    return "i=\(i), b=\(b), d=\(d), s=\(s), sum=\(i + 1)"
}
public func interpHeapStress(_ n: Int) -> Int {
    var acc = 0
    for k in 0..<n {
        let s = "iter=\(k)_ok=\(true)_val=\("0123456789abcdef")"
        acc += s.count
    }
    return acc
}

public func tuple2(_ a: Int, _ b: Int) -> (Int, Int) { return (a, b) }
public func tuple3(_ a: Int, _ b: Int, _ c: Int) -> (Int, Int, Int) { return (a, b, c) }
public func tupleIS(_ a: Int, _ s: String) -> (Int, String) { return (a, s) }
public func tupleUse(_ a: Int, _ s: String) -> String {
    let t = tupleIS(a, s)
    return "k=\(t.0),v=\(t.1)"
}
'''

DRIVER_SWIFT = r'''
import W8BLib

// 1. Wrapping, bitwise, smart shifts, repeat-while
print("wadd=\(wrapAdd(Int.max, 1))")
print("wsub=\(wrapSub(Int.min, 1))")
print("wmul=\(wrapMul(Int.max, 2))")
print("bit=\(bitwiseOps(0x1234, 0x0F0F))")
for sh in [0, 3, 63, 64, 100, -1, -3, -64, -100, Int.min] {
    print("sh(\(sh))=\(smartShift(-123456789, sh))")
}
print("rw0=\(repeatWhileSum(0))")
print("rw5=\(repeatWhileSum(5))")
print("rw9=\(repeatWhileSum(9))")

// 2. inout parameters
var ix = 7
inoutInt(&ix)
inoutFwd(&ix)
print("ioInt=\(ix)")
var ib = true
inoutBool(&ib)
print("ioBool=\(ib)")
var id = 4.0
inoutDouble(&id)
print("ioDbl=\(id)")
var is_ = "start"
inoutString(&is_)
print("ioStr=\(is_)")
var box = Box(x: 10, d: 2.0, b: false, s: "hello")
inoutBox(&box)
print("ioBox=\(box.x),\(box.d),\(box.b),\(box.s)")
var sa = 1, sb = 2
swapInts(&sa, &sb)
print("swI=\(sa),\(sb)")
var s1 = "first_0123456789abcdef", s2 = "second_9876543210abcdef"
swapStrings(&s1, &s2)
print("swS=\(s1)|\(s2)")

// 3. Optionals
print("oI=\(String(describing: optIntId(42)))|\(String(describing: optIntId(nil)))")
print("oB=\(String(describing: optBoolId(true)))|\(String(describing: optBoolId(false)))|\(String(describing: optBoolId(nil)))")
print("oD=\(String(describing: optDoubleId(3.25)))|\(String(describing: optDoubleId(nil)))")
print("oS=\(String(describing: optStringId("heap_0123456789abcdef")))|\(String(describing: optStringId(nil)))")
print("mOI=\(String(describing: makeOptInt(5)))|\(String(describing: makeOptInt(-1)))")
print("mOS=\(String(describing: makeOptStr("abc")))|\(String(describing: makeOptStr("")))")
print("coalI=\(optCoalesceInt(9, 99))|\(optCoalesceInt(nil, 99))")
print("coalS=\(optCoalesceStr("heap_0123456789abcdef", "def"))|\(optCoalesceStr(nil, "def_0123456789abcdef"))")
print("coalSC=\(optCoalesceShortCircuit(77))")
print("forceI=\(optForceInt(123))")
print("forceS=\(optForceStr("force_0123456789abcdef"))")
print("ifI=\(optIfLetInt(5))|\(optIfLetInt(nil))")
print("ifS=\(optIfLetStr("ok_0123456789abcdef"))|\(optIfLetStr(nil))")
print("ifB=\(optIfLetBool(true))|\(optIfLetBool(false))|\(optIfLetBool(nil))")
print("gdI=\(optGuardLetInt(7))|\(optGuardLetInt(nil))")
print("gdS=\(optGuardLetStr("yo_0123456789abcdef"))|\(optGuardLetStr(nil))")

// 4. Arrays + CoW + ARC stress
let ai = arrIntMake()
var aiCopy = ai
arrIntMutate(&aiCopy)
print("aIO=\(arrIntCount(ai)),\(arrIntGet(ai, 0)),\(arrIntSumForIn(ai))")
print("aIC=\(arrIntCount(aiCopy)),\(arrIntGet(aiCopy, 0)),\(arrIntGet(aiCopy, 4))")
print("aIE=\(arrIntCount(arrIntEmpty()))")
let astr = arrStrMake()
var astrCopy = astr
arrStrMutate(&astrCopy)
print("aSO=\(arrStrGet(astr, 0)),\(arrStrTotalLen(astr))")
print("aSC=\(arrStrGet(astrCopy, 0)),\(arrStrGet(astrCopy, 3)),\(arrStrTotalLen(astrCopy))")
print("aStress=\(arrStress(1000))")

// 5. Closures, String Interp, Tuples
let add5 = makeAdder(5)
let addStr = makeStrAdder(10, "abcdef_0123456789")
let zero = makeZeroCap()
let localCap = 100
print("cls1=\(add5(7))")
print("cls2=\(addStr(3))")
print("cls0=\(applyBinary(6, 7, zero))")
print("clsEsc=\(applyEsc(4, add5))")
print("clsNoEsc=\(applyNoEsc(9) { $0 + localCap })")
let mapped = mapInts([1, 2, 3, 4]) { $0 * 10 + 1 }
let filtered = filterInts([1, 2, 3, 4, 5, 6]) { $0 % 2 == 0 }
print("map=\(mapped)")
print("flt=\(filtered)")
print("cStress=\(closureStress(1000))")
print("interp=\(interpMulti(42, true, 3.25, "rapid_0123456789"))")
print("iStress=\(interpHeapStress(1000))")
let t2 = tuple2(11, 22)
let t3 = tuple3(3, 6, 9)
let tis = tupleIS(7, "tuple_0123456789abcdef")
print("t2=\(t2.0),\(t2.1)")
print("t3=\(t3.0),\(t3.1),\(t3.2)")
print("tis=\(tis.0),\(tis.1)")
print("tuse=\(tupleUse(9, "inner_0123456789abcdef"))")
'''

SCRIPT_SWIFT = r'''
var arr = [3, 6, 9]
arr.append(12)
var sum = (nil as Int?) ?? 0
for x in arr { sum += x }
let msg = "sum=\(sum) ok=\(true) pi=\(3.5)"
print(msg)
'''


def run(cmd, timeout=30, check=True, env=None):
    r = subprocess.run(cmd, text=True, capture_output=True, timeout=timeout, env=env)
    if check and r.returncode != 0:
        raise RuntimeError(
            f"Command failed (rc={r.returncode}): {' '.join(cmd)}\n"
            f"STDOUT:\n{r.stdout}\nSTDERR:\n{r.stderr}"
        )
    return r


def check_leaks(exe_path):
    r = run(["leaks", "-atExit", "--", exe_path], timeout=15, check=False)
    out = r.stdout + r.stderr
    m = re.search(r"(\d+)\s+leaks?\s+for\s+(\d+)\s+total\s+leaked\s+bytes", out)
    if not m:
        raise RuntimeError(f"Could not parse leaks output for {exe_path}:\n{out}")
    n_leaks = int(m.group(1))
    n_bytes = int(m.group(2))
    print(f"  leaks -atExit {os.path.basename(exe_path)}: {n_leaks} leaks, {n_bytes} bytes")
    if n_leaks != 0:
        raise RuntimeError(f"Memory leak detected in {exe_path}:\n{out}")


def main():
    os.makedirs(WORK, exist_ok=True)
    sdk = run(["xcrun", "--sdk", "macosx", "--show-sdk-path"]).stdout.strip()
    print(f"[1/7] SDK: {sdk}")

    # 1. Compile test_wave8b.c with -std=c11 -O2 -Wall -Wextra -Werror
    gen = os.path.join(WORK, "test_wave8b")
    run([
        "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        "-I", SRC,
        os.path.join(TESTS, "test_wave8b.c"),
        os.path.join(SRC, "codegen_abi.c"),
        os.path.join(SRC, "codegen_enum.c"),
        os.path.join(SRC, "codegen_fn.c"),
        "-o", gen,
    ])
    print("[2/7] test_wave8b compiled cleanly with -std=c11 -O2 -Wall -Wextra -Werror (0 warnings)")

    # 2. Emit W8B .o files
    r_emit = run([gen, WORK], timeout=5)
    assert "W8B_EMIT_OK" in r_emit.stdout

    # 3. Compile Swift reference W8BLib.swift + driver.swift
    lib_swift = os.path.join(WORK, "W8BLib.swift")
    drv_swift = os.path.join(WORK, "driver.swift")
    scr_swift = os.path.join(WORK, "script.swift")
    with open(lib_swift, "w") as f: f.write(LIB_SWIFT)
    with open(drv_swift, "w") as f: f.write(DRIVER_SWIFT)
    with open(scr_swift, "w") as f: f.write(SCRIPT_SWIFT)

    ref_lib_o = os.path.join(WORK, "W8BLib_ref.o")
    ref_mod = os.path.join(WORK, "W8BLib.swiftmodule")
    drv_o = os.path.join(WORK, "driver.o")
    run([
        "xcrun", "swift-frontend", "-c", "-sdk", sdk,
        "-target", "arm64-apple-macosx14.0", "-Onone",
        "-parse-as-library", "-enable-testing",
        "-module-name", "W8BLib",
        "-emit-module-path", ref_mod,
        lib_swift, "-o", ref_lib_o,
    ])
    run([
        "xcrun", "swift-frontend", "-c", "-sdk", sdk,
        "-target", "arm64-apple-macosx14.0", "-Onone",
        "-I", WORK,
        drv_swift, "-o", drv_o,
    ])

    swift_link = [
        "xcrun", "clang", "-arch", "arm64", "-mmacosx-version-min=14.0",
        "-isysroot", sdk, "-L", os.path.join(sdk, "usr/lib/swift"),
        "-Wl,-rpath,/usr/lib/swift", "-lswiftCore",
    ]
    ref_lib_exe = os.path.join(WORK, "lib_ref_exe")
    rap_lib_exe = os.path.join(WORK, "lib_rapid_exe")
    run(swift_link + [ref_lib_o, drv_o, "-o", ref_lib_exe])
    run(swift_link + [os.path.join(WORK, "W8BLib.o"), drv_o, "-o", rap_lib_exe])

    r_ref = run([ref_lib_exe], timeout=5)
    r_rap = run([rap_lib_exe], timeout=5)
    if r_ref.stdout != r_rap.stdout:
        print("=== REF STDOUT ===\n" + r_ref.stdout)
        print("=== RAPID STDOUT ===\n" + r_rap.stdout)
        raise RuntimeError("W8BLib stdout mismatch vs xcrun swift-frontend!")
    print(f"[3/7] W8BLib differential MATCH ({len(r_rap.stdout.splitlines())} lines, 0 crashes)")
    check_leaks(rap_lib_exe)

    # 4. Standalone script _main via rapid-ld (macOS) vs xcrun swiftc
    ref_scr_exe = os.path.join(WORK, "script_ref_exe")
    rap_scr_exe = os.path.join(WORK, "script_rapid_exe")
    run([
        "xcrun", "swiftc", "-sdk", sdk, "-target", "arm64-apple-macosx14.0",
        "-Onone", scr_swift, "-o", ref_scr_exe,
    ])
    run([
        RAPID_LD, "--platform", "macos", "--symmap", MACOS_SYMMAP,
        "-o", rap_scr_exe, os.path.join(WORK, "W8BScript.o"),
    ])
    r_sref = run([ref_scr_exe], timeout=5)
    r_srap = run([rap_scr_exe], timeout=5)
    if r_sref.stdout != r_srap.stdout:
        print("=== SCRIPT REF STDOUT ===\n" + repr(r_sref.stdout))
        print("=== SCRIPT RAPID STDOUT ===\n" + repr(r_srap.stdout))
        raise RuntimeError("W8BScript stdout mismatch vs xcrun swiftc!")
    print(f"[4/7] W8BScript rapid-ld macOS MATCH ({r_srap.stdout.strip()!r})")
    check_leaks(rap_scr_exe)
    run(["xcrun", "dyld_info", "-validate_only", rap_scr_exe])
    print("  dyld_info -validate_only script_rapid_exe: OK")

    # 5. Trap verification: force_unwrap(nil) AND arr_oob
    trap_opt_exe = os.path.join(WORK, "trap_opt_exe")
    trap_arr_exe = os.path.join(WORK, "trap_arr_exe")
    run([RAPID_LD, "--platform", "macos", "--symmap", MACOS_SYMMAP,
         "-o", trap_opt_exe, os.path.join(WORK, "W8BTrapOpt.o")])
    run([RAPID_LD, "--platform", "macos", "--symmap", MACOS_SYMMAP,
         "-o", trap_arr_exe, os.path.join(WORK, "W8BTrapArr.o")])
    r_to = run([trap_opt_exe], timeout=5, check=False)
    r_ta = run([trap_arr_exe], timeout=5, check=False)
    if r_to.returncode != -signal.SIGTRAP:
        raise RuntimeError(f"Expected SIGTRAP for force_unwrap(nil), got rc={r_to.returncode} stderr={r_to.stderr!r}")
    if r_ta.returncode != -signal.SIGTRAP or "Index out of range" not in r_ta.stderr:
        raise RuntimeError(f"Expected SIGTRAP + Index out of range for arr_oob, got rc={r_ta.returncode} stderr={r_ta.stderr!r}")
    print(f"[5/7] Traps verified: force_unwrap(nil) rc={r_to.returncode} (SIGTRAP), arr_oob rc={r_ta.returncode} (SIGTRAP, Index out of range)")

    # 6. iOS Simulator link via rapid-ld + dyld_info -validate_only
    ios_exe = os.path.join(WORK, "script_ios_exe")
    run([
        RAPID_LD, "--platform", "ios-simulator", "--symmap", IOS_SYMMAP,
        "-o", ios_exe, os.path.join(WORK, "W8BScript_ios.o"),
    ])
    run(["xcrun", "dyld_info", "-validate_only", ios_exe])
    print("[6/7] iOS Simulator rapid-ld + dyld_info -validate_only W8BScript_ios.o: OK")

    # 7. Run regressions: test_wave3d.py and test_wave7b.py
    run([sys.executable, os.path.join(TESTS, "test_wave3d.py")], timeout=120)
    print("  regression test_wave3d.py: OK")
    run([sys.executable, os.path.join(TESTS, "test_wave7b.py")], timeout=120)
    print("  regression test_wave7b.py: OK")
    print("[7/7] ALL WAVE-8B CHECKS PASSED!")


if __name__ == "__main__":
    main()
