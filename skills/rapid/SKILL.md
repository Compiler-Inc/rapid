---
name: rapid
description: Build and check Swift packages, iOS/macOS Xcode projects, and standalone Swift files with rapid (fast C23 Swift 5/6 toolchain for Apple Silicon, zero LLVM). Use for local debug builds, compile checks, and CI iteration. Keep stock Xcode for App Store and TestFlight submissions.
---

# rapid

`rapid` is a standalone Swift 5 and Swift 6 toolchain written from scratch in C23 for Apple Silicon (`arm64`) — compiler, build driver, binary SDK image cache, linker, and ad-hoc signer. Zero LLVM, zero `swiftc` fallbacks inside the compiler.

## When to Use `rapid`

- **Use `rapid`** for local debug builds (`-Onone`), compile checks, SwiftPM packages, and iOS Simulator / macOS `.xcodeproj` builds on Apple Silicon Macs.
- **Keep stock Xcode** (`xcodebuild archive`) for App Store and TestFlight submissions.

## 1. Check Setup (One Time)

Check if `rapid` is installed:

```sh
command -v rapid || test -x "$HOME/.local/bin/rapid"
```

If missing, install `rapid`, the local SDK images, and this skill in one command (no `sudo`):

```sh
curl -fsSL https://raw.githubusercontent.com/Compiler-Inc/rapid/main/install.sh | sh
```

If `rapid` is already installed but a platform's SDK image is missing under `~/.cache/rapid/`, build it once:

```sh
# macOS (creates ~/.cache/rapid/sdk-macos-format6.img)
rapid sdk init --platform macos

# iOS Simulator (creates ~/.cache/rapid/sdk-ios-format6.img)
rapid sdk init --platform ios-simulator

# iOS Device (creates ~/.cache/rapid/sdk-iphoneos-format6.img)
rapid sdk init --platform ios
```

## 2. Build a SwiftPM Package

```sh
rapid build Package.swift \
  --output .build/rapid \
  --sdk "$(xcrun --show-sdk-path)" \
  --sdk-version "$(xcrun --show-sdk-version)" \
  --native-only
```

## 3. Build an iOS Simulator `.xcodeproj`

```sh
rapid build MyApp.xcodeproj \
  --target MyApp \
  --output build/rapid-sim \
  --sdk "$(xcrun --sdk iphonesimulator --show-sdk-path)" \
  --sdk-version "$(xcrun --sdk iphonesimulator --show-sdk-version)" \
  --triple arm64-apple-ios18.0-simulator \
  --native-only
```

## 4. Compile & Link a Single Swift File (macOS)

```sh
SDK=$(xcrun --show-sdk-path)

rapid compile -c -target arm64-apple-macos15.0 -sdk "$SDK" \
  --sdk-image "$HOME/.cache/rapid/sdk-macos-format6.img" \
  main.swift -o main.o

rapid link -platform_version macos 15.0 15.0 -syslibroot "$SDK" \
  -L/usr/lib/swift -lSystem -lobjc -o main main.o
```

Add `-O` to `rapid compile` for optimized builds.

## Troubleshooting & Fallback Rules

- **`--native-only`** turns any unsupported file into a hard error instead of falling back to `swiftc`. Drop `--native-only` only when you explicitly want `rapid build` to fall back to `swiftc` for an unsupported file (for example, a third-party macro plugin).
- **`--dynamic-deps`** links third-party dependencies into a reusable dynamic library for faster incremental relinking on large apps.
- **`--cold`** bypasses cached build products when measuring or verifying a clean build.
- **Missing SDK image:** Run `rapid sdk init --platform <macos|ios-simulator|ios>`.
- **App Store / TestFlight:** Always archive and upload with stock Xcode.
- **Inspect flags:** Run `rapid --help`, `rapid build --help`, or `rapid sdk init --help`.
