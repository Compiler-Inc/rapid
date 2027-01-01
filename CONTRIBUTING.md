# Contributing

Thanks for taking an interest in `rapidc`.

This is a small, semi-serious compiler project built to explore how fast a zero-LLVM Swift toolchain in C23 can be while staying correct. I'm one maintainer, and I genuinely cannot review 10,000-line AI-generated pull requests — so contributions work a little differently here.

## How to Contribute (Words Only — No Code PRs)

**Please do not submit pull requests with code.** Direct code PRs will be closed with a link back to this guide.

Instead:

1. **Open a GitHub issue** using the [Design Proposal / Bug Fix Idea (Words Only)](.github/ISSUE_TEMPLATE/proposal.md) template.
2. **State the problem precisely:** what fails, what is slow, what is bloated, or what invariant is violated — with exact measurements or a minimal repro description.
3. **Work with your agent to design a solution — in words only.** No C patches, no diffs, no code blocks. Describe the root cause, the general rule, the invariants, the tradeoffs, and how you would verify it.
4. **Wait for critique:** I'll review the issue with my own agent, pressure-test the reasoning, and decide whether to adopt and implement it.

Writing the idea purely in prose forces both of us to reason about the *actual* design instead of drowning in generated boilerplate.

**Built compilers before AI?** If you have hands-on experience writing compilers pre-AI and can demonstrate it, reach out to me directly on X/Twitter ([@atharvavaidya](https://x.com/atharvavaidya)) and I'll make you a contributor.

## Priority Order

1. **Correct** — never miscompile, never silently fall back, never break ABI or ownership/concurrency rules.
2. **Complete** — solve the general language rule, never a patch for one file or one app.
3. **Fast & Small** — cut compile time, cut linked binary size (`__TEXT.__text` and total Mach-O size), and improve generated runtime performance via `-O`/`-Osize`.

## High-Value Areas Right Now

- **Correctness:** Swift 6/5 language edge cases, Objective-C/Clang header importing, concurrency/isolation, ownership/move semantics, mixed-object ABI parity.
- **Compile speed:** Parallelizing import fan-in during declaration loading (`decls`), speeding up SwiftUI `@ViewBuilder` lowering, reducing allocation or quadratic scans.
- **Generalized binary-size reduction:** Tighter instruction lowering, better register allocation, dead-code/ARC cleanup, and smaller runtime metadata — aiming to match or beat stock binary size.
- **Runtime performance:** Sound `-O`/`-Osize` optimization passes that preserve traps, deinit ordering, exclusivity, and concurrency semantics.

## What Makes a Great Proposal Issue

- **Specific problem & evidence:** Stage name, test case or measurement, before/after hypothesis.
- **General rule, not a special case:** Explain why this works for *any* Swift program, not just one snippet.
- **Clear invariants:** State what must remain true (e.g., determinism, memory safety, ABI compatibility, strict refusal when unknown).
- **Honest tradeoffs:** Call out risks, memory/disk costs, compile-time vs runtime tradeoffs, and edge cases.
- **Verification plan:** Say what test or check would prove the idea works (and what would disprove it).
- **Strictly words — no code, no diffs, no pseudo-patches.**
