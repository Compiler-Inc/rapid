# Architecture

`rapid` is a single-umbrella Swift 6 and Swift 5 toolchain written in **C23** (`-std=c23 -O2 -Wall -Wextra -Werror`) for arm64 Apple platforms (macOS, iOS, iOS Simulator, tvOS, and tvOS Simulator). Every layer from project/package graph to signed Mach-O bundle lives in this repository and builds into one unified binary via `make rapid` (and `make all` for the companion standalone tools).

## End-to-End Pipeline

```text
  Package.swift / Xcode project
              │
              ▼
  ┌─────────────────────────────────────────────────────────────────────┐
  │ 1. Build Driver  (tools/rapidc-build)                               │
  │    • tools/pkg_graph.c      parse manifest & topological target DAG │
  │    • tools/build_cache.c    content-hashed verified artifact cache  │
  │    • tools/asset_compile.c  asset & string catalogs                 │
  │    • tools/app_bundle.c     .app bundle scaffolding & Info.plist    │
  │    • tools/dsym_emit.c      dSYM companion emission                 │
  └───────────┬─────────────────────────────────────────────────────────┘
              │
              ├──► ┌────────────────────────────────────────────────────┐
              │    │ 2. Binary SDK Image  (sdk/, tools/sdk_*)           │
              │    │    • tools/sdk_extract.c      parallel extraction  │
              │    │    • tools/sdk_image_build.c  index & pack (~170MB)│
              │    │    • sdk/sdk_image*.c         zero-parse mmap read │
              │    └────────────────────────────────────────────────────┘
              │
              ▼
  ┌─────────────────────────────────────────────────────────────────────┐
  │ 3. Compiler  (compiler/rapidc_v6)                                   │
  │    Frontend (compiler/)                                             │
  │    • arena.c, lexer.c, parser.c, ast.c                              │
  │    • macro_expand.c, desugar_*.c, conf_synth*.c                     │
  │    • typecheck*.c           constraint-based Swift 6/5 type checker │
  │                                                                     │
  │    Unified Pipeline (one/)                                          │
  │    • dcl_*.c, c_*.c         declaration graph & Clang/ObjC importer │
  │    • ck_*.c, own_*.c, race_*.c  semantic, lifetime, concurrency     │
  │    • tq_*.c, tb_*.c, tt_*.c verified typed tree (.tt)               │
  │    • tl_*.c, abi_*.c, sym_*.c  ABI layout & Swift 6.4.4 mangling    │
  │    • lw_*.c, cbody_*.c, ir_*.c verified SSA IR (.ir)                │
  │    • em_*.c, rec_*.c        direct ARM64 machine code & Mach-O .o   │
  │    • gate*.c, module_image_write.c  object gates & .rmi images      │
  └───────────┬─────────────────────────────────────────────────────────┘
              │  arm64 .o files + .rmi module images
              ▼
  ┌─────────────────────────────────────────────────────────────────────┐
  │ 4. Linker & Signer  (linker/rapid-ld)                               │
  │    • linker/rapid_ld.c      64-way hash-sharded parallel Mach-O ld  │
  │    • linker/tbd_parse.c     .tbd stubs & RSM2 SDK symbol maps       │
  │    • linker/macho_archive.c BSD archives, FAT slices, XCFrameworks  │
  │    • linker/codesign.c      in-memory CommonCrypto ad-hoc signing   │
  └───────────┬─────────────────────────────────────────────────────────┘
              │
              ▼
     Signed arm64 MH_EXECUTE / MH_DYLIB / .app bundle
```

## Tradeoffs: Stock Apple Toolchain vs. `rapid`

| Dimension | Apple `swiftc` + LLVM + Xcode | `rapid` |
|---|---|---|
| Target matrix | Multi-arch (arm64/arm64e/x86_64), many OSes | arm64 Apple platforms (macOS, iOS, iOS Simulator, tvOS, tvOS Simulator) |
| Backend | Full LLVM IR + pass pipeline even at `-Onone` | Direct SSA IR → ARM64 Mach-O emitter in C23 |
| SDK & module loading | Textual `.swiftinterface` + Clang `.pcm` rebuilt per job | One-time `mmap`-able binary SDK image (~170 MB) + `.rmi` module images |
| Language implementation | Large C++ codebase + LLVM | ~599k LOC of C23 with arena allocation (~16s clean rebuild) |
| Linking & signing | `ld` + external `codesign` pass | Parallel 64-way sharded `rapid link` (`linker/rapid-ld`) + in-memory `CommonCrypto` signer |
| Unsupported features | Full Swift coverage | Strict refusal (`one_refuse`) — never guesses or miscompiles |
| `-O` / `-Osize` & code size | Mature LLVM optimizer, compact binaries | Debug binaries 17%–26% smaller; `-O` matches/beats `swiftc -O` on tight loops & data structures (`0.81×`–`1.05×`), `1.58×`–`2.00×` on broader Swift and actively improving |

## Subsystem Notes

### 1. Build Driver (`rapid build` / `tools/rapidc-build`)

The build driver coordinates target scheduling, caching, resource processing, linking, and packaging in one C23 binary (`tools/rapidc_build.c`, `tools/rapidc_build.h`). Every cached module is fingerprinted by content in `tools/build_cache.c` so unchanged targets are restored cleanly without re-running compilation. Pass `--native-only` to turn any unsupported file into a hard error instead of falling back to `swiftc`, and `--dynamic-deps` to keep third-party dependencies in a reusable dynamic library during iteration.

### 2. Binary SDK Image (`rapid sdk init` / `sdk/`, `tools/sdk_*`)

Instead of having every compiler invocation re-parse tens of megabytes of system `.swiftinterface` files and Clang/ObjC headers, `rapid sdk init` invokes `tools/sdk_extract` to extract SDK declarations, symbols, layouts, and foreign C/ObjC facts once (see `sdk/SDK_IMAGE.md`), and `tools/sdk_image_build` packs them into a single indexed binary image (`sdk/sdk_image.h`) that `rapid compile` `mmap`s directly for O(1) lookups. `tools/sdk_image_compare` guards image rebuilds against accidental declaration regressions.

### 3. Compiler (`rapid compile` / `compiler/` + `one/`)

- **`compiler/`** owns the C23 arena allocator, lexer, recursive-descent/Pratt parser, macro expansion hooks, desugaring, conformance synthesis, constraint-based Swift 6/5 type checker, and the compiler CLI driver.
- **`one/`** is the sole code-generation path (`one/pipe.h`). Header files define strict stage contracts (`ty.h`, `dcl.h`, `tq.h`, `tt.h`, `tl.h`, `ir.h`, `lw.h`, `em.h`, `gate.h`). Every stage verifies its invariants before handing off to the next: typed trees (`tt_verify`), SSA IR and definitive-init/move rules (`ir_*`), and emitted objects (`gate*.c`). Weak stubs (`*_stubs.c`) let the compiler link cleanly as handlers are completed without touching stub files.
- **Module images (`.rmi`):** Compiled modules serialize typed declarations, ABI summaries, and conformances into compact binary `.rmi` images (`one/module_image_write.c`) so downstream modules avoid re-checking dependencies.

### 4. Linker & Signer (`rapid link` / `linker/rapid-ld`)

`linker/rapid_ld.c` links arm64 `MH_EXECUTE` and `MH_DYLIB` images in parallel:

- Parallel `mmap` input parsing and 64-way hash-sharded symbol table merging with deterministic winner rules.
- Instant SDK symbol resolution via prebuilt RSM2 hash-table symbol maps (`tbd_parse.c`) alongside BSD archive and XCFramework slicing (`macho_archive.c`).
- Fused parallel section copy and arm64 relocation application, page-bucketed chained fixups, and parallel chunked `LC_UUID` / CodeDirectory SHA-256 hashing (`codesign.c`).
- Zero thread-spawn overhead on small links (`<= 16` inputs or `<= 1 MB` data) and deterministic output across thread counts.

### Verification & Proof Checkers (`proofs/`, `tests/`)

- **Differential feature corpus (`tests/features/`):** Compares `rapid` output and behavior against stock `swiftc 6.4.4`.
- **Mixed-object ABI tests (`tools/mixed_swiftc.c`):** Links `rapid`-compiled objects side-by-side with stock `swiftc` objects in the same binary.
- **Four pure-C23 formal proof checkers wired into `one_test`:**
  - `tests/one/proof_ownership/` — IR ownership and move/reinitialization invariants.
  - `tests/one/proof_ir_opt/` — translation validation and soundness checks for `-O`/`-Osize` passes.
  - `tests/one/proof_build_cache/` — build-cache dependency soundness and invalidation.
  - `tests/one/proof_machine/` — independently decodes emitted ARM64 instructions from `one/em_*.c`, verifies frame/ABI/block-cut equivalence and planted-bug refusal, and cross-checks instruction words against live Apple Silicon execution.
- **Lean 4 specifications (`proofs/`):** Formal specifications of core compiler invariants.

## Current Focus Areas

1. **Closing the remaining `-O` runtime gap:** `rapid -O` already matches or beats `swiftc -O` on tight loops (`0.85×`) and core data structures (`0.81×`–`1.05×`), and is down to `1.58×` geomean on general idiomatic Swift and `2.00×` on the 699-benchmark official Swift suite. Pushing broader Swift workloads below `1.00×` is the top post-1.0.0 priority.
2. **Whole-build & incremental compile speed:** Continuing to trim cold compilation, module-loading, and link latency across multi-target iOS apps, and scaling thread scheduling across all host cores.
3. **App Store Connect & TestFlight readiness:** End-to-end validation of Mach-O headers, linker metadata, code signatures, `.dSYM` bundles, and `-Osize` archives for store ingestion.
4. **Sanitizers & platform expansion:** Adding ASan/TSan hooks (linking Xcode's existing `libclang_rt.asan`/`tsan` runtimes), older iOS/macOS deployment targets, and broader Apple/Linux platform support.
