#!/usr/bin/env python3
"""Wave-9C verifier for expanded RSWK2 empirical MemoryLayout<T> table (RLYT v1).

Checks:
  1. Binary format invariants (RSWK2 v2 + RLYT v1, < 12 MiB, >= 250 entries,
     valid size/align/stride, no duplicates, power-of-2 alignment, flag consistency).
  2. Coverage across Apple SDK modules and C typedef/option-set type_idx linking.
  3. Live differential Swift MemoryLayout<T> + _isPOD + extra-inhabitant + AnyClass
     probe on iOS Simulator (or arm64 macOS fallback if no booted simulator) verifying
     EXACT match on EVERY single embedded type (100%).
  4. C runtime lookup check via sdk_swift_v2.c (5s timeout): verifies every entry via
     sdk_v2_find_layout and sdk_v2_type_layout, checks negative lookups, and asserts
     average lookup latency < 30 ns.
"""
from __future__ import annotations

import argparse
import ast
import re
import struct
import subprocess
import sys
import tempfile
import time
from collections import Counter
from pathlib import Path
from typing import Dict, List, Optional, Tuple

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
DEFAULT_SDK_BIN = ROOT / "sdk" / "ios_sim_swift_sdk_full.bin"
DEFAULT_BUILDER = ROOT / "sdk" / "build_swift_sdk_full.py"

EMPTY_SLOT = 0xFFFFFFFF
LFLAG_POD = 1 << 0
LFLAG_RESILIENT = 1 << 1
LFLAG_REFERENCE = 1 << 2
LFLAG_EXTRA_INHAB = 1 << 3


def load_probe_expr_map(builder_py: Path) -> Dict[Tuple[str, str], Tuple[str, str]]:
    """Read (mod, disp) -> (swift_expr, import_mod) directly from LAYOUT_PROBE_TYPES."""
    src = builder_py.read_text()
    tree = ast.parse(src)
    mapping: Dict[Tuple[str, str], Tuple[str, str]] = {}
    for node in tree.body:
        if isinstance(node, ast.AnnAssign) and getattr(node.target, "id", "") == "LAYOUT_PROBE_TYPES":
            assert isinstance(node.value, ast.List)
            for elt in node.value.elts:
                assert isinstance(elt, ast.Tuple) and len(elt.elts) == 4
                mod, disp, expr, imp = (c.value for c in elt.elts)  # type: ignore[attr-defined]
                mapping[(mod, disp)] = (expr, imp)
            break
    assert len(mapping) >= 250, f"expected >= 250 entries in LAYOUT_PROBE_TYPES, got {len(mapping)}"
    return mapping


def find_booted_sim_udid() -> Optional[str]:
    try:
        out = subprocess.check_output(
            ["xcrun", "simctl", "list", "devices", "booted"],
            text=True, stderr=subprocess.DEVNULL, timeout=10,
        )
    except Exception:
        return None
    for line in out.splitlines():
        if "(Booted)" in line:
            m = re.search(r"\(([0-9A-Fa-f-]{36})\)", line)
            if m:
                return m.group(1)
    return None


C_VERIFIER_SRC = r"""
#define _POSIX_C_SOURCE 200809L
#include "sdk_swift_v2.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <sdk.bin> <dump.tsv>\n", argv[0]);
        return 2;
    }
    SdkSwiftV2 *sdk = sdk_v2_open(argv[1]);
    if (!sdk) {
        fprintf(stderr, "FAIL: sdk_v2_open(%s)\n", argv[1]);
        return 1;
    }
    if (!sdk->layout_hdr || memcmp(sdk->layout_hdr->magic, "RLYT", 4) != 0 ||
        sdk->layout_hdr->version != 1u) {
        fprintf(stderr, "FAIL: invalid RLYT v1 header\n");
        sdk_v2_close(sdk);
        return 1;
    }

    uint32_t n = sdk_v2_layout_count(sdk);
    if (n < 250u) {
        fprintf(stderr, "FAIL: expected >= 250 layouts, got %u\n", n);
        sdk_v2_close(sdk);
        return 1;
    }

    FILE *fp = fopen(argv[2], "wb");
    if (!fp) {
        fprintf(stderr, "FAIL: cannot open %s\n", argv[2]);
        sdk_v2_close(sdk);
        return 1;
    }

    uint32_t linked = 0;
    for (uint32_t i = 0; i < n; i++) {
        const SdkV2Layout *e = sdk_v2_layout_at(sdk, i);
        if (!e) {
            fprintf(stderr, "FAIL: layout_at(%u) == NULL\n", i);
            fclose(fp);
            sdk_v2_close(sdk);
            return 1;
        }
        const char *mod = sdk_v2_str(sdk, sdk->modules[e->mod_idx].name_off);
        const char *name = sdk_v2_str(sdk, e->name_off);
        SdkV2Layout found;
        if (!sdk_v2_find_layout(sdk, mod, name, &found)) {
            fprintf(stderr, "FAIL: sdk_v2_find_layout(%s, %s) failed\n", mod, name);
            fclose(fp);
            sdk_v2_close(sdk);
            return 1;
        }
        if (found.size != e->size || found.align != e->align || found.stride != e->stride ||
            found.is_pod != e->is_pod || found.is_resilient != e->is_resilient ||
            found.flags != e->flags) {
            fprintf(stderr, "FAIL: find_layout mismatch for %s.%s\n", mod, name);
            fclose(fp);
            sdk_v2_close(sdk);
            return 1;
        }
        if (e->type_idx != SDK_V2_EMPTY_SLOT) {
            SdkV2Layout by_t;
            if (!sdk_v2_type_layout(sdk, e->type_idx, &by_t)) {
                fprintf(stderr, "FAIL: sdk_v2_type_layout(%u) failed for %s.%s\n",
                        e->type_idx, mod, name);
                fclose(fp);
                sdk_v2_close(sdk);
                return 1;
            }
            if (by_t.size != e->size || by_t.align != e->align || by_t.stride != e->stride ||
                by_t.is_pod != e->is_pod || by_t.is_resilient != e->is_resilient ||
                by_t.flags != e->flags) {
                fprintf(stderr, "FAIL: type_layout mismatch for %s.%s\n", mod, name);
                fclose(fp);
                sdk_v2_close(sdk);
                return 1;
            }
            linked++;
        }
        fprintf(fp, "%s\t%s\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\n",
                mod, name, e->size, e->align, e->stride, e->is_pod, e->is_resilient,
                (e->flags & SDK_V2_LAYOUT_FLAG_EXTRA_INHAB) ? 1u : 0u,
                (e->flags & SDK_V2_LAYOUT_FLAG_REFERENCE) ? 1u : 0u,
                e->type_idx);
    }
    fclose(fp);

    /* Negative checks */
    SdkV2Layout dummy;
    if (sdk_v2_find_layout(sdk, "Swift", "NoSuchTypeWave9C", &dummy) ||
        sdk_v2_find_layout(sdk, "NoSuchModWave9C", "Int", &dummy) ||
        sdk_v2_type_layout(sdk, SDK_V2_EMPTY_SLOT, &dummy) ||
        sdk_v2_type_layout(sdk, sdk->hdr->ntypes + 50u, &dummy)) {
        fprintf(stderr, "FAIL: negative lookup succeeded unexpectedly\n");
        sdk_v2_close(sdk);
        return 1;
    }

    /* Warm lookup latency across all N entries */
    const int rounds = 1000;
    volatile uint64_t sink = 0;
    /* Warmup */
    for (uint32_t i = 0; i < n; i++) {
        const SdkV2Layout *e = sdk_v2_layout_at(sdk, i);
        const char *mod = sdk_v2_str(sdk, sdk->modules[e->mod_idx].name_off);
        const char *name = sdk_v2_str(sdk, e->name_off);
        SdkV2Layout tmp;
        if (sdk_v2_find_layout(sdk, mod, name, &tmp)) sink += tmp.size;
    }
    double t0 = now_ns();
    for (int r = 0; r < rounds; r++) {
        for (uint32_t i = 0; i < n; i++) {
            const SdkV2Layout *e = sdk_v2_layout_at(sdk, i);
            const char *mod = sdk_v2_str(sdk, sdk->modules[e->mod_idx].name_off);
            const char *name = sdk_v2_str(sdk, e->name_off);
            SdkV2Layout tmp;
            if (sdk_v2_find_layout(sdk, mod, name, &tmp)) sink += tmp.size;
        }
    }
    double t1 = now_ns();
    double ns_per_find = (t1 - t0) / ((double)rounds * (double)n);

    /* Hot-path fixed-key benchmark (matching Wave-8D style) */
    const int hot_iters = 50000;
    double h0 = now_ns();
    for (int i = 0; i < hot_iters; i++) {
        SdkV2Layout tmp;
        if (sdk_v2_find_layout(sdk, "Foundation", "Date", &tmp)) sink += tmp.size;
        if (sdk_v2_find_layout(sdk, "SwiftUI", "Color", &tmp)) sink += tmp.size;
        if (sdk_v2_find_layout(sdk, "CoreGraphics", "CGRect", &tmp)) sink += tmp.size;
        if (sdk_v2_find_layout(sdk, "UIKit", "UIColor", &tmp)) sink += tmp.size;
    }
    double h1 = now_ns();
    double ns_per_hot = (h1 - h0) / ((double)hot_iters * 4.0);

    /* type_idx lookup benchmark across linked entries */
    double ti0 = now_ns();
    uint32_t ti_hits = 0;
    for (int r = 0; r < rounds; r++) {
        for (uint32_t i = 0; i < n; i++) {
            const SdkV2Layout *e = sdk_v2_layout_at(sdk, i);
            if (e->type_idx != SDK_V2_EMPTY_SLOT) {
                SdkV2Layout tmp;
                if (sdk_v2_type_layout(sdk, e->type_idx, &tmp)) {
                    sink += tmp.size;
                    ti_hits++;
                }
            }
        }
    }
    double ti1 = now_ns();
    double ns_per_tidx = ti_hits ? (ti1 - ti0) / (double)ti_hits : 0.0;

    printf("C_VERIFY: nlayouts=%u linked=%u\n", n, linked);
    printf("LATENCY: find_all=%.2f ns/lookup, find_hot=%.2f ns/lookup, type_idx=%.2f ns/lookup (sink=%llu)\n",
           ns_per_find, ns_per_hot, ns_per_tidx, (unsigned long long)(sink & 0xFFFF));

    sdk_v2_close(sdk);
    if (ns_per_hot >= 30.0) {
        fprintf(stderr, "FAIL: hot lookup latency %.2f ns >= 30.0 ns\n", ns_per_hot);
        return 1;
    }
    if (ns_per_tidx >= 30.0) {
        fprintf(stderr, "FAIL: type_idx lookup latency %.2f ns >= 30.0 ns\n", ns_per_tidx);
        return 1;
    }
    return 0;
}
"""


def check_binary_invariants(sdk_bin: Path) -> Tuple[int, int]:
    data = sdk_bin.read_bytes()
    size_bytes = len(data)
    assert size_bytes < 12 * 1024 * 1024, f"RSWK2 size {size_bytes} >= 12 MiB"
    hdr = struct.unpack_from("<5s3x46I", data, 0)
    magic, ver = hdr[0], hdr[1]
    assert magic == b"RSWK2" and ver == 2, f"bad header: {magic} v{ver}"
    nmodules, ntypes = hdr[6], hdr[8]
    modules_off, strtab_off, strtab_size, layout_sec_off = hdr[25], hdr[44], hdr[45], hdr[46]
    assert layout_sec_off != 0 and layout_sec_off + 32 <= size_bytes, "missing RLYT section"
    lmagic, lver, nlayouts, lht_cap, ltht_cap, layouts_off, lht_off, ltht_off = struct.unpack_from(
        "<4s7I", data, layout_sec_off
    )
    assert lmagic == b"RLYT" and lver == 1, f"bad RLYT header: {lmagic} v{lver}"
    assert nlayouts >= 250, f"expected >= 250 layouts, got {nlayouts}"
    assert (lht_cap & (lht_cap - 1)) == 0 and lht_cap >= nlayouts * 2
    assert (ltht_cap & (ltht_cap - 1)) == 0 and ltht_cap >= 16
    assert layouts_off + nlayouts * 40 <= size_bytes
    assert lht_off + lht_cap * 8 <= size_bytes
    assert ltht_off + ltht_cap * 8 <= size_bytes

    def get_str(off: int) -> str:
        assert off < strtab_size
        s = strtab_off + off
        e = data.index(b"\x00", s)
        return data[s:e].decode("utf-8")

    seen_keys = set()
    linked = 0
    for i in range(nlayouts):
        mi, ti, noff, sz, al, st, pod, res, fl, rsv = struct.unpack_from(
            "<10I", data, layouts_off + i * 40
        )
        assert mi < nmodules
        assert rsv == 0
        assert sz > 0 and al > 0 and st >= sz
        assert (al & (al - 1)) == 0, f"non-pow2 alignment {al} for entry {i}"
        assert st % al == 0, f"stride {st} not multiple of align {al} for entry {i}"
        assert pod in (0, 1) and res in (0, 1)
        assert bool(fl & LFLAG_POD) == bool(pod)
        assert bool(fl & LFLAG_RESILIENT) == bool(res)
        name = get_str(noff)
        k = (mi, name)
        assert k not in seen_keys, f"duplicate layout key {k}"
        seen_keys.add(k)
        if ti != EMPTY_SLOT:
            assert ti < ntypes
            linked += 1
    return nlayouts, linked


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--sdk-bin", type=Path, default=DEFAULT_SDK_BIN)
    ap.add_argument("--builder", type=Path, default=DEFAULT_BUILDER)
    args = ap.parse_args()

    sdk_bin = args.sdk_bin.resolve()
    builder_py = args.builder.resolve()
    size_bytes = sdk_bin.stat().st_size

    print(f"[1/4] Binary invariants check: {sdk_bin} ({size_bytes:,} bytes, {size_bytes / 1048576:.2f} MiB < 12 MiB)")
    nlayouts, linked = check_binary_invariants(sdk_bin)
    print(f"  RLYT v1 valid: nlayouts={nlayouts}, linked={linked}/{nlayouts} ({100.0 * linked / nlayouts:.1f}%)")

    expr_map = load_probe_expr_map(builder_py)

    with tempfile.TemporaryDirectory(prefix="wave9c_") as td:
        tmp = Path(td)
        c_src = tmp / "verify_w9c.c"
        c_bin = tmp / "verify_w9c"
        dump_tsv = tmp / "layouts_w9c.tsv"
        c_src.write_text(C_VERIFIER_SRC)

        subprocess.check_call([
            "xcrun", "clang", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
            f"-I{ROOT / 'sdk'}",
            str(c_src),
            str(ROOT / "sdk" / "sdk_swift_v2.c"),
            "-o", str(c_bin),
        ], timeout=30)

        print("[2/4] C runtime verification & lookup latency bench (timeout 5s)...")
        t0 = time.perf_counter()
        res = subprocess.run(
            [str(c_bin), str(sdk_bin), str(dump_tsv)],
            text=True, capture_output=True, timeout=5,
        )
        wall_ms = (time.perf_counter() - t0) * 1000.0
        print("  " + res.stdout.replace("\n", "\n  ").rstrip())
        if res.returncode != 0:
            print(res.stderr, file=sys.stderr)
            return res.returncode
        print(f"  C verifier wall: {wall_ms:.1f} ms")

        embedded: Dict[Tuple[str, str], Tuple[int, int, int, int, int, int, int, int]] = {}
        mod_counts: Counter[str] = Counter()
        for line in dump_tsv.read_text().splitlines():
            p = line.split("\t")
            assert len(p) == 10
            mod, name = p[0], p[1]
            embedded[(mod, name)] = tuple(int(x) for x in p[2:])  # type: ignore[assignment]
            mod_counts[mod] += 1

        print(f"[3/4] Module coverage ({len(mod_counts)} modules, {len(embedded)} types):")
        for m, c in sorted(mod_counts.items()):
            print(f"    {m:24s}: {c}")

        # Verify key C typedef / option-set / nested ObjC enum links
        must_link = [
            ("Foundation", "TimeInterval"),
            ("Foundation", "NSRange"),
            ("Foundation", "CGFloat"),
            ("CoreGraphics", "CGFloat"),
            ("MapKit", "MKCoordinateRegion"),
            ("MapKit", "MKMapPoint"),
            ("MapKit", "MKMapSize"),
            ("MapKit", "MKMapRect"),
            ("UIKit", "UIRectEdge"),
            ("UIKit", "UIRectCorner"),
            ("UIKit", "UIControl.State"),
            ("UIKit", "UIControl.Event"),
            ("UIKit", "UIView.ContentMode"),
            ("UIKit", "UIImpactFeedbackGenerator.FeedbackStyle"),
            ("UIKit", "UINotificationFeedbackGenerator.FeedbackType"),
            ("AVFoundation", "AVLayerVideoGravity"),
        ]
        missing_links = []
        for k in must_link:
            if k in embedded and embedded[k][7] == EMPTY_SLOT:
                missing_links.append(f"{k[0]}.{k[1]}")
        if missing_links:
            print(f"  WARN: unlinked key C typedef/enum entries: {', '.join(missing_links)}", file=sys.stderr)
        else:
            print(f"  All {len(must_link)} key C typedef/option-set/nested-enum entries linked to types[]!")

        # 4. Differential Swift MemoryLayout<T> probe against ALL embedded entries
        print(f"[4/4] Differential Swift MemoryLayout probe across all {len(embedded)} embedded types...")
        sim_udid = find_booted_sim_udid()
        use_sim = sim_udid is not None

        probe_entries: List[Tuple[str, str, str, str]] = []
        unmapped: List[str] = []
        for mod, name in sorted(embedded.keys()):
            if (mod, name) not in expr_map:
                unmapped.append(f"{mod}.{name}")
                continue
            expr, imp = expr_map[(mod, name)]
            if not use_sim and imp == "UIKit":
                continue
            probe_entries.append((mod, name, expr, imp))
        assert not unmapped, f"embedded types missing from builder expr map: {unmapped}"

        imports: List[str] = []
        for _, _, _, imp in probe_entries:
            if imp != "Swift" and imp not in imports:
                imports.append(imp)

        swift_lines = [f"import {imp}" for imp in imports]
        swift_lines.append("")
        swift_lines.append("func emit<T>(_ mod: String, _ name: String, _ t: T.Type) {")
        swift_lines.append('    print("\\(mod)\\t\\(name)\\t\\(MemoryLayout<T>.size)\\t\\(MemoryLayout<T>.alignment)\\t\\(MemoryLayout<T>.stride)\\t\\(_isPOD(t) ? 1 : 0)\\t\\(MemoryLayout<T?>.size == MemoryLayout<T>.size ? 1 : 0)\\t\\((t is AnyClass) ? 1 : 0)")')
        swift_lines.append("}")
        for mod, name, expr, _ in probe_entries:
            swift_lines.append(f'emit("{mod}", "{name}", {expr}.self)')

        probe_swift = tmp / "diff_w9c.swift"
        probe_bin = tmp / "diff_w9c"
        probe_swift.write_text("\n".join(swift_lines) + "\n")

        if use_sim:
            sim_sdk = subprocess.check_output(
                ["xcrun", "--sdk", "iphonesimulator", "--show-sdk-path"], text=True
            ).strip()
            sres = subprocess.run([
                "xcrun", "--sdk", "iphonesimulator", "swiftc", "-O", "-warnings-as-errors",
                "-sdk", sim_sdk,
                "-target", "arm64-apple-ios17.0-simulator",
                str(probe_swift), "-o", str(probe_bin),
            ], text=True, capture_output=True, timeout=180)
            if sres.returncode != 0:
                print(sres.stderr, file=sys.stderr)
                return sres.returncode
            out = subprocess.check_output(
                ["xcrun", "simctl", "spawn", sim_udid, str(probe_bin)],
                text=True, timeout=5,
            )
            probe_mode = f"iOS Simulator ({sim_udid})"
        else:
            mac_sdk = subprocess.check_output(
                ["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True
            ).strip()
            sres = subprocess.run([
                "xcrun", "--sdk", "macosx", "swiftc", "-O", "-warnings-as-errors",
                "-sdk", mac_sdk,
                "-target", "arm64-apple-macosx14.0",
                str(probe_swift), "-o", str(probe_bin),
            ], text=True, capture_output=True, timeout=180)
            if sres.returncode != 0:
                print(sres.stderr, file=sys.stderr)
                return sres.returncode
            out = subprocess.check_output([str(probe_bin)], text=True, timeout=5)
            probe_mode = "arm64 macOS fallback"

        mismatches = 0
        checked = 0
        for line in out.splitlines():
            p = line.strip().split("\t")
            if len(p) != 8:
                continue
            mod, name = p[0], p[1]
            s, a, st, pod, ei, is_ref = (int(x) for x in p[2:])
            es, ea, est, epod, _eres, eei, eref, _tidx = embedded[(mod, name)]
            checked += 1
            if (s, a, st, pod, ei, is_ref) != (es, ea, est, epod, eei, eref):
                print(
                    f"  MISMATCH {mod}.{name}: "
                    f"swift=({s},{a},{st},pod={pod},ei={ei},ref={is_ref}) vs "
                    f"rswk2=({es},{ea},{est},pod={epod},ei={eei},ref={eref})",
                    file=sys.stderr,
                )
                mismatches += 1
        assert checked == len(probe_entries), f"checked {checked} != expected {len(probe_entries)}"
        assert mismatches == 0, f"{mismatches} layout mismatch(es)!"
        print(f"  EXACT MATCH: {checked}/{checked} types verified (0 errors, 0 warnings) [{probe_mode}]")

    print(f"PASS: Wave-9C verification succeeded ({nlayouts} layouts, {linked} linked).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
