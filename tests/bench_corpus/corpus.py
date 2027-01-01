"""Benchmark standalone Swift programs and verify every execution."""

import argparse
import json
import math
import os
from pathlib import Path
import re
import signal
from statistics import median
import subprocess
import sys
import time

from telemetry import profile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
MODES = ("swiftc", "-Onone", "-O", "-Osize")
SIZE = 25
LINE = re.compile(rb"CHK=(0|[1-9][0-9]{0,19}) NS=([1-9][0-9]{0,18})\n?")


class Failure(Exception):
    pass


def launch(args, timeout, data=None):
    try:
        result = subprocess.run(args, input=data, capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        raise Failure(f"{Path(args[0]).name} timeout after {timeout}s") from None
    if result.returncode:
        code = result.returncode
        reason = f"exit {code}"
        if code == -signal.SIGALRM:
            reason = "runtime timeout after 15s"
        elif code < 0:
            reason = signal.Signals(-code).name
        lines = (result.stderr or result.stdout).decode(errors="replace").splitlines()
        detail = next((s for s in lines if "error:" in s), lines[0] if lines else "")
        raise Failure(f"{reason} {detail[:240]}".rstrip())
    return result


def command(args, data=None):
    return launch(args, 60, data).stdout


def parse_output(output):
    match = LINE.fullmatch(output)
    if not match:
        raise Failure(f"malformed output {output[:96]!r}")
    check = match[1].decode()
    ns = int(match[2])
    if int(check) >= 2**64 or ns >= 2**63:
        raise Failure("checksum or duration out of range")
    return check, ns


def execute(binary, expected):
    # The outer deadline also covers a program that replaces the alarm.
    result = launch(["perl", "-e", "alarm 15; exec @ARGV or die $!", binary], 17)
    check, ns = parse_output(result.stdout)
    if expected is not None and check != expected:
        raise Failure(f"CHK={check}, expected {expected}")
    return check, ns, result.stderr


def inventory(directory):
    files = {}
    errors = []
    for path in sorted(directory.glob("*.swift")):
        match = re.fullmatch(r"corpus_([0-9]{2})_[a-z0-9_]+\.swift", path.name)
        if not match or not 1 <= int(match[1]) <= SIZE:
            errors.append(f"unexpected source {path.name}")
            continue
        files.setdefault(int(match[1]), []).append(path)
    return files, errors


def sdk_image():
    explicit = os.getenv("SDK_IMAGE") or os.getenv("MAC_IMG")
    if explicit:
        return Path(explicit)
    header = ROOT / "sdk/sdk_image_format.h"
    if header.exists():
        match = re.search(r"#define SDK_IMG_VERSION\s+(\d+)", header.read_text())
        if match:
            filename = f"sdk-macos-format{match[1]}.img"
            for folder in (".cache/rapid",):
                image = Path.home() / folder / filename
                if image.is_file():
                    return image
    return None  # Allow the driver's built-in image search.


class Toolchain:
    def __init__(self, args):
        self.work = args.work
        self.swiftc = os.getenv("SWIFTC", "swiftc")
        self.rapid = args.rapid
        target = json.loads(command([self.swiftc, "-print-target-info"]))["target"]["triple"]
        self.target = ["-target", target]
        image = args.sdk_image or sdk_image()
        self.flags = ["--one-open=all"]
        if image:
            self.flags += ["--sdk-image", image]
        sdk = command(["xcrun", "--show-sdk-path"]).decode().strip()
        self.linker = ["clang", *self.target, "-isysroot", sdk]
        self.sampler = self.work / "sample.o"

    def link(self, obj, binary, *extra):
        command([*self.linker, obj, *extra, "-o", binary,
                 "-lswiftCore", "-lswiftDarwin", "-lswift_Concurrency"])

    def build(self, source, mode, row):
        binary = self.work / (source.stem + "." + mode)
        if mode == "swiftc":
            command([self.swiftc, "-O", *self.target, source, "-o", binary])
        else:
            obj = Path(str(binary) + ".o")
            args = [self.rapid, "compile", mode, *self.target, *self.flags, "-c", source, "-o", obj]
            start = time.perf_counter_ns()
            command(args)
            elapsed = time.perf_counter_ns() - start
            if mode == "-O":
                row["compile_ms"] = elapsed / 1e6
                row["object_bytes"] = obj.stat().st_size
            self.link(obj, binary)
        return binary

    def inspect(self, binary, check):
        if not self.sampler.exists():
            command(["clang", "-O2", "-c", HERE / "sample.c", "-o", self.sampler])
        sampled = self.work / "profile"
        self.link(Path(str(binary) + ".o"), sampled, self.sampler)
        return profile(binary, sampled, command, lambda path: execute(path, check)[2])

    def inspect_reference(self, source, check):
        # Keep the timed reference build unchanged. Only the second link needs
        # a separate object so it can use the same sampling method as rapid.
        binary = self.work / (source.stem + ".reference")
        obj = Path(str(binary) + ".o")
        command([self.swiftc, "-O", *self.target, "-c", source, "-o", obj])
        self.link(obj, binary)
        execute(binary, check)
        return self.inspect(binary, check)


def wait_for_capacity(limit):
    if limit is None:
        return
    notified = False
    while os.getloadavg()[0] >= limit:
        if not notified:
            print(f"Waiting for one-minute load below {limit:g}", file=sys.stderr, flush=True)
            notified = True
        time.sleep(5)


def benchmark(source, runs, tools, max_load=None):
    row = {"name": source.stem.removeprefix("corpus_"), "errors": [], "ns": {}}
    binaries = {}
    check = None
    wait_for_capacity(max_load)
    for mode in MODES:
        try:
            binaries[mode] = tools.build(source, mode, row)
        except (Failure, OSError) as error:
            row["errors"].append(f"{mode} build {error}")

    # Round zero is an untimed, checked warmup. Alternate execution order to
    # distribute temperature or load drift across the two timed compilers.
    for sample in range(runs + 1):
        wait_for_capacity(max_load)
        for mode in (MODES if sample % 2 == 0 else reversed(MODES)):
            if mode not in binaries:
                continue
            try:
                observed, ns, _ = execute(binaries[mode], check)
                if check is None:
                    check = observed
                if sample:
                    row["ns"].setdefault(mode, []).append(ns)
            except (Failure, OSError) as error:
                stage = f"sample {sample}" if sample else "warmup"
                row["errors"].append(f"{mode} {stage} {error}")
                del binaries[mode]

    row["chk"] = check
    medians = {mode: median(values) for mode, values in row["ns"].items()
               if len(values) == runs}
    row["median_ns"] = medians
    if "swiftc" in medians and "-O" in medians:
        reference, optimized = medians["swiftc"], medians["-O"]
        row["ratio"] = optimized / reference
        if optimized * 10 > reference * 11:
            try:
                row["profile"] = tools.inspect(binaries["-O"], check)
            except (Failure, OSError, ValueError) as error:
                row["errors"].append(f"profile {error}")
    if not row["errors"] and len(medians) != len(MODES):
        row["errors"].append("incomplete measurement")
    return row


def slowest(rows):
    return sorted((r for r in rows if "profile" in r), key=lambda r: -r["ratio"])


def compare_references(rows, tools, limit, max_load):
    candidates = [r for r in slowest(rows) if not r["errors"]]
    for row in candidates[:limit]:
        wait_for_capacity(max_load)
        name = row["name"]
        print(f"[reference] {name}", file=sys.stderr, flush=True)
        try:
            row["reference_profile"] = tools.inspect_reference(HERE / f"corpus_{name}.swift", row["chk"])
        except (Failure, OSError, ValueError) as error:
            row["errors"].append(f"reference profile {error}")


def cell(text):
    return str(text).replace("|", r"\|").replace("\n", " ")


def calls(entries):
    return ", ".join(f"`{cell(name)}` ×{count}" for name, count in entries) or "—"


def arc(stats):
    return f'{stats["retain"]}/{stats["release"]}/{stats["bridge"]}'


def comparison(rows):
    print("\n### Reference profiles\n")
    print("Pairs show swiftc / rapid. Call counts are static sites across each executable. "
          "Stack density refers to each compiler's hottest generated function. "
          "Library share is the fraction of samples mapped to other images.\n")
    print("| Program | Hottest swiftc function | bl | blr | ARC | Hot stack | Library share |")
    print("|:--|:--|--:|--:|--:|--:|--:|")
    for row in rows:
        pairs = []
        reference = row["reference_profile"]
        for p in (reference, row["profile"]):
            stats = p["all"]
            total_arc = stats["retain"] + stats["release"] + stats["bridge"]
            pairs.append((stats["bl"], stats["blr"], total_arc,
                          f'{p["hot"]["stack_pct"]:.1f}%', f'{p["external"]/p["samples"]:.1%}'))
        values = [f"{a} / {b}" for a, b in zip(*pairs)]
        print(f'| {row["name"]} | `{cell(reference["function"])}` | ' + " | ".join(values) + " |")


def report(rows, errors, runs):
    ok = [row for row in rows if not row["errors"]]
    unit = "run" if runs == 1 else "runs"
    print(f"## Differential benchmark ({runs} measured {unit} per mode)\n")
    print("| Program | Status | CHK | swiftc ms | rapid -O ms | ratio | compile ms | .o bytes |")
    print("|:--|:--|--:|--:|--:|--:|--:|--:|")
    for row in rows:
        med = row.get("median_ns", {})
        times = [f"{med[m] / 1e6:.3f}" if m in med else "—" for m in ("swiftc", "-O")]
        ratio = f'{row["ratio"]:.3f}×' if "ratio" in row else "—"
        compile_ms = f'{row["compile_ms"]:.2f}' if "compile_ms" in row else "—"
        passed = not row["errors"]
        fields = [row["name"], "OK" if passed else "FAIL", row.get("chk") if passed else "—",
                  *times, ratio, compile_ms, row.get("object_bytes", "—")]
        print("| " + " | ".join(map(cell, fields)) + " |")
    print(f"\ncoverage={len(ok)}/{SIZE}")
    if ok:
        ratios = [row["ratio"] for row in ok]
        print(f"\nVerified ratios have geometric mean {math.exp(sum(map(math.log, ratios)) / len(ok)):.3f}×"
              f" and median {median(ratios):.3f}×.")
    details = errors + [f'{r["name"]} {e}' for r in rows for e in r["errors"]]
    if details:
        print("\n### Failures\n")
        for message in details:
            print(f"- {cell(message)}")

    slow = slowest(rows)
    compared = [row for row in slow if "reference_profile" in row]
    if compared:
        comparison(compared)
    if slow:
        print("\n### Disassembly above 1.10×\n")
        print("Samples show hot / generated / total. ARC shows retain / release / bridge sites. "
              "Stack density counts stack stores and loads per 100 instructions in the hot function.\n")
        print("| Program | Hottest function | Samples | Stack stores + loads / instructions | "
              "Hot blr | Hot ARC | Top hot bl sites |")
        print("|:--|:--|--:|--:|--:|--:|:--|")
        for row in slow:
            p = row["profile"]
            h = p["hot"]
            print(f'| {row["name"]} | `{cell(p["function"])}` | {p["hits"]}/{p["in_program"]}/{p["samples"]} | '
                  f'{h["stores"]} + {h["loads"]} / {h["instructions"]} ({h["stack_pct"]:.1f}%) | '
                  f'{h["blr"]} | {arc(h)} | {calls(h["top"])} |')
        print("\n| Program | All blr | All ARC | Top bl sites in the program |")
        print("|:--|--:|--:|:--|")
        for row in slow:
            stats = row["profile"]["all"]
            print(f'| {row["name"]} | {stats["blr"]} | {arc(stats)} | {calls(stats["top"])} |')
        print("\n| Program | Library samples / total | Leading sampled library symbols |")
        print("|:--|--:|:--|")
        for row in slow:
            p = row["profile"]
            print(f'| {row["name"]} | {p["external"]}/{p["samples"]} | {calls(p["libraries"])} |')
    return len(ok)


def main():
    parser = argparse.ArgumentParser(prog="run_corpus.sh", description=__doc__)
    parser.add_argument("work", type=Path, help=argparse.SUPPRESS)
    parser.add_argument("--runs", type=int, default=5, help="measured runs per mode (default 5)")
    parser.add_argument("--rapid", default=os.getenv("RAPIDC", ROOT / "rapid"))
    parser.add_argument("--sdk-image", type=Path, help="override the SDK image")
    parser.add_argument("--max-load", type=float, help="wait for lower one-minute load before each round")
    parser.add_argument("--compare-top", type=int, default=0, metavar="N",
                        help="also sample swiftc for the N largest verified ratios above 1.10")
    parser.add_argument("--json", type=Path, help="also write raw samples, errors and profiles")
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("--runs must be positive")
    if not 0 <= args.compare_top <= SIZE:
        parser.error(f"--compare-top must be between 0 and {SIZE}")

    if args.max_load is not None and not (0 < args.max_load < math.inf):
        parser.error("--max-load must be finite and positive")

    files, errors = inventory(HERE)
    rows = []
    try:
        tools = Toolchain(args)
        for index in range(1, SIZE + 1):
            matches = files.get(index, [])
            if len(matches) != 1:
                rows.append({"name": f"{index:02}", "errors": [f"expected one file, found {len(matches)}"]})
                continue
            source = matches[0]
            print(f"[{index:02}/{SIZE}] {source.name}", file=sys.stderr, flush=True)
            rows.append(benchmark(source, args.runs, tools, args.max_load))
        if args.compare_top:
            compare_references(rows, tools, args.compare_top, args.max_load)
    except (Failure, OSError, ValueError, KeyError) as error:
        errors.append(f"setup or execution failed, {error}")
    except KeyboardInterrupt:
        errors.append("interrupted")

    passed = report(rows, errors, args.runs)
    if args.json:
        data = {"coverage": f"{passed}/{SIZE}", "runs": args.runs,
                "errors": errors, "programs": rows}
        args.json.write_text(json.dumps(data, indent=2) + "\n")
    return 0 if passed == SIZE and not errors else 1


if __name__ == "__main__":
    sys.exit(main())
