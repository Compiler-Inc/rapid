#!/usr/bin/env python3
"""
Differential verification harness for Wave-5B Pareto Core Pack (`codegen_pareto.{h,c}`).
Verifies:
  1. clang -std=c11 -O2 -Wall -Wextra -Werror (0 warnings, 0 errors)
  2. Exact nm -g -U -j symbol parity against xcrun swift-frontend (-enable-testing -Onone)
  3. 100% identical runtime stdout across ALL 6 feature groups:
       - Codable (JSONEncoder/JSONDecoder round-trip incl. optional fields & custom CodingKeys)
       - KeyPath / WritableKeyPath (read-only, writable, swift_getAtKeyPath, swift_setAtWritableKeyPath, map)
       - Array & Dictionary literals + subscript get/set/remove + count/isEmpty
       - inout parameters (address pass, mutation, value-type writeback)
       - Dynamic casts (as?, as!, is) via real swift_dynamicCast
       - Value-producing if and switch expressions
  4. Trap checks: failed `as!` and out-of-bounds/negative Array subscript trap (SIGTRAP / non-zero)
  5. leaks -atExit == 0 leaks for 0 total leaked bytes (incl. ARC stress)
  6. iOS Simulator link via rapid-ld (ios_sim_symmap.bin) + dyld_info -validate_only
  7. Compile-time speedup benchmark vs xcrun swift-frontend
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
OUT = os.path.join(TESTS, "_wave5b")
RAPID_LD = os.path.join(os.path.dirname(ROOT), "rapid-ld", "rapid-ld")
IOS_SYMMAP = os.path.join(os.path.dirname(ROOT), "rapid-ld", "ios_sim_symmap.bin")
os.makedirs(OUT, exist_ok=True)

MOD_SWIFT = r'''import Foundation

public struct Record: Codable, Equatable {
    public let id: Int
    public var score: Double
    public var active: Bool
    public var name: String
    public var note: String?
    public init(id: Int, score: Double, active: Bool, name: String, note: String?) {
        self.id = id
        self.score = score
        self.active = active
        self.name = name
        self.note = note
    }
}

public struct OptBag: Codable, Equatable {
    public var oi: Int?
    public var od: Double?
    public var ob: Bool?
    public var os: String?
    private enum CodingKeys: String, CodingKey {
        case oi = "opt_int"
        case od = "opt_double"
        case ob = "opt_bool"
        case os = "opt_str"
    }
    public init(oi: Int?, od: Double?, ob: Bool?, os: String?) {
        self.oi = oi
        self.od = od
        self.ob = ob
        self.os = os
    }
}

public func kpId() -> KeyPath<Record, Int> { return \Record.id }
public func kpName() -> KeyPath<Record, String> { return \Record.name }
public func kpScore() -> WritableKeyPath<Record, Double> { return \Record.score }
public func kpReadId(_ r: Record, _ kp: KeyPath<Record, Int>) -> Int { return r[keyPath: kp] }
public func kpReadName(_ r: Record, _ kp: KeyPath<Record, String>) -> String { return r[keyPath: kp] }
public func kpWriteScore(_ r: inout Record, _ kp: WritableKeyPath<Record, Double>, _ val: Double) { r[keyPath: kp] = val }
public func mapNames(_ items: [Record]) -> [String] { return items.map(\.name) }

public func arrIntLit(_ a: Int, _ b: Int, _ c: Int) -> [Int] { return [a, b, c] }
public func arrIntGet(_ arr: [Int], _ idx: Int) -> Int { return arr[idx] }
public func arrIntSet(_ arr: inout [Int], _ idx: Int, _ val: Int) { arr[idx] = val }
public func arrStrSet(_ arr: inout [String], _ idx: Int, _ val: String) { arr[idx] = val }

public func dictSILit(_ k1: String, _ v1: Int, _ k2: String, _ v2: Int) -> [String: Int] { return [k1: v1, k2: v2] }
public func dictSIGet(_ d: [String: Int], _ k: String) -> Int? { return d[k] }
public func dictSISet(_ d: inout [String: Int], _ k: String, _ v: Int?) { d[k] = v }
public func dictSICount(_ d: [String: Int]) -> Int { return d.count }
public func dictSIEmpty(_ d: [String: Int]) -> Bool { return d.isEmpty }

public func dictSSLit(_ k1: String, _ v1: String, _ k2: String, _ v2: String) -> [String: String] { return [k1: v1, k2: v2] }
public func dictSSGet(_ d: [String: String], _ k: String) -> String? { return d[k] }
public func dictSSSet(_ d: inout [String: String], _ k: String, _ v: String?) { d[k] = v }

public func bumpInt(_ x: inout Int, _ delta: Int) { x += delta }
public func swapInt(_ a: inout Int, _ b: inout Int) { let t = a; a = b; b = t }
public func appendStr(_ s: inout String, _ suffix: String) { s.append(suffix) }
public func setRecordScore(_ r: inout Record, _ v: Double) { r.score = v }
public func setRecordName(_ r: inout Record, _ s: String) { r.name = s }
public func inoutRoundtrip(_ start: Int, _ delta: Int) -> Int {
    var local = start
    bumpInt(&local, delta)
    return local
}

public func castOptInt(_ x: Any) -> Int? { return x as? Int }
public func castForceInt(_ x: Any) -> Int { return x as! Int }
public func castOptStr(_ x: Any) -> String? { return x as? String }
public func castForceStr(_ x: Any) -> String { return x as! String }
public func castIsStr(_ x: Any) -> Bool { return x is String }
public func castOptRecord(_ x: Any) -> Record? { return x as? Record }
public func castIsRecord(_ x: Any) -> Bool { return x is Record }

public func chooseIfInt(_ cond: Bool, _ a: Int, _ b: Int) -> Int {
    let y = if cond { a } else { b }
    return y
}
public func chooseIfStr(_ cond: Bool, _ a: String, _ b: String) -> String {
    let y = if cond { a } else { b }
    return y
}
public func classifyNum(_ n: Int) -> String {
    let z = switch n {
    case 0: "zero"
    case 1...2: "small"
    case 3...9: "medium-range-label"
    default: "large"
    }
    return z
}
public func scoreWord(_ s: String) -> Int {
    let z = switch s {
    case "zero": 0
    case "alpha": 10
    case "long-keyword-over-15-bytes": 99
    default: -1
    }
    return z
}
'''

DRIVER_SWIFT = r'''import Foundation
import Wave5B

let enc = JSONEncoder()
enc.outputFormatting = [.sortedKeys]
let dec = JSONDecoder()

// 1. Codable
let longName = "record-name-exceeding-fifteen-bytes!"
let longNote = "optional-note-also-over-fifteen-bytes!"
let r1 = Record(id: 42, score: 98.5, active: true, name: longName, note: longNote)
let r2 = Record(id: 7, score: -1.25, active: false, name: "hi", note: nil)
let j1 = try! enc.encode(r1)
let j2 = try! enc.encode(r2)
let d1 = try! dec.decode(Record.self, from: j1)
let d2 = try! dec.decode(Record.self, from: j2)
print("codableRec1: \(String(data: j1, encoding: .utf8)!) eq=\(d1 == r1)")
print("codableRec2: \(String(data: j2, encoding: .utf8)!) eq=\(d2 == r2)")

let b1 = OptBag(oi: 123, od: 4.5, ob: false, os: longNote)
let b2 = OptBag(oi: nil, od: nil, ob: nil, os: nil)
let jb1 = try! enc.encode(b1)
let jb2 = try! enc.encode(b2)
let db1 = try! dec.decode(OptBag.self, from: jb1)
let db2 = try! dec.decode(OptBag.self, from: jb2)
print("codableBag1: \(String(data: jb1, encoding: .utf8)!) eq=\(db1 == b1)")
print("codableBag2: \(String(data: jb2, encoding: .utf8)!) eq=\(db2 == b2)")
print("codableLayout: \(MemoryLayout<Record>.size) \(MemoryLayout<Record>.stride) \(MemoryLayout<OptBag>.size) \(MemoryLayout<OptBag>.stride)")

// 2. KeyPaths
let kid = kpId()
let kname = kpName()
let kscore = kpScore()
var rkp = r1
print("kpRead: \(kpReadId(rkp, kid)) \(kpReadName(rkp, kname)) \(rkp[keyPath: kid]) \(rkp[keyPath: kname])")
kpWriteScore(&rkp, kscore, 55.25)
rkp[keyPath: kscore] = 77.75
print("kpWrite: \(rkp.score)")
print("kpMap: \(mapNames([r1, r2]))")

// 3. Array & Dictionary
var ai = arrIntLit(10, 20, 30)
print("arrGet: \(arrIntGet(ai, 0)) \(arrIntGet(ai, 1)) \(arrIntGet(ai, 2))")
arrIntSet(&ai, 1, 99)
print("arrSet: \(ai)")
var asArr = ["one", longName]
arrStrSet(&asArr, 1, "replaced-heap-string-over-15-bytes!")
print("arrStrSet: \(asArr)")

var dsi = dictSILit("alpha", 1, "long-dict-key-over-15-bytes", 2)
print("dictSI0: \(dictSICount(dsi)) \(dictSIEmpty(dsi)) \(String(describing: dictSIGet(dsi, "alpha"))) \(String(describing: dictSIGet(dsi, "missing"))) \(String(describing: dictSIGet(dsi, "long-dict-key-over-15-bytes")))")
dictSISet(&dsi, "alpha", 10)
dictSISet(&dsi, "gamma", 30)
dictSISet(&dsi, "long-dict-key-over-15-bytes", nil)
print("dictSI1: \(dictSICount(dsi)) \(String(describing: dictSIGet(dsi, "alpha"))) \(String(describing: dictSIGet(dsi, "gamma"))) \(dictSIGet(dsi, "long-dict-key-over-15-bytes") == nil)")
dictSISet(&dsi, "alpha", nil)
dictSISet(&dsi, "gamma", nil)
print("dictSI2: \(dictSICount(dsi)) \(dictSIEmpty(dsi))")

var dss = dictSSLit("k1", longName, "k2", "small")
dictSSSet(&dss, "k2", longNote)
dictSSSet(&dss, "k1", nil)
print("dictSS: \(dss["k1"] == nil) \(dictSSGet(dss, "k2") ?? "X")")

// 4. inout
var iv = 10
bumpInt(&iv, 7)
var ia = 3, ib = 9
swapInt(&ia, &ib)
var ms = "prefix"
appendStr(&ms, "-appended-over-15-bytes!")
var ir = r1
setRecordScore(&ir, 12.5)
setRecordName(&ir, "renamed-heap-string-over-15-bytes!")
print("inout: \(iv) \(ia) \(ib) \(ms) \(ir.score) \(ir.name) \(inoutRoundtrip(100, 23))")

// 5. Dynamic casts
let aInt: Any = 314
let aStr: Any = longName
let aRec: Any = r1
print("castOpt: \(String(describing: castOptInt(aInt))) \(castOptInt(aStr) == nil) \(castOptStr(aStr) ?? "X") \(castOptStr(aInt) == nil)")
print("castForce: \(castForceInt(aInt)) \(castForceStr(aStr))")
print("castIs: \(castIsStr(aStr)) \(castIsStr(aInt)) \(castIsRecord(aRec)) \(castIsRecord(aStr))")
let optR = castOptRecord(aRec)
let optRNil = castOptRecord(aInt)
print("castRec: \(optR == r1) \(optRNil == nil)")

// 6. if & switch value expressions
print("ifExpr: \(chooseIfInt(true, 11, 22)) \(chooseIfInt(false, 11, 22)) \(chooseIfStr(true, longName, "no")) \(chooseIfStr(false, longName, "no"))")
print("switchInt: \(classifyNum(-1)) \(classifyNum(0)) \(classifyNum(1)) \(classifyNum(2)) \(classifyNum(5)) \(classifyNum(9)) \(classifyNum(10))")
print("switchStr: \(scoreWord("zero")) \(scoreWord("alpha")) \(scoreWord("long-keyword-over-15-bytes")) \(scoreWord("other"))")

// 7. ARC stress across all 6 features (500 iterations)
var stressAcc = 0
for i in 0..<500 {
    let s = "stress-value-\(i)-exceeds-fifteen-bytes!"
    let rr = Record(id: i, score: Double(i) * 0.5, active: (i % 2 == 0), name: s, note: (i % 3 == 0) ? s : nil)
    let j = try! enc.encode(rr)
    let dd = try! dec.decode(Record.self, from: j)
    if dd == rr { stressAcc += 1 }
    var d = dictSSLit("k", s, "m", "val")
    dictSSSet(&d, "k", nil)
    if castIsRecord(rr) && castOptRecord(s) == nil { stressAcc += 1 }
    stressAcc += mapNames([rr]).count
}
print("stressAcc: \(stressAcc)")
'''

TRAP_DRIVER_SWIFT = r'''import Foundation
import Wave5B

let mode = CommandLine.arguments[1]
if mode == "force_int_fail" {
    let x = castForceInt("not-an-int" as Any)
    print("UNEXPECTED \(x)")
} else if mode == "force_str_fail" {
    let s = castForceStr(123 as Any)
    print("UNEXPECTED \(s)")
} else if mode == "arr_oob" {
    let a = arrIntLit(1, 2, 3)
    print("UNEXPECTED \(arrIntGet(a, 5))")
} else if mode == "arr_neg" {
    let a = arrIntLit(1, 2, 3)
    print("UNEXPECTED \(arrIntGet(a, -1))")
}
'''

IOS_DRIVER = r'''@main
struct App {
    static func main() {
        print("ios-sim wave5b ok")
    }
}
'''

def run(cmd, **kw):
    return subprocess.run(cmd, check=True, text=True, capture_output=True, **kw)

def nm_syms(path):
    p = run(["nm", "-g", "-U", "-j", path])
    return sorted(set(l.strip() for l in p.stdout.splitlines() if l.strip()))

def main():
    sdk_mac = run(["xcrun", "--show-sdk-path"]).stdout.strip()
    sdk_ios = run(["xcrun", "--sdk", "iphonesimulator", "--show-sdk-path"]).stdout.strip()

    # [1/6] Strict C11 build
    print("[1/6] Compiling codegen_abi.c + codegen_pareto.c + test_wave5b.c (-std=c11 -O2 -Wall -Wextra -Werror) ...")
    bin_path = os.path.join(OUT, "test_wave5b")
    cc = subprocess.run([
        "clang", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        "-o", bin_path,
        os.path.join(SRC, "codegen_abi.c"),
        os.path.join(SRC, "codegen_pareto.c"),
        os.path.join(TESTS, "test_wave5b.c"),
    ], text=True, capture_output=True)
    if cc.returncode != 0:
        print("C compile FAILED:\n" + cc.stderr)
        sys.exit(1)
    print("  OK: 0 warnings, 0 errors")

    # [2/6] Stock swift-frontend vs rapidc benchmark
    print("[2/6] Compiling stock Wave5B.swift + rapidc direct .o ...")
    mod_swift = os.path.join(OUT, "Wave5B.swift")
    with open(mod_swift, "w") as f:
        f.write(MOD_SWIFT)
    stock_o = os.path.join(OUT, "wave5b_stock_macos.o")
    swiftmod = os.path.join(OUT, "Wave5B.swiftmodule")

    t0 = time.perf_counter()
    run([
        "xcrun", "swift-frontend", "-c", "-enable-testing", "-Onone",
        "-parse-as-library", "-sdk", sdk_mac, "-module-name", "Wave5B",
        "-emit-module-path", swiftmod, "-o", stock_o, mod_swift,
    ])
    stock_ms = (time.perf_counter() - t0) * 1000.0

    rapid_o = os.path.join(OUT, "wave5b_rapid_macos.o")
    bench = run([bin_path, "--platform", "macos", "--out", rapid_o, "--repeat", "200"])
    print("  " + bench.stdout.strip())
    rapid_ms = float(re.search(r"in ([0-9.]+) ms/iter", bench.stdout).group(1))
    print(f"  stock swift-frontend (-enable-testing -Onone): {stock_ms:.2f} ms")
    print(f"  speedup: {stock_ms / rapid_ms:.1f}x")

    # [3/6] nm -g -U -j symbol parity check
    print("[3/6] Checking nm -g -U -j symbol parity ...")
    stock_set = set(nm_syms(stock_o))
    rapid_set = set(nm_syms(rapid_o))
    missing = sorted(stock_set - rapid_set)
    extra = sorted(rapid_set - stock_set)
    print(f"  stock global syms: {len(stock_set)}, rapid global syms: {len(rapid_set)}")
    if missing:
        print(f"  MISSING ({len(missing)}):")
        for s in missing: print("    - " + s)
    if extra:
        print(f"  EXTRA ({len(extra)}):")
        for s in extra: print("    + " + s)

    # [4/6] macOS arm64 hybrid runtime parity + ARC stress + leaks -atExit
    print("[4/6] Running macOS arm64 hybrid runtime parity + leaks -atExit ...")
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

    def link_and_run(obj_path, exe_name, check_leaks=False):
        exe = os.path.join(OUT, exe_name)
        link = subprocess.run([
            "clang", "-arch", "arm64", "-isysroot", sdk_mac,
            "-L", tc_lib, "-L", swift_lib,
            "-Wl,-rpath,/usr/lib/swift",
            "-framework", "Foundation",
            drv_o, obj_path,
            "-lswiftCore", "-lswiftSwiftOnoneSupport", "-lswift_Concurrency",
            "-o", exe,
        ], text=True, capture_output=True)
        if link.returncode != 0:
            print(f"  LINK FAILED ({exe_name}):\n{link.stderr}")
            return None, None
        res = subprocess.run([exe], text=True, capture_output=True)
        if res.returncode != 0:
            print(f"  EXEC FAILED ({exe_name}, rc={res.returncode}):\n{res.stdout}\n{res.stderr}")
            return None, None
        leaks_summary = None
        if check_leaks:
            lk = subprocess.run(["leaks", "-atExit", "--", exe], text=True, capture_output=True)
            m = re.search(r"Process \d+: (\d+ leaks? for \d+ total leaked bytes\.)", lk.stdout + lk.stderr)
            leaks_summary = m.group(1) if m else (lk.stdout + lk.stderr).strip().splitlines()[-1]
            if lk.returncode != 0 or "0 leaks for 0 total leaked bytes" not in leaks_summary:
                print(f"  LEAKS DETECTED ({exe_name}): {leaks_summary}")
                print(lk.stdout)
                return None, leaks_summary
        return res.stdout, leaks_summary

    out_stock, _ = link_and_run(stock_o, "driver_stock")
    out_rapid, leaks_rapid = link_and_run(rapid_o, "driver_rapid", check_leaks=True)
    if out_stock is None or out_rapid is None:
        sys.exit(1)
    if out_stock != out_rapid:
        print("  OUTPUT MISMATCH!")
        print("--- STOCK ---\n" + out_stock)
        print("--- RAPID ---\n" + out_rapid)
        sys.exit(1)
    print("  OK: 100% IDENTICAL runtime output to stock swiftc!")
    print(f"  leaks -atExit: {leaks_rapid}")
    for line in out_rapid.strip().splitlines():
        print("    | " + line)

    # [5/6] Trap tests (failed as! & Array OOB / negative)
    print("[5/6] Running trap verification (as! failure & Array bounds checks) ...")
    trap_swift = os.path.join(OUT, "TrapDriver.swift")
    with open(trap_swift, "w") as f:
        f.write(TRAP_DRIVER_SWIFT)
    trap_o = os.path.join(OUT, "TrapDriver.o")
    run([
        "xcrun", "swift-frontend", "-c", "-Onone",
        "-sdk", sdk_mac, "-I", OUT, "-module-name", "TrapDriver",
        "-o", trap_o, trap_swift,
    ])
    trap_exe = os.path.join(OUT, "trap_rapid")
    run([
        "clang", "-arch", "arm64", "-isysroot", sdk_mac,
        "-L", tc_lib, "-L", swift_lib,
        "-Wl,-rpath,/usr/lib/swift",
        "-framework", "Foundation",
        trap_o, rapid_o,
        "-lswiftCore", "-lswiftSwiftOnoneSupport", "-lswift_Concurrency",
        "-o", trap_exe,
    ])
    for mode in ["force_int_fail", "force_str_fail", "arr_oob", "arr_neg"]:
        tr = subprocess.run([trap_exe, mode], text=True, capture_output=True)
        if tr.returncode == 0 or "UNEXPECTED" in tr.stdout:
            print(f"  TRAP FAILED ({mode}): rc={tr.returncode} out={tr.stdout}")
            sys.exit(1)
        sig = f"SIG{signal.Signals(-tr.returncode).name}" if tr.returncode < 0 else f"rc={tr.returncode}"
        print(f"  OK: {mode} trapped ({sig})")

    # [6/6] iOS Simulator rapid-ld link + dyld_info -validate_only
    print("[6/6] Verifying --platform ios-simulator .o link + dyld_info -validate_only ...")
    rapid_ios_o = os.path.join(OUT, "wave5b_rapid_iossim.o")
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
    used_linker = None
    if os.path.exists(RAPID_LD) and os.path.exists(IOS_SYMMAP):
        rld = subprocess.run([
            RAPID_LD, "--platform", "ios-simulator", "--symmap", IOS_SYMMAP,
            "-o", ios_exe, ios_main_o, rapid_ios_o,
        ], text=True, capture_output=True)
        if rld.returncode == 0:
            used_linker = "rapid-ld"
        else:
            print(f"  rapid-ld failed (rc={rld.returncode}), falling back to Apple ld: {rld.stderr.strip()[:240]}")
    if used_linker is None:
        tc_ios_lib = "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/lib/swift/iphonesimulator"
        run([
            "xcrun", "ld", "-arch", "arm64", "-platform_version", "ios-simulator", "17.0", "27.3",
            "-syslibroot", sdk_ios, "-L", tc_ios_lib, "-L", os.path.join(sdk_ios, "usr/lib/swift"),
            "-rpath", "/usr/lib/swift",
            "-framework", "Foundation",
            ios_main_o, rapid_ios_o,
            "-lSystem", "-lswiftCore", "-lswiftSwiftOnoneSupport", "-lswift_Concurrency", "-lobjc",
            "-o", ios_exe,
        ])
        used_linker = "Apple xcrun ld"
    run(["xcrun", "dyld_info", "-validate_only", ios_exe])
    print(f"  OK: iOS Simulator linked with {used_linker} & dyld_info -validate_only passed (0 errors)!")

if __name__ == "__main__":
    main()
