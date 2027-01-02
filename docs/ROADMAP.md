# Roadmap

What shipped in **1.0.0**, and where `rapid` goes next.

---

## Shipped in 1.0.0

- **100% open-source suite coverage (`129 / 129`).** Every Swift 6.4.4-passing repository in the Swift source compatibility suite builds cleanly with zero crashes and zero fallbacks to `swiftc`.
- **Core `-O` performance baseline (`~2×` target).** `0.85×` on tight loops, `0.81×`–`1.05×` on `swift-collections`, `1.58×` geomean on general idiomatic Swift, and `2.00×` geomean (`1.69×` median; `1.59×` on the original 497 baseline) on the official Swift benchmark suite.
- **Whole-build caching & dynamic dependency iteration.** Content-verified incremental builds (`rapid build`) and `--dynamic-deps` support for fast edit-compile-link loops.
- **Release hardening & CI gate.** Automated `scripts/ci-gate.sh` verification, differential fuzzing, ownership/optimizer/machine-code/build-cache verifiers, and clean release packaging.

---

## Next — Right After 1.0.0

- **Push `-O` runtime speed from `~2×` to `< 1.00×`.** Close the remaining release-mode gap vs `swiftc -O` on broad idiomatic Swift and the official Swift benchmark suite.
- **App Store Connect & TestFlight validation.** Verify Mach-O load commands, linker version metadata, code signatures, `.dSYM` bundles, and `-Osize` archives end-to-end through App Store Connect ingestion.
- **Compile-time speed loop.** Profile and cut remaining hotspots in parsing, type checking, IR lowering, and linking to push clean builds even further ahead of stock Swift.
- **AddressSanitizer & ThreadSanitizer (`-sanitize=address`, `-sanitize=thread`).** Emit sanitizer hooks directly from `rapid`'s IR and ARM64 emitter and link Apple's existing `libclang_rt.asan` / `libclang_rt.tsan` runtimes from Xcode — no LLVM dependency required.
- **Older iOS & macOS deployment targets.** Full compatibility for apps targeting older OS versions (for example iOS 15–17 and macOS 13–14), including back-deployed standard library APIs, weak-linked symbols, and availability checks.

---

## Platform Expansion

- **More Apple platforms.** Add `watchOS`, `visionOS`, and `Mac Catalyst` alongside `macOS`, `iOS`, `iOS Simulator`, `tvOS`, and `tvOS Simulator`.
- **Linux (`arm64`, then `x86_64`).** ELF object emission, ELF linker support, and prebuilt Linux Swift SDK images for server-side Swift.
- **x86_64 & Windows.** An `x86_64` code generator and Windows/COFF linking.

---

## Tooling & Developer Experience

- **Full Swift macro plugin support.** Run arbitrary third-party Swift macro plugins seamlessly inside `rapid build`.
- **IDE & Xcode toolchain integration.** Drop-in toolchain switching, fast incremental builds, and editor/LSP support.
- **Smaller release binaries & richer debugging.** Tighter `-Osize` codegen and deeper LLDB expression-evaluation fidelity.
- **Broader formal verification.** Expand machine-checked proofs for optimization passes and ARM64 lowering (see [`proofs/README.md`](../proofs/README.md)).
