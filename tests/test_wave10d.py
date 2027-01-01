#!/usr/bin/env python3
"""
test_wave10d.py — End-to-end Wave-10D verification suite.

Tests generalized SwiftUI View stored properties (Optional, arrays, closure
callbacks, Color, Font, Date, UUID, CGSize, CGPoint, local enums), multi-stmt
body (local let bindings, if let optional unwrapping, switch returning views),
@State optionals / local enums, and @StateObject/@ObservedObject/@Bindable
metadata emission on remote iOS Simulator.

Does NOT invoke swift-frontend at any point.
"""
import os
import plistlib
import shutil
import subprocess
import sys
import time
from pathlib import Path

BASE_DIR = Path(os.environ.get("RAPID_BASE_DIR", os.path.expanduser("~/.cache/rapid/base")))
WORK_DIR = Path(os.environ.get("RAPID_WORK_DIR", os.path.expanduser("~/.cache/rapid/w10d")))
RAPID_LD = BASE_DIR / "rapid-ld" / "rapid-ld"
SYMMAP = BASE_DIR / "rapid-ld" / "ios_sim_symmap.bin"
SRC_DIR = BASE_DIR / "rapidc_v6" / "src"

SIM_UDID = "575E08F8-4153-4858-B8A3-B12A079C20CF"  # iPhone 18 Pro Max

APP1_SWIFT = r'''
import SwiftUI
import Foundation
import CoreGraphics

enum StatusMode {
    case ready
    case running
    case done
}

struct DetailCard: View {
    let subtitle: String?
    let accent: Color
    let badgeFont: Font
    let onAction: () -> Void
    let tags: [String]
    let numbers: [Int]
    let updatedAt: Date
    let itemId: UUID
    let cardSize: CGSize
    let origin: CGPoint
    let countOpt: Int?
    let mode: StatusMode

    var body: some View {
        let header = subtitle ?? "No Subtitle"
        let tint = accent
        let totalTags = tags.count

        VStack(alignment: .leading, spacing: 10) {
            Text(header)
                .font(.headline)
                .foregroundStyle(tint)

            if let sub = subtitle {
                Text("Unwrapped: \(sub)")
                    .font(.subheadline)
                    .foregroundStyle(.secondary)
            } else {
                Text("Subtitle was nil")
                    .font(.subheadline)
                    .foregroundStyle(.orange)
            }

            if let c = countOpt {
                HStack {
                    Text("CountOpt:")
                        .font(.caption)
                    Text(c, format: .number)
                        .font(.caption)
                        .bold()
                }
            }

            switch mode {
            case .ready:
                Label("Ready", systemImage: "checkmark.circle.fill")
                    .foregroundStyle(.green)
            case .running:
                Label("Running", systemImage: "hourglass")
                    .foregroundStyle(.orange)
            case .done:
                Label("Done", systemImage: "flag.checkered")
                    .foregroundStyle(.blue)
            }

            Text("Tags count: \(totalTags)")
                .font(.caption)
                .foregroundStyle(.secondary)

            HStack(spacing: 8) {
                ForEach(tags, id: \.self) { tag in
                    Text(tag)
                        .font(.caption)
                        .padding(6)
                        .background(.gray.opacity(0.15))
                        .cornerRadius(8)
                }
            }

            Button("Run Callback") {
                onAction()
            }
            .buttonStyle(.borderedProminent)
        }
        .padding(14)
        .background(.white)
        .cornerRadius(14)
        .shadow(color: .black.opacity(0.08), radius: 5, x: 0, y: 2)
    }
}

struct ShowcaseRootView: View {
    @State var taps: Int = 0
    @State var optCount: Int? = nil
    @State var optFlag: Bool? = true
    @State var optNote: String? = "Loaded from @State optional"
    @State var mode: StatusMode = .ready

    var body: some View {
        let accent = Color.indigo
        let title = "Wave 10D"
        let showHeader = true

        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 14) {
                    if showHeader {
                        Text(title)
                            .font(.largeTitle)
                            .bold()
                            .foregroundStyle(accent)
                    }

                    if let note = optNote {
                        Text(note)
                            .font(.subheadline)
                            .foregroundStyle(.secondary)
                    }

                    DetailCard(
                        subtitle: "Rich Multi-Prop View",
                        accent: accent,
                        badgeFont: .headline,
                        onAction: { taps += 1 },
                        tags: ["arm64", "swiftui", "arc"],
                        numbers: [1, 2, 3],
                        updatedAt: Date(),
                        itemId: UUID(),
                        cardSize: CGSize(width: 240, height: 80),
                        origin: CGPoint(x: 12, y: 8),
                        countOpt: optCount,
                        mode: mode
                    )

                    DetailCard(
                        subtitle: nil,
                        accent: .teal,
                        badgeFont: .subheadline,
                        onAction: { mode = .running },
                        tags: ["nil-safe"],
                        numbers: [42],
                        updatedAt: Date(),
                        itemId: UUID(),
                        cardSize: CGSize(width: 200, height: 60),
                        origin: CGPoint(x: 0, y: 0),
                        countOpt: 7,
                        mode: .done
                    )

                    HStack(spacing: 10) {
                        Text(taps, format: .number)
                            .font(.title2.monospacedDigit())
                        Button("Set 42") {
                            optCount = 42
                        }
                        .buttonStyle(.bordered)
                        Button("Clear") {
                            optCount = nil
                        }
                        .buttonStyle(.bordered)
                        Button("Run") {
                            mode = .running
                        }
                        .buttonStyle(.borderedProminent)
                    }
                }
                .padding(16)
            }
            .navigationTitle("Wave 10D")
        }
    }
}

@main
struct PropShowcaseApp: App {
    var body: some Scene {
        WindowGroup {
            ShowcaseRootView()
        }
    }
}
'''

APP2_SWIFT = r'''
import SwiftUI

enum Theme {
    case ocean
    case forest
    case sunset
    case slate
}

struct ThemeBadge: View {
    let label: String?
    let theme: Theme
    let number: Int?

    var body: some View {
        let fallback = label ?? "Default"
        VStack(alignment: .leading, spacing: 6) {
            switch theme {
            case .ocean:
                Text(fallback).foregroundStyle(.blue)
            case .forest:
                Text(fallback).foregroundStyle(.green)
            case .sunset:
                Text(fallback).foregroundStyle(.orange)
            case .slate:
                Text(fallback).foregroundStyle(.gray)
            }
            if let n = number {
                Text(n, format: .number).font(.caption)
            } else {
                Text("none").font(.caption).foregroundStyle(.secondary)
            }
        }
        .padding(10)
        .background(.gray.opacity(0.1))
        .cornerRadius(10)
    }
}

struct SwitchRootView: View {
    @State var selected: Int? = 2
    @State var enabled: Bool? = nil
    @State var caption: String? = nil
    @State var theme: Theme = .sunset

    var body: some View {
        VStack(spacing: 12) {
            ThemeBadge(label: nil, theme: theme, number: selected)
            ThemeBadge(label: "Explicit", theme: .ocean, number: nil)
            if let cap = caption {
                Text(cap)
            } else {
                Text("Caption is nil").foregroundStyle(.secondary)
            }
            HStack(spacing: 8) {
                Button("Ocean") { theme = .ocean }
                Button("Forest") { theme = .forest }
                Button("Clear Num") { selected = nil }
            }
            .buttonStyle(.bordered)
        }
        .padding(16)
    }
}

@main
struct SwitchNilDemoApp: App {
    var body: some Scene {
        WindowGroup {
            SwitchRootView()
        }
    }
}
'''

# Compile-only check for @StateObject / @ObservedObject / @Bindable metadata & VWT emission
OBS_SWIFT = r'''
import SwiftUI

struct ObsWrapperView: View {
    @StateObject var owner: ExternalStore
    @ObservedObject var observed: ExternalStore
    @Bindable var bindable: ExternalModel
    @State var optLabel: String? = nil

    var body: some View {
        let heading = optLabel ?? "Observation Ready"
        VStack(spacing: 8) {
            Text(heading)
                .font(.headline)
            if let lbl = optLabel {
                Text(lbl)
            }
        }
        .padding(12)
    }
}
'''


def run(cmd, check=True, **kw):
    print("+", " ".join(str(c) for c in cmd))
    return subprocess.run([str(c) for c in cmd], check=check, text=True, **kw)


def build_compiler():
    out = WORK_DIR / "test_wave10d"
    cmd = [
        "clang", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        "-I", WORK_DIR / "swiftui",
        "-I", SRC_DIR,
        SRC_DIR / "arena.c",
        SRC_DIR / "ast.c",
        SRC_DIR / "lexer.c",
        SRC_DIR / "parser.c",
        WORK_DIR / "swiftui" / "swiftui_dsl.c",
        WORK_DIR / "tests" / "test_wave10d.c",
        "-o", out,
    ]
    run(cmd)
    run([out, "--unit"], timeout=5)
    return out


def bundle_app(name, bundle_id, exe_path, app_dir):
    if app_dir.exists():
        shutil.rmtree(app_dir)
    app_dir.mkdir(parents=True)
    dst_exe = app_dir / name
    shutil.copy2(exe_path, dst_exe)
    os.chmod(dst_exe, 0o755)
    plist = {
        "CFBundleExecutable": name,
        "CFBundleIdentifier": bundle_id,
        "CFBundleName": name,
        "CFBundlePackageType": "APPL",
        "CFBundleShortVersionString": "1.0",
        "CFBundleVersion": "1",
        "LSRequiresIPhoneOS": True,
        "MinimumOSVersion": "26.0",
        "UILaunchScreen": {},
        "UISupportedInterfaceOrientations": ["UIInterfaceOrientationPortrait"],
    }
    with open(app_dir / "Info.plist", "wb") as f:
        plistlib.dump(plist, f)
    run(["codesign", "--force", "--sign", "-", str(app_dir)])


def verify_obs_compile(compiler):
    swift_path = WORK_DIR / "ObsWrapper.swift"
    obj_path = WORK_DIR / "ObsWrapper.o"
    swift_path.write_text(OBS_SWIFT)
    t0 = time.monotonic()
    r = subprocess.run([str(compiler), "-m", "ObsWrapper", "-o", str(obj_path), str(swift_path)],
                       capture_output=True, text=True, timeout=5)
    compile_ms = (time.monotonic() - t0) * 1000.0
    if r.stdout.strip():
        print(r.stdout.strip())
    if r.returncode != 0:
        print(r.stderr.strip(), file=sys.stderr)
        raise RuntimeError("ObsWrapper compile failed")
    nm = subprocess.run(["nm", str(obj_path)], capture_output=True, text=True, check=True).stdout
    assert "StateObject" in nm, "missing StateObject symbol ref"
    assert "ObservedObject" in nm, "missing ObservedObject symbol ref"
    assert "Bindable" in nm, "missing Bindable symbol ref"
    print(f"[PASS] ObsWrapper emitted @StateObject/@ObservedObject/@Bindable refs ({compile_ms:.2f} ms)")
    return {"name": "ObsWrapper (obj-only)", "compile_ms": compile_ms, "link_ms": 0.0, "dyld_ok": True, "alive": True}


def verify_app(compiler, name, mod_name, bundle_id, swift_src, boot_sim=True):
    swift_path = WORK_DIR / f"{name}.swift"
    obj_path = WORK_DIR / f"{name}.o"
    exe_path = WORK_DIR / f"{name}.bin"
    app_dir = WORK_DIR / f"{name}.app"
    swift_path.write_text(swift_src)

    t0 = time.monotonic()
    r = subprocess.run([str(compiler), "-m", mod_name, "-o", str(obj_path), str(swift_path)],
                       capture_output=True, text=True, timeout=5)
    compile_ms = (time.monotonic() - t0) * 1000.0
    if r.stdout.strip():
        print(r.stdout.strip())
    if r.returncode != 0:
        print(r.stderr.strip(), file=sys.stderr)
        raise RuntimeError(f"compile failed for {name}")

    t1 = time.monotonic()
    run([
        RAPID_LD,
        "--platform", "ios-simulator",
        "--minos", "26.0",
        "--sdk", "27.3",
        "--symmap", SYMMAP,
        "-o", exe_path,
        obj_path,
        "--stats",
    ], timeout=10)
    link_ms = (time.monotonic() - t1) * 1000.0

    di = subprocess.run(["xcrun", "dyld_info", "-validate_only", str(exe_path)],
                        capture_output=True, text=True, timeout=5)
    dyld_ok = (di.returncode == 0)
    print(f"[dyld_info] {name}: rc={di.returncode} {di.stdout.strip()} {di.stderr.strip()}")
    if not dyld_ok:
        raise RuntimeError(f"dyld_info failed for {name}")

    bundle_app(name, bundle_id, exe_path, app_dir)

    if boot_sim:
        subprocess.run(["xcrun", "simctl", "boot", SIM_UDID], capture_output=True)
        subprocess.run(["xcrun", "simctl", "bootstatus", SIM_UDID, "-b"], check=True)

    run(["xcrun", "simctl", "install", SIM_UDID, app_dir])
    run(["xcrun", "simctl", "terminate", SIM_UDID, bundle_id], check=False)
    lr = run(["xcrun", "simctl", "launch", SIM_UDID, bundle_id], capture_output=True)
    pid = lr.stdout.strip().split(":")[-1].strip()
    print(f"[launch] {name}: pid={pid}")

    time.sleep(3.0)
    alive = subprocess.run(["ps", "-p", pid], capture_output=True).returncode == 0
    print(f"[alive] {name} (pid={pid}): {alive}")
    if not alive:
        raise RuntimeError(f"{name} crashed within 3s after launch!")

    run(["xcrun", "simctl", "terminate", SIM_UDID, bundle_id], check=False)
    return {"name": name, "compile_ms": compile_ms, "link_ms": link_ms, "dyld_ok": dyld_ok, "alive": alive}


def main():
    WORK_DIR.mkdir(parents=True, exist_ok=True)
    compiler = build_compiler()
    results = []
    try:
        results.append(verify_obs_compile(compiler))
        results.append(verify_app(compiler, "PropShowcase", "PropShowcase", "com.rapidbuild.w10d.propshowcase",
                                  APP1_SWIFT, boot_sim=True))
        results.append(verify_app(compiler, "SwitchNilDemo", "SwitchNilDemo", "com.rapidbuild.w10d.switchnildemo",
                                  APP2_SWIFT, boot_sim=False))
    finally:
        subprocess.run(["xcrun", "simctl", "shutdown", SIM_UDID], capture_output=True)

    print("\n=== WAVE-10D SUMMARY ===")
    for r in results:
        print(f"  {r['name']}: compile={r['compile_ms']:.2f}ms link={r['link_ms']:.2f}ms dyld_ok={r['dyld_ok']} alive={r['alive']}")


if __name__ == "__main__":
    main()
