---
name: Design Proposal / Bug Fix Idea (Words Only)
about: Describe a problem and an agent-assisted solution strictly in words — no code or diffs.
labels: proposal
---

> **Reminder:** Please do **not** include code, patches, or diffs in this issue (and do not open a code PR). State the problem precisely, work with your agent to come up with a solution, and explain the whole proposal **in words only**. See `CONTRIBUTING.md`.

### Area

<!-- Pick one or more: Correctness | Compile Speed | Binary Size | Runtime Optimization | Linker | Build Driver | SDK Image | Verification -->

### Precise Problem Statement

<!-- What is wrong, slow, missing, or larger than it should be? Include measurements, stage names, or a short plain-English description of how to reproduce it. -->

### Root Cause

<!-- Why does this happen in the current design? Reference subsystem names or files in prose if helpful, without pasting code. -->

### Proposed Solution (Words Only — No Code)

<!-- Explain the general rule you and your agent propose. Focus on data structures, invariants, ordering, and tradeoffs — strictly prose. -->

### Edge Cases & Tradeoffs

<!-- What could break? What costs (memory, disk, compile time, binary size, complexity) does this add? Where should the compiler still strictly refuse? -->

### Verification Plan

<!-- How should we prove this works and stays sound? What test case, differential comparison, proof checker, or benchmark would falsify it? -->
