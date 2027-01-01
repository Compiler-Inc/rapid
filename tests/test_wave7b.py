#!/usr/bin/env python3
"""
Differential verification harness for Wave-7B:
  1. Zero-warning C11 compilation (-std=c11 -O2 -Wall -Wextra -Werror)
  2. Existing test_wave3d.c regression build & execution
  3. W7BLib differential test vs xcrun swift-frontend (short/heap/empty/chained/loop/
     compare/count/isEmpty/ternary/if-expr/switch-int/switch-enum/multi-String struct)
     + leaks -atExit == 0 leaks
  4. W7BScript standalone _main linked directly with rapid-ld (macOS) vs xcrun swiftc
     + 100% identical stdout + leaks -atExit == 0 leaks
  5. W7BTrap assert(false) trap verification (SIGTRAP)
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
WORK = os.path.join(TESTS, "_wave7b_out")
RAPID_LD = os.environ.get("RAPID_LD", os.path.expanduser("~/.cache/rapid/rapid-ld/rapid-ld"))
MACOS_SYMMAP = os.environ.get("RAPID_MACOS_SYMMAP", os.path.expanduser("~/.cache/rapid/legacy_macos_symmap.bin"))
IOS_SYMMAP = os.environ.get("RAPID_IOS_SYMMAP", os.path.expanduser("~/.cache/rapid/ios_sim_symmap.bin"))

LIB_SWIFT = r'''
public struct Pair {
    public var first: String
    public var second: String
    public init(first: String, second: String) { self.first = first; self.second = second }
}

public enum Msg {
    case text(String)
    case none
}

public func concatShortShort() -> String { return "ab" + "cd" }
public func concatShortToHeap() -> String { return "0123456789" + "0123456789" }
public func concatHeapShort() -> String { return "0123456789abcdef" + "!" }
public func concatShortHeap() -> String { return ">" + "0123456789abcdef" }
public func concatHeapHeap() -> String { return "0123456789abcdef" + "ghijklmnopqrstuv" }
public func concatEmpty() -> String { return ("" + "xy") + ("" + "z") }
public func concatChain4(_ a: String, _ b: String, _ c: String, _ d: String) -> String {
    return (a + b) + (c + d)
}
public func concatVars() -> String {
    var s = "start"
    s += "_mid"
    s = s + "_0123456789abcdef"
    return s
}
public func concatLoop(_ n: Int) -> Int {
    var s = ""
    for _ in 0..<n { s += "x" }
    return s.count
}
public func concatLoopStress(_ n: Int) -> Int {
    var hits = 0
    for _ in 0..<n {
        let tmp = ("alpha_0123456789" + "_beta_") + ("gamma_9876543210" + "_delta")
        if tmp == "alpha_0123456789_beta_gamma_9876543210_delta" { hits += 1 }
    }
    return hits
}
public func strCompareMask() -> Int {
    var m = 0
    if ("ab" + "cd") == "abcd" { m += 1 }
    if ("0123456789" + "abcdef") != "other" { m += 2 }
    if "abc" < "abd" { m += 4 }
    if "abc" <= "abc" { m += 8 }
    if "z" > "a" { m += 16 }
    return ("z" >= "z") ? (m + 32) : m
}
public func strCount(_ s: String) -> Int { return s.count }
public func strIsEmpty(_ s: String) -> Bool { return s.isEmpty }
public func ternConcat(_ c: Bool, _ a: String, _ b: String) -> String {
    return c ? (a + "_then_0123456789") : (b + "_else")
}
public func ifExprTest(_ x: Int) -> String {
    if x > 0 {
        let tmp = "pos_" + "0123456789abcdef"
        return tmp
    } else {
        return "neg_or_zero"
    }
}
public func switchIntExpr(_ x: Int) -> String {
    switch x {
    case 0: return "zero"
    case 1: return "one_" + "0123456789abcdef"
    default: return "many"
    }
}
public func switchEnumExpr(_ hasText: Bool) -> String {
    let m: Msg = hasText ? .text("hello_0123456789") : .none
    switch m {
    case .text(let txt): return "msg:" + txt
    case .none: return "empty"
    }
}
public func pairConcat() -> String {
    var p = Pair(first: "0123456789" + "abcdef", second: "ghijkl" + "mnopqrstuvwxyz")
    p.first = "FIRST_" + "0123456789abcdef"
    p.second = "SECOND_" + "0123456789abcdef"
    return p.first + ":" + p.second
}
public func concatDeep() -> String {
    return "a0" + "b1" + "c2" + "d3" + "e4" + "f5" + "g6" + "h7" + "i8" + "j9" + "k0" + "l1"
}
public func concatParams(_ a: String, _ b: String) -> String {
    return a + b
}
'''

DRIVER_SWIFT = r'''
import W7BLib

print("shortShort=\(concatShortShort())")
print("shortToHeap=\(concatShortToHeap())")
print("heapShort=\(concatHeapShort())")
print("shortHeap=\(concatShortHeap())")
print("heapHeap=\(concatHeapHeap())")
print("empty=\(concatEmpty())")
print("chain4=\(concatChain4("alpha_", "0123456789_", "beta_", "9876543210"))")
print("vars=\(concatVars())")
print("loop=\(concatLoop(1000))")
print("stress=\(concatLoopStress(1000))")
print("cmp=\(strCompareMask())")
print("cnt0=\(strCount(""))")
print("cntH=\(strCount("0123456789abcdef"))")
print("empT=\(strIsEmpty(""))")
print("empF=\(strIsEmpty("x"))")
print("ternT=\(ternConcat(true, "A", "B"))")
print("ternF=\(ternConcat(false, "A", "B"))")
print("ifPos=\(ifExprTest(5))")
print("ifNeg=\(ifExprTest(-2))")
print("swI0=\(switchIntExpr(0))")
print("swI1=\(switchIntExpr(1))")
print("swI9=\(switchIntExpr(9))")
print("swET=\(switchEnumExpr(true))")
print("swEF=\(switchEnumExpr(false))")
print("pair=\(pairConcat())")
print("deep=\(concatDeep())")
print("param=\(concatParams("beta_", "alpha"))")
'''

SCRIPT_SWIFT = r'''
func greet(_ name: String) -> String {
    return "hello, " + (name + "!")
}
var sum = 0
for i in 1...5 { sum += i }
var k = 0
while k < 3 { k += 1 }
var msg = greet("rapid_0123456789")
print()
print(42)
print(true)
print(false)
print("hello")
print(3.5)
print(sum, k == 3, "hi" + "!", 2.25)
print(1, 2, 3, separator: " | ", terminator: ";\n")
print(msg)
print(msg.count, msg.isEmpty)
if sum == 15 {
    print(true ? "branch:ok" : "branch:no")
} else {
    print("branch:fail")
}
switch sum {
case 10: print("sw:ten")
case 15: print("sw:fifteen")
default: print("sw:other")
}
assert(sum == 15)
precondition(msg.count > 15)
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

    # 1. Compile test_wave7b.c with -std=c11 -O2 -Wall -Wextra -Werror
    gen = os.path.join(WORK, "test_wave7b")
    run([
        "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        "-I", SRC,
        os.path.join(TESTS, "test_wave7b.c"),
        os.path.join(SRC, "codegen_abi.c"),
        os.path.join(SRC, "codegen_enum.c"),
        os.path.join(SRC, "codegen_fn.c"),
        "-o", gen,
    ])
    print("[2/7] test_wave7b compiled cleanly with -std=c11 -O2 -Wall -Wextra -Werror (0 warnings)")

    # Also verify test_wave3d.c compiles cleanly against updated codegen_fn.{h,c}
    w3d_bin = os.path.join(WORK, "test_wave3d")
    run([
        "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        "-I", SRC,
        os.path.join(TESTS, "test_wave3d.c"),
        os.path.join(SRC, "codegen_abi.c"),
        os.path.join(SRC, "codegen_enum.c"),
        os.path.join(SRC, "codegen_fn.c"),
        "-o", w3d_bin,
    ])
    run([w3d_bin, os.path.join(WORK, "w3d_mac.o"), os.path.join(WORK, "w3d_ios.o")], timeout=5)
    print("[3/7] test_wave3d regression compiled (-Werror 0 warnings) & ran cleanly")

    # 2. Emit W7BLib/W7BScript/W7BTrap .o files
    r_emit = run([gen, WORK], timeout=5)
    assert "W7B_EMIT_OK" in r_emit.stdout

    # 3. Compile Swift reference W7BLib.swift + Driver.swift
    lib_swift = os.path.join(WORK, "W7BLib.swift")
    drv_swift = os.path.join(WORK, "driver.swift")
    scr_swift = os.path.join(WORK, "script.swift")
    with open(lib_swift, "w") as f: f.write(LIB_SWIFT)
    with open(drv_swift, "w") as f: f.write(DRIVER_SWIFT)
    with open(scr_swift, "w") as f: f.write(SCRIPT_SWIFT)

    ref_lib_o = os.path.join(WORK, "W7BLib_ref.o")
    ref_mod = os.path.join(WORK, "W7BLib.swiftmodule")
    drv_o = os.path.join(WORK, "driver.o")
    run([
        "xcrun", "swift-frontend", "-c", "-sdk", sdk,
        "-target", "arm64-apple-macosx14.0", "-Onone",
        "-parse-as-library", "-enable-testing",
        "-module-name", "W7BLib",
        "-emit-module-path", ref_mod,
        lib_swift, "-o", ref_lib_o,
    ])
    run([
        "xcrun", "swift-frontend", "-c", "-sdk", sdk,
        "-target", "arm64-apple-macosx14.0", "-Onone",
        "-I", WORK,
        drv_swift, "-o", drv_o,
    ])

    ref_lib_exe = os.path.join(WORK, "lib_ref_exe")
    rap_lib_exe = os.path.join(WORK, "lib_rapid_exe")
    swift_link = [
        "xcrun", "clang", "-arch", "arm64", "-mmacosx-version-min=14.0",
        "-isysroot", sdk, "-L", os.path.join(sdk, "usr/lib/swift"),
        "-Wl,-rpath,/usr/lib/swift", "-lswiftCore",
    ]
    run(swift_link + [ref_lib_o, drv_o, "-o", ref_lib_exe])
    run(swift_link + [os.path.join(WORK, "W7BLib.o"), drv_o, "-o", rap_lib_exe])

    r_ref = run([ref_lib_exe], timeout=5)
    r_rap = run([rap_lib_exe], timeout=5)
    if r_ref.stdout != r_rap.stdout:
        print("=== REF STDOUT ===\n" + r_ref.stdout)
        print("=== RAPID STDOUT ===\n" + r_rap.stdout)
        raise RuntimeError("W7BLib stdout mismatch vs xcrun swift-frontend!")
    print(f"[4/7] W7BLib differential MATCH ({len(r_rap.stdout.splitlines())} lines, 0 crashes)")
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
        "-o", rap_scr_exe, os.path.join(WORK, "W7BScript.o"),
    ])
    r_sref = run([ref_scr_exe], timeout=5)
    r_srap = run([rap_scr_exe], timeout=5)
    if r_sref.stdout != r_srap.stdout:
        print("=== SCRIPT REF STDOUT ===\n" + repr(r_sref.stdout))
        print("=== SCRIPT RAPID STDOUT ===\n" + repr(r_srap.stdout))
        raise RuntimeError("W7BScript stdout mismatch vs xcrun swiftc!")
    print(f"[5/7] W7BScript rapid-ld macOS MATCH ({len(r_srap.stdout.splitlines())} lines, 0 crashes)")
    check_leaks(rap_scr_exe)
    run(["xcrun", "dyld_info", "-validate_only", rap_scr_exe])
    print("  dyld_info -validate_only script_rapid_exe: OK")

    # 5. Trap test (assert(false) -> SIGTRAP / -5)
    trap_exe = os.path.join(WORK, "trap_rapid_exe")
    run([
        RAPID_LD, "--platform", "macos", "--symmap", MACOS_SYMMAP,
        "-o", trap_exe, os.path.join(WORK, "W7BTrap.o"),
    ])
    r_trap = run([trap_exe], timeout=5, check=False)
    if r_trap.returncode != -signal.SIGTRAP:
        raise RuntimeError(f"Expected SIGTRAP (-5), got rc={r_trap.returncode} out={r_trap.stdout!r}")
    print(f"[6/7] W7BTrap assert(false) trapped cleanly with SIGTRAP (rc={r_trap.returncode})")

    # 6. iOS Simulator link via rapid-ld + dyld_info -validate_only
    ios_exe = os.path.join(WORK, "script_ios_exe")
    run([
        RAPID_LD, "--platform", "ios-simulator", "--symmap", IOS_SYMMAP,
        "-o", ios_exe, os.path.join(WORK, "W7BScript_ios.o"),
    ])
    run(["xcrun", "dyld_info", "-validate_only", ios_exe])
    print("[7/7] iOS Simulator rapid-ld + dyld_info -validate_only W7BScript_ios.o: OK")

    print("ALL WAVE-7B CHECKS PASSED!")


if __name__ == "__main__":
    main()
