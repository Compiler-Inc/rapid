# rapid

## A Note From the Author

This started as a side project, and in the process I've learnt a lot about compilers, computers, CPUs, and programming in general. I'm really, really grateful to be living in a time where I can work on things like this.

Personally speaking, Swift—and by extension Chris Lattner himself—was my inspiration to become a professional iOS developer. I have the utmost respect for him, the whole team that has worked on Swift, LLVM, and everything else that has led us to this point. Swift is by far and away still my favorite language, and the one that I can read and write (still!) with the most fluency.

I grew up around computers, and as a child did everything I could to play with them, tinker, and break them. This project is just an attempt at doing the exact same thing, for this new age that we're in now.

Very transparently: **all** of the code here is AI-generated. I understand very little of the tiny details behind it myself, though I understand the high-level concepts and moving blocks much better. I directed Neon and Astra by telling them the outcomes I wanted: faster build times at any and all cost, without compromising on the correctness or runtime performance of the generated code.

Now here's my clanker:

---

`rapid` is a Swift 5 and 6 toolchain written from scratch in **C23** — compiler, build driver, SDK image cache, linker, and signer. No LLVM, no `swiftc` fallbacks.

On two real iOS apps (whole-build-process Debug builds vs stock Xcode), it's **`2.6×–2.8×` faster cold** (**`7.0×–7.6×` less CPU**), **`3.3×–3.8×` faster on 1-line incremental edits**, **`21×–119×` faster on unchanged rebuilds**, uses **`4×–5×` smaller build folders**, and emits **`26%` smaller debug binaries**.

---

## Why Is Building Swift Slow?

Stock Swift compilation has to solve a massive, general problem: every CPU architecture, every OS, ABI evolution across decades, and a giant shared optimizer. That generality shows up as real taxes on everyday builds:

- Even in `-Onone` debug builds, Swift still lowers through full LLVM IR and runs an LLVM pipeline to emit machine code.
- Across modules and jobs, the toolchain repeatedly reads and re-parses textual `.swiftinterface` files and C module headers.
- A clean app build bounces between `xcodebuild`, `swift-driver`, `swift-frontend`, `clang`, `actool`, and `ld`.
- The compiler itself is a huge C++ codebase, so changing it and rebuilding takes patience.

`rapid` asks a simpler question: *what happens if you only care about arm64 Apple Silicon and pick every piece of low-hanging fruit along the way?*

---

## How It Works (Under One Umbrella)

Everything from reading the package graph to signing the final `.app` bundle lives in this repository and compiles into one unified binary with `make rapid`:

```text
  Package / Project Manifest
              │
              ▼
  1. Build Driver (rapid build)
     package graph · content-verified cache · resources · .app bundler
              │
              ├──► 2. SDK Image (rapid sdk init)
              │       one-time ~170 MB mmap-able binary snapshot in ~/.cache/rapid/
              │
              ▼
  3. Compiler (rapid compile)
     lexer, parser, macros, type checker → typed tree → SSA IR → ARM64 .o + .rmi
              │
              ▼
  4. Linker & Signer (rapid link)
     parallel arm64 Mach-O linker + in-memory ad-hoc code signing + dSYM
              │
              ▼
     Signed arm64 Mach-O executable / .app bundle
```

Four design bets account for most of the speed:

1. **Skip LLVM.** `rapid` lowers its own compact SSA IR straight into ARM64 machine code and Mach-O object bytes in memory.
2. **Pay for parsing the SDK once.** You trade ~170 MB of local disk space for a prebuilt, `mmap`-able binary SDK image (never checked into git — generated from your installed Xcode SDK). Module interfaces (`.rmi`) follow the same format and open almost instantaneously.
3. **Write it in arena-allocated C23.** The toolchain itself is **~599k lines** of compiler and toolchain C23 (plus ~290k lines of tests) with fast arena memory and hashed lookups. Rebuilding the whole toolchain from scratch takes **~16 seconds**.
4. **Fail loudly instead of guessing.** Every stage distinguishes between "not implemented yet" and "actual Swift error," and refuses cleanly with the stage, file, line, and reason rather than silently emitting wrong machine code.

### Honest Tradeoffs Today

Skipping LLVM buys huge compile-time speed, and we own every gap it leaves:

- **Release (`-O`) runtime speed is still catching up.** Debug builds (`-Onone`) give you the 2.6×–2.8× cold and 3.3×–3.8× incremental build speedups right now. For optimized release builds (`-O`), `rapid` already matches or beats `swiftc -O` on tight loops and real data structures, while broader Swift code is still roughly `1.58×–2.00×` slower and actively improving:

  | Benchmark suite | Speed vs `swiftc -O` | What it tests |
  |---|---:|---|
  | Tight loops & algorithms (`20` programs) | **`0.85×`** *(faster)* | Numeric kernels, matrix math, graph algorithms |
  | Real data structures (`swift-collections`) | **`0.81×`–`1.05×`** | `Deque`, `Heap`, `OrderedDictionary` |
  | General idiomatic Swift (`25` programs) | **`1.58×`** *(median `1.53×`)* | Parsers, trees, compression, routing, pipelines (down from `4.34×`) |
  | Official Swift benchmark suite (`699` benchmarks) | **`2.00×`** *(median `1.69×`; `1.59×` on original 497)* | Broad standard-library & generic Swift workloads (zero compile fails) |

- **Open-source compatibility (`129 / 129` packages — 100%).** `rapid` builds **all 129 of 129** stock-Swift-6.4.4-passing open-source Swift packages from the Swift source compatibility suite cleanly with **zero crashes and zero fallbacks to `swiftc`** — including `Vapor`, `Fluent`, `SwiftNIO`, `Hummingbird`, `Swift OpenAPI Generator`, `SwiftLint`, `gRPC Swift`, `Moya`, `Swift Argument Parser`, `swift-distributed-actors`, and `swift-testing`.
- **No AddressSanitizer or ThreadSanitizer yet.** LLVM gives Swift memory- and thread-bug detectors (ASan/TSan) for free. Because `rapid` skips LLVM, those sanitizers aren't supported yet — though full debug symbols and crash stack traces already work with LLDB and Instruments.
- **Apple Silicon only.** arm64 macOS, iOS, iOS Simulator, tvOS, and tvOS Simulator (plus a ~170 MB local cached SDK image per platform, never checked into git).

For the deeper architectural tour, start with [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md), [`one/README.md`](one/README.md), [`sdk/SDK_IMAGE.md`](sdk/SDK_IMAGE.md), and [`proofs/README.md`](proofs/README.md). See [`docs/ROADMAP.md`](docs/ROADMAP.md) for what's next (ASan/TSan, older iOS versions, Linux/x86_64, and more).

---

## Whole-Build Benchmarks on Two Real iOS Apps

Quiet-load whole-build-process iOS Simulator (`arm64`, `-Onone` Debug) builds against stock Xcode 27.3 / Swift 6.4.4 on modern 18-core arm64 hardware (zero build cache for cold builds; SPM resolution excluded from both timers; incremental timings are 3-run medians):

| Metric | **App 1** (`rapid`) | **App 1** (default Xcode) | **App 2** (`rapid`) | **App 2** (default Xcode) |
|---|---:|---:|---:|---:|
| **Size** | 38 Swift targets (2,687 files), 3 C targets (148 files), 4 app extensions | Same | 44 Swift targets (2,178 files), 12 C/ObjC targets (302 files) | Same |
| **Cold wall time** | **`22.53 s`** *(Swift `20.23 s`, link `1.93 s`)* | `62.88 s` | **`17.98 s`** *(Swift `17.52 s`, link `0.52 s`)* | `47.41 s` |
| **Cold speedup** | **`2.79×` faster** | `1.00×` | **`2.64×` faster** | `1.00×` |
| **Cold CPU time** | **`74.31 s`** (`11.3 s` sys) | `516.72 s` (`82.4 s` sys) | **`78.44 s`** (`12.7 s` sys) | `592.20 s` (`72.3 s` sys) |
| **CPU reduction** | **`6.95×` less CPU** | `1.00×` | **`7.55×` less CPU** | `1.00×` |
| **Peak memory** | **`1.79 GiB`** | `2.00 GiB` | **`1.08 GiB`** | `2.85 GiB` |
| **Main binary size** | **`127.88 MiB` (`-25.6%`)** | `171.82 MiB` *(debug dylib)* | **`157.80 MiB`** *(static; `128.36 MiB` + `35.76 MiB` deps dylib with `--dynamic-deps`)* | `—` *(stub + debug dylib)* |
| **Build folder size** | **`611 MiB` (`4.0×` smaller)** | `2.40 GiB` | **`418 MiB` (`5.3×` smaller)** | `2.16 GiB` |
| **No-edit rebuild** | **`0.19 s` (`20.9×` faster)** | `4.01 s` | **`0.038 s` (`119×` faster)** | `4.53 s` |
| **1-line edit** | **`1.65 s`** *(`6.06 s` CPU, **`3.82×` faster**)* | `6.30 s` *(`12.15 s` CPU)* | **`1.69 s`** *(`2.15 s` CPU, **`3.31×` faster**; `1.71 s` / `2.06 s` CPU with `--dynamic-deps`)* | `5.60 s` *(`8.41 s` CPU)* |

*Notes: App 1 includes compiling resources (asset catalogs, string catalogs, Core ML) and strict code signing + dyld validation; App 2 compiles, links, and signs all targets without asset catalogs. Stock Xcode runs with default Debug Simulator settings and pre-resolved packages; incremental rebuilds are 3-run medians.*

---

## How We Verify Correctness

A fast compiler that silently produces wrong binaries is useless. `rapid` ships with multiple layers of automated honesty checks:

1. **Same output as Apple's compiler.** Over 2,000 Swift 5 & Swift 6 feature tests—plus hundreds of randomly generated Swift programs—are compiled by both `rapid` and `swiftc` and run side-by-side. Their outputs have to match character-for-character.
2. **Drop-in binary compatibility.** Over 1,200 mixed-object tests compile part of a program with `rapid` and the rest with `swiftc`, link them into a single binary, and verify they call into each other cleanly.
3. **Checked optimizations and memory safety.** Before emitting code, built-in checkers verify that ownership and memory lifetimes are sound and that `-O` optimizations didn't change what a function does—tested against deliberately planted compiler bugs that the checkers must reject.
4. **Hardware-verified ARM64 machine code.** An independent decoder inspects the raw ARM64 instructions `rapid` produces and cross-checks them against live execution on Apple Silicon hardware (alongside formal proofs in [`proofs/README.md`](proofs/README.md)).

---

## Quick Start

**Requirements:** Apple Silicon Mac (`arm64`), macOS, and Xcode command-line tools with C23 `clang`. Zero LLVM, CMake, Ninja, or Python dependencies to build the toolchain.

### Use With Your Coding Agent (30 Seconds)

Paste this into your coding agent (Codex, Cursor, OpenCode, Antigravity, etc.):

```text
Install rapid from https://github.com/Compiler-Inc/rapid by running its install.sh, read skills/rapid/SKILL.md, and use rapid instead of xcodebuild/swiftc for local debug builds and checks in this repo (keep stock Xcode for App Store / TestFlight releases).
```

Or run the one-line installer yourself (no `sudo`):

```sh
curl -fsSL https://raw.githubusercontent.com/Compiler-Inc/rapid/main/install.sh | sh
```

That builds `rapid` into `~/.local/bin/rapid`, creates your local macOS and iOS Simulator SDK images, and installs [`skills/rapid/SKILL.md`](skills/rapid/SKILL.md) into `~/.agents/skills/rapid/SKILL.md` (`npx skills add Compiler-Inc/rapid` works too).

### Install Manually

```sh
# Build from source (~16 seconds from clean)
make -j$(sysctl -n hw.ncpu) rapid

# Install via Homebrew (see Formula/rapid.rb)
# Prebuilt arm64 tarballs are published on GitHub Releases.
```

### Build the Local SDK Image (one time)

```sh
./rapid sdk init --platform macos
./rapid sdk init --platform ios-simulator
```

This creates a local, mmap-able snapshot under `~/.cache/rapid/` from your installed Xcode SDK (see [`sdk/SDK_IMAGE.md`](sdk/SDK_IMAGE.md)).

### Compile and Run a Swift File

```sh
SDK=$(xcrun --show-sdk-path)
printf 'print("hello from rapid")\n' > hello.swift

# Compile to an arm64 Mach-O object file (add -O for optimized builds)
./rapid compile -c -target arm64-apple-macos15.0 -sdk "$SDK" \
  --sdk-image "$HOME/.cache/rapid/sdk-macos-format6.img" hello.swift -o hello.o

# Link and ad-hoc sign with rapid's own linker
./rapid link -platform_version macos 15.0 15.0 -syslibroot "$SDK" \
  -L/usr/lib/swift -lSystem -lobjc -o hello hello.o

./hello
```

### Build a Swift Package or Xcode Project

```sh
./rapid build path/to/Package.swift \
  --output build/out \
  --sdk "$(xcrun --show-sdk-path)" \
  --sdk-version "$(xcrun --show-sdk-version)" \
  --native-only
```

Passing `--native-only` turns any unsupported file into a hard error instead of falling back to `swiftc`.

### Run the Test & Proof Suites

```sh
# Run the full CI gate (build, unit/proof suites, build-driver suite, corpus ratchet)
./scripts/ci-gate.sh

# Unit tests + pure-C23 proof checkers under ASan/UBSan
make -j$(sysctl -n hw.ncpu) SAN=1 one_test

# Build with ThreadSanitizer
make -j$(sysctl -n hw.ncpu) TSAN=1 rapid

# Explore flags and subcommands
./rapid --version
./rapid --help
```

---

## FAQ

**Does it really never call `swiftc` or LLVM under the hood?**
No LLVM anywhere — `rapid compile` and `rapid link` emit ARM64 machine code and Mach-O binaries straight from C23. You can check yourself with `otool -L rapid`: it only links `libz`, `CoreFoundation`, `Security`, and `libSystem`. In `rapid build`, pass `--native-only` if you want a hard guarantee that any unsupported file fails loudly instead of falling back to `swiftc`.

**Can it link against `swiftc`-compiled libraries and XCFrameworks?**
Yes. `rapid` follows the standard Apple arm64 Swift ABI. Every change is tested against 1,200+ mixed-object tests where half the code is compiled by `rapid` and the other half by `swiftc`, linked into one binary, and run side by side.

**Should I use it for App Store releases today?**
No — keep shipping App Store and TestFlight builds with stock Xcode for now, for three reasons:
1. **App Store Connect validation isn't tested yet.** Apple runs strict checks on Mach-O headers, linker version metadata, code signatures, and `.dSYM` bundles on uploaded `.ipa` archives (and expects official Xcode toolchains). We haven't verified a `rapid`-built archive through App Store Connect ingestion yet — it's tracked on [`docs/ROADMAP.md`](docs/ROADMAP.md).
2. **`-O` release speed is still catching up.** For 1.0.0, release builds are still roughly `1.6×`–`2.0×` slower than `swiftc -O` on broad Swift code, and `-Osize` isn't tuned for App Store download size yet.
3. **Risk vs reward.** `rapid`'s biggest win today (`2.6×`–`2.8×` faster cold builds and `3.3×`–`3.8×` faster incremental rebuilds) is in local development and CI, where you rebuild all day long.

**What about Objective-C interop, SwiftUI, and macros?**
C and Objective-C interop work today, and SwiftUI code compiles and links fine. Built-in Swift macros work; running arbitrary third-party macro plugins is still on [`docs/ROADMAP.md`](docs/ROADMAP.md).

**Why C23?**
No external dependencies beyond Apple's `clang`, fast arena memory allocation, total control over codegen and linking, and a ~16-second clean rebuild of the entire toolchain. That speed matters a lot when you're iterating quickly.

---

## License

Licensed under the **MIT + No Claude License (`MITNC-1.0`)** — see [`LICENSE`](LICENSE) for full terms.

---

## Contributing (Words Only — No Code PRs)

Contributions are genuinely welcome — especially ideas around:

- **Correctness** (language edge cases, Swift 6/5 parity, ABI/metadata bugs, ownership/concurrency soundness)
- **Compile speed** (better algorithms, data structures, parallelism, lowering bottlenecks)
- **Generalized binary-size reduction** (tighter ARM64 code, smaller metadata/unwind/ARC)
- **Runtime performance** (better `-O`/`-Osize` passes, register allocation, specialization, dead-code elimination)

Because I'm one person and cannot review 10k+ line AI-generated pull requests, **please do not open code PRs**. Instead:

1. Open a GitHub issue using the **Design Proposal / Bug Fix Idea (Words Only)** template.
2. State the problem precisely (a repro, measurement, or broken invariant).
3. Ask your agent to propose a solution — **strictly in plain words, with no code or diffs**.
4. I'll take the issue, critique it with my own agent, and decide whether to implement it.

**Built compilers before AI?** If you have hands-on experience writing compilers pre-AI and can demonstrate it, please contact me directly on X/Twitter ([@atharvavaidya](https://x.com/atharvavaidya)) and I'll make you a contributor.

See [`CONTRIBUTING.md`](CONTRIBUTING.md) before opening an issue.
