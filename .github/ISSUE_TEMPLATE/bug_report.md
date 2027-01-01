---
name: Bug Report (Minimal Repro)
about: Report a crash, miscompilation, refusal, or swiftc parity mismatch with a minimal Swift repro.
labels: bug
---

> **Reminder:** Please do **not** open code PRs or paste large diffs (see `CONTRIBUTING.md`). A tiny repro that fails with `rapid` and passes with `swiftc` is the single most helpful thing you can send.

### Environment

- `rapid --version`:
- `swiftc --version`:
- macOS version:
- Architecture: (`arm64`)

### Minimal Swift Repro

```swift
// Smallest snippet that reproduces the issue
```

### Exact Command

```sh
rapid compile ...
```

### Expected Output (`swiftc`)

```text

```

### Actual Output (`rapid`)

```text

```

### Stage / Error Message (if refused or crashed)

<!-- Paste the exact stage, file, line, and error reason printed by rapid. -->
