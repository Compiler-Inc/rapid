# Architecture

`rapidc` is a single-umbrella Swift 6 and Swift 5 toolchain written in **C23** (`-std=c23 -O2 -Wall -Wextra -Werror`) for arm64 Apple platforms (macOS and iOS Simulator). Every layer from project/package graph to signed Mach-O bundle lives in this repository and builds via `make all`.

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

## Tradeoffs: Stock Apple Toolchain vs. `rapidc`

| Dimension | Apple `swiftc` + LLVM + Xcode | `rapidc` |
|---|---|---|
| Target matrix | Multi-arch (arm64/arm64e/x86_64), many OSes | arm64 Apple platforms (macOS, iOS Simulator) only |
| Backend | Full LLVM IR + pass pipeline even at `-Onone` | Direct SSA IR → ARM64 Mach-O emitter in C23 |
| SDK & module loading | Textual `.swiftinterface` + Clang `.pcm` rebuilt per job | One-time `mmap`-able binary SDK image (~170 MB) + `.rmi` module images |
| Language implementation | Large C++ codebase + LLVM | ~404k LOC of C23 with arena allocation (~2s self-compile) |
| Linking & signing | `ld` + external `codesign` pass | Parallel 64-way sharded `rapid-ld` + in-memory `CommonCrypto` signer |
| Unsupported features | Full Swift coverage | Strict refusal (`one_refuse`) — never guesses or miscompiles |
| `-O` / `-Osize` & code size | Mature LLVM optimizer, compact binaries | Still `-Onone`-focused (`__TEXT.__text` ~1.58× stock); optimizer & size work pending |

## Subsystem Notes

### 1. Build Driver (`tools/rapidc-build`)

The build driver coordinates target scheduling, caching, resource processing, linking, and packaging in one C23 binary (`tools/rapidc_build.c`, `tools/rapidc_build.h`). Every cached module is fingerprinted by content in `tools/build_cache.c` so unchanged targets are restored cleanly without re-running compilation. Note that `tools/rapidc-build` currently offers `--native-only` to force strict error reporting on refusals when running native-only benchmarks or tests.

### 2. Binary SDK Image (`sdk/`, `tools/sdk_*`)

Instead of having every compiler invocation re-parse tens of megabytes of system `.swiftinterface` files and Clang/ObjC headers, `tools/sdk_extract` extracts SDK declarations, symbols, layouts, and foreign C/ObjC facts once (see `sdk/SDK_IMAGE.md`), and `tools/sdk_image_build` packs them into a single indexed binary image (`sdk/sdk_image.h`) that `rapidc_v6` `mmap`s directly for O(1) lookups. `tools/sdk_image_compare` guards image rebuilds against accidental declaration regressions.

### 3. Compiler (`compiler/` + `one/`)

- **`compiler/`** owns the C23 arena allocator, lexer, recursive-descent/Pratt parser, macro expansion hooks, desugaring, conformance synthesis, constraint-based Swift 6/5 type checker, and the `rapidc_v6` CLI driver.
- **`one/`** is the sole code-generation path (`one/pipe.h`). Header files define strict stage contracts (`ty.h`, `dcl.h`, `tq.h`, `tt.h`, `tl.h`, `ir.h`, `lw.h`, `em.h`, `gate.h`). Every stage verifies its invariants before handing off to the next: typed trees (`tt_verify`), SSA IR and definitive-init/move rules (`ir_*`), and emitted objects (`gate*.c`). Weak stubs (`*_stubs.c`) let the compiler link cleanly as handlers are completed without touching stub files.
- **Module images (`.rmi`):** Compiled modules serialize typed declarations, ABI summaries, and conformances into compact binary `.rmi` images (`one/module_image_write.c`) so downstream modules avoid re-checking dependencies.

### 4. Linker & Signer (`linker/rapid-ld`)

`linker/rapid_ld.c` links arm64 `MH_EXECUTE` and `MH_DYLIB` images in parallel:

- Parallel `mmap` input parsing and 64-way hash-sharded symbol table merging with deterministic winner rules.
- Instant SDK symbol resolution via prebuilt RSM2 hash-table symbol maps (`tbd_parse.c`) alongside BSD archive and XCFramework slicing (`macho_archive.c`).
- Fused parallel section copy and arm64 relocation application, page-bucketed chained fixups, and parallel chunked `LC_UUID` / CodeDirectory SHA-256 hashing (`codesign.c`).
- Zero thread-spawn overhead on small links (`<= 16` inputs or `<= 1 MB` data) and deterministic output across thread counts.

### Verification & Proof Checkers (`proofs/`, `tests/`)

- **Differential feature corpus (`tests/features/`):** Compares `rapidc` output and behavior against stock `swiftc 6.4.4`.
- **Mixed-object ABI tests (`tools/mixed_swiftc.c`):** Links `rapidc`-compiled objects side-by-side with stock `swiftc` objects in the same binary.
- **Three pure-C23 formal proof checkers wired into `one_test`:**
  - `tests/one/proof_ownership/` — IR ownership and move/reinitialization invariants.
  - `tests/one/proof_build_cache/` — build-cache dependency soundness and invalidation.
  - `tests/one/proof_machine/` — independently decodes emitted ARM64 instructions from `one/em_*.c`, verifies frame/ABI/block-cut equivalence and planted-bug refusal, and cross-checks instruction words against live Apple Silicon execution.
- **Lean 4 specifications (`proofs/`):** Formal specifications of core compiler invariants.

## Current Bottlenecks & Next Optimization Targets

Measured on the 38-target, 2,687-file real iOS app cold DAG (`38.59 s` vs `122.63 s` stock):

1. **Single-threaded import fan-in during `decls`:** On small modules with few imports, `rapidc` is already `10–20×` faster than stock. On a top-level app target with 30+ imports, single-threaded declaration loading accounts for ~75% of module compile time.
2. **SwiftUI `@ViewBuilder` generic trees in `lower`:** Large SwiftUI modules still spend disproportionate time instantiating and lowering deeply nested generic builder trees (`1.4×–3.1×` speedup vs `10–20×` on non-UI modules).
3. **Binary size (`__TEXT.__text` `131.7 MB` vs `83.0 MB` stock at `-Onone`):** Tighter lowering, register allocation, dead-code/ARC elimination, and redundant metadata pruning are planned to match or beat stock binary size.
4. **Release optimization (`-O` / `-Osize`):** Full optimization passes that preserve observable behavior (traps, deinit order, exclusivity, concurrency) remain ahead once completeness gates are satisfied.
