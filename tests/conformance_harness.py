#!/usr/bin/env python3
"""
Differential Swift 6 conformance harness: rapidc_v6 vs swiftc 6.4.4.

The corpus lives in test_ext_swift_conformance.c. Build that file, then:

  conformance_harness.py run --corpus <test binary> --compiler <rapidc_v6>
  conformance_harness.py run --corpus <test binary> --oracle-only
  conformance_harness.py merge <report.json> <report.json> ...
  conformance_harness.py embed <case dir> <test_ext_swift_conformance.c>

`run` also accepts a directory of cases, which is how new cases are written:
<dir>/<category>/<name>.swift, first line `// conformance: run` or
`// conformance: reject`. `embed` folds such a directory into the C table.

run cases    pass when the program builds and its exit status and stdout bytes
             equal the oracle's, and `leaks -atExit` finds 0 bytes. A program
             that ends in a trap or abort has no at-exit state, so only its status and
             stdout are compared.
reject cases pass when the compiler reports an error on a line where the oracle
             reports one. Declining to compile ("FALLBACK") is counted as
             unsupported, never as a correct rejection.

No expected output is stored: every expectation comes from the oracle. A case
the oracle does not handle cleanly is an invalid case and fails the run.
Compatible with Python 3.9+.
"""
from __future__ import annotations

import argparse
import base64
import collections
import concurrent.futures
import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from typing import Any, Dict, List, NamedTuple, Optional, Set, Tuple

ORACLE_VERSION = "6.4.4"
ORACLE_FLAGS = ["-swift-version", "6", "-Onone", "-module-name", "Main"]
RUN_TIMEOUT = 5
COMPILE_TIMEOUT = 60
MAX_JOBS = 4
HEADER = re.compile(r"\A// conformance: (run|reject)\n")
NAME = re.compile(r"[a-z0-9]+(?:_[a-z0-9]+)*\Z")
ERROR_LINE = re.compile(r"^[^\n]*?:(\d+):\d+: error: (.*)$", re.M)
LEAK_LINE = re.compile(r"(\d+) leaks? for (\d+) total leaked bytes")
BEGIN_MARK = "/* BEGIN CASES */\n"
END_MARK = "/* END CASES */\n"


class Case(NamedTuple):
    category: str
    name: str
    kind: str
    source: str

    @property
    def id(self) -> str:
        return f"{self.category}/{self.name}"


class Proc(NamedTuple):
    code: Optional[int]  # None on timeout
    out: bytes
    err: bytes


def spawn(cmd: List[str], timeout: float, cwd: Optional[str] = None) -> Proc:
    """Run cmd in its own process group so a timeout also ends its children."""
    p = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, cwd=cwd, start_new_session=True)
    try:
        out, err = p.communicate(timeout=timeout)
        return Proc(p.returncode, out, err)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(p.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        out, err = p.communicate()
        return Proc(None, out, err)


def text(b: bytes) -> str:
    return b.decode("utf-8", "replace")


def error_lines(output: str) -> Dict[int, List[str]]:
    found: Dict[int, List[str]] = {}
    for line, message in ERROR_LINE.findall(output):
        found.setdefault(int(line), []).append(message.strip())
    return found


def load_dir(root: str) -> List[Case]:
    cases = []
    for category in sorted(os.listdir(root)):
        sub = os.path.join(root, category)
        if not os.path.isdir(sub):
            continue
        for entry in sorted(os.listdir(sub)):
            stem, ext = os.path.splitext(entry)
            if ext != ".swift":
                continue
            with open(os.path.join(sub, entry), encoding="utf-8", newline="") as f:
                source = f.read()
            header = HEADER.match(source)
            if not header or not NAME.match(stem) or not NAME.match(category):
                raise SystemExit(f"{sub}/{entry}: bad name or missing conformance header")
            cases.append(Case(category, stem, header.group(1), source))
    return cases


def load_corpus(path: str, scratch: str) -> List[Case]:
    if os.path.isdir(path):
        return load_dir(path)
    out = os.path.join(scratch, "corpus")
    os.makedirs(out)
    p = spawn([os.path.abspath(path), "--extract", out], COMPILE_TIMEOUT)
    if p.code != 0:
        raise SystemExit(f"{path} --extract failed: {text(p.err)}")
    return load_dir(out)


class Harness:
    def __init__(self, args: argparse.Namespace, scratch: str):
        self.args = args
        self.scratch = scratch
        self.sdk = subprocess.check_output(["xcrun", "--show-sdk-path"], text=True).strip()
        self.swiftc = subprocess.check_output(["xcrun", "-f", "swiftc"], text=True).strip()
        self.clang = subprocess.check_output(["xcrun", "-f", "clang"], text=True).strip()
        version = subprocess.run([self.swiftc, "--version"], text=True, capture_output=True).stdout
        if f"Swift version {ORACLE_VERSION} " not in version:
            raise SystemExit(f"oracle must be swiftc {ORACLE_VERSION}, found: {version.strip()}")
        self.oracle_key = version + self.sdk + " ".join(ORACLE_FLAGS)
        self.sdk_table = ["--sdk-table", os.path.abspath(args.sdk_table)] if args.sdk_table else []
        toolchain = os.path.dirname(os.path.dirname(self.swiftc))
        self.link_flags = [
            "-arch", "arm64", "-isysroot", self.sdk,
            "-L", os.path.join(toolchain, "lib/swift/macosx"),
            "-L", os.path.join(self.sdk, "usr/lib/swift"),
            "-Wl,-rpath,/usr/lib/swift", "-framework", "Foundation",
            "-lswiftCore", "-lswiftSwiftOnoneSupport", "-lswift_Concurrency",
            "-lswift_StringProcessing", "-lswiftSynchronization", "-lswiftDispatch",
            "-lswiftObjectiveC", "-lswiftDarwin",
        ]

    # -- shared -----------------------------------------------------------

    def leaked(self, exe: str) -> Tuple[Optional[int], str]:
        """Bytes leaked at exit, or None with the reason they are unknown."""
        why = ""
        for _ in range(2):  # attaching can fail transiently on a busy host
            p = spawn(["/usr/bin/leaks", "-atExit", "--", exe], RUN_TIMEOUT * 3)
            m = LEAK_LINE.search(text(p.out))
            if m:
                return int(m.group(2)), m.group(0)
            why = "leaks timed out" if p.code is None else text(p.out + p.err)[-300:]
        return None, why

    # -- oracle -----------------------------------------------------------

    def oracle(self, case: Case, src: str, work: str) -> Dict[str, Any]:
        cache = None
        if self.args.cache:
            digest = hashlib.sha256((self.oracle_key + "\0" + case.source).encode()).hexdigest()
            cache = os.path.join(self.args.cache, digest + ".json")
            if os.path.exists(cache):
                with open(cache, encoding="utf-8") as f:
                    return json.load(f)
        result = self.oracle_uncached(case, src, work)
        if cache and not result.get("invalid"):
            tmp = f"{cache}.{os.getpid()}.{case.name}"
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(result, f)
            os.replace(tmp, cache)
        return result

    def oracle_uncached(self, case: Case, src: str, work: str) -> Dict[str, Any]:
        exe = os.path.join(work, "oracle")
        # A full build, not -typecheck: initialization, exclusivity and
        # isolation errors are only reported by later passes.
        c = spawn([self.swiftc, *ORACLE_FLAGS, "-o", exe, src], COMPILE_TIMEOUT, work)
        errors = error_lines(text(c.out + c.err))
        if c.code is None:
            return {"invalid": "oracle compile timed out"}
        if case.kind == "reject":
            if c.code == 0:
                return {"invalid": "oracle accepts this reject case"}
            if c.code != 1 or not errors:
                return {"invalid": f"oracle failed without a located error: {text(c.err)[-300:]}"}
            return {"errors": {str(k): v for k, v in errors.items()}}
        if c.code != 0:
            return {"invalid": "oracle rejects this run case: " + text(c.err)[-600:]}
        first = spawn([exe], RUN_TIMEOUT, work)
        if first.code is None:
            return {"invalid": "oracle program timed out"}
        for _ in range(self.args.repeat - 1):  # hash seeds and scheduling vary per process
            again = spawn([exe], RUN_TIMEOUT, work)
            if (again.code, again.out) != (first.code, first.out):
                return {"invalid": "oracle output differs between runs"}
        if not first.out and first.code >= 0:  # a trap can lose buffered stdout
            return {"invalid": "oracle program prints nothing"}
        result: Dict[str, Any] = {"code": first.code, "out": base64.b64encode(first.out).decode()}
        if first.code >= 0:
            leaked, why = self.leaked(exe)
            if leaked != 0:
                return {"invalid": f"oracle program is not leak free: {why}"}
        elif first.code not in (-signal.SIGTRAP, -signal.SIGABRT):  # runtime checks use both
            return {"invalid": f"oracle program died with signal {-first.code}"}
        return result

    # -- compiler under test ----------------------------------------------

    def candidate(self, case: Case, src: str, work: str, want: Dict[str, Any]) -> Tuple[str, str]:
        obj, exe = os.path.join(work, "rapid.o"), os.path.join(work, "rapid")
        c = spawn([self.args.compiler, "-c", src, "-o", obj, "--target", "macos",
                   "--module-name", "Main", *self.sdk_table], RUN_TIMEOUT, work)
        output = text(c.out) + text(c.err)
        if c.code is None:
            return "compiler_timeout", ""
        if c.code < 0 or c.code >= 128:
            return "compiler_crash", f"status {c.code}: {output[-200:]}"
        verdict = re.search(r"^(OK|ERROR|FALLBACK)\t[^\t\n]*\t?(.*)$", text(c.out), re.M)
        status, reason = verdict.groups() if verdict else ("", output[-200:])

        if case.kind == "reject":
            if c.code == 0:
                return "accepted_invalid", ""
            if status != "ERROR":
                return "unsupported", reason
            mine, theirs = error_lines(output), want["errors"]
            shared = [n for n in mine if str(n) in theirs]
            if not shared:
                return "wrong_line", f"reported {sorted(mine)}, oracle {sorted(map(int, theirs))}: {reason}"
            exact = any(set(mine[n]) & set(theirs[str(n)]) for n in shared)
            return "pass", "same message" if exact else "same line"

        if c.code != 0:
            return ("false_error" if status == "ERROR" else "unsupported"), reason
        if not os.path.exists(obj):
            return "unsupported", "no object written"
        # Load only the libraries the program uses, as the oracle does: merely
        # having Foundation in the process changes some dynamic casts.
        strip = [] if re.search(r"^import Foundation$", case.source, re.M) else ["-Wl,-dead_strip_dylibs"]
        l = spawn([self.clang, *self.link_flags, *strip, obj, "-o", exe], COMPILE_TIMEOUT, work)
        if l.code != 0:
            return "link_fail", text(l.err)[:300]
        r = spawn([exe], RUN_TIMEOUT, work)
        if r.code is None:
            return "run_timeout", ""
        if r.code != want["code"]:
            return "exit_mismatch", f"status {r.code}, oracle {want['code']}"
        expected = base64.b64decode(want["out"])
        if r.out != expected:
            got, exp = r.out.splitlines(), expected.splitlines()
            n = next((i for i, (a, b) in enumerate(zip(got, exp)) if a != b), min(len(got), len(exp)))
            show = lambda ls: repr(text(ls[n]))[:120] if n < len(ls) else "<end>"
            return "stdout_mismatch", f"line {n + 1}: {show(got)}, oracle {show(exp)}"
        if r.code >= 0:
            leaked, why = self.leaked(exe)
            if leaked is None:
                return "leak_check_failed", why
            if leaked:
                return "leak", why
        return "pass", ""

    def check(self, case: Case) -> Dict[str, Any]:
        work = tempfile.mkdtemp(dir=self.scratch)
        try:
            src = os.path.join(work, "case.swift")
            with open(src, "w", encoding="utf-8", newline="") as f:
                f.write(case.source)
            want = self.oracle(case, src, work)
            if "invalid" in want:
                status, detail = "invalid_case", want["invalid"]
            elif self.args.oracle_only:
                status = "valid"
                if case.kind == "reject":
                    detail = "; ".join(f"{n}: {m[0]}" for n, m in want["errors"].items())
                else:
                    detail = f"status {want['code']}, {len(base64.b64decode(want['out']))} bytes"
            else:
                status, detail = self.candidate(case, src, work, want)
            return {"id": case.id, "category": case.category, "kind": case.kind,
                    "status": status, "detail": detail}
        except Exception as e:  # one broken case must not hide the other results
            return {"id": case.id, "category": case.category, "kind": case.kind,
                    "status": "harness_error", "detail": f"{type(e).__name__}: {e}"}
        finally:
            shutil.rmtree(work, ignore_errors=True)


def summarize(results: List[Dict[str, Any]]) -> int:
    """Print the scoreboard and return the process exit status."""
    good = ("pass", "valid")
    totals: Dict[str, List[int]] = collections.OrderedDict()
    for r in results:
        t = totals.setdefault(r["category"], [0, 0])
        t[0] += r["status"] in good
        t[1] += 1
    print(f"{'category':<16}{'pass':>6}{'total':>7}")
    for category, (ok, n) in totals.items():
        print(f"{category:<16}{ok:>6}{n:>7}")
    print("statuses:")
    for status, n in collections.Counter(r["status"] for r in results).most_common():
        print(f"  {status:<18}{n:>5}")
    reasons = collections.Counter(r["detail"] for r in results if r["status"] == "unsupported")
    if reasons:
        print("most common unsupported reasons:")
        for reason, n in reasons.most_common(10):
            print(f"  {n:>4}  {reason}")
    passed = sum(r["status"] in good for r in results)
    print(f"TOTAL pass={passed} fail={len(results) - passed} total={len(results)}")
    if any(r["status"] in ("invalid_case", "harness_error") for r in results):
        return 2
    return 0 if results and passed == len(results) else 1


def write_report(path: Optional[str], results: List[Dict[str, Any]]) -> None:
    if path:
        with open(path, "w", encoding="utf-8") as f:
            json.dump(results, f, indent=1, ensure_ascii=False)
            f.write("\n")


def cmd_run(args: argparse.Namespace) -> int:
    if not args.oracle_only and not args.compiler:
        raise SystemExit("run needs --compiler or --oracle-only")
    if args.compiler:
        args.compiler = os.path.abspath(args.compiler)
    if args.cache:
        args.cache = os.path.abspath(args.cache)
        os.makedirs(args.cache, exist_ok=True)
    index, count = (int(x) for x in args.shard.split("/"))
    if not 1 <= index <= count:
        raise SystemExit("--shard is i/n with 1 <= i <= n")
    started = time.time()
    with tempfile.TemporaryDirectory(prefix="conformance.") as scratch:
        cases = load_corpus(args.corpus, scratch)
        if args.filter:
            cases = [c for c in cases if re.search(args.filter, c.id)]
        cases = cases[index - 1::count]
        if not cases:
            raise SystemExit("no cases selected")
        harness = Harness(args, scratch)
        jobs = max(1, min(args.jobs, MAX_JOBS))
        with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
            results = list(pool.map(harness.check, cases))
    for r in results:
        if r["status"] != "pass" or args.verbose:
            if args.verbose or r["status"] != "valid":
                print(f"{r['status']:<18}{r['id']}: {r['detail']}".replace("\n", "\n    "))
    write_report(args.json, results)
    code = summarize(results)
    print(f"elapsed {time.time() - started:.1f}s")
    return code


def cmd_merge(args: argparse.Namespace) -> int:
    results: List[Dict[str, Any]] = []
    seen: Set[str] = set()
    for path in args.reports:
        with open(path, encoding="utf-8") as f:
            for r in json.load(f):
                if r["id"] in seen:
                    raise SystemExit(f"{r['id']} appears in more than one report")
                seen.add(r["id"])
                results.append(r)
    results.sort(key=lambda r: r["id"])
    write_report(args.json, results)
    return summarize(results)


def c_literal(line: str) -> str:
    out: List[str] = []
    for b in line.encode("utf-8"):
        ch = chr(b)
        if ch in '\\"':
            out.append("\\" + ch)
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\t":
            out.append("\\t")
        elif ch == "?" and out and out[-1] in ("?", "\\?"):
            out.append("\\?")  # no trigraphs
        elif 0x20 <= b < 0x7F:
            out.append(ch)
        elif b == 0:
            raise SystemExit("cases cannot contain NUL")
        else:
            out.append(f"\\{b:03o}")
    return '"' + "".join(out) + '"'


def cmd_embed(args: argparse.Namespace) -> int:
    cases = load_dir(args.cases)
    rows = []
    for c in cases:
        body = c.source[HEADER.match(c.source).end():]  # type: ignore[union-attr]
        lines = "\n".join("     " + c_literal(l) for l in body.splitlines(keepends=True))
        rows.append(f'    {{"{c.category}", "{c.name}", {c.kind.upper()},\n{lines}}},\n')
    with open(args.c_file, encoding="utf-8") as f:
        old = f.read()
    head, rest = old.split(BEGIN_MARK)
    tail = rest.split(END_MARK)[1]
    with open(args.c_file, "w", encoding="utf-8") as f:
        f.write(head + BEGIN_MARK + "".join(rows) + END_MARK + tail)
    print(f"embedded {len(cases)} cases")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Differential Swift 6 conformance harness")
    sub = ap.add_subparsers(dest="command", required=True)
    run = sub.add_parser("run", help="run cases against the oracle and the compiler")
    run.add_argument("--corpus", required=True, help="built corpus binary, or a case directory")
    run.add_argument("--compiler", help="rapidc_v6 binary")
    run.add_argument("--sdk-table", help="SDK table for rapidc_v6")
    run.add_argument("--oracle-only", action="store_true", help="only validate the cases")
    run.add_argument("--repeat", type=int, default=3, help="oracle runs that must agree")
    run.add_argument("--cache", help="directory for oracle results, keyed by source and toolchain")
    run.add_argument("--filter", help="regex over category/name")
    run.add_argument("--shard", default="1/1", help="i/n: every n-th case starting at i")
    run.add_argument("--jobs", type=int, default=MAX_JOBS, help=f"at most {MAX_JOBS}")
    run.add_argument("--json", help="write per-case results here")
    run.add_argument("--verbose", action="store_true", help="also list passing cases")
    run.set_defaults(func=cmd_run)
    merge = sub.add_parser("merge", help="combine shard reports")
    merge.add_argument("reports", nargs="+")
    merge.add_argument("--json")
    merge.set_defaults(func=cmd_merge)
    embed = sub.add_parser("embed", help="write a case directory into the C table")
    embed.add_argument("cases")
    embed.add_argument("c_file")
    embed.set_defaults(func=cmd_embed)
    args = ap.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
