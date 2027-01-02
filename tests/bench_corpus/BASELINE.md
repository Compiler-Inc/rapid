# Corpus baseline

> **Historical baseline (pre-1.0.0):** The table below records diagnostic measurements taken at `b0e7b94bd` (`4.342×` geomean, `4.253×` median). By `rapid 1.0.0`, this suite improved to **`1.58×` geomean (`1.53×` median)** — see the top-level [`README.md`](../../README.md) for current numbers.

The compiler under test was built from `main` at `b0e7b94bd` with SDK image
format 6. The reference was `swiftc 6.4.4 -O` on the same host.

```sh
tests/bench_corpus/run_corpus.sh --runs 15 --max-load 6 --compare-top 25 --json results.json > results.md
```

All four modes agreed on every checksum across **1,500 measured executions**
and **100 warmups**. All profiler replays and separately linked reference
executables produced the same checksums. The [measurement notes](README.md#measurement-and-verification)
explain the timing boundaries and counters. Ratios divide the optimized
median by the reference median. The load gate reduces interference on a
shared host. Small differences need repeated measurements.

## Where to investigate

- **Slice iteration in 13.** The optimized executable has 22 indirect call
  sites versus one in the reference. Libraries account for 90.6% of samples.
  `IndexingIterator.next()` alone accounts for 279 of 1,766. Inspect
  specialization of `ArraySlice` iteration and allocation during byte iteration.
- **Sorting in 17.** The hottest generated function is the edge comparator,
  with no direct calls. Look at the caller and the library sort. Libraries
  account for 85.7% of samples versus 4.1% in the reference. Insertion sort
  and memory allocation are the leading library symbols.
- **Value copies in 02.** In `InlineScanner.scan`, stack density is 36.5%
  versus 6.5% in the reference. Inspect the five copy and five destroy sites
  for the scanner, alongside ten array getter sites.
- **Queue operations in 09.** The scheduler has 17 indirect call sites and 38
  reference-counting sites in `simulate` alone. Inspect comparator dispatch,
  array uniqueness checks and ownership in `push` and `pop`.
- **Ownership in 11 and 01.** For LZ77/RLE, `swift_retain` and `swift_release`
  together account for 105 of 345 samples. The CSV reader has four append
  sites in `consume` and library code accounts for 86.2% of samples. Inspect
  the lifetime of array buffers as the output grows.
- **Array access in 20.** The ratio fell from 9.262× at `7a45970a7` to
  3.676× at `b0e7b94bd`. Library samples fell from 66.3% to 6.1%, yet
  `Gaussian.pass` still has three array getter sites. Compare how often
  the inner loop takes those paths before optimizing the remaining calls.

These observations suggest experiments. Static call counts include cold code,
and stack traffic also includes local storage and argument passing. A sampled
library symbol can cover adjacent internal instructions.

## Differential benchmark (15 measured runs per mode)

| Program | Status | CHK | swiftc ms | rapid -O ms | ratio | compile ms | .o bytes |
|:--|:--|--:|--:|--:|--:|--:|--:|
| 01_csv_ledger | OK | 11276790166216851300 | 4.598 | 37.170 | 8.084× | 68.31 | 49432 |
| 02_markdown | OK | 5066364708515060275 | 3.519 | 35.203 | 10.004× | 55.60 | 40528 |
| 03_http_routes | OK | 1158926448797004558 | 8.485 | 19.652 | 2.316× | 96.18 | 62648 |
| 04_word_ngrams | OK | 9932499390621668755 | 3.792 | 15.072 | 3.975× | 136.28 | 73744 |
| 05_btree | OK | 4102819908786349271 | 6.986 | 25.911 | 3.709× | 189.35 | 104624 |
| 06_red_black | OK | 5390448216447718701 | 9.864 | 46.929 | 4.758× | 113.26 | 87816 |
| 07_deque | OK | 4143949369898403169 | 2.878 | 15.668 | 5.444× | 131.15 | 60888 |
| 08_open_map | OK | 3271551698547609061 | 3.241 | 22.392 | 6.909× | 169.41 | 63176 |
| 09_priority_queue | OK | 3304282565934696586 | 3.235 | 31.629 | 9.777× | 102.86 | 49720 |
| 10_radix_trie | OK | 16767751678773085820 | 6.105 | 41.851 | 6.855× | 162.62 | 119832 |
| 11_lz77_rle | OK | 12711089216775397940 | 6.050 | 50.948 | 8.421× | 83.55 | 42808 |
| 12_wire_codecs | OK | 1134149233460492055 | 3.393 | 15.580 | 4.592× | 98.01 | 39184 |
| 13_checksums | OK | 10424240131159608791 | 4.642 | 64.770 | 13.953× | 59.92 | 36832 |
| 14_pathfinding | OK | 6538158546636109997 | 2.826 | 5.713 | 2.022× | 95.44 | 46776 |
| 15_dependencies | OK | 13492425649843443270 | 3.907 | 16.672 | 4.267× | 102.54 | 46552 |
| 16_dinic | OK | 3401244166665853592 | 4.790 | 12.761 | 2.664× | 96.73 | 39952 |
| 17_kruskal | OK | 17758717152412877535 | 3.721 | 42.024 | 11.294× | 76.69 | 37208 |
| 18_least_squares | OK | 11772741151237954293 | 1.954 | 8.239 | 4.216× | 177.37 | 44280 |
| 19_fft_filter | OK | 4092910530680781575 | 1.680 | 7.145 | 4.253× | 131.90 | 34440 |
| 20_gaussian_blur | OK | 7046763085013558543 | 2.303 | 8.466 | 3.676× | 70.24 | 31592 |
| 21_nbody | OK | 1956265574136929167 | 1.420 | 1.777 | 1.251× | 95.84 | 47816 |
| 22_neural_net | OK | 16950563704963681137 | 4.745 | 9.638 | 2.031× | 153.98 | 50568 |
| 23_expression_vm | OK | 13674163526779777088 | 4.275 | 6.996 | 1.636× | 64.46 | 32944 |
| 24_config_combinators | OK | 16048103696931527606 | 3.629 | 7.846 | 2.162× | 146.56 | 100288 |
| 25_event_pipeline | OK | 935993632468842472 | 1.469 | 4.681 | 3.187× | 76.73 | 51536 |

coverage=25/25

Verified ratios have geometric mean 4.342× and median 4.253×.

### Reference profiles

Pairs show swiftc / rapid. Call counts are static sites across each executable. Stack density refers to each compiler's hottest generated function. Library share is the fraction of samples mapped to other images.

| Program | Hottest swiftc function | bl | blr | ARC | Hot stack | Library share |
|:--|:--|--:|--:|--:|--:|--:|
| 13_checksums | `Checksums.update(_:table:)` | 61 / 198 | 1 / 22 | 9 / 39 | 0.0% / 33.0% | 0.0% / 90.6% |
| 17_kruskal | `specialized _merge<A>(low:mid:high:buffer:by:)` | 113 / 218 | 1 / 12 | 26 / 58 | 4.8% / 26.7% | 4.1% / 85.7% |
| 02_markdown | `InlineScanner.scan(_:)` | 89 / 228 | 0 / 8 | 23 / 78 | 6.5% / 36.5% | 61.6% / 79.1% |
| 09_priority_queue | `specialized PriorityQueue.siftDown(_:)` | 126 / 419 | 29 / 50 | 34 / 120 | 19.8% / 41.9% | 3.8% / 61.1% |
| 11_lz77_rle | `Encoder.longest(at:limit:)` | 165 / 398 | 0 / 7 | 48 / 138 | 5.1% / 28.9% | 12.8% / 58.0% |
| 01_csv_ledger | `reconcile(_:count:)` | 246 / 323 | 2 / 8 | 65 / 105 | 14.5% / 26.7% | 39.2% / 86.2% |
| 08_open_map | `auditStock(_:)` | 129 / 457 | 99 / 96 | 28 / 100 | 5.2% / 36.7% | 2.0% / 48.9% |
| 10_radix_trie | `TrieNode.sharedLength(_:)` | 360 / 1949 | 0 / 2 | 97 / 425 | 12.5% / 41.8% | 53.3% / 87.3% |
| 07_deque | `Monitor.observe(_:)` | 175 / 538 | 35 / 62 | 42 / 163 | 6.1% / 35.1% | 4.4% / 55.7% |
| 06_red_black | `specialized RankedMap.insert(_:_:_:)` | 248 / 946 | 11 / 33 | 79 / 333 | 2.7% / 36.5% | 67.3% / 73.5% |
| 12_wire_codecs | `transcode(_:)` | 115 / 305 | 0 / 9 | 30 / 95 | 7.3% / 30.8% | 24.2% / 75.6% |
| 15_dependencies | `makeTasks(_:salt:)` | 130 / 385 | 0 / 18 | 41 / 100 | 9.8% / 25.1% | 56.2% / 77.9% |
| 19_fft_filter | `filter(_:length:)` | 83 / 202 | 0 / 7 | 24 / 53 | 12.9% / 31.1% | 1.2% / 4.0% |
| 18_least_squares | `Matrix.qr()` | 90 / 315 | 0 / 23 | 30 / 118 | 5.2% / 37.2% | 4.4% / 11.7% |
| 04_word_ngrams | `specialized Set._Variant.insert(_:)` | 315 / 573 | 8 / 12 | 101 / 211 | 15.1% / 22.4% | 60.3% / 72.6% |
| 05_btree | `specialized BTree.put(_:value:)` | 536 / 1395 | 24 / 36 | 122 / 365 | 3.2% / 23.4% | 62.0% / 76.4% |
| 20_gaussian_blur | `Gaussian.pass(_:)` | 74 / 193 | 0 / 7 | 23 / 77 | 7.2% / 27.0% | 4.1% / 6.1% |
| 25_event_pipeline | `Hysteresis.process(_:)` | 139 / 316 | 17 / 55 | 45 / 116 | 3.1% / 36.8% | 9.8% / 30.6% |
| 16_dinic | `Network.send(_:to:limit:)` | 134 / 331 | 0 / 19 | 38 / 92 | 5.1% / 28.2% | 27.3% / 55.0% |
| 03_http_routes | `specialized Collection<>.split(separator:maxSplits:omittingEmptySubsequences:)` | 511 / 786 | 3 / 9 | 221 / 411 | 19.3% / 26.6% | 79.2% / 95.0% |
| 24_config_combinators | `specialized Sequence._copySequenceContents(initializing:)` | 387 / 742 | 32 / 59 | 133 / 294 | 17.5% / 39.9% | 68.1% / 79.5% |
| 22_neural_net | `classify(_:)` | 236 / 394 | 1 / 13 | 112 / 127 | 17.5% / 28.8% | 70.2% / 53.2% |
| 14_pathfinding | `specialized Frontier.takeMinimum()` | 106 / 247 | 17 / 32 | 19 / 50 | 5.6% / 25.6% | 3.1% / 7.1% |
| 23_expression_vm | `Expression.evaluate(_:)` | 122 / 260 | 0 / 1 | 20 / 79 | 5.8% / 28.1% | 21.8% / 14.6% |
| 21_nbody | `Columns.step(dt:)` | 104 / 348 | 1 / 28 | 43 / 146 | 4.9% / 20.5% | 0.0% / 2.3% |

### Disassembly above 1.10×

Samples show hot / generated / total. ARC shows retain / release / bridge sites. Stack density counts stack stores and loads per 100 instructions in the hot function.

| Program | Hottest function | Samples | Stack stores + loads / instructions | Hot blr | Hot ARC | Top hot bl sites |
|:--|:--|--:|--:|--:|--:|:--|
| 13_checksums | `fingerprint(_:)` | 49/113/1766 | 134 + 121 / 772 (33.0%) | 2 | 0/1/1 | `swift_unknownObjectRelease` ×4, `Array.subscript.getter` ×3, `Array.count.getter` ×2, `swift_unknownObjectRetain` ×2, `type metadata accessor for ArraySlice<UInt8>` ×2 |
| 17_kruskal | `closure #1 in kruskal(_:vertices:)` | 34/88/736 | 2 + 6 / 30 (26.7%) | 0 | 0/0/0 | — |
| 02_markdown | `InlineScanner.scan(_:)` | 69/96/498 | 260 + 166 / 1167 (36.5%) | 3 | 0/0/4 | `Array.subscript.getter` ×10, `copy InlineScanner` ×5, `destroy InlineScanner` ×5, `swift_isUniquelyReferenced_nonNull_native` ×3, `type metadata accessor for [Span]` ×3 |
| 09_priority_queue | `simulate(_:weights:quantum:)` | 72/129/457 | 804 + 799 / 3830 (41.9%) | 17 | 6/6/26 | `swift_isUniquelyReferenced_nonNull_bridgeObject` ×21, `type metadata accessor for [Job]` ×21, `swift_bridgeObjectRetain` ×14, `swift_bridgeObjectRelease` ×12, `Array.subscript.modify` ×12 |
| 11_lz77_rle | `Encoder.compress()` | 80/102/345 | 171 + 213 / 1330 (28.9%) | 2 | 0/0/21 | `Array.subscript.getter` ×14, `swift_bridgeObjectRetain` ×11, `type metadata accessor for [UInt8]` ×11, `swift_bridgeObjectRelease` ×10, `swift_isUniquelyReferenced_nonNull_native` ×10 |
| 01_csv_ledger | `LedgerReader.consume(_:)` | 61/102/982 | 64 + 59 / 461 (26.7%) | 1 | 0/0/4 | `type metadata accessor for [UInt8]` ×5, `Array.append(_:)` ×4, `swift_isUniquelyReferenced_nonNull_native` ×4, `swift_bridgeObjectRelease` ×3, `precondition(_:_:file:line:)` ×2 |
| 08_open_map | `auditStock(_:)` | 65/82/190 | 820 + 633 / 3955 (36.7%) | 14 | 0/0/37 | `type metadata accessor for Slot<StockID, Int>` ×33, `Array.count.getter` ×24, `swift_bridgeObjectRelease` ×21, `swift_bridgeObjectRetain` ×16, `Array.subscript.getter` ×14 |
| 10_radix_trie | `search(_:)` | 37/83/1356 | 1274 + 1567 / 6789 (41.8%) | 2 | 22/43/90 | `swift_beginAccess` ×132, `swift_endAccess` ×52, `swift_bridgeObjectRetain` ×47, `swift_bridgeObjectRelease` ×43, `swift_release` ×43 |
| 07_deque | `Monitor.observe(_:)` | 84/88/244 | 556 + 466 / 2913 (35.1%) | 13 | 0/0/58 | `swift_bridgeObjectRelease` ×31, `swift_bridgeObjectRetain` ×27, `type metadata accessor for Reading?` ×26, `Array.count.getter` ×19, `Array.subscript.getter` ×15 |
| 06_red_black | `RankedMap.insert(_:_:_:) [specialized]` | 41/98/612 | 367 + 282 / 1778 (36.5%) | 0 | 40/44/0 | `swift_beginAccess` ×55, `swift_release` ×44, `swift_retain` ×40, `swift_endAccess` ×30, `?? infix<A>(_:_:)` ×10 |
| 12_wire_codecs | `transcode(_:)` | 27/80/418 | 245 + 156 / 1300 (30.8%) | 5 | 0/0/33 | `swift_bridgeObjectRelease` ×21, `swift_bridgeObjectRetain` ×12, `type metadata accessor for [UInt8]` ×6, `IndexingIterator.next()` ×5, `precondition(_:_:file:line:)` ×5 |
| 15_dependencies | `Dependencies.findCycle(_:)` | 27/97/547 | 154 + 128 / 1124 (25.1%) | 1 | 0/0/19 | `swift_bridgeObjectRelease` ×11, `swift_bridgeObjectRetain` ×8, `Array.count.getter` ×7, `Array.subscript.getter` ×7, `type metadata accessor for [Int]` ×6 |
| 19_fft_filter | `Transform.apply(_:inverse:)` | 100/119/126 | 148 + 151 / 961 (31.1%) | 3 | 0/0/6 | `swift_isUniquelyReferenced_nonNull_native` ×10, `Array.subscript.getter` ×4, `type metadata accessor for [Complex]` ×4, `swift_bridgeObjectRetain` ×3, `swift_bridgeObjectRelease` ×3 |
| 18_least_squares | `fit(_:)` | 53/94/111 | 605 + 664 / 3408 (37.2%) | 11 | 0/0/63 | `swift_bridgeObjectRelease` ×36, `Array.subscript.getter` ×29, `swift_bridgeObjectRetain` ×27, `swift_isUniquelyReferenced_nonNull_bridgeObject` ×15, `type metadata accessor for [Double]` ×11 |
| 04_word_ngrams | `Concordance.ingest(_:)` | 73/86/503 | 271 + 266 / 2392 (22.4%) | 4 | 0/0/17 | `swift_bridgeObjectRelease` ×12, `swift_isUniquelyReferenced_nonNull_native` ×6, `Array.subscript.getter` ×6, `swift_bridgeObjectRetain` ×5, `type metadata accessor for [Int]` ×4 |
| 05_btree | `queryPages(_:)` | 32/82/512 | 526 + 532 / 4522 (23.4%) | 1 | 25/27/69 | `swift_beginAccess` ×65, `swift_bridgeObjectRelease` ×36, `swift_bridgeObjectRetain` ×33, `Array.subscript.getter` ×31, `swift_endAccess` ×30 |
| 20_gaussian_blur | `Gaussian.pass(_:)` | 100/105/114 | 56 + 60 / 430 (27.0%) | 1 | 0/0/7 | `swift_bridgeObjectRelease` ×4, `swift_bridgeObjectRetain` ×3, `Array.subscript.getter` ×3, `_allocateUninitializedArray<A>(_:)` ×1, `type metadata accessor for [Int]` ×1 |
| 25_event_pipeline | `genericChain<A, B, C>(_:_:_:_:) [specialized]` | 23/81/124 | 236 + 150 / 1048 (36.8%) | 10 | 0/0/17 | `swift_bridgeObjectRelease` ×9, `swift_bridgeObjectRetain` ×8, `swift_isUniquelyReferenced_nonNull_bridgeObject` ×8, `Array.subscript.modify` ×8, `type metadata accessor for [Hysteresis.Phase]` ×6 |
| 16_dinic | `Network.send(_:to:limit:)` | 48/99/260 | 61 + 72 / 472 (28.2%) | 3 | 0/0/8 | `Array.subscript.getter` ×8, `swift_bridgeObjectRetain` ×6, `Array.subscript.modify` ×3, `type metadata accessor for [Int]` ×3, `swift_isUniquelyReferenced_nonNull_native` ×2 |
| 03_http_routes | `parseRequest(_:)` | 11/22/1053 | 383 + 318 / 2634 (26.6%) | 3 | 0/0/157 | `swift_bridgeObjectRelease` ×116, `swift_bridgeObjectRetain` ×41, `witness Substring for Collection` ×15, `Array.subscript.getter` ×12, `Character.init(_builtinExtendedGraphemeClusterLiteral:utf8CodeUnitCount:isASCII:)` ×11 |
| 24_config_combinators | `Grammar.read(_:)` | 32/85/557 | 480 + 427 / 2276 (39.9%) | 1 | 0/0/98 | `swift_bridgeObjectRelease` ×78, `swift_bridgeObjectRetain` ×20, `Array.count.getter` ×11, `Array.subscript.getter` ×11, `String.init(_builtinStringLiteral:utf8CodeUnitCount:isASCII:)` ×4 |
| 22_neural_net | `Layer.backward(_:output:gradient:rate:)` | 54/97/233 | 40 + 65 / 365 (28.8%) | 2 | 0/0/0 | `Array.subscript.getter` ×5, `swift_isUniquelyReferenced_nonNull_native` ×4, `type metadata accessor for [Double]` ×2, `Array.subscript.modify` ×2, `__rapidc_arr_rep_nSwift_Double_u` ×1 |
| 14_pathfinding | `Frontier.takeMinimum() [specialized]` | 58/104/112 | 63 + 60 / 480 (25.6%) | 0 | 0/0/0 | `swift_isUniquelyReferenced_nonNull_native` ×4, `type metadata accessor for [Visit]` ×2, `Array.subscript.getter` ×1, `witness [Visit] for BidirectionalCollection` ×1, `witness [Visit] for RangeReplaceableCollection` ×1 |
| 23_expression_vm | `VirtualMachine.execute(_:locals:)` | 47/81/103 | 142 + 134 / 981 (28.1%) | 0 | 0/0/0 | `swift_isUniquelyReferenced_nonNull_native` ×21, `type metadata accessor for [Int]` ×13, `witness [Int] for BidirectionalCollection` ×7, `witness [Int] for RangeReplaceableCollection` ×7, `RangeReplaceableCollection<>.removeLast()` ×7 |
| 21_nbody | `step(_:dt:)` | 42/85/87 | 91 + 105 / 956 (20.5%) | 3 | 0/0/12 | `swift_isUniquelyReferenced_nonNull_native` ×8, `swift_bridgeObjectRetain` ×6, `swift_bridgeObjectRelease` ×6, `Array.subscript.getter` ×3, `type metadata accessor for [Body]` ×3 |

| Program | All blr | All ARC | Top bl sites in the program |
|:--|--:|--:|:--|
| 13_checksums | 22 | 2/5/32 | `swift_bridgeObjectRelease` ×20, `swift_bridgeObjectRetain` ×12, `free` ×11, `swift_unknownObjectRelease` ×10, `swift_getAssociatedTypeWitness` ×8 |
| 17_kruskal | 12 | 0/0/58 | `swift_bridgeObjectRelease` ×37, `Array.subscript.getter` ×24, `swift_bridgeObjectRetain` ×21, `swift_isUniquelyReferenced_nonNull_native` ×16, `type metadata accessor for [Edge]` ×14 |
| 02_markdown | 8 | 1/0/77 | `swift_bridgeObjectRelease` ×46, `swift_bridgeObjectRetain` ×31, `Array.subscript.getter` ×19, `String.init(_builtinStringLiteral:utf8CodeUnitCount:isASCII:)` ×15, `swift_getWitnessTable` ×8 |
| 09_priority_queue | 50 | 20/20/80 | `swift_bridgeObjectRelease` ×44, `swift_bridgeObjectRetain` ×36, `type metadata accessor for [Job]` ×32, `Array.subscript.getter` ×23, `swift_isUniquelyReferenced_nonNull_bridgeObject` ×21 |
| 11_lz77_rle | 7 | 1/0/137 | `swift_bridgeObjectRelease` ×82, `swift_bridgeObjectRetain` ×55, `Array.subscript.getter` ×35, `type metadata accessor for [UInt8]` ×25, `swift_isUniquelyReferenced_nonNull_native` ×20 |
| 01_csv_ledger | 8 | 1/0/104 | `swift_bridgeObjectRelease` ×64, `swift_bridgeObjectRetain` ×40, `String.init(_builtinStringLiteral:utf8CodeUnitCount:isASCII:)` ×21, `_allocateUninitializedArray<A>(_:)` ×15, `type metadata accessor for [UInt8]` ×10 |
| 08_open_map | 96 | 11/10/79 | `swift_bridgeObjectRelease` ×46, `Array.count.getter` ×38, `type metadata accessor for Slot<StockID, Int>` ×37, `swift_getTupleTypeMetadata2` ×34, `swift_bridgeObjectRetain` ×33 |
| 10_radix_trie | 2 | 68/136/221 | `swift_beginAccess` ×286, `swift_release` ×136, `StaticString.init(_builtinStringLiteral:utf8CodeUnitCount:isASCII:)` ×133, `precondition(_:_:file:line:)` ×133, `swift_bridgeObjectRetain` ×123 |
| 07_deque | 62 | 2/2/159 | `swift_bridgeObjectRelease` ×90, `swift_bridgeObjectRetain` ×69, `type metadata accessor for Reading?` ×42, `Array.subscript.getter` ×28, `type metadata accessor for Int?` ×24 |
| 06_red_black | 33 | 155/164/14 | `swift_beginAccess` ×206, `swift_release` ×164, `swift_endAccess` ×156, `swift_retain` ×155, `?? infix<A>(_:_:)` ×48 |
| 12_wire_codecs | 9 | 0/0/95 | `swift_bridgeObjectRelease` ×65, `swift_bridgeObjectRetain` ×30, `type metadata accessor for [UInt8]` ×25, `_allocateUninitializedArray<A>(_:)` ×14, `Array.count.getter` ×13 |
| 15_dependencies | 18 | 0/0/100 | `swift_bridgeObjectRelease` ×59, `type metadata accessor for [Int]` ×49, `swift_bridgeObjectRetain` ×41, `Array.count.getter` ×22, `Array.subscript.getter` ×20 |
| 19_fft_filter | 7 | 0/0/53 | `swift_bridgeObjectRelease` ×32, `swift_bridgeObjectRetain` ×21, `swift_isUniquelyReferenced_nonNull_bridgeObject` ×15, `swift_isUniquelyReferenced_nonNull_native` ×14, `Array.subscript.getter` ×13 |
| 18_least_squares | 23 | 0/0/118 | `swift_bridgeObjectRelease` ×67, `Array.subscript.getter` ×53, `swift_bridgeObjectRetain` ×51, `swift_isUniquelyReferenced_nonNull_bridgeObject` ×25, `type metadata accessor for [Double]` ×23 |
| 04_word_ngrams | 12 | 2/3/206 | `swift_bridgeObjectRelease` ×128, `swift_bridgeObjectRetain` ×78, `_allocateUninitializedArray<A>(_:)` ×48, `String.init(_builtinStringLiteral:utf8CodeUnitCount:isASCII:)` ×33, `Array.subscript.getter` ×16 |
| 05_btree | 36 | 79/89/197 | `swift_beginAccess` ×217, `swift_endAccess` ×127, `swift_bridgeObjectRelease` ×109, `swift_release` ×89, `swift_bridgeObjectRetain` ×88 |
| 20_gaussian_blur | 7 | 0/0/77 | `swift_bridgeObjectRelease` ×46, `swift_bridgeObjectRetain` ×31, `Array.subscript.getter` ×15, `swift_isUniquelyReferenced_nonNull_bridgeObject` ×10, `type metadata accessor for [Double]` ×9 |
| 25_event_pipeline | 55 | 0/1/115 | `swift_bridgeObjectRelease` ×66, `swift_bridgeObjectRetain` ×49, `Array.subscript.modify` ×25, `type metadata accessor for [Hysteresis.Phase]` ×18, `Array.init(repeating:count:)` ×17 |
| 16_dinic | 19 | 1/0/91 | `swift_bridgeObjectRelease` ×49, `swift_bridgeObjectRetain` ×42, `type metadata accessor for [Int]` ×28, `swift_isUniquelyReferenced_nonNull_native` ×24, `Array.subscript.getter` ×24 |
| 03_http_routes | 9 | 1/0/410 | `swift_bridgeObjectRelease` ×287, `swift_bridgeObjectRetain` ×123, `String.init(_builtinStringLiteral:utf8CodeUnitCount:isASCII:)` ×33, `witness Substring for Collection` ×25, `Character.init(_builtinExtendedGraphemeClusterLiteral:utf8CodeUnitCount:isASCII:)` ×20 |
| 24_config_combinators | 59 | 3/0/291 | `swift_bridgeObjectRelease` ×199, `swift_bridgeObjectRetain` ×92, `String.init(_builtinStringLiteral:utf8CodeUnitCount:isASCII:)` ×32, `Array.count.getter` ×26, `Array.subscript.getter` ×26 |
| 22_neural_net | 13 | 2/0/125 | `swift_bridgeObjectRelease` ×80, `swift_bridgeObjectRetain` ×45, `Array.subscript.getter` ×39, `type metadata accessor for [Double]` ×16, `copy Layer` ×13 |
| 14_pathfinding | 32 | 0/0/50 | `swift_bridgeObjectRelease` ×31, `swift_bridgeObjectRetain` ×19, `Array.subscript.getter` ×19, `free` ×13, `Array.count.getter` ×12 |
| 23_expression_vm | 1 | 12/25/42 | `swift_isUniquelyReferenced_nonNull_native` ×29, `swift_bridgeObjectRelease` ×27, `swift_release` ×25, `swift_bridgeObjectRetain` ×15, `type metadata accessor for [Int]` ×15 |
| 21_nbody | 28 | 3/2/141 | `swift_bridgeObjectRelease` ×81, `swift_bridgeObjectRetain` ×60, `swift_isUniquelyReferenced_nonNull_native` ×18, `swift_allocObject` ×17, `type metadata accessor for [Body]` ×15 |

| Program | Library samples / total | Leading sampled library symbols |
|:--|--:|:--|
| 13_checksums | 1600/1766 | `IndexingIterator.next()` ×279, `xzm_free_tc` ×192, `xzm_malloc_tc` ×154 |
| 17_kruskal | 631/736 | `xzm_free_tc` ×84, `xzm_malloc_tc` ×75, `MutableCollection<>._insertionSort(within:sortedEnd:by:)` ×71 |
| 02_markdown | 394/498 | `IndexingIterator.next()` ×67, `xzm_free_tc` ×45, `free` ×26 |
| 09_priority_queue | 279/457 | `xzm_free_tc` ×45, `xzm_malloc_tc` ×37, `swift_retain` ×31 |
| 11_lz77_rle | 200/345 | `swift_release` ×61, `swift_retain` ×44, `swift_isClassOrObjCExistentialType` ×20 |
| 01_csv_ledger | 846/982 | `IndexingIterator.next()` ×81, `xzm_free_tc` ×58, `__chkstk_darwin` ×53 |
| 08_open_map | 93/190 | `swift_isClassOrObjCExistentialType` ×16, `platform_memmove` ×11, `getCache` ×8 |
| 10_radix_trie | 1184/1356 | `__chkstk_darwin` ×67, `swift_release` ×53, `getCache` ×52 |
| 07_deque | 136/244 | `swift_release` ×30, `swift_retain` ×27, `swift_isClassOrObjCExistentialType` ×12 |
| 06_red_black | 450/612 | `swift_beginAccess` ×59, `swift_release` ×37, `xzm_free_tc` ×36 |
| 12_wire_codecs | 316/418 | `swift_isClassOrObjCExistentialType` ×36, `Array._checkSubscript(_:wasNativeTypeChecked:)` ×29, `static Array<A>.== infix(_:_:)` ×20 |
| 15_dependencies | 426/547 | `swift_isClassOrObjCExistentialType` ×51, `xzm_free_tc` ×35, `xzm_malloc_tc` ×23 |
| 19_fft_filter | 5/126 | `swift_isUniquelyReferenced_nonNull_native` ×4, `xzm_free_outlined` ×1 |
| 18_least_squares | 13/111 | `swift_isUniquelyReferenced_nonNull_bridgeObject` ×11, `protocol witness for BinaryInteger._lowWord.getter in conformance UInt32` ×1, `Double.init<A>(_:)` ×1 |
| 04_word_ngrams | 365/503 | `swift_retain` ×57, `swift_release` ×56, `swift_bridgeObjectRetain` ×28 |
| 05_btree | 391/512 | `swift_beginAccess` ×43, `swift_isClassOrObjCExistentialType` ×39, `swift_release` ×36 |
| 20_gaussian_blur | 7/114 | `swift_isUniquelyReferenced_nonNull_bridgeObject` ×4, `Int64.init(_:)` ×3 |
| 25_event_pipeline | 38/124 | `swift_isClassOrObjCExistentialType` ×18, `swift_release` ×5, `Array.subscript.modify` ×3 |
| 16_dinic | 143/260 | `swift_isClassOrObjCExistentialType` ×38, `swift_retain` ×13, `Array.subscript.modify` ×10 |
| 03_http_routes | 1000/1053 | `Collection.split(maxSplits:omittingEmptySubsequences:whereSeparator:)` ×57, `swift::TargetContextDescriptor<swift::InProcess>::getGenericContext` ×40, `mach_absolute_time` ×34 |
| 24_config_combinators | 443/557 | `mach_absolute_time` ×46, `swift_retain` ×29, `xzm_malloc_tc` ×24 |
| 22_neural_net | 124/233 | `tanh` ×30, `swift_isClassOrObjCExistentialType` ×11, `swift_retain` ×6 |
| 14_pathfinding | 8/112 | `swift_retain` ×3, `swift_release` ×3, `swift_isUniquelyReferenced_nonNull_bridgeObject` ×2 |
| 23_expression_vm | 15/103 | `swift_isUniquelyReferenced_nonNull_native` ×4, `xzm_malloc_tc` ×3, `mach_absolute_time` ×3 |
| 21_nbody | 2/87 | `assert(_:_:file:line:)` ×2 |

## Earlier measurements

Each row below comes from a separate 15-run pass at a load limit of 6.
The same sources produced the same 25 checksums in every pass. Object sizes
and call sites are totals across the 25 optimized programs. Time ratios
can vary with host load even when the generated code is unchanged.

| Revision | Geometric mean | Median | Object bytes | bl | blr | ARC sites |
|:--|--:|--:|--:|--:|--:|--:|
| `7a45970a7` | 4.611× | 4.285× | 1,410,096 | 12,742 | 638 | 4,086 |
| `24a25210e` | 4.750× | 4.547× | 1,405,544 | 12,742 | 638 | 4,086 |
| `b0e7b94bd` | 4.342× | 4.253× | 1,395,184 | 12,466 | 628 | 3,893 |

Three additional seven-run passes at `7a45970a7` used a load limit of 9.
Their geometric means were 4.659×, 4.591× and 4.491×. They identified
the same seven largest slowdowns, but the order varied. These ranges show
the sensitivity of individual ratios to timing noise at that revision.

| Program | Lowest earlier ratio | Highest earlier ratio |
|:--|--:|--:|
| 01_csv_ledger | 7.607× | 8.372× |
| 02_markdown | 9.389× | 10.518× |
| 09_priority_queue | 9.551× | 9.997× |
| 11_lz77_rle | 8.430× | 8.591× |
| 13_checksums | 13.081× | 15.743× |
| 17_kruskal | 9.099× | 12.550× |
| 20_gaussian_blur | 8.693× | 10.407× |

## Additional source variants

The coverage score applies to the 25 numbered programs. During development,
five variants with matching reference checksums exposed compiler failures.
The table records separate replays. All five passed at `-Onone` both times.
Every numbered source runs the same algorithms and checks in every mode.
The runner has no failure allowlist.

| Program | Change relative to the measured source | At `7a45970a7` | At `b0e7b94bd` |
|:--|:--|:--|:--|
| 08 | Advance the slot index in place modulo capacity | `-O` exceeded 15 seconds | Same timeout |
| 10 | Recursively traverse compressed prefixes during lookup | `-O` refused a test-bit branch outside its signed 14-bit range | Same build error |
| 15 | Omit `ready.reserveCapacity(edges.count)` | `-O` trapped in the schedule computation | Same trap |
| 24 | Consume the closing quote inside the scalar parser | `-O` failed the invalid-document count | All modes passed |
| 24 | Backtrack using escaping throwing closures and a saved cursor | `-O` and `-Osize` failed the cross-format check | All modes passed |

The measured versions use a bounded probe offset, iterative prefix lookup,
a preallocated ready queue and typed parser combinators.
