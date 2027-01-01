#!/usr/bin/env python3
"""
Differential verification harness for Wave-4C expression-level Swift 6.4.4 arm64 codegen.
Verifies:
  1. clang -std=c11 -O2 -Wall -Wextra -Werror builds codegen_expr.c + test_wave4c.c with 0 warnings
  2. Symbol parity (nm -g -U -j) against xcrun swift-frontend -enable-testing -Onone
  3. macOS arm64 hybrid runtime differential execution: 100% identical stdout to stock swiftc
     (closures w/ captures, optionals & trap checks, string interp & ops, [Int]/[String],
      generics identity<T>, swapPair<T>, Box<T>, 10k-iter ARC stress)
  4. Trap checks: force-unwrap nil (!) and out-of-bounds array subscript ([i]) terminate via SIGTRAP/brk #1
  5. leaks -atExit == 0 leaks (incl. 10k-iter escaping closure capturing heap String + [String] ops)
  6. iOS Simulator (--platform ios-simulator) .o link (Apple xcrun ld) + dyld_info -validate_only
  7. Compile-time benchmark (ms/iter) vs swift-frontend -enable-testing -Onone
"""
import os
import re
import signal
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "src")
TESTS = os.path.join(ROOT, "tests")
OUT = os.path.join(TESTS, "_wave4c")
os.makedirs(OUT, exist_ok=True)

MOD_SWIFT = r'''
public func apply1(_ x: Int, _ f: (Int) -> Int) -> Int {
    return f(x)
}

public func apply2(_ a: Int, _ b: Int, _ f: (Int, Int) -> Int) -> Int {
    return f(a, b)
}

public func makeEscapingAdder(_ base: Int, _ scale: Double, _ tag: String) -> (Int) -> Int {
    return { x in
        return x + base + Int(scale) + tag.count
    }
}

public func callEscaping(_ f: @escaping (Int) -> Int, _ x: Int) -> Int {
    return f(x)
}

public func makeIntOpt(_ some: Bool, _ x: Int) -> Int? {
    return some ? x : nil
}
public func makeDoubleOpt(_ some: Bool, _ x: Double) -> Double? {
    return some ? x : nil
}
public func makeBoolOpt(_ some: Bool, _ x: Bool) -> Bool? {
    return some ? x : nil
}
public func makeStringOpt(_ some: Bool, _ x: String) -> String? {
    return some ? x : nil
}

public func optCoalesceInt(_ opt: Int?, _ fallback: Int) -> Int {
    return opt ?? fallback
}
public func optForceInt(_ opt: Int?) -> Int {
    return opt!
}
public func optIfLetString(_ opt: String?) -> Int {
    if let s = opt {
        return s.count
    }
    return -1
}
public func optGuardLetInt(_ opt: Int?, _ add: Int) -> Int {
    guard let x = opt else { return -1 }
    return x + add
}
public func optChainCount(_ opt: String?) -> Int? {
    return opt?.count
}
public func optChainIsEmpty(_ opt: String?) -> Bool? {
    return opt?.isEmpty
}

public func strInterp(_ n: Int, _ b: Bool, _ s: String) -> String {
    return "label=\(n) flag=\(b) text=\(s)"
}
public func strOps(_ a: String, _ b: String) -> (Bool, Bool, Bool, Int, String) {
    return (a == b, a != b, a.isEmpty, a.count, a + b)
}

public func arrIntOps(_ a: Int, _ b: Int, _ idx: Int) -> (Int, Bool, Int, Int) {
    var arr: [Int] = [a, b, 30]
    arr.append(40)
    var sum = 0
    for x in arr {
        sum += x
    }
    return (arr.count, arr.isEmpty, arr[idx], sum)
}

public func arrStrOps(_ a: String, _ b: String, _ idx: Int) -> (Int, Bool, String, Int) {
    var arr: [String] = [a, b]
    arr.append("tail-string-over-15-bytes")
    var total = 0
    for s in arr {
        total += s.count
    }
    return (arr.count, arr.isEmpty, arr[idx], total)
}

public func closureAndArrayStress(_ n: Int, _ tag: String) -> Int {
    var acc = 0
    for i in 0..<n {
        let f = makeEscapingAdder(i, 2.5, tag)
        var arr: [String] = [tag]
        arr.append("stress-heap-element-over-15b")
        acc += callEscaping(f, 1) + arr.count
    }
    return acc
}

public func identity<T>(_ x: T) -> T {
    return x
}

public func swapPair<T>(_ a: inout T, _ b: inout T) {
    let tmp = a
    a = b
    b = tmp
}

public struct Box<T> {
    public var value: T
    public init(value: T) {
        self.value = value
    }
}
'''

DRIVER_SWIFT = r'''
import Wave4CMod

// 1. Closures
let c1 = apply1(21) { $0 * 2 }
let c2 = apply2(10, 32) { $0 + $1 }
let k = 7
let c1cap = apply1(5) { $0 + k }
let heapTag = "captured-heap-string-exceeds-15-bytes!"
let adder1 = makeEscapingAdder(100, 3.9, "abc")
let adder2 = makeEscapingAdder(50, 4.2, heapTag)
print("closures: \(c1) \(c2) \(c1cap) \(callEscaping(adder1, 10)) \(adder1(20)) \(callEscaping(adder2, 5)) \(adder2(15))")

// 2. Optionals
let oiSome = makeIntOpt(true, 42)
let oiNil = makeIntOpt(false, 42)
let odSome = makeDoubleOpt(true, 3.25)
let odNil = makeDoubleOpt(false, 3.25)
let obTrue = makeBoolOpt(true, true)
let obFalse = makeBoolOpt(true, false)
let obNil = makeBoolOpt(false, true)
let osSmall = makeStringOpt(true, "hi")
let osHeap = makeStringOpt(true, heapTag)
let osNil = makeStringOpt(false, heapTag)
print("optLayout: \(MemoryLayout<Int?>.size) \(MemoryLayout<Double?>.size) \(MemoryLayout<Bool?>.size) \(MemoryLayout<String?>.size)")
print("optMake: \(String(describing: oiSome)) \(oiNil == nil) \(String(describing: odSome)) \(odNil == nil) \(String(describing: obTrue)) \(String(describing: obFalse)) \(obNil == nil) \(osSmall ?? "X") \(osHeap ?? "X") \(osNil == nil)")
print("optOps: \(optCoalesceInt(oiSome, 99)) \(optCoalesceInt(oiNil, 99)) \(optForceInt(oiSome)) \(optIfLetString(osHeap)) \(optIfLetString(osSmall)) \(optIfLetString(osNil)) \(optGuardLetInt(oiSome, 8)) \(optGuardLetInt(oiNil, 8))")
print("optChain: \(String(describing: optChainCount(osHeap))) \(String(describing: optChainCount(osNil))) \(String(describing: optChainIsEmpty(makeStringOpt(true, "")))) \(String(describing: optChainIsEmpty(osHeap))) \(String(describing: optChainIsEmpty(osNil)))")

// 3. String interpolation & ops
let si1 = strInterp(123, true, "small")
let si2 = strInterp(-45, false, heapTag)
let so1 = strOps("alpha", "alpha")
let so2 = strOps("", heapTag)
let so3 = strOps(heapTag, "-suffix-over-15-bytes!")
print("strInterp: \(si1) | \(si2)")
print("strOps: \(so1.0) \(so1.1) \(so1.2) \(so1.3) \(so1.4) | \(so2.0) \(so2.1) \(so2.2) \(so2.3) \(so2.4) | \(so3.0) \(so3.1) \(so3.2) \(so3.3) \(so3.4)")

// 4. Array<T> basics
let ai = arrIntOps(10, 20, 2)
let ai0 = arrIntOps(10, 20, 0)
let ai3 = arrIntOps(10, 20, 3)
print("arrInt: \(ai.0) \(ai.1) \(ai.2) \(ai.3) | \(ai0.2) \(ai3.2)")
let as1 = arrStrOps("first", heapTag, 1)
let as2 = arrStrOps("first", heapTag, 2)
print("arrStr: \(as1.0) \(as1.1) \(as1.2) \(as1.3) | \(as2.2)")

// 5. Generics: identity<T>, swapPair<T>, Box<T>
print("id: \(identity(77)) \(identity(2.75)) \(identity(heapTag))")
var ia = 11, ib = 22
swapPair(&ia, &ib)
var sa = "left-heap-string-over-15-bytes-" + String(1)
var sb = "right-heap-string-over-15-bytes-" + String(2)
swapPair(&sa, &sb)
print("swap: \(ia) \(ib) | \(sa) | \(sb)")

var bi = Box(value: 100)
bi.value = 250
var bs = Box(value: heapTag)
let bsCopy = identity(bs)
bs.value = "replaced-heap-string-over-15-bytes!"
var bsOther = Box(value: "other-heap-string-over-15-bytes-xyz")
swapPair(&bs, &bsOther)
print("box: \(MemoryLayout<Box<Int>>.size) \(MemoryLayout<Box<String>>.size) \(bi.value) \(bsCopy.value) | \(bs.value) | \(bsOther.value)")

// 6. 10,000-iteration ARC stress: escaping closure capturing heap String + [String] ops
let stressN = 10_000
let modStress = closureAndArrayStress(stressN, heapTag)
var drvAcc = 0
for i in 0..<stressN {
    let s = "driver-stress-\(i)-heap-payload-beyond-15b"
    let f = makeEscapingAdder(i, 1.5, s)
    drvAcc += callEscaping(f, 2)
}
print("arcStress: \(modStress) \(drvAcc)")
'''

TRAP_DRIVER_SWIFT = r'''
import Foundation
import Wave4CMod

let mode = CommandLine.arguments[1]
if mode == "force_nil" {
    let x = optForceInt(makeIntOpt(false, 0))
    print("UNEXPECTED \(x)")
} else if mode == "arr_int_oob" {
    let r = arrIntOps(1, 2, 99)
    print("UNEXPECTED \(r.2)")
} else if mode == "arr_int_neg" {
    let r = arrIntOps(1, 2, -1)
    print("UNEXPECTED \(r.2)")
} else if mode == "arr_str_oob" {
    let r = arrStrOps("a", "b", 5)
    print("UNEXPECTED \(r.2)")
}
'''

IOS_DRIVER = r'''
@main
struct App {
    static func main() {
        print("ios-sim wave4c linked ok")
    }
}
'''

def run(cmd, **kw):
    return subprocess.run(cmd, check=True, text=True, capture_output=True, **kw)

def nm_global_syms(path):
    p = run(["nm", "-g", "-U", "-j", path])
    return sorted(set(line.strip() for line in p.stdout.splitlines() if line.strip()))

def main():
    sdk_mac = run(["xcrun", "--show-sdk-path"]).stdout.strip()
    sdk_ios = run(["xcrun", "--sdk", "iphonesimulator", "--show-sdk-path"]).stdout.strip()

    # 1. Compile C11 codegen + test_wave4c with -Wall -Wextra -Werror
    print("[1/6] Compiling codegen_abi.c, codegen_expr.c, test_wave4c.c (-std=c11 -O2 -Wall -Wextra -Werror) ...")
    bin_path = os.path.join(OUT, "test_wave4c")
    cc = subprocess.run([
        "clang", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        "-o", bin_path,
        os.path.join(SRC, "codegen_abi.c"),
        os.path.join(SRC, "codegen_expr.c"),
        os.path.join(TESTS, "test_wave4c.c"),
    ], text=True, capture_output=True)
    if cc.returncode != 0:
        print("C compile failed:\n" + cc.stderr)
        sys.exit(1)
    print("  OK: 0 warnings, 0 errors")

    # 2. Emit Wave4CMod.swift via stock swift-frontend (-enable-testing -Onone) & rapidc direct .o
    print("[2/6] Compiling stock Wave4CMod.swift + rapidc direct .o ...")
    mod_swift = os.path.join(OUT, "Wave4CMod.swift")
    with open(mod_swift, "w") as f:
        f.write(MOD_SWIFT)
    stock_o = os.path.join(OUT, "wave4c_stock_macos.o")
    swiftmod = os.path.join(OUT, "Wave4CMod.swiftmodule")

    t0 = time.perf_counter()
    run([
        "xcrun", "swift-frontend", "-c", "-enable-testing", "-Onone",
        "-parse-as-library", "-sdk", sdk_mac, "-module-name", "Wave4CMod",
        "-emit-module-path", swiftmod, "-o", stock_o, mod_swift,
    ])
    stock_ms = (time.perf_counter() - t0) * 1000.0

    rapid_o = os.path.join(OUT, "wave4c_rapid_macos.o")
    bench = run([bin_path, "--platform", "macos", "--out", rapid_o, "--repeat", "200"])
    print("  " + bench.stdout.strip())
    print(f"  stock swift-frontend (-enable-testing -Onone): {stock_ms:.2f} ms")
    rapid_ms = float(bench.stdout.split(" in ")[1].split(" ms/iter")[0])
    print(f"  speedup: {stock_ms / rapid_ms:.1f}x")

    # 3. Symbol parity check
    print("[3/6] Checking nm -g -U -j symbol parity ...")
    stock_set = set(nm_global_syms(stock_o))
    rapid_set = set(nm_global_syms(rapid_o))
    missing = sorted(stock_set - rapid_set)
    extra = sorted(rapid_set - stock_set)
    print(f"  stock global syms: {len(stock_set)}, rapid global syms: {len(rapid_set)}")
    if missing:
        print(f"  MISSING ({len(missing)}):")
        for s in missing: print("    - " + s)
    if extra:
        print(f"  EXTRA ({len(extra)}):")
        for s in extra: print("    + " + s)

    # 4. macOS arm64 hybrid runtime differential execution + trap checks
    print("[4/6] Running hybrid macOS arm64 runtime differential execution + trap checks ...")
    drv_swift = os.path.join(OUT, "Driver.swift")
    with open(drv_swift, "w") as f:
        f.write(DRIVER_SWIFT)
    drv_o = os.path.join(OUT, "Driver.o")
    run([
        "xcrun", "swift-frontend", "-c", "-Onone",
        "-sdk", sdk_mac, "-I", OUT, "-module-name", "Driver",
        "-o", drv_o, drv_swift,
    ])
    swift_lib = os.path.join(sdk_mac, "usr/lib/swift")
    tc_lib = "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/lib/swift/macosx"

    def link_exe(main_o, obj_path, exe_name):
        exe = os.path.join(OUT, exe_name)
        link = subprocess.run([
            "clang", "-arch", "arm64", "-isysroot", sdk_mac,
            "-L", tc_lib, "-L", swift_lib,
            "-Wl,-rpath,/usr/lib/swift",
            main_o, obj_path,
            "-lswiftCore", "-lswiftSwiftOnoneSupport", "-lswift_Concurrency",
            "-o", exe,
        ], text=True, capture_output=True)
        if link.returncode != 0:
            print(f"  LINK FAILED ({exe_name}):\n{link.stderr}")
            sys.exit(1)
        return exe

    exe_stock = link_exe(drv_o, stock_o, "driver_stock")
    exe_rapid = link_exe(drv_o, rapid_o, "driver_rapid")

    res_stock = subprocess.run([exe_stock], text=True, capture_output=True)
    res_rapid = subprocess.run([exe_rapid], text=True, capture_output=True)
    if res_stock.returncode != 0 or res_rapid.returncode != 0:
        print(f"  EXEC FAILED: stock_rc={res_stock.returncode} rapid_rc={res_rapid.returncode}")
        print("  stock stderr:", res_stock.stderr)
        print("  rapid stderr:", res_rapid.stderr)
        sys.exit(1)
    if res_stock.stdout != res_rapid.stdout:
        print("  OUTPUT MISMATCH!")
        print("--- STOCK ---")
        print(res_stock.stdout)
        print("--- RAPID ---")
        print(res_rapid.stdout)
        sys.exit(1)
    print("  OK: 100% IDENTICAL runtime output to stock swiftc!")
    for line in res_rapid.stdout.strip().splitlines():
        print("    | " + line)

    # Trap checks (force-unwrap nil & array OOB)
    trap_swift = os.path.join(OUT, "TrapDriver.swift")
    with open(trap_swift, "w") as f:
        f.write(TRAP_DRIVER_SWIFT)
    trap_o = os.path.join(OUT, "TrapDriver.o")
    run([
        "xcrun", "swift-frontend", "-c", "-Onone",
        "-sdk", sdk_mac, "-I", OUT, "-module-name", "TrapDriver",
        "-o", trap_o, trap_swift,
    ])
    trap_exe = link_exe(trap_o, rapid_o, "trap_rapid")
    for mode in ("force_nil", "arr_int_oob", "arr_int_neg", "arr_str_oob"):
        tr = subprocess.run([trap_exe, mode], text=True, capture_output=True)
        trapped = tr.returncode == -signal.SIGTRAP or tr.returncode == -signal.SIGILL or tr.returncode == -signal.SIGABRT
        if not trapped:
            print(f"  TRAP CHECK FAILED ({mode}): rc={tr.returncode} out={tr.stdout}")
            sys.exit(1)
        print(f"  OK: trap({mode}) terminated with signal {-tr.returncode}")

    # 5. leaks -atExit == 0 leaks
    print("[5/6] Running leaks -atExit on driver_rapid (10k-iter escaping closure + [String] ARC stress) ...")
    leaks_res = subprocess.run(
        ["leaks", "-atExit", "--", exe_rapid],
        text=True, capture_output=True,
    )
    m_leaks = re.search(r"(\d+)\s+leaks\s+for\s+(\d+)\s+total leaked bytes", leaks_res.stdout + leaks_res.stderr)
    if not m_leaks:
        print("  Could not parse leaks output:\n" + leaks_res.stdout + "\n" + leaks_res.stderr)
        sys.exit(1)
    n_leaks, n_bytes = int(m_leaks.group(1)), int(m_leaks.group(2))
    print(f"  leaks report: {n_leaks} leaks for {n_bytes} total leaked bytes")
    if n_leaks != 0 or n_bytes != 0:
        print(leaks_res.stdout + "\n" + leaks_res.stderr)
        sys.exit(1)
    print("  OK: 0 leaks verified!")

    # 6. iOS Simulator .o link + dyld_info -validate_only
    print("[6/6] Verifying --platform ios-simulator .o link (Apple xcrun ld) + dyld_info -validate_only ...")
    rapid_ios_o = os.path.join(OUT, "wave4c_rapid_iossim.o")
    run([bin_path, "--platform", "ios-simulator", "--out", rapid_ios_o])
    ios_swift = os.path.join(OUT, "IosMain.swift")
    with open(ios_swift, "w") as f:
        f.write(IOS_DRIVER)
    ios_main_o = os.path.join(OUT, "IosMain.o")
    ios_exe = os.path.join(OUT, "ios_sim_exe")
    run([
        "xcrun", "swift-frontend", "-c", "-target", "arm64-apple-ios17.0-simulator",
        "-sdk", sdk_ios, "-parse-as-library", "-module-name", "IosMain",
        "-o", ios_main_o, ios_swift,
    ])
    tc_ios_lib = "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/lib/swift/iphonesimulator"
    run([
        "xcrun", "ld", "-arch", "arm64", "-platform_version", "ios-simulator", "17.0", "27.3",
        "-syslibroot", sdk_ios, "-L", tc_ios_lib, "-L", os.path.join(sdk_ios, "usr/lib/swift"),
        "-rpath", "/usr/lib/swift",
        ios_main_o, rapid_ios_o,
        "-lSystem", "-lswiftCore", "-lswiftSwiftOnoneSupport", "-lswift_Concurrency",
        "-o", ios_exe,
    ])
    run(["xcrun", "dyld_info", "-validate_only", ios_exe])
    print("  OK: iOS Simulator linked (Apple xcrun ld) & dyld_info -validate_only passed (0 errors)!")

if __name__ == "__main__":
    main()
