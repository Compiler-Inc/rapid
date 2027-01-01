#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="${REPO_ROOT:-$(cd "$SCRIPT_DIR/../.." && pwd)}"
RAPIDC="${RAPIDC:-$REPO_ROOT/compiler/rapidc_v6}"
STRESS_DIR="${STRESS_DIR:-$SCRIPT_DIR}"
FUZZ_COUNT="${FUZZ_COUNT:-8}"
RUN_TIMEOUT_SEC="${RUN_TIMEOUT_SEC:-15}"
WORK="${WORK:-$(mktemp -d "${TMPDIR:-/tmp}/stress_edge.XXXXXX")}"
KEEP_WORK="${KEEP_WORK:-0}"
trap 'if [ "$KEEP_WORK" != "1" ]; then rm -rf "$WORK"; fi' EXIT

if [ ! -x "$RAPIDC" ]; then
    echo "error: rapidc_v6 not found at $RAPIDC" >&2
    exit 1
fi

IMG_VER="$(sed -n 's/^#define SDK_IMG_VERSION \([0-9]*\)u.*/\1/p' "$REPO_ROOT/sdk/sdk_image_format.h" 2>/dev/null || echo 6)"
MAC_IMG="${MAC_IMG:-${RAPID_SDK_IMAGE:-$HOME/.cache/rapid/sdk-macos-format${IMG_VER}.img}}"
IOS_IMG="${IOS_IMG:-${RAPID_IOS_SDK_IMAGE:-$HOME/.cache/rapid/sdk-ios-format${IMG_VER}.img}}"
MODE="${STRESS_MODE:-auto}"

if [ "$MODE" = "auto" ]; then
    if [ -f "$MAC_IMG" ]; then
        MODE="macos"
    elif [ -f "$IOS_IMG" ]; then
        MODE="ios-sim"
    else
        echo "error: neither $MAC_IMG nor $IOS_IMG found" >&2
        exit 1
    fi
fi

if [ "$MODE" = "macos" ]; then
    SDK_IMAGE="$MAC_IMG"
    TARGET="arm64-apple-macosx26.0"
    SDK_PATH="$(xcrun --sdk macosx --show-sdk-path)"
    SWIFTC_CMD=(xcrun --sdk macosx swiftc)
    RUN_PREFIX=()
else
    SDK_IMAGE="$IOS_IMG"
    TARGET="arm64-apple-ios26.0-simulator"
    SDK_PATH="$(xcrun --sdk iphonesimulator --show-sdk-path)"
    SWIFTC_CMD=(xcrun --sdk iphonesimulator swiftc)
    SIM_ID="${SIM_ID:-$(xcrun simctl list devices booted 2>/dev/null | sed -n 's/.*(\([0-9A-F-]\{36\}\)) (Booted).*/\1/p' | head -n 1)}"
    if [ -z "$SIM_ID" ]; then
        echo "error: no booted iOS simulator found for ios-sim mode" >&2
        exit 1
    fi
    RUN_PREFIX=(xcrun simctl spawn "$SIM_ID")
fi

while [ $# -gt 0 ]; do
    case "$1" in
        --rapidc) RAPIDC="$2"; shift 2 ;;
        --fuzz) FUZZ_COUNT="$2"; shift 2 ;;
        --keep-work) KEEP_WORK=1; shift ;;
        *) echo "unknown arg: $1" >&2; exit 2 ;;
    esac
done

echo "stress_edge: mode=$MODE target=$TARGET fuzz=$FUZZ_COUNT"
echo "stress_edge: rapidc=$RAPIDC"
echo "stress_edge: swiftc=$("${SWIFTC_CMD[@]}" --version 2>/dev/null | head -n 1)"

compile_rapidc() {
    local opt="$1" src="$2" out="$3" obj="$3.o"
    RAPIDC_MAX_MEM_MB="${RAPIDC_MAX_MEM_MB:-2048}" \
    RAPIDC_MAX_SEC="${RAPIDC_MAX_SEC:-60}" \
    "$RAPIDC" "$opt" -c "$src" -o "$obj" -target "$TARGET" --sdk-image "$SDK_IMAGE" --one-open=all >/dev/null
    clang -target "$TARGET" -isysroot "$SDK_PATH" "$obj" -o "$out" -lswiftCore -lswiftDarwin -lswift_Concurrency >/dev/null
}

compile_swiftc() {
    local src="$1" out="$2"
    "${SWIFTC_CMD[@]}" -O -target "$TARGET" "$src" -o "$out" >/dev/null
}

run_capture() {
    local bin="$1" out_file="$2"
    local rc=0
    if [ ${#RUN_PREFIX[@]} -gt 0 ]; then
        env MallocScribble=1 perl -e 'alarm shift; exec @ARGV or exit 127' "$RUN_TIMEOUT_SEC" "${RUN_PREFIX[@]}" "$bin" >"$out_file" 2>/dev/null || rc=$?
    else
        env MallocScribble=1 perl -e 'alarm shift; exec @ARGV or exit 127' "$RUN_TIMEOUT_SEC" "$bin" >"$out_file" 2>/dev/null || rc=$?
    fi
    return "$rc"
}

is_clean_trap() {
    local rc="$1"
    case "$rc" in
        132|133|134|138) return 0 ;;
        *) return 1 ;;
    esac
}

# Build and run pure-C23 differential fuzz generator into $WORK/fuzz
FUZZ_DIR="$WORK/fuzz"
mkdir -p "$FUZZ_DIR"
if [ "$FUZZ_COUNT" -gt 0 ]; then
    clang -std=c23 -O2 -Wall -Wextra -Werror "$STRESS_DIR/gen_fuzz.c" -o "$WORK/gen_fuzz"
    "$WORK/gen_fuzz" "$FUZZ_DIR" "$FUZZ_COUNT"
fi

RESULTS_TSV="$WORK/results.tsv"
: > "$RESULTS_TSV"

run_case() {
    local src="$1"
    local name
    name="$(basename "$src" .swift)"
    local is_trap=0
    case "$name" in
        trap_*) is_trap=1 ;;
    esac

    local sw_bin="$WORK/${name}.swiftcO"
    local sw_out="$WORK/${name}.sw.out"
    local sw_rc=0
    if ! compile_swiftc "$src" "$sw_bin" 2>"$WORK/${name}.sw.err"; then
        local d
        d="$(head -n 2 "$WORK/${name}.sw.err" | tr '\t\n' '  ' | cut -c1-120)"
        printf "%s\tSWIFTC_FAIL\t-\t-\t-\t%s\n" "$name" "$d" >> "$RESULTS_TSV"
        return 0
    fi
    run_capture "$sw_bin" "$sw_out" || sw_rc=$?

    local opts=(-Onone -O -Osize)
    local statuses=()
    local details=()
    for opt in "${opts[@]}"; do
        local tag="${opt#-}"
        local bin="$WORK/${name}.${tag}"
        local out="$WORK/${name}.${tag}.out"
        local err="$WORK/${name}.${tag}.err"
        local rc=0
        if ! compile_rapidc "$opt" "$src" "$bin" 2>"$err"; then
            local msg
            msg="$(head -n 1 "$err" | tr '\t\n' '  ' | cut -c1-60)"
            statuses+=("COMPILE_FAIL")
            details+=("${tag}:${msg}")
            continue
        fi
        run_capture "$bin" "$out" || rc=$?

        if [ "$is_trap" = "1" ]; then
            if [ "$rc" = "0" ] || grep -q "SHOULD_TRAP:" "$out" 2>/dev/null; then
                statuses+=("NO_TRAP(rc=$rc)")
                details+=("${tag}:exited_$rc")
            elif is_clean_trap "$rc"; then
                statuses+=("TRAP_OK($rc)")
            elif [ "$rc" = "142" ]; then
                statuses+=("TIMEOUT")
                details+=("${tag}:timeout")
            else
                statuses+=("TRAP_ODD($rc)")
                details+=("${tag}:rc=$rc(sw=$sw_rc)")
            fi
        else
            if [ "$rc" != "$sw_rc" ]; then
                statuses+=("EXIT($rc!=$sw_rc)")
                details+=("${tag}:rc=$rc")
            elif ! cmp -s "$sw_out" "$out"; then
                local got exp
                exp="$(head -n 1 "$sw_out" | tr '\t\n' ' ' | cut -c1-40)"
                got="$(head -n 1 "$out" | tr '\t\n' ' ' | cut -c1-40)"
                statuses+=("MISMATCH")
                details+=("${tag}:exp=[$exp] got=[$got]")
            else
                statuses+=("OK")
            fi
        fi
    done

    local detail_str=""
    if [ ${#details[@]} -gt 0 ]; then
        detail_str="$(IFS='; '; echo "${details[*]}")"
    fi
    printf "%s\t%s\t%s\t%s\t%s\t%s\n" \
        "$name" "sw=$sw_rc" "${statuses[0]}" "${statuses[1]}" "${statuses[2]}" "$detail_str" >> "$RESULTS_TSV"
}

for src in "$STRESS_DIR"/*.swift; do
    [ -f "$src" ] || continue
    run_case "$src"
done
for src in "$FUZZ_DIR"/*.swift; do
    [ -f "$src" ] || continue
    run_case "$src"
done

python3 - "$RESULTS_TSV" << 'PYEOF'
import sys

path = sys.argv[1]
rows = []
with open(path) as f:
    for line in f:
        parts = line.rstrip("\n").split("\t")
        if len(parts) < 5:
            continue
        detail = parts[5] if len(parts) > 5 else ""
        rows.append((parts[0], parts[1], parts[2], parts[3], parts[4], detail))

print(f"{'test':<32} {'oracle':<7} {'-Onone':<16} {'-O':<16} {'-Osize':<16} detail")
print("-" * 112)
counts = {k: {"PASS": 0, "FAIL": 0} for k in ("Onone", "O", "Osize")}
sw_fail = 0
for name, sw, on, o, osz, detail in rows:
    print(f"{name:<32} {sw:<7} {on:<16} {o:<16} {osz:<16} {detail}")
    if sw == "SWIFTC_FAIL":
        sw_fail += 1
        continue
    for key, st in (("Onone", on), ("O", o), ("Osize", osz)):
        if st == "OK" or st.startswith("TRAP_OK("):
            counts[key]["PASS"] += 1
        else:
            counts[key]["FAIL"] += 1

print("-" * 112)
total = len(rows) - sw_fail
for key in ("Onone", "O", "Osize"):
    p, fl = counts[key]["PASS"], counts[key]["FAIL"]
    print(f"SUMMARY -{key:<6}: PASS={p}/{total} FAIL={fl}")
if sw_fail:
    print(f"SWIFTC_FAIL={sw_fail}")

bad = any(counts[k]["FAIL"] > 0 for k in ("Onone", "O", "Osize")) or sw_fail > 0
sys.exit(1 if bad else 0)
PYEOF
