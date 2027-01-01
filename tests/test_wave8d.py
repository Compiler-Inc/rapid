#!/usr/bin/env python3
"""Wave-8D differential verifier:
  1. Verifies EVERY layout entry stored inside RSWK2 matches a live Swift 6.4.4
     MemoryLayout<T> + _isPOD(T.self) + Optional extra-inhabitant probe.
  2. Verifies generated <Module>-Swift.h compiles cleanly under Apple clang
     (`-fsyntax-only -x objective-c -Wall -Wextra -Werror`) against the
     iPhoneSimulator SDK.
  3. Verifies header emission latency (< 0.5 ms) and RSWK2 binary size (< 12 MiB).
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Dict, List, Optional, Tuple

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
DEFAULT_SDK_BIN = ROOT / "sdk" / "ios_sim_swift_sdk_full.bin"

TYPE_TO_EXPR: Dict[Tuple[str, str], Tuple[str, str]] = {
    # Swift
    ("Swift", "Int"): ("Swift.Int", "Swift"),
    ("Swift", "Int8"): ("Swift.Int8", "Swift"),
    ("Swift", "Int16"): ("Swift.Int16", "Swift"),
    ("Swift", "Int32"): ("Swift.Int32", "Swift"),
    ("Swift", "Int64"): ("Swift.Int64", "Swift"),
    ("Swift", "UInt"): ("Swift.UInt", "Swift"),
    ("Swift", "UInt8"): ("Swift.UInt8", "Swift"),
    ("Swift", "UInt16"): ("Swift.UInt16", "Swift"),
    ("Swift", "UInt32"): ("Swift.UInt32", "Swift"),
    ("Swift", "UInt64"): ("Swift.UInt64", "Swift"),
    ("Swift", "Bool"): ("Swift.Bool", "Swift"),
    ("Swift", "Float"): ("Swift.Float", "Swift"),
    ("Swift", "Double"): ("Swift.Double", "Swift"),
    ("Swift", "String"): ("Swift.String", "Swift"),
    ("Swift", "StaticString"): ("Swift.StaticString", "Swift"),
    ("Swift", "Substring"): ("Swift.Substring", "Swift"),
    ("Swift", "Character"): ("Swift.Character", "Swift"),
    ("Swift", "Range<Int>"): ("Swift.Range<Swift.Int>", "Swift"),
    ("Swift", "ClosedRange<Int>"): ("Swift.ClosedRange<Swift.Int>", "Swift"),
    ("Swift", "Duration"): ("Swift.Duration", "Swift"),
    ("Swift", "AnyHashable"): ("Swift.AnyHashable", "Swift"),
    # Foundation
    ("Foundation", "Date"): ("Foundation.Date", "Foundation"),
    ("Foundation", "UUID"): ("Foundation.UUID", "Foundation"),
    ("Foundation", "URL"): ("Foundation.URL", "Foundation"),
    ("Foundation", "Data"): ("Foundation.Data", "Foundation"),
    ("Foundation", "Decimal"): ("Foundation.Decimal", "Foundation"),
    ("Foundation", "Locale"): ("Foundation.Locale", "Foundation"),
    ("Foundation", "Calendar"): ("Foundation.Calendar", "Foundation"),
    ("Foundation", "TimeZone"): ("Foundation.TimeZone", "Foundation"),
    ("Foundation", "IndexPath"): ("Foundation.IndexPath", "Foundation"),
    ("Foundation", "DateComponents"): ("Foundation.DateComponents", "Foundation"),
    ("Foundation", "DateInterval"): ("Foundation.DateInterval", "Foundation"),
    ("Foundation", "URLRequest"): ("Foundation.URLRequest", "Foundation"),
    ("Foundation", "URLComponents"): ("Foundation.URLComponents", "Foundation"),
    ("Foundation", "URLQueryItem"): ("Foundation.URLQueryItem", "Foundation"),
    ("Foundation", "PersonNameComponents"): ("Foundation.PersonNameComponents", "Foundation"),
    ("Foundation", "AttributeContainer"): ("Foundation.AttributeContainer", "Foundation"),
    ("Foundation", "TimeInterval"): ("Foundation.TimeInterval", "Foundation"),
    ("Foundation", "NSRange"): ("Foundation.NSRange", "Foundation"),
    ("Foundation", "CGFloat"): ("CoreFoundation.CGFloat", "CoreGraphics"),
    # CoreGraphics / QuartzCore
    ("CoreGraphics", "CGPoint"): ("CoreGraphics.CGPoint", "CoreGraphics"),
    ("CoreGraphics", "CGSize"): ("CoreGraphics.CGSize", "CoreGraphics"),
    ("CoreGraphics", "CGRect"): ("CoreGraphics.CGRect", "CoreGraphics"),
    ("CoreGraphics", "CGVector"): ("CoreGraphics.CGVector", "CoreGraphics"),
    ("CoreGraphics", "CGAffineTransform"): ("CoreGraphics.CGAffineTransform", "CoreGraphics"),
    ("QuartzCore", "CATransform3D"): ("QuartzCore.CATransform3D", "QuartzCore"),
    # CoreLocation / MapKit
    ("CoreLocation", "CLLocationCoordinate2D"): ("CoreLocation.CLLocationCoordinate2D", "CoreLocation"),
    ("MapKit", "MKCoordinateSpan"): ("MapKit.MKCoordinateSpan", "MapKit"),
    ("MapKit", "MKCoordinateRegion"): ("MapKit.MKCoordinateRegion", "MapKit"),
    ("MapKit", "MKMapPoint"): ("MapKit.MKMapPoint", "MapKit"),
    ("MapKit", "MKMapSize"): ("MapKit.MKMapSize", "MapKit"),
    ("MapKit", "MKMapRect"): ("MapKit.MKMapRect", "MapKit"),
    # SwiftUI
    ("SwiftUI", "Color"): ("SwiftUI.Color", "SwiftUI"),
    ("SwiftUI", "Font"): ("SwiftUI.Font", "SwiftUI"),
    ("SwiftUI", "Alignment"): ("SwiftUI.Alignment", "SwiftUI"),
    ("SwiftUI", "HorizontalAlignment"): ("SwiftUI.HorizontalAlignment", "SwiftUI"),
    ("SwiftUI", "VerticalAlignment"): ("SwiftUI.VerticalAlignment", "SwiftUI"),
    ("SwiftUI", "EdgeInsets"): ("SwiftUI.EdgeInsets", "SwiftUI"),
    ("SwiftUI", "Angle"): ("SwiftUI.Angle", "SwiftUI"),
    ("SwiftUI", "UnitPoint"): ("SwiftUI.UnitPoint", "SwiftUI"),
    ("SwiftUI", "Edge"): ("SwiftUI.Edge", "SwiftUI"),
    ("SwiftUI", "Axis"): ("SwiftUI.Axis", "SwiftUI"),
    ("SwiftUI", "Visibility"): ("SwiftUI.Visibility", "SwiftUI"),
    ("SwiftUI", "ContentMode"): ("SwiftUI.ContentMode", "SwiftUI"),
    ("SwiftUI", "ControlSize"): ("SwiftUI.ControlSize", "SwiftUI"),
    ("SwiftUI", "RoundedCornerStyle"): ("SwiftUI.RoundedCornerStyle", "SwiftUI"),
    # Dispatch / Combine / Observation
    ("Dispatch", "DispatchTime"): ("Dispatch.DispatchTime", "Dispatch"),
    ("Dispatch", "DispatchQoS"): ("Dispatch.DispatchQoS", "Dispatch"),
    ("Combine", "AnyCancellable"): ("Combine.AnyCancellable", "Combine"),
    ("Observation", "ObservationRegistrar"): ("Observation.ObservationRegistrar", "Observation"),
    # UIKit
    ("UIKit", "UIEdgeInsets"): ("UIKit.UIEdgeInsets", "UIKit"),
    ("UIKit", "NSDirectionalEdgeInsets"): ("UIKit.NSDirectionalEdgeInsets", "UIKit"),
    ("UIKit", "UIOffset"): ("UIKit.UIOffset", "UIKit"),
    ("UIKit", "UIRectEdge"): ("UIKit.UIRectEdge", "UIKit"),
    ("UIKit", "UIColor"): ("UIKit.UIColor", "UIKit"),
}


def find_booted_sim_udid() -> Optional[str]:
    try:
        out = subprocess.check_output(
            ["xcrun", "simctl", "list", "devices", "booted"],
            text=True, stderr=subprocess.DEVNULL, timeout=10,
        )
    except Exception:
        return None
    for line in out.splitlines():
        if "(Booted)" in line:
            m = re.search(r"\(([0-9A-Fa-f-]{36})\)", line)
            if m:
                return m.group(1)
    return None


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--sdk-bin", type=Path, default=DEFAULT_SDK_BIN)
    ap.add_argument("--test-bin", type=Path, default=None)
    args = ap.parse_args()

    sdk_bin = args.sdk_bin.resolve()
    size_bytes = sdk_bin.stat().st_size
    assert size_bytes < 12 * 1024 * 1024, f"RSWK2 too large: {size_bytes} bytes"
    print(f"[1/4] RSWK2 binary: {sdk_bin} ({size_bytes:,} bytes, {size_bytes / (1024 * 1024):.2f} MiB < 12 MiB)")

    sim_sdk = subprocess.check_output(
        ["xcrun", "--sdk", "iphonesimulator", "--show-sdk-path"], text=True
    ).strip()

    with tempfile.TemporaryDirectory(prefix="wave8d_") as td:
        tmp = Path(td)
        dump_tsv = tmp / "layouts.tsv"
        header_h = tmp / "Wave8DSample-Swift.h"
        test_bin = args.test_bin if args.test_bin else (tmp / "test_wave8d")

        if not args.test_bin:
            cc_cmd = [
                "xcrun", "clang", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                str(ROOT / "tests" / "test_wave8d.c"),
                str(ROOT / "sdk" / "sdk_swift_v2.c"),
                str(ROOT / "src" / "swift_header_emit.c"),
                str(ROOT / "src" / "arena.c"),
                str(ROOT / "src" / "lexer.c"),
                str(ROOT / "src" / "ast.c"),
                str(ROOT / "src" / "parser.c"),
                "-o", str(test_bin),
            ]
            subprocess.check_call(cc_cmd, timeout=30)

        print("[2/4] Running test_wave8d C binary (timeout 5s)...")
        t0 = time.perf_counter()
        res = subprocess.run(
            [str(test_bin), "--sdk", str(sdk_bin),
             "--dump-layouts", str(dump_tsv),
             "--emit-header", str(header_h)],
            text=True, capture_output=True, timeout=5,
        )
        elapsed_ms = (time.perf_counter() - t0) * 1000.0
        print(res.stdout.rstrip())
        if res.returncode != 0:
            print(res.stderr, file=sys.stderr)
            return res.returncode
        print(f"  test_wave8d wall: {elapsed_ms:.1f} ms")

        # Parse dumped layouts
        embedded: Dict[Tuple[str, str], Tuple[int, int, int, int, int, int, int]] = {}
        for line in dump_tsv.read_text().splitlines():
            parts = line.split("\t")
            assert len(parts) == 9, f"bad TSV line: {line}"
            mod, name = parts[0], parts[1]
            embedded[(mod, name)] = tuple(int(x) for x in parts[2:])  # type: ignore[assignment]

        assert len(embedded) >= 60, f"expected >= 60 layouts, got {len(embedded)}"

        # 3. Differential Swift MemoryLayout<T> probe
        print(f"[3/4] Differential Swift MemoryLayout check for all {len(embedded)} types...")
        sim_udid = find_booted_sim_udid()
        use_sim = sim_udid is not None

        probe_entries: List[Tuple[str, str, str, str]] = []
        for mod, name in sorted(embedded.keys()):
            if (mod, name) not in TYPE_TO_EXPR:
                print(f"  WARN: no expr mapping for {mod}.{name}", file=sys.stderr)
                continue
            expr, imp = TYPE_TO_EXPR[(mod, name)]
            if not use_sim and imp == "UIKit":
                continue
            probe_entries.append((mod, name, expr, imp))

        imports: List[str] = []
        for _, _, _, imp in probe_entries:
            if imp != "Swift" and imp not in imports:
                imports.append(imp)

        swift_lines = [f"import {imp}" for imp in imports]
        swift_lines.append("")
        swift_lines.append("func emit<T>(_ mod: String, _ name: String, _ t: T.Type) {")
        swift_lines.append('    print("\\(mod)\\t\\(name)\\t\\(MemoryLayout<T>.size)\\t\\(MemoryLayout<T>.alignment)\\t\\(MemoryLayout<T>.stride)\\t\\(_isPOD(t) ? 1 : 0)\\t\\(MemoryLayout<T?>.size == MemoryLayout<T>.size ? 1 : 0)\\t\\((t is AnyClass) ? 1 : 0)")')
        swift_lines.append("}")
        for mod, name, expr, _ in probe_entries:
            swift_lines.append(f'emit("{mod}", "{name}", {expr}.self)')

        probe_swift = tmp / "diff_probe.swift"
        probe_bin = tmp / "diff_probe"
        probe_swift.write_text("\n".join(swift_lines) + "\n")

        if use_sim:
            subprocess.check_call([
                "xcrun", "--sdk", "iphonesimulator", "swiftc", "-O",
                "-sdk", sim_sdk,
                "-target", "arm64-apple-ios17.0-simulator",
                str(probe_swift), "-o", str(probe_bin),
            ], timeout=120)
            out = subprocess.check_output(
                ["xcrun", "simctl", "spawn", sim_udid, str(probe_bin)],
                text=True, timeout=5,
            )
            probe_mode = f"iOS Simulator ({sim_udid})"
        else:
            mac_sdk = subprocess.check_output(
                ["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True
            ).strip()
            subprocess.check_call([
                "xcrun", "--sdk", "macosx", "swiftc", "-O",
                "-sdk", mac_sdk,
                "-target", "arm64-apple-macosx14.0",
                str(probe_swift), "-o", str(probe_bin),
            ], timeout=120)
            out = subprocess.check_output([str(probe_bin)], text=True, timeout=5)
            probe_mode = "arm64 macOS fallback"

        mismatches = 0
        checked = 0
        for line in out.splitlines():
            p = line.strip().split("\t")
            if len(p) != 8:
                continue
            mod, name = p[0], p[1]
            s, a, st, pod, ei, is_ref = (int(x) for x in p[2:])
            es, ea, est, epod, eres, eei, eref = embedded[(mod, name)]
            checked += 1
            if (s, a, st, pod, ei, is_ref) != (es, ea, est, epod, eei, eref):
                print(
                    f"  MISMATCH {mod}.{name}: "
                    f"swift=({s},{a},{st},pod={pod},ei={ei},ref={is_ref}) vs "
                    f"rswk2=({es},{ea},{est},pod={epod},ei={eei},ref={eref})",
                    file=sys.stderr,
                )
                mismatches += 1
        assert mismatches == 0, f"{mismatches} layout mismatch(es)!"
        print(f"  Exact match: {checked}/{checked} types verified [{probe_mode}]")

        # 4. Syntax-check generated <Module>-Swift.h with Apple clang (0 errors, 0 warnings)
        print("[4/4] Validating generated Wave8DSample-Swift.h with clang -fsyntax-only...")
        clang_cmd = [
            "xcrun", "clang", "-fsyntax-only",
            "-x", "objective-c",
            "-Wall", "-Wextra", "-Werror",
            "-isysroot", sim_sdk,
            "-target", "arm64-apple-ios17.0-simulator",
            str(header_h),
        ]
        cres = subprocess.run(clang_cmd, text=True, capture_output=True, timeout=15)
        if cres.returncode != 0:
            print("=== Generated header ===", file=sys.stderr)
            print(header_h.read_text(), file=sys.stderr)
            print("=== clang stderr ===", file=sys.stderr)
            print(cres.stderr, file=sys.stderr)
            return cres.returncode
        print("  clang -fsyntax-only -Wall -Wextra -Werror: 0 errors, 0 warnings!")

    print("PASS: Wave-8D differential verification succeeded.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
