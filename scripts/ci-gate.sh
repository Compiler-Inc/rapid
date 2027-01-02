#!/usr/bin/env bash
# End-to-end verification gate for rapid.
#
# Usage:
#   scripts/ci-gate.sh [--jobs N] [--allow-dirty] [--skip-corpus]
#
# Stages:
#   1. Build all toolchain binaries (make all)
#   2. Build and run unit/proof suites (make one_test + tests/one/*)
#   3. Build and run build-driver tests (tests/test_ext_rapidc_build)
#   4. Run the full Swift feature corpus via tests/full_programs.c
#   5. Run the release zero-leak check (scripts/cut-release.sh --check-only)
#   6. Optional external suite via $RAPID_CI_EXTRA_SUITE
set -euo pipefail

ulimit -c 0
export RAPIDC_MAX_MEM_MB="${RAPIDC_MAX_MEM_MB:-2048}"
export RAPIDC_MAX_SEC="${RAPIDC_MAX_SEC:-60}"

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO_ROOT"

NCPU="$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)"
DEFAULT_JOBS="$NCPU"
if [ "$DEFAULT_JOBS" -gt 6 ]; then DEFAULT_JOBS=6; fi
JOBS="$DEFAULT_JOBS"
ALLOW_DIRTY=0
SKIP_CORPUS=0

while [ $# -gt 0 ]; do
    case "$1" in
        --jobs) JOBS="${2:?missing value for --jobs}"; shift 2 ;;
        --allow-dirty) ALLOW_DIRTY=1; shift ;;
        --skip-corpus) SKIP_CORPUS=1; shift ;;
        -h|--help)
            sed -n '2,13p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "ci-gate.sh: unknown option '$1'" >&2
            exit 2
            ;;
    esac
done

echo "[ci-gate] root=$REPO_ROOT jobs=$JOBS mem=${RAPIDC_MAX_MEM_MB}MB sec=${RAPIDC_MAX_SEC}s"

if [ "$ALLOW_DIRTY" -eq 0 ] && [ -n "$(git status --porcelain --untracked-files=no)" ]; then
    echo "ci-gate.sh: working tree has uncommitted tracked changes (pass --allow-dirty to override)" >&2
    exit 1
fi

echo "[1/6] Building toolchain (make -j$JOBS all) ..."
make -j"$JOBS" all

echo "[2/6] Building and running unit & proof suites (make -j$JOBS one_test) ..."
make -j"$JOBS" one_test
for bin in build/obj/tests/one/*/test_all build/obj/tests/one/proof_*/test_*; do
    if [ -x "$bin" ]; then
        echo "  -> $bin"
        "$bin"
    fi
done

echo "[3/6] Building and running build-driver suite ..."
make -j"$JOBS" tests/test_ext_rapidc_build
./tests/test_ext_rapidc_build

if [ "$SKIP_CORPUS" -eq 0 ]; then
    echo "[4/6] Running full Swift feature corpus ..."
    SDK_IMG="${RAPID_MACOS_SDK_IMAGE:-$HOME/.cache/rapid/sdk-macos-format6.img}"
    if [ ! -f "$SDK_IMG" ]; then
        echo "  SDK image missing ($SDK_IMG) — generating via ./rapid sdk init --platform macos --allow-missing --jobs $JOBS"
        ./rapid sdk init --platform macos --allow-missing --jobs "$JOBS"
    fi
    RUNNER="/tmp/rapid-gate-full-programs-$$"
    CORPUS_LOG="/tmp/rapid-gate-corpus-$$.log"
    BASELINE="scripts/corpus-known-refusals.txt"
    trap 'rm -f "$RUNNER" "$CORPUS_LOG"' EXIT
    clang -std=c11 -O2 -Wall -Wextra -Werror tests/full_programs.c -o "$RUNNER"
    CORPUS_ARGS=(--rapidc compiler/rapidc_v6 --sdk-image "$SDK_IMG" --corpus tests/features --jobs "$JOBS")
    if [ -n "${RAPID_CORPUS_CACHE:-}" ] && [ -d "$RAPID_CORPUS_CACHE" ]; then
        CORPUS_ARGS+=(--cache "$RAPID_CORPUS_CACHE")
    fi
    CORPUS_RC=0
    "$RUNNER" "${CORPUS_ARGS[@]}" >"$CORPUS_LOG" 2>&1 || CORPUS_RC=$?
    tail -n 20 "$CORPUS_LOG"
    if [ "$CORPUS_RC" -ge 3 ]; then
        echo "ci-gate.sh: full_programs aborted with exit code $CORPUS_RC" >&2
        exit "$CORPUS_RC"
    fi
    python3 - "$CORPUS_LOG" "$BASELINE" <<'PY'
import re, sys
from pathlib import Path

log_path, base_path = Path(sys.argv[1]), Path(sys.argv[2])
text = log_path.read_text(errors="replace")
lines = text.splitlines()

def parse_kv(prefix):
    for line in reversed(lines):
        if line.startswith(prefix + " "):
            return dict(re.findall(r"(\w+)=([0-9]+(?:/[0-9]+)?)", line))
    return None

corpus = parse_kv("CORPUS")
controls = parse_kv("CONTROLS")
programs = parse_kv("PROGRAMS")
errors = []

if not corpus:
    errors.append("missing CORPUS summary line")
else:
    for k in ("unknown_rows", "extra_files", "missing_images"):
        if int(corpus.get(k, -1)) != 0:
            errors.append(f"CORPUS {k}={corpus.get(k)} (expected 0)")

if not controls:
    errors.append("missing CONTROLS summary line")
else:
    rej = controls.get("rejected", "")
    parts = rej.split("/")
    if len(parts) != 2 or int(parts[1]) == 0 or parts[0] != parts[1]:
        errors.append(f"CONTROLS rejected={rej} (expected N/N)")

if not programs:
    errors.append("missing PROGRAMS summary line")
else:
    for k in ("different", "incomplete", "compiler_errors", "foreign_errors", "link_errors", "run_errors"):
        if int(programs.get(k, -1)) != 0:
            errors.append(f"PROGRAMS {k}={programs.get(k)} (expected 0)")
    executed = int(programs.get("executed", 0))
    passed = int(programs.get("passed", 0))
    if executed < 2000 or passed != executed:
        errors.append(f"PROGRAMS passed={passed} executed={executed} (expected >= 2000 and all passing)")

known = {l.strip() for l in base_path.read_text().splitlines() if l.strip() and not l.strip().startswith("#")}
actual_refused = {
    p[1] for l in lines
    if l.startswith("CASE\t") and len(p := l.split("\t")) >= 4 and p[2] == "positive" and p[3] == "refused"
}
new_refusals = sorted(actual_refused - known)
fixed_refusals = sorted(known - actual_refused)

if new_refusals:
    errors.append(f"{len(new_refusals)} NEW positive refusal(s): " + ", ".join(new_refusals[:20]))
if fixed_refusals:
    print(f"[ci-gate] NOTE: {len(fixed_refusals)} previously refused case(s) no longer refuse; tighten {base_path}: " + ", ".join(fixed_refusals[:20]))

if errors:
    for e in errors:
        print(f"ci-gate.sh: FAIL — {e}", file=sys.stderr)
    sys.exit(1)
print(f"[ci-gate] corpus ratchet PASS: executed={programs['executed']} passed={programs['passed']} known_refusals={len(actual_refused)}/{len(known)}")
PY
    rm -f "$RUNNER" "$CORPUS_LOG"
    trap - EXIT
else
    echo "[4/6] Skipping full Swift feature corpus (--skip-corpus)"
fi

echo "[5/6] Running zero-leak gate ..."
if [ "$ALLOW_DIRTY" -eq 0 ]; then
    if [ -x ./scripts/cut-release.sh ]; then
        ./scripts/cut-release.sh --check-only --out /tmp/rapid-gate-dist-check
        rm -rf /tmp/rapid-gate-dist-check
    else
        echo "      skipping release export check (scripts/cut-release.sh not present)"
    fi
else
    echo "      skipping cut-release.sh --check-only (--allow-dirty)"
fi

if [ -n "${RAPID_CI_EXTRA_SUITE:-}" ]; then
    echo "[6/6] Running extra suite ($RAPID_CI_EXTRA_SUITE) ..."
    if [ ! -x "$RAPID_CI_EXTRA_SUITE" ]; then
        echo "ci-gate.sh: RAPID_CI_EXTRA_SUITE is not executable: $RAPID_CI_EXTRA_SUITE" >&2
        exit 2
    fi
    "$RAPID_CI_EXTRA_SUITE"
else
    echo "[6/6] No RAPID_CI_EXTRA_SUITE configured"
fi

echo "[ci-gate] PASS"
