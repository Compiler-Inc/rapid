#!/usr/bin/env python3
"""
test_wave6c.py — End-to-end Wave-6C test suite (builds, links with rapid-ld,
validates with dyld_info, launches & screenshots on iPhone 18 Pro Max).

Runs on an Apple Silicon host under $RAPID_WORK_DIR (default ~/.cache/rapid/w6c).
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
WORK_DIR = Path(os.environ.get("RAPID_WORK_DIR", os.path.expanduser("~/.cache/rapid/w6c")))
RAPID_LD = BASE_DIR / "rapid-ld" / "rapid-ld"
SYMMAP = BASE_DIR / "rapid-ld" / "ios_sim_symmap.bin"
SRC_DIR = BASE_DIR / "rapidc_v6" / "src"

SIM_UDID = "575E08F8-4153-4858-B8A3-B12A079C20CF"  # iPhone 18 Pro Max

APP1_SWIFT = r'''
import SwiftUI

struct StatusBadge: View {
    let title: String
    let index: Int
    @Binding var isEnabled: Bool

    var body: some View {
        HStack(spacing: 12) {
            ZStack {
                Circle()
                    .fill(.blue)
                    .frame(width: 34, height: 34)
                Text(index, format: .number)
                    .font(.headline)
                    .bold()
                    .foregroundStyle(.white)
            }
            VStack(alignment: .leading, spacing: 2) {
                Text(title)
                    .font(.headline)
                    .foregroundStyle(.primary)
                Text(isEnabled ? "Active" : "Paused")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
            Spacer()
            Button(isEnabled ? "Pause" : "Start") {
                isEnabled.toggle()
            }
            .buttonStyle(.borderedProminent)
        }
        .padding(12)
        .background(.white)
        .cornerRadius(14)
        .shadow(color: .black.opacity(0.10), radius: 6, x: 0, y: 3)
    }
}

struct DashboardView: View {
    @Environment(\.colorScheme) var colorScheme
    @State var isEnabled: Bool = true
    @State var taps: Int = 0

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 16) {
                    RoundedRectangle(cornerRadius: 18)
                        .fill(.indigo)
                        .frame(height: 120)
                        .shadow(color: .indigo.opacity(0.35), radius: 10, x: 0, y: 5)
                        .overlay(alignment: .bottomLeading) {
                            VStack(alignment: .leading, spacing: 4) {
                                Label("SwiftUI DSL", systemImage: "sparkles")
                                    .font(.title2)
                                    .foregroundStyle(.white)
                                Text(colorScheme == .dark ? "Dark Mode" : "Light Mode")
                                    .font(.subheadline)
                                    .foregroundStyle(.white.opacity(0.85))
                            }
                            .padding(16)
                        }

                    HStack(spacing: 10) {
                        Capsule()
                            .fill(.teal)
                            .frame(width: 96, height: 28)
                            .overlay(alignment: .center) {
                                Text("Native")
                                    .font(.caption)
                                    .bold()
                                    .foregroundStyle(.white)
                            }
                        Capsule()
                            .fill(.orange)
                            .frame(width: 96, height: 28)
                            .overlay(alignment: .center) {
                                Text("arm64")
                                    .font(.caption)
                                    .bold()
                                    .foregroundStyle(.white)
                            }
                        Spacer()
                        ProgressView()
                    }

                    VStack(alignment: .leading, spacing: 10) {
                        Toggle("Live Updates", isOn: $isEnabled)
                            .font(.headline)
                        ProgressView(value: 0.72, total: 1.0)
                    }
                    .padding(14)
                    .background(.gray.opacity(0.12))
                    .clipShape(RoundedRectangle(cornerRadius: 14))

                    HStack {
                        Label("Taps", systemImage: "hand.tap.fill")
                            .font(.headline)
                        Spacer()
                        Text(taps, format: .number)
                            .font(.title2.monospacedDigit())
                            .foregroundStyle(.blue)
                        Button("Tap +1") {
                            taps += 1
                        }
                        .buttonStyle(.borderedProminent)
                    }
                    .padding(14)
                    .background(.white)
                    .cornerRadius(14)
                    .shadow(color: .black.opacity(0.08), radius: 5, x: 0, y: 2)

                    Divider()

                    VStack(alignment: .leading, spacing: 10) {
                        Text("ForEach Items (@Binding)")
                            .font(.headline)
                            .foregroundStyle(.secondary)
                        ForEach(0..<3) { idx in
                            StatusBadge(title: "Component", index: idx, isEnabled: $isEnabled)
                        }
                    }
                }
                .padding(16)
            }
            .navigationTitle("Wave 6C DSL")
        }
    }
}

@main
struct DslDemoApp: App {
    var body: some Scene {
        WindowGroup {
            DashboardView()
        }
    }
}
'''

APP2_SWIFT = r'''
import SwiftUI

struct ListHomeView: View {
    @State var enabled: Bool = true

    var body: some View {
        NavigationStack {
            List {
                Toggle("Sync Enabled", isOn: $enabled)
                ForEach(0..<4) { i in
                    HStack {
                        Label("Row", systemImage: "star.fill")
                        Spacer()
                        Text(i, format: .number)
                            .foregroundStyle(.secondary)
                    }
                }
                ProgressView()
            }
            .navigationTitle("List & ForEach")
        }
    }
}

@main
struct ListDemoApp: App {
    var body: some Scene {
        WindowGroup {
            ListHomeView()
        }
    }
}
'''

APP3_SWIFT = r'''
import SwiftUI

struct ShapesView: View {
    @State var count: Int = 0

    var body: some View {
        VStack(spacing: 20) {
            ZStack {
                Color.teal
                    .frame(width: 220, height: 90)
                    .clipShape(Capsule())
                    .shadow(color: .black.opacity(0.2), radius: 6, x: 0, y: 3)
                Text("Capsule Color")
                    .font(.headline)
                    .foregroundStyle(.white)
            }
            HStack(spacing: 16) {
                Circle()
                    .fill(.orange)
                    .frame(width: 64, height: 64)
                RoundedRectangle(cornerRadius: 12)
                    .fill(.purple)
                    .frame(width: 120, height: 64)
                    .opacity(0.9)
            }
            Button {
                count += 1
            } label: {
                Label("Count Up", systemImage: "plus.circle.fill")
                    .font(.headline)
                    .padding(12)
                    .background(.blue)
                    .foregroundStyle(.white)
                    .cornerRadius(12)
            }
            Text(count, format: .number)
                .font(.largeTitle.monospacedDigit())
        }
        .padding(24)
    }
}

@main
struct ShapesDemoApp: App {
    var body: some Scene {
        WindowGroup {
            ShapesView()
        }
    }
}
'''


def run(cmd, check=True, **kw):
    print("+", " ".join(str(c) for c in cmd))
    return subprocess.run([str(c) for c in cmd], check=check, text=True, **kw)


def build_compiler():
    out = WORK_DIR / "test_wave6c"
    cmd = [
        "clang", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        "-I", WORK_DIR / "swiftui",
        "-I", SRC_DIR,
        SRC_DIR / "arena.c",
        SRC_DIR / "ast.c",
        SRC_DIR / "lexer.c",
        SRC_DIR / "parser.c",
        WORK_DIR / "swiftui" / "swiftui_dsl.c",
        WORK_DIR / "tests" / "test_wave6c.c",
        "-o", out,
    ]
    run(cmd)
    run([out, "--unit"])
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


def verify_app(compiler, name, mod_name, bundle_id, swift_src, take_screenshot=False, boot_sim=True):
    swift_path = WORK_DIR / f"{name}.swift"
    obj_path = WORK_DIR / f"{name}.o"
    exe_path = WORK_DIR / f"{name}.bin"
    app_dir = WORK_DIR / f"{name}.app"
    swift_path.write_text(swift_src)

    t0 = time.monotonic()
    r = subprocess.run([str(compiler), "-m", mod_name, "-o", str(obj_path), str(swift_path)],
                       capture_output=True, text=True)
    compile_ms = (time.monotonic() - t0) * 1000.0
    if r.stdout.strip(): print(r.stdout.strip())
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
    ])
    link_ms = (time.monotonic() - t1) * 1000.0

    # Verify with dyld_info
    di = subprocess.run(["xcrun", "dyld_info", "-validate_only", str(exe_path)], capture_output=True, text=True)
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

    if take_screenshot:
        shot = WORK_DIR / "swiftui_dsl_demo.png"
        run(["xcrun", "simctl", "io", SIM_UDID, "screenshot", shot])
        print(f"[screenshot] saved {shot} ({shot.stat().st_size} bytes)")

    run(["xcrun", "simctl", "terminate", SIM_UDID, bundle_id], check=False)
    return {"name": name, "compile_ms": compile_ms, "link_ms": link_ms, "dyld_ok": dyld_ok, "alive": alive}


def main():
    WORK_DIR.mkdir(parents=True, exist_ok=True)
    compiler = build_compiler()
    results = []
    try:
        results.append(verify_app(compiler, "DslDemo", "DslDemo", "com.rapidbuild.w6c.dsldemo",
                                  APP1_SWIFT, take_screenshot=True, boot_sim=True))
        results.append(verify_app(compiler, "ListDemo", "ListDemo", "com.rapidbuild.w6c.listdemo",
                                  APP2_SWIFT, take_screenshot=False, boot_sim=False))
        results.append(verify_app(compiler, "ShapesDemo", "ShapesDemo", "com.rapidbuild.w6c.shapesdemo",
                                  APP3_SWIFT, take_screenshot=False, boot_sim=False))
    finally:
        subprocess.run(["xcrun", "simctl", "shutdown", SIM_UDID], capture_output=True)

    print("\n=== SUMMARY ===")
    for r in results:
        print(f"  {r['name']}: compile={r['compile_ms']:.2f}ms link={r['link_ms']:.2f}ms dyld_ok={r['dyld_ok']} alive={r['alive']}")


if __name__ == "__main__":
    main()
