#!/bin/bash
# bash tests/full_programs/check.sh COMPILER SDK_IMAGE [SDK_TABLE]
# Exercise the runner with real builds, then disturb one observation at a time.
set -eu
export SDKROOT=$(xcrun --sdk macosx --show-sdk-path)
export REAL="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
temp=$(mktemp -d)
trap 'rm -rf "$temp"' EXIT
clang -std=c11 -O2 -Wall -Wextra -Werror tests/full_programs.c -o "$temp/runner"
mkdir -p "$temp/cases/sample/"{pair,single,lib,imported/Shapes}
pair="$temp/cases/sample/pair"
printf 'func value() -> Int { 3 }\n' > "$pair/Part.swift"
cat > "$pair/main.swift" <<'SWIFT'
#if DIFFERENT_OUTPUT
print(4)
#else
print(value())
#endif
SWIFT
printf '3\n' > "$pair/expected.txt"
printf 'print(7)\n' > "$temp/cases/sample/single/main.swift"
printf '7\n' > "$temp/cases/sample/single/expected.txt"
printf 'driver none\n' > "$temp/cases/sample/lib/options"
printf 'public func f() -> Int { 4 }\n' > "$temp/cases/sample/lib/Lib.swift"
printf linked > "$temp/cases/sample/lib/expected.txt"
imported="$temp/cases/sample/imported"
printf 'modules Shapes\n' > "$imported/options"
printf 'public func sides() -> Int { 4 }\n' > "$imported/Shapes/Sides.swift"
printf 'import Shapes\nprint(sides())\n' > "$imported/main.swift"
printf '4\n' > "$imported/expected.txt"

cat > "$temp/compiler" <<'DRIVER'
#!/bin/bash
set -eu
test "$1" = --batch
spec=$2
for arg; do
    case "$arg" in --one-report=*) report=${arg#*=} ;; esac
done
if [[ "$ACTION" = different ]]; then set -- "$@" -D DIFFERENT_OUTPUT; fi
"$REAL" "$@" > status
if [[ "$ACTION" = image ]]; then
    mv module.image lost
    cat status
    exit 0
fi
driver=$(awk -F'\t' '$1 ~ /\/main.swift$/ {print $2}' "$spec")
case "$ACTION" in
    ok|different) ;;
    changed)
        if [[ -n "$driver" ]]; then printf '\0' >> ../module-0/0.o; fi ;;
    missing) mv "$driver" lost ;;
    empty) : > "$driver" ;;
    symlink) mv "$driver" lost; ln -s lost "$driver" ;;
    extra) cp "$driver" unexpected.o ;;
    failed) cat status; exit 1 ;;
    no-report) mv "$report" lost ;;
    duplicate) tail -1 status ;;
    odd-index)
        awk -F'\t' 'BEGIN {OFS="\t"} $1==1 && $2=="file" {$1="1x"} {print}' "$report" > altered
        mv altered "$report" ;;
    partial)
        awk -F'\t' '$3!="source" || $5==1' "$report" > altered
        mv altered "$report" ;;
    refusal)
        mv "$driver" lost
        awk -F'\t' 'BEGIN {OFS="\t"} $1==1 && $2=="file" {$3="refused"} {print}' "$report" > altered
        mv altered "$report"
        awk -F'\t' 'BEGIN {OFS="\t"} $2 ~ /\/main.swift$/ {$1="FALLBACK"; $3="fixture"} {print}' status
        exit 0 ;;
    *) exit 2 ;;
esac
cat status
DRIVER
chmod +x "$temp/compiler"
args=(--rapidc "$temp/compiler" --sdk-image "$2" --corpus "$temp/cases" --jobs 1 --files)
if [[ $# -gt 2 ]]; then args+=(--sdk-table "$3"); fi
for mode in 5 6; do
    ACTION=ok "$temp/runner" "${args[@]}" --swift-version "$mode" > "$temp/result" || { cat "$temp/result"; exit 1; }
    grep -q '^PROGRAMS positive=3 executed=3 passed=3 ' "$temp/result"
    grep -q '^CONTROLS rejected=0/0 error_lines=0/0 nonzero=0/0 libraries=1/1$' "$temp/result"
    grep -q '^POSITIVE_FILES swift=5 main=3 written=5 ' "$temp/result"
done
trial() {
    local code=0
    ACTION="$1" "$temp/runner" "${args[@]}" "sample/${4:-pair}" > "$temp/result" || code=$?
    if [[ $code != 1 ]] || ! grep -q "$2" "$temp/result" || ! grep -q "^PROGRAMS positive=1 executed=$3 passed=0 " "$temp/result"; then
        echo "unexpected result for $1" >&2
        cat "$temp/result"
        exit 1
    fi
}
for action in missing empty symlink; do trial "$action" ' missing=1 ' 0; done
trial extra ' extra_files=1 ' 0
trial failed ' compiler_errors=1 ' 0
trial no-report ' unknown=2 ' 0
trial duplicate ' unknown=1 ' 0
trial odd-index ' unknown=1 ' 0
trial refusal ' refused=1 ' 0
trial image ' missing_images=1' 0 imported
trial different ' different=1 ' 1

# A refusal with only one of two required errors must not pass the diagnostic check.
invalid="$temp/cases/sample/invalid"
mkdir "$invalid"
printf 'expect errors\n' > "$invalid/options"
printf 'func first() -> Int { false }\nfunc second() -> Int { false }\n' > "$invalid/Bad.swift"
if swiftc -swift-version 6 -typecheck -parse-as-library "$invalid/Bad.swift" > "$temp/diagnostics" 2>&1; then exit 1; fi
sed -nE 's|^.*/Bad.swift:([0-9]+):[0-9]+: error: (.*)$|Bad.swift:\1: error: \2|p' "$temp/diagnostics" > "$invalid/expected.txt"
test "$(wc -l < "$invalid/expected.txt")" -eq 2
code=0
ACTION=partial "$temp/runner" "${args[@]}" sample/invalid > "$temp/result" || code=$?
if [[ $code != 1 ]] || ! grep -q '^CONTROLS rejected=1/1 error_lines=0/1 ' "$temp/result"; then
    cat "$temp/result"
    exit 1
fi

cat > "$temp/reference" <<'REFERENCE'
#!/bin/bash
case "$*" in
    *Bad.swift*) swiftc "$@" || exit 88 ;;
    *) exec swiftc "$@" ;;
esac
REFERENCE
chmod +x "$temp/reference"
broken() {
    local code=0
    ACTION=ok "$temp/runner" "${args[@]}" "$@" > "$temp/result" || code=$?
    if [[ $code != 2 ]] || ! grep -q ' broken=1 ' "$temp/result"; then
        cat "$temp/result"
        return 1
    fi
}
fail=0
broken --swiftc "$temp/reference" sample/invalid || fail=1
mkdir "$temp/cases/sample/single/Unlisted"
printf 'func invalid(\n' > "$temp/cases/sample/single/Unlisted/Broken.swift"
broken sample/single || fail=1
trial changed ' unknown=1 ' 0 imported
test "$fail" = 0

printf '9\n' > "$pair/expected.txt"
code=0
ACTION=ok "$temp/runner" "${args[@]}" sample/pair > "$temp/result" || code=$?
test "$code" = 2
grep -q ' broken=1 ' "$temp/result"
grep -q '^PROGRAMS positive=0 executed=0 passed=0 ' "$temp/result"
echo 'full_programs controls passed'
