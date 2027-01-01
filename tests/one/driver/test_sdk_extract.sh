#!/bin/bash
# Pass tools/sdk_extract. The fixture is a device and simulator stub with
# one versioned linker directive for each environment.
set -euo pipefail
extract=$1
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/usr/lib"
printf 'Sample\tSample\tclang\t\t\t0\t\t\t\tlibrary:Sample\n' > "$tmp/modules.tsv"
cat > "$tmp/usr/lib/libSample.tbd" <<'END'
--- !tapi-tbd
tbd-version: 4
targets: [ arm64-tvos, arm64-tvos-simulator ]
install-name: '/usr/lib/libSample.dylib'
exports:
  - targets: [ arm64-tvos, arm64-tvos-simulator ]
    symbols: [ '$ld$previous$/lib$1$3$device', '$ld$previous$/lib$1$8$simulator' ]
...
END
read_symbols() {
    "$extract" "$tmp" "arm64-vendor-$target" "$tmp" "$tmp" "$tmp" 2 symbols "$@" 2>"$tmp/log"
}
target=tvos15.0
if read_symbols Sample Absent; then exit 1; fi
grep -q '1 of 2 modules failed' "$tmp/log"
if read_symbols --allow-missing Absent; then exit 1; fi
read_symbols --allow-missing Sample Absent
grep -q '1 of 2 modules failed' "$tmp/log"
grep -q 'device' "$tmp/Sample.symbols.tsv"
if grep -q 'simulator' "$tmp/Sample.symbols.tsv"; then exit 1; fi
target=tvos15.0-simulator
read_symbols Sample
grep -q 'simulator' "$tmp/Sample.symbols.tsv"
if grep -q 'device' "$tmp/Sample.symbols.tsv"; then exit 1; fi

# A foreign enum used only in a signature can need a separate framework.
# A locally defined enum or ambiguous definition must not pull one in.
for name in Codes Left Right; do
    dir="$tmp/System/Library/Frameworks/$name.framework/Headers"
    mkdir -p "$dir"
    touch "$dir/$name.h"
done
printf '#usr\tkind\tflags\nc:@E@Local\t11\t0\nc:@E@Local@Here\t14\t0\nc:@E@Mode\t11\t0\nc:@E@State\t11\t0\n' > "$tmp/Reader.facts.tsv"
printf '#usr\tkind\tflags\nc:@E@Mode@On\t14\t0\n' > "$tmp/Codes.facts.tsv"
printf '#usr\tkind\tflags\nc:@E@Local@There\t14\t0\nc:@E@State@Open\t14\t0\n' > "$tmp/Left.facts.tsv"
printf '#usr\tkind\tflags\nc:@E@State@Closed\t14\t0\n' > "$tmp/Right.facts.tsv"
cat > "$tmp/swift-synthesize-interface" <<'END'
#!/bin/sh
set -eu
while [ "$#" -gt 1 ]; do
    case "$1" in
        -o) interface=$2 ;;
        -output-dir) graph=$2 ;;
        -include) test "$2" = -Xcc && defs=$3 ;;
    esac
    shift
done
test "$(cat "$defs")" = '#include <Codes/Codes.h>'
if [ -n "${interface-}" ]; then
    : > "$interface"
else
    printf '{"symbols":[],"relationships":[]}' > "$graph/Reader.symbols.json"
fi
printf 'ok\n' >> "${0%/*}/calls"
END
cat > "$tmp/swift-frontend" <<'END'
#!/bin/sh
echo '{"items":[]}'
END
chmod +x "$tmp/swift-synthesize-interface" "$tmp/swift-frontend"
ln -s swift-synthesize-interface "$tmp/swift-symbolgraph-extract"
"$extract" "$tmp" arm64-vendor-ios15.0 "$tmp" "$tmp" "$tmp" 1 clang Reader
test "$(grep -c '^ok$' "$tmp/calls")" = 3
