# Swift differential corpus

Each of the 25 numbered files is a standalone executable with generated input.
Run the entire suite from the repository root with a built `rapid` and a matching SDK image.

```sh
tests/bench_corpus/run_corpus.sh --runs 5 --json results.json > results.md
```

The [recorded baseline](BASELINE.md) includes all 25 checksums, timings,
hot functions and call counts. To repeat its full comparison, use
`--runs 15 --max-load 6 --compare-top 25`.

The runner needs Python 3.9+, Bash, Perl, and the native command-line toolchain
(`swiftc`, `clang`, `otool`, `nm`, `c++filt` and `xcrun swift-demangle`). It derives the host
target from `swiftc -print-target-info`. Use `--rapid PATH` or `RAPIDC` to select
a compiler, `SWIFTC` for the reference, and `--sdk-image PATH` or `SDK_IMAGE` for
a specific image. Without an override it checks the versioned cache, the
shared image directory, then the compiler's normal search path.

Pass `--max-load 9` on a shared host to wait for the one-minute load to drop
below 9 before building each program and starting each round. Progress goes to
standard error. The Markdown report goes to standard output. `--json` also
records individual durations in nanoseconds, median durations, errors and
profiles for each slow program. Check the exit status even if a report was written.

## Measurement and verification

- The reference is `swiftc -O`. Each source also builds with `rapid compile` at
  `-Onone`, `-O` and `-Osize`. The compiler limits are 2048 MB and 60 seconds.
  Linking uses the same host SDK. Temporary products are removed on exit.
- Every program prints a single `CHK=<UInt64> NS=<Int64>` record. The
  monotonic clock brackets the workload, excluding process launch and output.
  Floating-point workloads check numerical invariants before hashing quantized
  results. Hash-table iteration order never defines a result.
- One checked warmup precedes the measured rounds. Every execution must agree
  with the reference, including warmups, repeated samples and profiler replays.
  The four modes alternate forward and reverse order. The runtime alarm is 15
  seconds per invocation. Only positive, in-range times are accepted.
- `swiftc ms` and `rapid -O ms` are medians. The ratio divides the latter by
  the former. `compile ms` is wall time for a single `rapid -O` object build,
  excluding linking. `.o bytes` is the size of that relocatable object.
- A missing or duplicate number, build refusal, unsuccessful exit, timeout,
  malformed record, mismatch or missing required profile fails the run. Other
  programs still run. `coverage=X/25` counts complete rows. Unexpected extra
  sources also fail the inventory check. Only complete rows enter summaries.

## Reading the telemetry

When the unrounded ratio exceeds 1.10, the runner disassembles the timed
`rapid -O` executable with `otool -tv`. It reports the five most frequent
direct call targets, indirect `blr` count and direct `swift_retain`,
`swift_release` and `swift_bridgeObject*` sites for both the whole program
and its hottest sampled function. Retain and release totals include their
`_n` variants. These counts measure static sites. One site can execute many times.

For a side-by-side comparison, `--compare-top N` also profiles the `swiftc -O`
versions of the N slowest verified rows above the threshold. It runs after all
timings and builds reference objects separately. Both the plain link and the
sampled link must reproduce the original checksum. Requested comparison
failures also count against coverage. The default skips this extra pass.

A second link of the same object adds `sample.c`. It samples the benchmark
thread between the two clock calls, removes the image slide and maps program
counters to functions. Timed executables never include the sampler. Replays
stop after 80 in-program samples or eight attempts. The three counts give
samples in the leading function, in generated text, and overall. The last
table reports the three most frequently sampled library symbols. Samples
outside both library and known function ranges remain unattributed. The sampler
looks up the nearest available library symbol with `dladdr` after the workload
finishes. A symbol can cover adjacent internal code. Counts include repeated
samples at the same instruction. Sampling can change the leading function
when several functions are close.

Stack density is a spill/reload proxy. It counts stack- and frame-relative
loads and stores, excluding the frame pointer and return-address pair, as a
percentage of instructions in the leading function. A pair counts once.
Local variables, argument traffic and register saves can contribute too.
Use the counts to choose what to inspect. Establish causality by testing a change.

## Workloads

| ID | Work and independent checks |
|:--|:--|
| 01 | Chunked CSV ledger with quotes, escaped quotes, multiline fields and three chunk sizes |
| 02 | Recursive Markdown inline spans, escapes, code runs and balanced link destinations |
| 03 | URL decoding, repeated HTTP headers, form fields and malformed escape rejection |
| 04 | UTF-8 word interning, document frequency, bigrams and trigrams |
| 05 | Generic B-tree splits, updates, range queries and leaf-depth checks |
| 06 | Generic left-leaning red-black tree with rank, select and black-height checks |
| 07 | Generic growing ring deque for monotone extrema and notification scheduling |
| 08 | Generic open-addressed map with collisions, tombstones, resizing and replacement checks |
| 09 | Generic priority queues with captured comparators for two preemptive schedules |
| 10 | Path-compressed radix trie with exact and prefix counts, deletions and edge merging |
| 11 | Bounded LZ77 search, RLE, overlapping expansion, round trips and invalid packets |
| 12 | Base85, hex and unsigned varints, all tail lengths, round trips and overflow checks |
| 13 | CRC32, Adler32 and SipHash-2-4 with fixed vectors and streamed checksum comparisons |
| 14 | Weighted grid navigation with a generic four-way heap, A* and Dijkstra cross-checks |
| 15 | Topological scheduling, critical paths and explicit cycle witnesses |
| 16 | Dinic blocking flows, residual pairs, flow conservation and min-cut verification |
| 17 | Union-find Kruskal with path compression and small-graph Prim comparisons |
| 18 | Dense matrix multiplication and least squares via Cholesky and independent QR |
| 19 | Radix-2 FFT filter with overlap-add and sampled direct convolution |
| 20 | Separable Gaussian blur with reflected edges and direct 2D checks |
| 21 | N-body integration in both row and column layouts with momentum checks |
| 22 | Neural network training with forward and backward passes and a finite-difference check |
| 23 | Recursive indirect enum expression trees, branch patching and a stack bytecode VM |
| 24 | Throwing parser combinators for TOML tables and two-level YAML mappings with shared scalars |
| 25 | Stateful event stages with generic protocol requirements and mutable existential dispatch |

The parsers and codecs implement the subsets used by their fixtures.
Each source runs offline with no input files or shared Swift support module. Keep the
inputs, algorithm checks and digest computations identical across modes.
Run `python3 -B tests/bench_corpus/test_corpus.py` to check the harness without
compiling the corpus.
