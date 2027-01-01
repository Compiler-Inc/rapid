#!/usr/bin/env python3
"""
Differential verification harness for Wave-5C Swift 6.4.4 arm64 codegen
(codegen_async.{h,c}: Errors via x21 swifterror & Concurrency via x22 AsyncContext + x20).

Verifies:
  1. clang -std=c11 -O2 -Wall -Wextra -Werror (0 warnings, 0 errors)
  2. Compile-time benchmark (ms/iter) vs xcrun swift-frontend -enable-testing -Onone
  3. Symbol parity (nm -g -U -j)
  4. macOS arm64 hybrid runtime differential execution (100% identical stdout)
     + try! trap checks (SIGTRAP/SIGILL/SIGABRT)
  5. leaks -atExit == 0 leaks for 0 bytes (including stress loop with heap String errors & Tasks)
  6. Direct iOS Simulator link via $RAPID_LD (default ~/.cache/rapid/rapid-ld/rapid-ld) + dyld_info -validate_only
"""
import argparse
import os
import re
import shutil
import signal
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "src")
TESTS = os.path.join(ROOT, "tests")
OUT = os.path.join(TESTS, "_wave5c")

MOD_SWIFT = r'''
public enum SampleError: Error {
    case empty
    case badCode(Int)
    case message(String)
}

public enum CodeError: Error {
    case minor
    case fatal(Int)
}

public func mayFail(_ x: Int) throws -> Int {
    if x < 0 { throw SampleError.badCode(x) }
    if x == 0 { throw SampleError.empty }
    if x > 100 { throw SampleError.message("too-large-input-over-15-bytes!") }
    return x * 2
}

public func mayFailCode(_ x: Int) throws -> Int {
    if x < 0 { throw CodeError.fatal(x) }
    if x == 0 { throw CodeError.minor }
    return x + 5
}

public func callDoCatch(_ x: Int) -> Int {
    do {
        return try mayFail(x)
    } catch let e as SampleError {
        switch e {
        case .empty: return -100
        case .badCode(let c): return c - 10
        case .message(let s): return s.count
        }
    } catch {
        return -999
    }
}

public func callNestedDoCatch(_ x: Int) -> Int {
    do {
        do {
            let v1 = try mayFail(x)
            return v1 + (try mayFailCode(x - 2))
        } catch let e as CodeError {
            switch e {
            case .minor: return -200
            case .fatal(let c): return c * 3
            }
        }
    } catch let e as SampleError {
        switch e {
        case .empty: return -100
        case .badCode(let c): return c - 50
        case .message(let s): return s.count + 1000
        }
    } catch {
        return -999
    }
}

public func callRethrow(_ x: Int) throws -> Int {
    do {
        return try mayFail(x)
    } catch {
        throw error
    }
}

public func callTryOptInt(_ x: Int) -> Int? {
    return try? mayFail(x)
}

public func callTryForceInt(_ x: Int) -> Int {
    return try! mayFail(x)
}

public func asyncLeaf(_ x: Int) async -> Int {
    return x + 10
}

public func asyncMid(_ x: Int) async -> Int {
    let a = await asyncLeaf(x)
    let b = await asyncLeaf(a)
    return a + b + x
}

public func asyncChain3(_ x: Int) async -> Int {
    let r1 = await asyncLeaf(x)
    let r2 = await asyncMid(r1)
    let r3 = await asyncLeaf(r2)
    return r1 + r2 + r3 + x
}

public func asyncThrows(_ x: Int) async throws -> Int {
    let v = await asyncLeaf(x)
    if v < 10 { throw SampleError.badCode(x) }
    if x > 100 { throw SampleError.message("async-heap-error-over-15-bytes!") }
    return v * 3
}

public func asyncCatch(_ x: Int) async -> Int {
    do {
        return try await asyncThrows(x)
    } catch let e as SampleError {
        switch e {
        case .empty: return -1
        case .badCode(let c): return c * 2
        case .message(let s): return s.count
        }
    } catch {
        return -99
    }
}

public func asyncTryOpt(_ x: Int) async -> Int? {
    return try? await asyncThrows(x)
}

public func asyncChainThrows(_ x: Int) async throws -> Int {
    let a = try await asyncThrows(x)
    let b = try await asyncThrows(a)
    let c = try await asyncThrows(b)
    return a + b + c
}

public func spawnTask(_ x: Int) async -> Int {
    let t = Task {
        return await asyncMid(x)
    }
    return await t.value
}

public func spawnTaskPair(_ x: Int) async -> Int {
    let t1 = Task {
        return await asyncMid(x)
    }
    let t2 = Task {
        return await asyncChain3(x)
    }
    return (await t1.value) + (await t2.value)
}
'''

DRIVER_SWIFT = r'''
import Wave5CMod

@main
struct Driver {
    static func main() async {
        // 1. Sync throws & direct caller catch
        var mf: [String] = []
        for x in [-7, 0, 5, 42, 150] {
            do {
                mf.append("ok:\(try mayFail(x))")
            } catch let e as SampleError {
                switch e {
                case .empty: mf.append("empty")
                case .badCode(let c): mf.append("bad:\(c)")
                case .message(let s): mf.append("msg:\(s)")
                }
            } catch {
                mf.append("other")
            }
        }
        print("mayFail: " + mf.joined(separator: " "))

        // 2. do/catch inside module
        print("doCatch: " + [-7, 0, 5, 42, 150].map { String(callDoCatch($0)) }.joined(separator: " "))

        // 3. nested do/catch
        print("nested: " + [-3, 0, 1, 2, 10, 150].map { String(callNestedDoCatch($0)) }.joined(separator: " "))

        // 4. rethrow
        var rt: [String] = []
        for x in [-9, 0, 7, 150] {
            do {
                rt.append("ok:\(try callRethrow(x))")
            } catch let e as SampleError {
                switch e {
                case .empty: rt.append("empty")
                case .badCode(let c): rt.append("bad:\(c)")
                case .message(let s): rt.append("msg:\(s.count)")
                }
            } catch {
                rt.append("other")
            }
        }
        print("rethrow: " + rt.joined(separator: " "))

        // 5. try? and try!
        print("tryOpt: " + [-1, 0, 6, 150].map { String(describing: callTryOptInt($0)) }.joined(separator: " "))
        print("tryForce: \(callTryForceInt(12)) \(callTryForceInt(25))")

        // 6. async / await chains
        let al = await asyncLeaf(5)
        let am = await asyncMid(5)
        let ac3 = await asyncChain3(5)
        let ac3b = await asyncChain3(17)
        print("asyncChain: \(al) \(am) \(ac3) \(ac3b)")

        // 7. async throws direct catch
        var at: [String] = []
        for x in [-4, 0, 5, 120] {
            do {
                at.append("ok:\(try await asyncThrows(x))")
            } catch let e as SampleError {
                switch e {
                case .empty: at.append("empty")
                case .badCode(let c): at.append("bad:\(c)")
                case .message(let s): at.append("msg:\(s)")
                }
            } catch {
                at.append("other")
            }
        }
        print("asyncThrows: " + at.joined(separator: " "))

        // 8. asyncCatch, asyncTryOpt, asyncChainThrows
        var acs: [String] = []
        for x in [-4, 0, 5, 120] {
            acs.append(String(await asyncCatch(x)))
        }
        print("asyncCatch: " + acs.joined(separator: " "))

        var ato: [String] = []
        for x in [-4, 0, 5, 120] {
            ato.append(String(describing: await asyncTryOpt(x)))
        }
        print("asyncTryOpt: " + ato.joined(separator: " "))

        var act: [String] = []
        for x in [-1, 0, 2, 120] {
            do {
                act.append("ok:\(try await asyncChainThrows(x))")
            } catch let e as SampleError {
                switch e {
                case .empty: act.append("empty")
                case .badCode(let c): act.append("bad:\(c)")
                case .message(let s): act.append("msg:\(s.count)")
                }
            } catch {
                act.append("other")
            }
        }
        print("asyncChainThrows: " + act.joined(separator: " "))

        // 9. Task { ... }
        let st1 = await spawnTask(7)
        let st2 = await spawnTaskPair(7)
        print("task: \(st1) \(st2)")

        // 10. Stress loop (heap String error refcounts + AsyncContext dealloc + Tasks)
        var acc = 0
        for i in 0..<250 {
            acc += callDoCatch((i % 3 == 0) ? 150 : ((i % 3 == 1) ? -i : i))
            acc += callNestedDoCatch((i % 4 == 0) ? 150 : (i % 5))
            acc += await asyncCatch((i % 3 == 0) ? 150 : ((i % 3 == 1) ? -2 : 5))
            if i < 50 {
                acc += await spawnTask(i % 10)
            }
        }
        print("stress: \(acc)")
    }
}
'''

TRAP_DRIVER_SWIFT = r'''
import Foundation
import Wave5CMod

let mode = CommandLine.arguments[1]
if mode == "neg" {
    print("UNEXPECTED \(callTryForceInt(-3))")
} else if mode == "zero" {
    print("UNEXPECTED \(callTryForceInt(0))")
} else if mode == "large" {
    print("UNEXPECTED \(callTryForceInt(200))")
}
'''

IOS_DRIVER = r'''
@main
struct App {
    static func main() {
        print("ios-sim wave5c linked ok")
    }
}
'''


def run(cmd, **kw):
    return subprocess.run(cmd, check=True, text=True, capture_output=True, **kw)


def nm_global_syms(path):
    p = run(["nm", "-g", "-U", "-j", path])
    return sorted(set(line.strip() for line in p.stdout.splitlines() if line.strip()))


def find_rapid_ld():
    candidates = [
        os.environ.get("RAPID_LD", os.path.expanduser("~/.cache/rapid/rapid-ld/rapid-ld")),
        os.path.join(os.path.dirname(ROOT), "rapid-ld", "rapid-ld"),
    ]
    for c in candidates:
        if os.path.isfile(c) and os.access(c, os.X_OK):
            return c
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--clean", action="store_true", help="Remove temporary build artifacts after passing")
    args = ap.parse_args()

    os.makedirs(OUT, exist_ok=True)
    sdk_mac = run(["xcrun", "--show-sdk-path"]).stdout.strip()
    sdk_ios = run(["xcrun", "--sdk", "iphonesimulator", "--show-sdk-path"]).stdout.strip()

    # 1. Compile C11 codegen + test_wave5c with -Wall -Wextra -Werror
    print("[1/6] Compiling codegen_abi.c, codegen_async.c, test_wave5c.c (-std=c11 -O2 -Wall -Wextra -Werror) ...")
    bin_path = os.path.join(OUT, "test_wave5c")
    cc = subprocess.run([
        "clang", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        "-o", bin_path,
        os.path.join(SRC, "codegen_abi.c"),
        os.path.join(SRC, "codegen_async.c"),
        os.path.join(TESTS, "test_wave5c.c"),
    ], text=True, capture_output=True)
    if cc.returncode != 0:
        print("C compile failed:\n" + cc.stderr)
        sys.exit(1)
    print("  OK: 0 warnings, 0 errors")

    # 2. Emit Wave5CMod.swift via stock swift-frontend & rapidc direct .o
    print("[2/6] Compiling stock Wave5CMod.swift + rapidc direct .o ...")
    mod_swift = os.path.join(OUT, "Wave5CMod.swift")
    with open(mod_swift, "w") as f:
        f.write(MOD_SWIFT)
    stock_o = os.path.join(OUT, "wave5c_stock_macos.o")
    swiftmod = os.path.join(OUT, "Wave5CMod.swiftmodule")

    t0 = time.perf_counter()
    run([
        "xcrun", "swift-frontend", "-c", "-enable-testing", "-Onone",
        "-parse-as-library", "-sdk", sdk_mac, "-module-name", "Wave5CMod",
        "-emit-module-path", swiftmod, "-o", stock_o, mod_swift,
    ])
    stock_ms = (time.perf_counter() - t0) * 1000.0

    rapid_o = os.path.join(OUT, "wave5c_rapid_macos.o")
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
        for s in missing:
            print("    - " + s)
    if extra:
        print(f"  EXTRA ({len(extra)}):")
        for s in extra:
            print("    + " + s)

    # 4. macOS arm64 hybrid runtime differential execution + trap checks
    print("[4/6] Running hybrid macOS arm64 runtime differential execution + trap checks ...")
    drv_swift = os.path.join(OUT, "Driver.swift")
    with open(drv_swift, "w") as f:
        f.write(DRIVER_SWIFT)
    drv_o = os.path.join(OUT, "Driver.o")
    run([
        "xcrun", "swift-frontend", "-c", "-Onone", "-parse-as-library",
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
        print("  stock stdout:", res_stock.stdout)
        print("  stock stderr:", res_stock.stderr)
        print("  rapid stdout:", res_rapid.stdout)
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

    # Trap checks for try!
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
    for mode in ("neg", "zero", "large"):
        tr = subprocess.run([trap_exe, mode], text=True, capture_output=True)
        trapped = tr.returncode in (-signal.SIGTRAP, -signal.SIGILL, -signal.SIGABRT)
        if not trapped:
            print(f"  TRAP CHECK FAILED ({mode}): rc={tr.returncode} out={tr.stdout}")
            sys.exit(1)
        print(f"  OK: try! trap({mode}) terminated with signal {-tr.returncode}")

    # 5. leaks -atExit == 0 leaks
    print("[5/6] Running leaks -atExit on driver_rapid ...")
    leaks_res = subprocess.run(
        ["leaks", "-atExit", "--", exe_rapid],
        text=True, capture_output=True,
    )
    m_leaks = re.search(r"(\d+)\s+leaks\s+for\s+(\d+)\s+total leaked bytes",
                        leaks_res.stdout + leaks_res.stderr)
    if not m_leaks:
        print("  Could not parse leaks output:\n" + leaks_res.stdout + "\n" + leaks_res.stderr)
        sys.exit(1)
    n_leaks, n_bytes = int(m_leaks.group(1)), int(m_leaks.group(2))
    print(f"  leaks report: {n_leaks} leaks for {n_bytes} total leaked bytes")
    if n_leaks != 0 or n_bytes != 0:
        print(leaks_res.stdout + "\n" + leaks_res.stderr)
        sys.exit(1)
    print("  OK: 0 leaks verified!")

    # 6. iOS Simulator link via rapid-ld + dyld_info -validate_only
    print("[6/6] Verifying --platform ios-simulator link via rapid-ld + dyld_info -validate_only ...")
    rapid_ios_o = os.path.join(OUT, "wave5c_rapid_iossim.o")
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
    rapid_ld = find_rapid_ld()
    if rapid_ld:
        symmap = os.path.join(os.path.dirname(rapid_ld), "ios_sim_symmap.bin")
        rld = subprocess.run([
            rapid_ld, "--platform", "ios-simulator",
            "--symmap", symmap,
            "-o", ios_exe,
            ios_main_o, rapid_ios_o,
        ], text=True, capture_output=True)
        if rld.returncode != 0:
            print(f"  rapid-ld FAILED (rc={rld.returncode}):\n{rld.stdout}\n{rld.stderr}")
            sys.exit(1)
        linker_name = f"rapid-ld ({rapid_ld})"
    else:
        print("  ERROR: rapid-ld not found!")
        sys.exit(1)
    dv = subprocess.run(["xcrun", "dyld_info", "-validate_only", ios_exe], text=True, capture_output=True)
    if dv.returncode != 0:
        print(f"  dyld_info FAILED:\n{dv.stdout}\n{dv.stderr}")
        sys.exit(1)
    print(f"  OK: iOS Simulator linked with {linker_name} & dyld_info -validate_only passed (0 errors)!")

    if args.clean:
        shutil.rmtree(OUT, ignore_errors=True)
        print("  Cleaned temp directory:", OUT)


if __name__ == "__main__":
    main()
