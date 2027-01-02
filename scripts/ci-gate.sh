#!/usr/bin/env bash
# End-to-end verification gate for rapid.
#
# Usage:
#   scripts/ci-gate.sh [--jobs N] [--allow-dirty] [--skip-corpus]
#                      [--corpus-only] [--shard K/N] [--baseline PATH]
#                      [--fast] [--p42-only]
#
# Stages:
#   1. Build all toolchain binaries (make all)
#   2. Build and run unit/proof suites (make one_test + tests/one/*)
#   3. Build and run build-driver tests (tests/test_ext_rapidc_build)
#   4. Run the Swift feature corpus via tests/full_programs.c (optionally sharded)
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
CORPUS_ONLY=0
FAST=0
P42_ONLY=0
SHARD=""
BASELINE=""

while [ $# -gt 0 ]; do
    case "$1" in
        --jobs) JOBS="${2:?missing value for --jobs}"; shift 2 ;;
        --allow-dirty) ALLOW_DIRTY=1; shift ;;
        --skip-corpus) SKIP_CORPUS=1; shift ;;
        --corpus-only) CORPUS_ONLY=1; shift ;;
        --fast) FAST=1; shift ;;
        --p42-only) P42_ONLY=1; shift ;;
        --shard) SHARD="${2:?missing value for --shard}"; shift 2 ;;
        --baseline) BASELINE="${2:?missing value for --baseline}"; shift 2 ;;
        -h|--help)
            sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "ci-gate.sh: unknown option '$1'" >&2
            exit 2
            ;;
    esac
done

SHARD_INDEX=0
SHARD_COUNT=0
if [ -n "$SHARD" ]; then
    if ! [[ "$SHARD" =~ ^([0-9]+)/([0-9]+)$ ]]; then
        echo "ci-gate.sh: invalid --shard '$SHARD' (expected K/N)" >&2
        exit 2
    fi
    SHARD_INDEX="${BASH_REMATCH[1]}"
    SHARD_COUNT="${BASH_REMATCH[2]}"
    if [ "$SHARD_INDEX" -lt 1 ] || [ "$SHARD_COUNT" -lt 1 ] || [ "$SHARD_INDEX" -gt "$SHARD_COUNT" ]; then
        echo "ci-gate.sh: --shard '$SHARD' must satisfy 1 <= K <= N" >&2
        exit 2
    fi
fi

if [ -z "$BASELINE" ]; then
    BASELINE="scripts/corpus-known-refusals.txt"
fi

MODE_LABEL=""
if [ "$FAST" -eq 1 ]; then MODE_LABEL=" mode=fast"; fi
if [ "$P42_ONLY" -eq 1 ]; then MODE_LABEL=" mode=p42-only"; fi
echo "[ci-gate] root=$REPO_ROOT jobs=$JOBS mem=${RAPIDC_MAX_MEM_MB}MB sec=${RAPIDC_MAX_SEC}s${SHARD:+ shard=$SHARD}${MODE_LABEL} baseline=$BASELINE"

if [ "$ALLOW_DIRTY" -eq 0 ] && [ -n "$(git status --porcelain --untracked-files=no)" ]; then
    echo "ci-gate.sh: working tree has uncommitted tracked changes (pass --allow-dirty to override)" >&2
    exit 1
fi

if [ "$P42_ONLY" -eq 1 ]; then
    echo "[p42] Building and running build/obj/tests/one/P42/test_all ..."
    make -j"$JOBS" build/obj/tests/one/P42/test_all
    ./build/obj/tests/one/P42/test_all
    echo "[ci-gate] PASS"
    exit 0
fi

if [ "$CORPUS_ONLY" -eq 0 ]; then
    echo "[1/6] Building toolchain (make -j$JOBS all) ..."
    make -j"$JOBS" all

    echo "[2/6] Building and running unit & proof suites (make -j$JOBS one_test) ..."
    make -j"$JOBS" one_test
    P42_BIN="build/obj/tests/one/P42/test_all"
    P42_PID=""
    P42_LOG=""
    if [ "$FAST" -eq 0 ] && [ "$JOBS" -ge 2 ] && [ -x "$P42_BIN" ]; then
        P42_LOG="/tmp/rapid-gate-p42-$$.log"
        echo "  -> $P42_BIN (parallel)"
        "$P42_BIN" >"$P42_LOG" 2>&1 &
        P42_PID=$!
    fi
    for bin in build/obj/tests/one/*/test_all; do
        if [ -x "$bin" ]; then
            if [ "$bin" = "$P42_BIN" ] && { [ "$FAST" -eq 1 ] || [ -n "$P42_PID" ]; }; then continue; fi
            echo "  -> $bin"
            "$bin"
        fi
    done
    for bin in build/obj/tests/one/proof_*/test_*; do
        if [ -x "$bin" ] && [ "$(basename "$bin")" != "test_all" ]; then
            echo "  -> $bin"
            "$bin"
        fi
    done

    echo "[3/6] Building and running build-driver suite ..."
    make -j"$JOBS" tests/test_ext_rapidc_build
    ./tests/test_ext_rapidc_build

    if [ -n "$P42_PID" ]; then
        P42_RC=0
        wait "$P42_PID" || P42_RC=$?
        cat "$P42_LOG"
        rm -f "$P42_LOG"
        if [ "$P42_RC" -ne 0 ]; then
            echo "ci-gate.sh: $P42_BIN failed with exit code $P42_RC" >&2
            exit "$P42_RC"
        fi
    fi
else
    echo "[1-3/6] Skipping full build, unit/proof, and driver suites (--corpus-only)"
    if [ -x "./rapid" ]; then
        ln -sf ../rapid compiler/rapidc_v6
    else
        echo "  building ./rapid + compiler/rapidc_v6 (make -j$JOBS rapid compiler/rapidc_v6) ..."
        make -j"$JOBS" rapid compiler/rapidc_v6
    fi
fi

if [ "$SKIP_CORPUS" -eq 0 ]; then
    echo "[4/6] Running Swift feature corpus${SHARD:+ (shard $SHARD)} ..."
    SDK_IMG="${RAPID_MACOS_SDK_IMAGE:-$HOME/.cache/rapid/sdk-macos-format6.img}"
    if [ ! -f "$SDK_IMG" ]; then
        echo "  SDK image missing ($SDK_IMG) — generating via ./rapid sdk init --platform macos --allow-missing --jobs $JOBS"
        ./rapid sdk init --platform macos --allow-missing --jobs "$JOBS"
    fi

    SHARD_FEATURES=()
    SMOKE_CASES=()
    if [ "$SHARD_COUNT" -gt 0 ]; then
        IDX=0
        while IFS= read -r dir; do
            feat="$(basename "$dir")"
            if [ $((IDX % SHARD_COUNT)) -eq $((SHARD_INDEX - 1)) ]; then
                SHARD_FEATURES+=("$feat")
            fi
            IDX=$((IDX + 1))
        done < <(find tests/features -mindepth 1 -maxdepth 1 -type d | sort)
        if [ "${#SHARD_FEATURES[@]}" -eq 0 ]; then
            echo "ci-gate.sh: shard $SHARD selected 0 features" >&2
            exit 2
        fi
        echo "  shard features (${#SHARD_FEATURES[@]}): ${SHARD_FEATURES[*]}"
    elif [ "$FAST" -eq 1 ]; then
        while IFS= read -r line; do
            case "$line" in
                ""|\#*) continue ;;
                *) SMOKE_CASES+=("$line") ;;
            esac
        done < scripts/corpus-smoke-cases.txt
        if [ "${#SMOKE_CASES[@]}" -eq 0 ]; then
            echo "ci-gate.sh: smoke corpus list is empty" >&2
            exit 2
        fi
        echo "  smoke cases (${#SMOKE_CASES[@]})"
    fi

    RUNNER="/tmp/rapid-gate-full-programs-$$"
    CORPUS_LOG="/tmp/rapid-gate-corpus-$$.log"
    trap 'rm -f "$RUNNER" "$CORPUS_LOG"' EXIT
    clang -std=c11 -O2 -Wall -Wextra -Werror tests/full_programs.c -o "$RUNNER"
    CORPUS_ARGS=(--rapidc compiler/rapidc_v6 --sdk-image "$SDK_IMG" --corpus tests/features --jobs "$JOBS")
    if [ -n "${RAPID_CORPUS_CACHE:-}" ]; then
        if [ "${RAPID_CORPUS_CACHE_WRITE:-0}" = "1" ]; then
            mkdir -p "$RAPID_CORPUS_CACHE"
            CORPUS_ARGS+=(--cache "$RAPID_CORPUS_CACHE" --write-cache)
        elif [ -d "$RAPID_CORPUS_CACHE" ]; then
            CORPUS_ARGS+=(--cache "$RAPID_CORPUS_CACHE")
        fi
    fi
    if [ "${#SHARD_FEATURES[@]}" -gt 0 ]; then
        CORPUS_ARGS+=("${SHARD_FEATURES[@]}")
    elif [ "${#SMOKE_CASES[@]}" -gt 0 ]; then
        CORPUS_ARGS+=("${SMOKE_CASES[@]}")
    fi
    CORPUS_RC=0
    "$RUNNER" "${CORPUS_ARGS[@]}" >"$CORPUS_LOG" 2>&1 || CORPUS_RC=$?
    tail -n 20 "$CORPUS_LOG"
    if [ "$CORPUS_RC" -ge 3 ]; then
        echo "ci-gate.sh: full_programs aborted with exit code $CORPUS_RC" >&2
        exit "$CORPUS_RC"
    fi
    if [ "${#SMOKE_CASES[@]}" -gt 0 ]; then
        FILTER_MODE="smoke"
        FILTER_ITEMS=("${SMOKE_CASES[@]}")
    else
        FILTER_MODE="shard"
        FILTER_ITEMS=("${SHARD_FEATURES[@]+"${SHARD_FEATURES[@]}"}")
    fi
    python3 - "$CORPUS_LOG" "$BASELINE" "$SHARD_COUNT" "$FILTER_MODE" "${FILTER_ITEMS[@]+"${FILTER_ITEMS[@]}"}" <<'PY'
import re, sys
from pathlib import Path

log_path, base_path = Path(sys.argv[1]), Path(sys.argv[2])
shard_count = int(sys.argv[3])
filter_mode = sys.argv[4]
filter_items = set(sys.argv[5:])
is_smoke = filter_mode == "smoke"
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

bad_verdicts = {"difference", "compiler-error", "foreign-error", "link-error", "run-error", "incomplete"}
bad_cases = []
bad_names = set()
file_details = {}
refused_details = {}
actual_refused = set()
for l in lines:
    if l.startswith("FILE\t"):
        fp = l.split("\t")
        if len(fp) >= 4:
            file_details.setdefault(fp[1], []).append(l)
        continue
    if not l.startswith("CASE\t"):
        continue
    p = l.split("\t")
    if len(p) >= 4 and p[2] == "positive":
        if p[3] in bad_verdicts:
            bad_cases.append(l)
            bad_names.add(p[1])
        elif p[3] == "refused":
            actual_refused.add(p[1])
            refused_details[p[1]] = p[6] if len(p) >= 7 else ""

if bad_cases:
    print(f"[ci-gate] Non-passing executed case(s) ({len(bad_cases)}):")
    for l in bad_cases:
        print("  " + l)
        cname = l.split("\t")[1]
        for fl in file_details.get(cname, []):
            print("    " + fl)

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
    if len(parts) != 2 or parts[0] != parts[1] or (shard_count == 0 and int(parts[1]) == 0):
        errors.append(f"CONTROLS rejected={rej} (expected N/N)")

if not programs:
    errors.append("missing PROGRAMS summary line")
else:
    for k in ("different", "incomplete", "compiler_errors", "foreign_errors", "link_errors", "run_errors"):
        if int(programs.get(k, -1)) != 0:
            errors.append(f"PROGRAMS {k}={programs.get(k)} (expected 0)")
    executed = int(programs.get("executed", 0))
    passed = int(programs.get("passed", 0))
    min_exec = max(1, len(filter_items) - 5) if is_smoke else (max(1, 1000 // shard_count) if shard_count > 0 else 2000)
    if executed < min_exec or passed != executed:
        errors.append(f"PROGRAMS passed={passed} executed={executed} (expected >= {min_exec} and all passing)")

known = {l.strip() for l in base_path.read_text().splitlines() if l.strip() and not l.strip().startswith("#")}
if is_smoke:
    known = {c for c in known if c in filter_items}
elif filter_items:
    known = {c for c in known if c.split("/", 1)[0] in filter_items}

new_refusals = sorted(actual_refused - known)
fixed_refusals = sorted(known - actual_refused)

if new_refusals:
    print(f"[ci-gate] NEW positive refusal(s) ({len(new_refusals)}):")
    for c in new_refusals:
        detail = refused_details.get(c, "")
        print(f"  {c}" + (f"\t{detail}" if detail else ""))
        for fl in file_details.get(c, []):
            print("    " + fl)
    errors.append(f"{len(new_refusals)} NEW positive refusal(s): " + ", ".join(new_refusals))
if fixed_refusals:
    print(f"[ci-gate] NOTE: {len(fixed_refusals)} previously refused case(s) no longer refuse; tighten {base_path}: " + ", ".join(fixed_refusals))

if errors:
    for e in errors:
        print(f"ci-gate.sh: FAIL — {e}", file=sys.stderr)
    sys.exit(1)
print(f"[ci-gate] corpus ratchet PASS: executed={programs['executed']} passed={programs['passed']} known_refusals={len(actual_refused)}/{len(known)}")
PY
    rm -f "$RUNNER" "$CORPUS_LOG"
    trap - EXIT
else
    echo "[4/6] Skipping Swift feature corpus (--skip-corpus)"
fi

if [ "$CORPUS_ONLY" -eq 0 ]; then
    echo "[5/6] Running zero-leak gate ..."
    if [ "$ALLOW_DIRTY" -eq 0 ]; then
        if [ -x ./scripts/cut-release.sh ]; then
            dist_check="$(mktemp -d /tmp/rapid-gate-dist-check-XXXXXX)"
            trap 'rm -rf "$dist_check"' EXIT
            ./scripts/cut-release.sh --check-only --out "$dist_check"
            rm -rf "$dist_check"
            trap - EXIT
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
else
    echo "[5-6/6] Skipping release check and extra suite (--corpus-only)"
fi

echo "[ci-gate] PASS"
