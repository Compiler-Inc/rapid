#!/usr/bin/env python3
"""Wave-13A end-to-end verification suite:
1. Compile rapidmod.c + test_sdk_rapidmod.c + test_wave13a.c with -std=c11 -O2 -Wall -Wextra -Werror
2. Run test_sdk_rapidmod regression (verifies RMOD1 backwards compatibility)
3. Run test_wave13a C unit tests (RMOD2 round-trip, O(log E) exts, hash cutoff, <0.02 ms mmap open)
4. Convert a rich synthetic third-party SPM .swiftinterface -> .rapidmod, verify deterministic SHA-256
   and read back via rapidmod.c
5. Convert 3 real Apple SDK .swiftinterface files (Observation, UniformTypeIdentifiers, CoreTransferable)
   into .rapidmod, verify deterministic SHA-256, conversion time, <0.02 ms mmap open, and C readback!
"""

from __future__ import annotations

import hashlib
import os
import re
import subprocess
import sys
import tempfile

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT_DIR = os.path.dirname(SCRIPT_DIR)
SDK_DIR = os.path.join(ROOT_DIR, "sdk")
sys.path.insert(0, SDK_DIR)

import swiftinterface_to_rapidmod as conv  # noqa: E402

SYNTHETIC_SPM_SWIFTINTERFACE = """\
// swift-interface-format-version: 1.0
// swift-compiler-version: Apple Swift version 6.0 (swiftlang-6.0.0.9.10)
// swift-module-flags: -target arm64-apple-ios17.0-simulator -enable-library-evolution -module-name SampleKit
public import Swift
public import Foundation
@_exported public import Observation
public import SwiftUI

#if os(macOS)
public struct MacOnlyHelper {
  public var unused: Swift::Int
}
#else
public struct PlatformConfig : Swift::Sendable {
  public let timeout: Swift::Double
}
#endif

@available(iOS 17.0, *)
public protocol DataSource : Swift::Sendable {
  associatedtype Record : Swift::Identifiable
  @MainActor func loadRecords(limit: Swift::Int) async throws -> [Self.Record]
  var isReady: Swift::Bool { get }
}

@available(iOS 17.0, *)
@frozen
public struct Pair<T : Swift::Equatable, U : Swift::Sendable> : Swift::Sendable {
  public let first: T
  public var second: U
  public mutating func update(_ next: U)
}

@available(iOS 17.0, *)
@Observable
@MainActor
open class BaseController : Foundation::NSObject {
  public var status: Swift::String
  public init()
  open func refresh() async throws
}

@available(iOS 17.0, *)
@MainActor
public final class FeedController : BaseController, DataSource {
  public typealias Record = Swift::String
  public var items: [Swift::String]
  override public func refresh() async throws
  public func loadRecords(limit: Swift::Int) async throws -> [Swift::String]
  public var isReady: Swift::Bool {
    get
  }
}

@available(iOS 17.0, *)
@MainActor
public struct CounterPanel : SwiftUI::View {
  @State public var count: Swift::Int
  @Binding public var isExpanded: Swift::Bool
  @Environment(\\.colorScheme) public var scheme: Swift::String
  public let header: Swift::String
  public var body: some SwiftUI::View {
    get
  }
}

extension Swift::String {
  public static let kitVersion: Swift::String = "1.0.0"
  public var trimmedCount: Swift::Int {
    get
  }
  public func prefixed(with tag: Swift::String) -> Swift::String
}

public func < (lhs: SampleKit::PlatformConfig, rhs: SampleKit::PlatformConfig) -> Swift::Bool
public func fetchRemote<Value : Swift::Decodable & Swift::Sendable>(path: Swift::String) async throws -> Value
public let defaultBatchSize: Swift::Int = 32
"""


def parse_inspect(output: str) -> dict:
    for line in output.splitlines():
        if line.startswith("INSPECT "):
            info = {}
            for tok in line[len("INSPECT "):].split():
                if "=" in tok:
                    k, v = tok.split("=", 1)
                    info[k] = v
            return info
    raise AssertionError(f"missing INSPECT line in:\n{output}")


def run_cmd(cmd: list[str], cwd: str | None = None) -> subprocess.CompletedProcess:
    proc = subprocess.run(cmd, cwd=cwd, text=True, capture_output=True)
    if proc.returncode != 0:
        raise AssertionError(
            f"Command failed ({proc.returncode}): {' '.join(cmd)}\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )
    return proc


def find_sdk_swiftinterfaces() -> list[tuple[str, str]]:
    sdk_path = run_cmd(["xcrun", "--sdk", "iphonesimulator", "--show-sdk-path"]).stdout.strip()
    candidates = [
        ("Observation", os.path.join(sdk_path, "usr/lib/swift/Observation.swiftmodule/arm64-apple-ios-simulator.swiftinterface")),
        ("UniformTypeIdentifiers", os.path.join(sdk_path, "usr/lib/swift/UniformTypeIdentifiers.swiftmodule/arm64-apple-ios-simulator.swiftinterface")),
        ("CoreTransferable", os.path.join(sdk_path, "System/Library/Frameworks/CoreTransferable.framework/Modules/CoreTransferable.swiftmodule/arm64-apple-ios-simulator.swiftinterface")),
    ]
    found = []
    for name, path in candidates:
        if os.path.isfile(path):
            found.append((name, path))
        else:
            raise AssertionError(f"Real Apple SDK swiftinterface not found: {path}")
    return found


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="w13a_") as td:
        bin_w13a = os.path.join(td, "test_wave13a")
        bin_sdk = os.path.join(td, "test_sdk_rapidmod")
        rmod_c = os.path.join(SDK_DIR, "rapidmod.c")
        sdk_c = os.path.join(SDK_DIR, "sdk_swift.c")
        sdk_bin = os.path.join(SDK_DIR, "ios_sim_swift_sdk.bin")

        # 1. Compile with strict flags
        print("[1/5] Compiling with -std=c11 -O2 -Wall -Wextra -Werror ...")
        run_cmd(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                 rmod_c, os.path.join(SCRIPT_DIR, "test_wave13a.c"), "-o", bin_w13a])
        run_cmd(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                 rmod_c, sdk_c, os.path.join(SDK_DIR, "test_sdk_rapidmod.c"), "-o", bin_sdk])
        print("  [OK] 0 warnings")

        # 2. Regression: test_sdk_rapidmod
        print("[2/5] Running test_sdk_rapidmod regression ...")
        if os.path.isfile(sdk_bin):
            run_cmd([bin_sdk, sdk_bin])
            print("  [OK] test_sdk_rapidmod passed")
        else:
            print("  [SKIP] ios_sim_swift_sdk.bin not present")

        # 3. C unit test suite
        print("[3/5] Running test_wave13a C unit tests ...")
        out = run_cmd([bin_w13a]).stdout
        for line in out.splitlines():
            print(" ", line)

        # 4. Synthetic third-party SPM .swiftinterface round-trip
        print("[4/5] Converting synthetic SPM .swiftinterface (SampleKit) ...")
        spm_in = os.path.join(td, "SampleKit.swiftinterface")
        spm_a = os.path.join(td, "SampleKit_a.rapidmod")
        spm_b = os.path.join(td, "SampleKit_b.rapidmod")
        with open(spm_in, "w", encoding="utf-8") as fp:
            fp.write(SYNTHETIC_SPM_SWIFTINTERFACE)
        sa = conv.convert_file(spm_in, spm_a)
        sb = conv.convert_file(spm_in, spm_b)
        assert sa["sha256"] == sb["sha256"], "SampleKit SHA-256 not deterministic!"
        insp = run_cmd([bin_w13a, "--inspect", spm_a]).stdout
        info = parse_inspect(insp)
        print(f"  SampleKit: {sa['bytes']}B convert={sa['elapsed_ms']}ms mmap_avg={info['open_avg_ms']}ms sha256={sa['sha256'][:16]}")
        assert info["module"] == "SampleKit"
        assert info["has_v2"] == "1"
        assert float(info["open_avg_ms"]) < 0.02, f"mmap open too slow: {info['open_avg_ms']} ms"
        assert "STRUCT PlatformConfig" in insp and "MacOnlyHelper" not in insp, "#if branch failed"
        assert "STRUCT Pair generics=2" in insp, "Pair generics missing"
        assert "STRUCT CounterPanel" in insp and "view_props=4" in insp, "CounterPanel view_props missing"
        assert "PROTO DataSource reqs=3" in insp, f"DataSource reqs mismatch:\n{insp}"
        assert "CLASS BaseController super=Foundation.NSObject" in insp, "BaseController superclass missing"
        assert "CLASS FeedController super=BaseController" in insp, "FeedController superclass missing"
        assert "EXT Swift.String" in insp and "members=3" in insp, f"Swift.String ext mismatch:\n{insp}"
        assert "FUNC fetchRemote generics=1" in insp, "fetchRemote generics missing"
        print("  [OK] SampleKit SPM conversion, determinism, and C readback verified")

        # 5. Real Apple SDK .swiftinterface files
        print("[5/5] Converting 3 real Apple SDK .swiftinterface files ...")
        expectations = {
            "Observation": ("Observable", "ObservationRegistrar", "ObservationTracking"),
            "UniformTypeIdentifiers": ("UTType",),
            "CoreTransferable": ("Transferable", "TransferRepresentation"),
        }
        for name, path in find_sdk_swiftinterfaces():
            out_a = os.path.join(td, f"{name}_a.rapidmod")
            out_b = os.path.join(td, f"{name}_b.rapidmod")
            ra = conv.convert_file(path, out_a)
            rb = conv.convert_file(path, out_b)
            assert ra["sha256"] == rb["sha256"], f"{name} SHA-256 not deterministic!"
            insp = run_cmd([bin_w13a, "--inspect", out_a]).stdout
            info = parse_inspect(insp)
            assert info["has_v2"] == "1", f"{name} missing v2"
            assert info["module"] == name, f"{name} module mismatch: {info['module']}"
            assert float(info["open_avg_ms"]) < 0.02, f"{name} mmap open too slow: {info['open_avg_ms']} ms"
            for sym in expectations[name]:
                assert sym in insp, f"{name} missing expected symbol '{sym}' in C readback:\n{insp}"
            print(
                f"  [OK] {name:<24} {ra['bytes']:>6}B  convert={ra['elapsed_ms']:>6.2f}ms  "
                f"mmap_avg={info['open_avg_ms']}ms  sha256={ra['sha256'][:16]}  "
                f"s={info['structs']} e={info['enums']} p={info['protocols']} c={info['classes']} "
                f"ext={info['extensions']} f={info['funcs']} g={info['generics']}"
            )

    print("\nALL WAVE 13A PYTHON TESTS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
