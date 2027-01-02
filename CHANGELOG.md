# Changelog

All notable changes to `rapid` are recorded here.

## [Unreleased]

### Added
- **End-to-end CI gate (`scripts/ci-gate.sh`):** Builds all toolchain binaries, runs unit tests and all four pure-C23 proof suites, runs the build-driver test suite, and enforces a zero-regression ratchet against `scripts/corpus-known-refusals.txt`.
- **Whole-build incremental caching & `--dynamic-deps`:** Content-verified rebuilds (`rapid build`) and reusable dynamic dependency linking for fast incremental iteration.

### Fixed
- Real-world compiler regressions across generic witness accessor patching, enumerated keypath destructuring, reentrant property-wrapper inference, and weak optional chaining reads.
- macOS 15 SDK portability fixes for `codesign.c` dynamic symbol lookup and `posix_spawn_file_actions_addchdir` fallbacks.
- Host-scaled concurrency defaults and critical-path-weighted thread allocation in the build driver (pending merge).

## [1.0.0] - 2027-01-01

First public release of `rapid` — a standalone Swift 6 and Swift 5 toolchain written from scratch in C23 for Apple Silicon (`arm64`), with zero LLVM dependency and zero `swiftc` fallbacks inside the compiler.

### Highlights

- **Unified toolchain binary (`rapid`):**
  - `rapid compile` — lexer, parser, macro expansion, type checker, SSA IR, `-O` / `-Osize` / `-Onone` optimizer, ARM64 machine-code emitter, and `.rmi` module interface writer.
  - `rapid build` — SwiftPM and `.xcodeproj` build driver with content-verified caching, resources, `.app` bundling, and `--native-only` strict mode.
  - `rapid link` — parallel arm64 Mach-O linker with in-memory ad-hoc code signing and DWARF 5 / `.dSYM` generation.
  - `rapid sdk init` — one-time prebuilt, mmap-able binary SDK image builder cached under `~/.cache/rapid/`.
- **100% open-source compatibility (`129 / 129`):** Builds every stock-Swift-6.4.4-passing package in `swift-source-compat-suite` cleanly with zero crashes and zero fallbacks to `swiftc`, including `swift-distributed-actors`, `swift-testing`, `Vapor`, `Fluent`, `SwiftNIO`, `Hummingbird`, `SwiftLint`, and `gRPC Swift`.
- **Whole-build debug wins:** `2.6×` to `2.8×` faster cold builds (`7.0×` to `7.6×` less CPU), `3.3×` to `3.8×` faster 1-line incremental edits, `21×` to `119×` faster unchanged rebuilds, `4×` to `5×` smaller build folders, and up to `26%` smaller debug binaries on two real production iOS apps compared with stock Xcode 27.3 / Swift 6.4.4.
- **Release (`-O`) performance baseline:** `0.85×` geomean on tight loops (`bench_general`), `0.81×`–`1.05×` on `swift-collections`, `1.58×` geomean (`1.53×` median) across 25 general idiomatic Swift programs, and `2.00×` geomean (`1.69×` median; `1.59×` on the original 497 baseline) across 699 official Swift benchmarks with zero compile failures.
- **ABI-compatible with `swiftc`:** Verified with 1,200+ mixed-object tests linking `rapid` and `swiftc` outputs into the same binary.
- **Built-in verification:** Over 2,000 Swift 5/6 parity tests, differential fuzzing, ownership and `-O` translation validators, and independent ARM64 instruction decoding verified on Apple Silicon hardware.
- **Platform support:** `arm64` macOS, iOS, iOS Simulator, tvOS, and tvOS Simulator.

### Known Limits in 1.0.0

- **Apple Silicon only** (`watchOS`, `visionOS`, Mac Catalyst, Linux, and `x86_64` are tracked on [`docs/ROADMAP.md`](docs/ROADMAP.md)).
- **Release (`-O`) speed:** Matches or beats `swiftc -O` on tight loops and core data structures; pushing broader Swift workloads from `~2×` to `< 1.00×` continues in post-1.0.0 releases.
- **No ASan/TSan yet:** Debug symbols and crash stack traces work with LLDB and Instruments; sanitizer instrumentation is planned post-1.0.0.
- **Third-party macro plugins:** Built-in macros work; arbitrary external macro plugins are planned post-1.0.0.
- **App Store submissions:** Keep using stock Xcode for App Store / TestFlight submissions for now.
