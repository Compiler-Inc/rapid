# How we know the compiler isn't silently breaking your code

Writing a compiler from scratch is fun until it miscompiles one line of your app and you spend three hours debugging a ghost.

So we test `rapid`'s correctness two different ways.

## 1. Live checks that run on the real compiler (every commit)

These are small C23 programs in this repo that poke at the actual compiler, optimizer, linker, and build cache directly. Because they test the real code we ship, they can't go out of date.

- **Memory ownership** (`tests/one/proof_ownership/`) — makes sure generated Swift code doesn't leak objects, free the same thing twice, or read uninitialized memory.
- **Optimizer** (`tests/one/proof_ir_opt/`) — runs before-and-after checks on every optimization pass to make sure "faster" never changes what your function returns, writes, or frees. We also plant fake optimizer bugs on purpose to make sure the checker catches them.
- **ARM64 machine code** (`tests/one/proof_machine/`) — decodes the actual instructions `rapid` emits, checks stack frames and register rules, and runs thousands of emitted instructions directly on Apple Silicon hardware to verify they do what we think they do.
- **Build cache** (`tests/one/proof_build_cache/`) — checks that skipping unchanged files never leaves behind a stale build.

## 2. Lean 4 math proofs (the files in this folder)

Early in the project, we also wrote mathematical proofs in Lean 4 (`v4.14.0`) for the trickiest parts of the design:

- `RapidProofs/TypeLayout.lean` — struct field spacing, alignment math, and how small enums pack into unused bits.
- `RapidProofs/Arm64ABI.lean` — ARM64 calling rules, 16-byte stack alignment, and making sure functions don't clobber registers they promised to save.
- `RapidProofs/StackFrameSoundness.lean` — making sure local variable slots on the stack still point to the right place even when the stack pointer moves mid-function.
- `RapidProofs/MachOLink.lean` — Mach-O segment alignment, deterministic parallel linking, branch ranges, and code-signing page coverage.
- `RapidProofs/EarlyCutoff.lean` — proving it's safe to skip rebuilding downstream modules when a module's public interface didn't change.
- `CheckAxioms.lean` — makes sure none of the proofs cheat with `sorry` or custom axioms.

To run them yourself from `proofs/`:

```sh
lake build && lake env lean -M 2000 CheckAxioms.lean
```

## Why the Lean proofs are simpler than the C code

Fair question: the Lean files were written early on to check the core ideas on paper. Since then, the real C23 compiler grew a lot more real-world stuff — async and coroutine frames, dynamic stack allocations, 16 KB code-signing pages, per-declaration caching, and richer enum layouts.

All of that real-world code is tested directly by the live C23 verifiers above. The Lean files haven't been expanded to model every new feature yet, so treat them as proofs of the core design rather than a 1:1 mirror of every line of C.

(Fun bit: `StackFrameSoundness.lean` actually caught a real bug early on where throwing an error moved the stack pointer right before reading a local slot. We fixed it in the compiler and added a permanent check for it in `proof_machine` so it can't come back.)
