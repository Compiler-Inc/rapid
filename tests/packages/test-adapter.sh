#!/bin/bash
# Run from the built tree with the local SDK image. Only temporary sources.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
tree=$(cd "$here/../.." && pwd)
. "$here/results.sh"
. "$here/objects.sh"
t=$(mktemp -d)
trap 'rm -rf "${t:?}"' EXIT
export SDKROOT=$(xcrun --sdk macosx --show-sdk-path)
v=$(sed -n "s/^#define SDK_IMG_VERSION \\([0-9]*\\)u.*/\\1/p" "$tree/sdk/sdk_image_format.h")
export IMAGE=${IMAGE:-${RAPID_SDK_IMAGE:-$HOME/.cache/rapid/sdk-macos-format$v.img}}
export TABLE
export RAPIDC=${RAPIDC:-$tree/compiler/rapidc_v6}
export RECORD_TO=$t/records STOCK=$t/stock PACKAGE_ARGS=$t/arguments
mkdir -p "$RECORD_TO"
"$here/build-arguments.sh" "$PACKAGE_ARGS"
cat > "$STOCK" <<'EOF'
#!/bin/bash
printf '%s\n' "$@" >> "$RECORD_TO/calls"
EOF
chmod +x "$STOCK"
adapter() { perl -e 'alarm 20; exec @ARGV or exit 127' "$here/as-swiftc.sh" "$@"; }
fail() { echo "FAIL: $*" >&2; exit 1; }
refused() {
  if adapter "$@" > "$t/out" 2>&1; then fail "unexpected success for $*"; fi
  [ ! -e "$RECORD_TO/calls" ] || fail "stock called for $*"
}

src="$t/a file.swift"
echo 'public func add(_ x: Int) -> Int { x + 1 }' > "$src"
printf '%s\r\n' "$src" > "$t/list"
printf "'%s' -o '%s'\r\n" "$src" "$t/program" > "$t/inner"
printf '@%s\n' "$t/inner" > "$t/outer"
refused -filelist "$t/list" -o "$t/program"
refused -frontend -emit-object -filelist "$t/missing" -o "$t/obj.o"
refused -c -filelist "$t/list" -o "$t/obj.o"
refused -c -Xfrontend -filelist -Xfrontend "$t/list" -o "$t/obj.o"
refused -emit-object - -o "$t/obj"
refused @"$t/outer"
refused @"$t/missing"
refused -print-target-info "$src"
refused "$t/a -print-target-info b.swift" -o "$t/program"
refused -c "$src" "$t/other.o"
refused -emit-library "$src" -o "$t/lib"
refused -Xlinker -filelist -Xlinker "$t/list" "$t/b.o"
refused "$t/unknown.o"
refused -c "$src" -Xcc -isysroot
refused -c "$src" --batch "$t/other"
refused -c "$src" -emit-module
refused -c "$src" -output-file-map "$t/unknown"
printf '@%s\n' "$t/outer" > "$t/inner"
refused @"$t/outer"
echo 'dispatch negatives passed'

target=$(swiftc -print-target-info | jq -r .target.triple)
adapter -print-target-info -target "$target" -sdk "$SDKROOT"
grep -qx -- -print-target-info "$RECORD_TO/calls"
rm "$RECORD_TO/calls"
for mode in 5 6; do
  o=$t/$mode.o
  module=$t/$mode.swiftmodule
  jq -n --arg f "$src" --arg o "$o" '{($f):{object:$o}}' > "$t/map"
  flags=(-parse-as-library -module-name Local -sdk "$SDKROOT" -target "$target" -swift-version "$mode")
  perl -e 'alarm 20; exec @ARGV or exit 127' swiftc -frontend -c "${flags[@]}" -filelist "$t/list" -o "$t/control.$mode.o"
  adapter -frontend -c "${flags[@]}" -filelist "$t/list" -o "$t/frontend.$mode.o"
  [ -s "$t/control.$mode.o" ] && [ -s "$t/frontend.$mode.o" ] || fail "missing frontend object"
  printf '%s\n' "-c '$src' -output-file-map '$t/map' -emit-module -emit-module-path '$module'" > "$t/inner"
  adapter "${flags[@]}" @"$t/outer"
  [ -s "$o" ] && [ -s "$module" ] && [ ! -e "$RECORD_TO/calls" ] || fail "missing compile in mode $mode"
  refused -c "$src" -output-file-map "$t/map"
  refused -Xlinker -force_load -Xlinker "$t/lib" "$o"
  refused -L "$t" -lUnknown "$o"
  printf '"%s"\n' "$o" > "$t/objects"
  adapter @"$t/objects" -strict-memory-safety -o "$t/program"
  grep -Fqx "$o" "$RECORD_TO/calls"
  grep -Fqx -- -strict-memory-safety "$RECORD_TO/calls"
  rm "$RECORD_TO/calls"
  refused @"$t/objects" -strict-memory-safety:migrate -o "$t/program"
  refused @"$t/objects" -strict-memory-safety "$src" -o "$t/program"
  refused -strict-memory-safety "$t/unknown.o" -o "$t/program"
  adapter @"$t/objects" -Xlinker -rpath -Xlinker @loader_path/../ -o "$t/program"
  grep -Fqx "$o" "$RECORD_TO/calls"
  rm "$RECORD_TO/calls"
  adapter @"$t/objects" -Xlinker -alias -Xlinker _orig -Xlinker _dest -Xlinker -install_name -Xlinker @rpath/libLocal.dylib -runtime-compatibility-version 5.6 -lc++ -enable-experimental-feature StrictConcurrency -o "$t/program"
  grep -Fqx "$o" "$RECORD_TO/calls"
  grep -Fqx -- -alias "$RECORD_TO/calls"
  grep -Fqx -- _orig "$RECORD_TO/calls"
  grep -Fqx -- _dest "$RECORD_TO/calls"
  grep -Fqx -- -lc++ "$RECORD_TO/calls"
  rm "$RECORD_TO/calls"
  # -add_ast_path pointing at our RCMODULE image is omitted from the stock
  # linker call, while a non-RCMODULE .swiftmodule is still forwarded.
  printf 'NOTRCMO\x00' > "$t/other.swiftmodule"
  adapter @"$t/objects" -Xlinker -add_ast_path -Xlinker "$module" -Xlinker -add_ast_path -Xlinker "$t/other.swiftmodule" -o "$t/program"
  if grep -Fqx "$module" "$RECORD_TO/calls"; then fail "forwarded RCMODULE -add_ast_path to stock linker"; fi
  grep -Fqx "$t/other.swiftmodule" "$RECORD_TO/calls" || fail "dropped non-RCMODULE -add_ast_path"
  rm "$RECORD_TO/calls"
  refused @"$t/objects" -Xlinker -add_ast_path -Xlinker "$t/not_a_module.o" -o "$t/program"
  refused @"$t/objects" -Xlinker -alias -Xlinker _orig -o "$t/program"
  refused @"$t/objects" -Xlinker -alias -Xlinker -bad -Xlinker _dest -o "$t/program"
  refused @"$t/objects" -Xlinker -install_name -Xlinker @"$t/list" -o "$t/program"
  refused @"$t/objects" -runtime-compatibility-version -bad -o "$t/program"
  refused "${flags[@]}" -c "$src" -output-file-map "$t/map" -Xlinker -alias -Xlinker _a -Xlinker _b
  refused "${flags[@]}" -c "$src" -output-file-map "$t/map" -runtime-compatibility-version 5.6
  refused "${flags[@]}" -c "$src" -output-file-map "$t/map" -lc++
  echo changed >> "$o"
  refused @"$t/objects"
  echo "mode $mode verified compile, link and substitution checks passed"
done

# Non-Swift objects without Swift metadata pass check_objects; any Swift
# metadata section (even renamed to .c.o), .swift.o, bad bytes, or symlinks fail.
echo 'int helper_fn(void) { return 7; }' > "$t/helper.c"
cc -c "$t/helper.c" -o "$t/helper.c.o"
printf '%s\n' "$t/helper.c.o" > "$t/c_list"
check_objects "$RECORD_TO" "$t/c_list"
cp "$t/control.5.o" "$t/sneaky.swift.o"
printf '%s\n' "$t/sneaky.swift.o" > "$t/bad_list"
if check_objects "$RECORD_TO" "$t/bad_list" 2> "$t/err"; then fail "accepted unverified .swift.o"; fi
cp "$t/control.5.o" "$t/sneaky.c.o"
printf '%s\n' "$t/sneaky.c.o" > "$t/bad_list"
if check_objects "$RECORD_TO" "$t/bad_list" 2> "$t/err"; then fail "accepted Swift object renamed to .c.o"; fi
echo 'public struct S { public var x: Int = 1 }' > "$t/meta.swift"
swiftc -parse-as-library -c "$t/meta.swift" -o "$t/meta.c.o"
otool -l "$t/meta.c.o" | grep -q '__swift5_' || fail "expected __swift5_ section in meta.c.o"
printf '%s\n' "$t/meta.c.o" > "$t/bad_list"
if check_objects "$RECORD_TO" "$t/bad_list" 2> "$t/err"; then fail "accepted __swift5_ object renamed to .c.o"; fi
echo "not an object" > "$t/corrupt.c.o"
printf '%s\n' "$t/corrupt.c.o" > "$t/bad_list"
if check_objects "$RECORD_TO" "$t/bad_list" 2> "$t/err"; then fail "accepted corrupt .c.o"; fi
ln -s "$t/helper.c.o" "$t/sym.c.o"
printf '%s\n' "$t/sym.c.o" > "$t/bad_list"
if check_objects "$RECORD_TO" "$t/bad_list" 2> "$t/err"; then fail "accepted symlinked .c.o"; fi
echo 'non-Swift object provenance checks passed'

# warn-long flags: valid non-negative integers accepted via -Xfrontend; invalid values rejected.
wo=$t/warn.o
jq -n --arg f "$src" --arg o "$wo" '{($f):{object:$o}}' > "$t/map"
adapter "${flags[@]}" -c "$src" -output-file-map "$t/map" \
  -Xfrontend -warn-long-expression-type-checking=200 -Xfrontend -warn-long-function-bodies=100
[ -s "$wo" ] || fail "missing object with warn-long flags"
rm -f "$wo"
refused "${flags[@]}" -c "$src" -output-file-map "$t/map" -Xfrontend -warn-long-expression-type-checking=-1
refused "${flags[@]}" -c "$src" -output-file-map "$t/map" -Xfrontend -warn-long-expression-type-checking=
refused "${flags[@]}" -c "$src" -output-file-map "$t/map" -Xfrontend -warn-long-expression-type-checking=abc
echo 'warn-long flag checks passed'

# Refusal vs compiler failure vs SIGTERM cancellation error markers.
WORK=$t/m_refuse adapter -Xlinker -force_load -Xlinker "$t/lib" "$t/helper.c.o" > /dev/null 2>&1 && fail "expected refusal" || :
[ "$(cat "$t/m_refuse/error")" = refused ] || fail "expected refused marker, got $(cat "$t/m_refuse/error" 2>/dev/null)"
mkdir -p "$t/m_comp" "$t/m_term"
jq -n --arg f "$src" --arg o "$t/m_comp/out.o" '{($f):{object:$o}}' > "$t/m_comp/map.json"
jq -n --arg f "$src" --arg o "$t/m_term/out.o" '{($f):{object:$o}}' > "$t/m_term/map.json"
cat > "$t/fail_rapidc" <<'EOF'
#!/bin/bash
exit 1
EOF
chmod +x "$t/fail_rapidc"
RAPIDC=$t/fail_rapidc WORK=$t/m_comp adapter "${flags[@]}" -c "$src" -output-file-map "$t/m_comp/map.json" > /dev/null 2>&1 && fail "expected compiler fail" || :
[ "$(cat "$t/m_comp/error")" = compiler ] || fail "expected compiler marker, got $(cat "$t/m_comp/error" 2>/dev/null)"
cat > "$t/term_rapidc" <<'EOF'
#!/bin/bash
kill -TERM $$
EOF
chmod +x "$t/term_rapidc"
RAPIDC=$t/term_rapidc WORK=$t/m_term adapter "${flags[@]}" -c "$src" -output-file-map "$t/m_term/map.json" > /dev/null 2>&1 && fail "expected sigterm fail" || :
[ "$(cat "$t/m_term/error")" = interrupted ] || fail "expected interrupted marker, got $(cat "$t/m_term/error" 2>/dev/null)"
cat > "$t/term_args" <<'EOF'
#!/bin/bash
kill -TERM $$
EOF
chmod +x "$t/term_args"
PACKAGE_ARGS=$t/term_args WORK=$t/m_aterm adapter -c "$src" -o "$t/never.o" > /dev/null 2>&1 && fail "expected args sigterm" || :
[ "$(cat "$t/m_aterm/error")" = interrupted ] || fail "expected interrupted marker for args sigterm, got $(cat "$t/m_aterm/error" 2>/dev/null)"
echo 'adapter error marker checks passed'

# A positive report cannot turn arbitrary bytes or a reused inode into a new
# relocatable object, even when that output is not part of a later link.
mkdir "$t/report"
printf '%s\t%s\n' "$src" "$t/bogus.o" > "$t/report/batch"
printf 'OK\t%s\n' "$src" > "$t/report/out"
printf '%s\n' $'-\tmodule\t1\t-' $'0\tfile\twritten\t-' > "$t/report/one.tsv"
echo text > "$t/bogus.o"
if written_objects "$t/report" 2> "$t/err"; then fail "accepted text as an object"; fi
rm "$t/bogus.o"
ln "$t/frontend.5.o" "$t/bogus.o"
if written_objects "$t/report" 2> "$t/err"; then fail "accepted an earlier object"; fi

# A batch may return success despite refusing an input. It must not publish
# its image, even if a stale object or a stale image was available.
echo 'public func broken() -> Int { false }' > "$src"
jq -n --arg f "$src" --arg o "$t/refused.o" '{($f):{object:$o}}' > "$t/map"
refused "${flags[@]}" -c "$src" -output-file-map "$t/map" -emit-module -emit-module-path "$t/no.swiftmodule"
[ ! -e "$t/no.swiftmodule" ] || fail "published image of refused batch"
touch "$t/refused.o"
refused "${flags[@]}" -c "$src" -output-file-map "$t/map"
echo 'refused batch checks passed'

s=$t/control; o=$t/candidate; mkdir "$s" "$o"
check() {
  local got
  got=$(package_results "$s" "$o")
  [ "$got" = "$1" ] || fail "expected $1, got $got"
}
echo 0 > "$s/test.code"; echo 0 > "$o/test.code"
: > "$s/test.log"; : > "$o/test.log"; check no-tests
echo "Test Case '-[A one]' skipped (0.1 seconds)." > "$s/test.log"
cp "$s/test.log" "$o/test.log"; check no-tests
echo "Test Case '-[A one]' passed (0.1 seconds)." >> "$s/test.log"
cp "$s/test.log" "$o/test.log"; check same
echo 142 > "$o/test.code"; check wrong
echo 142 > "$s/test.code"; check matched-failure
echo 0 > "$s/test.code"; echo 0 > "$o/test.code"
cat > "$s/test.log" <<'EOF'
✔ Test runner() passed after 0.01 seconds.
✔  Test same() passed after 0.01 seconds.
✔ Test same() passed after 0.02 seconds.
➜  Test item() skipped: "off"
✔ Test run with 4 tests in 2 suites passed after 0.02 seconds.
EOF
cp "$s/test.log" "$o/test.log"; check log-match
[ "$(wc -l < "$o/results" | tr -d ' ')" = 4 ]
sed '2d' "$s/test.log" > "$o/test.log"; check wrong
sed '/runner/d' "$s/test.log" > "$o/test.log"; check wrong
sed '/skipped/d' "$s/test.log" > "$o/test.log"; check wrong
cp "$s/test.log" "$o/test.log"
cat > "$s/test.events" <<'EOF'
{"kind":"event","payload":{"kind":"runStarted","messages":[]}}
{"kind":"test","payload":{"kind":"function","id":"A/same()"}}
{"kind":"test","payload":{"kind":"function","id":"B/same()"}}
{"kind":"test","payload":{"kind":"function","id":"runner()"}}
{"kind":"test","payload":{"kind":"function","id":"item()"}}
{"kind":"event","payload":{"kind":"testStarted","testID":"A/same()"}}
{"kind":"event","payload":{"kind":"testStarted","testID":"B/same()"}}
{"kind":"event","payload":{"kind":"testStarted","testID":"runner()"}}
{"kind":"event","payload":{"kind":"testSkipped","testID":"item()","messages":[{"symbol":"skip"}]}}
{"kind":"event","payload":{"kind":"testEnded","testID":"runner()","messages":[{"symbol":"pass"}]}}
{"kind":"event","payload":{"kind":"testEnded","testID":"A/same()","messages":[{"symbol":"pass"}]}}
{"kind":"event","payload":{"kind":"testEnded","testID":"B/same()","messages":[{"symbol":"pass"}]}}
{"kind":"event","payload":{"kind":"runEnded","messages":[{"symbol":"pass"}]}}
EOF
cp "$s/test.events" "$o/test.events"; check same
sed 's|B/same|A/same|' "$s/test.events" > "$o/test.events"; check wrong
grep -v testStarted "$s/test.events" > "$o/test.events"
cp "$o/test.events" "$s/test.events"; check incomplete
rm "$s/test.events" "$o/test.events"
echo "Test Case '-[A one]' failed (0.1 seconds)." > "$s/test.log"
cp "$s/test.log" "$o/test.log"; check matched-failure
echo 1 > "$s/test.code"; echo 1 > "$o/test.code"; check matched-failure
echo bad > "$s/test.code"; check incomplete
echo 'test statuses, duplicate outcomes, skips and suite identity passed'

# Identical re-invocation of an already verified compile is reused (zero stock);
# tampered objects, tampered modules, or mismatched flags are still refused.
rt=$t/reuse; mkdir -p "$rt/cmd"
rsrc="$rt/item.swift"; ro="$rt/item.swift.o"; rmod="$rt/Item.swiftmodule"
echo 'public func twice(_ x: Int) -> Int { x + x }' > "$rsrc"
jq -n --arg f "$rsrc" --arg o "$ro" '{($f):{object:$o}}' > "$rt/map.json"
rflags=(-parse-as-library -module-name Item -sdk "$SDKROOT" -target "$target" -swift-version 6 -c "$rsrc" -output-file-map "$rt/map.json" -emit-module -emit-module-path "$rmod")
RECORD_TO="$rt/cmd" adapter "${rflags[@]}"
[ "$(cat "$rt/cmd"/*/kind)" = compile ] || fail "expected initial compile"
[ ! -e "$rt/cmd/stock" ] || fail "stock called for initial compile"
RECORD_TO="$rt/cmd" adapter "${rflags[@]}"
grep -qx reused "$rt/cmd"/*/kind || fail "expected reused kind on identical re-invocation"
[ ! -e "$rt/cmd/stock" ] || fail "stock called for reused compile"
if RECORD_TO="$rt/cmd" adapter -parse-as-library -module-name Item -sdk "$SDKROOT" -target "$target" -swift-version 5 -c "$rsrc" -output-file-map "$rt/map.json" -emit-module -emit-module-path "$rmod" > /dev/null 2>&1; then
  fail "expected refusal on mismatched reuse flags"
fi
echo tamper >> "$ro"
if RECORD_TO="$rt/cmd" adapter "${rflags[@]}" > /dev/null 2>&1; then
  fail "expected refusal on tampered reused object"
fi
echo 'reused compile checks passed'

# Dynamic library dependency (-l<name>) passes only when lib<name>.dylib was
# produced by a prior verified link job in RECORD_TO and its bytes match.
dt=$t/dyn; mkdir -p "$dt/cmd"
cat > "$dt/stock" <<'EOF'
#!/bin/bash
out=""
prev=""
for a in "$@"; do
  if [ "$prev" = "-o" ]; then out=$a; fi
  prev=$a
done
[ -n "$out" ] && printf 'dylib-%s\n' "${out##*/}" > "$out"
printf '%s\n' "$@" >> "$RECORD_TO/calls"
EOF
chmod +x "$dt/stock"
dsrc="$dt/dyn.swift"; dobj="$dt/dyn.swift.o"
echo 'public func dynVal() -> Int { 42 }' > "$dsrc"
jq -n --arg f "$dsrc" --arg o "$dobj" '{($f):{object:$o}}' > "$dt/map.json"
RECORD_TO="$dt/cmd" STOCK="$dt/stock" adapter -parse-as-library -module-name Dyn -sdk "$SDKROOT" -target "$target" -swift-version 6 -c "$dsrc" -output-file-map "$dt/map.json"
RECORD_TO="$dt/cmd" STOCK="$dt/stock" adapter "$dobj" -emit-library -Xlinker -install_name -Xlinker @rpath/libDyn.dylib -o "$dt/libDyn.dylib"
RECORD_TO="$dt/cmd" STOCK="$dt/stock" adapter "$dobj" -L "$dt" -lDyn -o "$dt/prog"
grep -Fqx -- -lDyn "$dt/cmd/calls" || fail "expected -lDyn passed to stock linker"
if RECORD_TO="$dt/cmd" STOCK="$dt/stock" adapter "$dobj" -L "$dt" -lMissing -o "$dt/prog2" > /dev/null 2>&1; then
  fail "expected refusal for unverified -lMissing"
fi
echo tamper >> "$dt/libDyn.dylib"
if RECORD_TO="$dt/cmd" STOCK="$dt/stock" adapter "$dobj" -L "$dt" -lDyn -o "$dt/prog3" > /dev/null 2>&1; then
  fail "expected refusal for tampered libDyn.dylib"
fi
echo 'verified dynamic library checks passed'

# audit_objects allows unbuilt output-file-map entries only when absent from
# ours on-disk, linked, and stock/build; any .o on disk or in stock fails.
at=$(perl -MCwd=abs_path -e 'print abs_path(shift)' "$t")/audit; mkdir -p "$at/src/pkg" "$at/stock/pkg/build/debug/Used.build" "$at/stock/pkg/build/debug/Unused.build" "$at/ours/pkg/build/debug/Used.build" "$at/ours/pkg/build/debug/Unused.build" "$at/ours/pkg/cmd/c1" "$at/ours/pkg/cmd/c2" "$at/ours/pkg/cmd/l1"
echo 'public func u() -> Int { 1 }' > "$at/src/pkg/Used.swift"
echo 'public func n() -> Int { 2 }' > "$at/src/pkg/Unused.swift"
cp "$t/frontend.5.o" "$at/stock/pkg/build/debug/Used.build/Used.swift.o"
cp "$t/frontend.5.o" "$at/ours/pkg/build/debug/Used.build/Used.swift.o"
jq -n --arg f "$at/src/pkg/Used.swift" --arg o "$at/stock/pkg/build/debug/Used.build/Used.swift.o" '{($f):{object:$o}}' > "$at/stock/pkg/build/debug/Used.build/output-file-map.json"
jq -n --arg f "$at/src/pkg/Unused.swift" --arg o "$at/stock/pkg/build/debug/Unused.build/Unused.swift.o" '{($f):{object:$o}}' > "$at/stock/pkg/build/debug/Unused.build/output-file-map.json"
jq -n --arg f "$at/src/pkg/Used.swift" --arg o "$at/ours/pkg/build/debug/Used.build/Used.swift.o" '{($f):{object:$o}}' > "$at/ours/pkg/build/debug/Used.build/output-file-map.json"
jq -n --arg f "$at/src/pkg/Unused.swift" --arg o "$at/ours/pkg/build/debug/Unused.build/Unused.swift.o" '{($f):{object:$o}}' > "$at/ours/pkg/build/debug/Unused.build/output-file-map.json"
# Build minimal verified compile, reused compile, and link records.
uhash=$(shasum -a 256 "$at/ours/pkg/build/debug/Used.build/Used.swift.o" | awk '{print $1}')
echo compile > "$at/ours/pkg/cmd/c1/kind"
printf '%s\t%s\t%s\n' "$at/src/pkg/Used.swift" "$at/ours/pkg/build/debug/Used.build/Used.swift.o" "$uhash" > "$at/ours/pkg/cmd/c1/verified"
printf '%s\t%s\n' "$at/src/pkg/Used.swift" "$at/ours/pkg/build/debug/Used.build/Used.swift.o" > "$at/ours/pkg/cmd/c1/batch"
printf -- '-c\0%s\0' "$at/src/pkg/Used.swift" > "$at/ours/pkg/cmd/c1/args"
printf 'job\0compile\0' > "$at/ours/pkg/cmd/c1/expanded"
echo reused > "$at/ours/pkg/cmd/c2/kind"
echo c1 > "$at/ours/pkg/cmd/c2/reused"
cp "$at/ours/pkg/cmd/c1/batch" "$at/ours/pkg/cmd/c2/batch"
cp "$at/ours/pkg/cmd/c1/args" "$at/ours/pkg/cmd/c2/args"
cp "$at/ours/pkg/cmd/c1/expanded" "$at/ours/pkg/cmd/c2/expanded"
printf 'prog\n' > "$at/ours/pkg/build/debug/prog"
echo link > "$at/ours/pkg/cmd/l1/kind"
printf '%s\n' "$at/ours/pkg/build/debug/Used.build/Used.swift.o" > "$at/ours/pkg/cmd/l1/objects"
printf 'job\0link\0-o\0%s\0object\0%s\0' "$at/ours/pkg/build/debug/prog" "$at/ours/pkg/build/debug/Used.build/Used.swift.o" > "$at/ours/pkg/cmd/l1/expanded"
link_plan "$at/ours/pkg" > "$at/ours/pkg/before.links"
product_digests "$at/ours/pkg" "$at/ours/pkg/before.links" > "$at/ours/pkg/before.products"
audit_objects "$at/stock/pkg" "$at/ours/pkg" || fail "audit_objects rejected unbuilt output-file-map entry"
mkdir -p "$at/stock/pkg/build/debug/Unused.build"
cp "$t/frontend.5.o" "$at/stock/pkg/build/debug/Unused.build/Unused.swift.o"
if audit_objects "$at/stock/pkg" "$at/ours/pkg" > /dev/null 2>&1; then
  fail "audit_objects allowed skipping target built by stock"
fi
echo 'audit_objects unbuilt-target and reused checks passed'

# No-link C-only and Swift-library packages pass only when stock also has no links.
nl=$at/nolink; mkdir -p "$nl/src/pkg" "$nl/stock/pkg/build/debug/C.build" "$nl/stock/pkg/cmd/q1" "$nl/ours/pkg/build/debug/C.build" "$nl/ours/pkg/cmd/q1"
cp "$t/helper.c.o" "$nl/stock/pkg/build/debug/C.build/Foo.c.o"
cp "$t/helper.c.o" "$nl/ours/pkg/build/debug/C.build/Foo.c.o"
printf -- '-print-target-info\0' > "$nl/stock/pkg/cmd/q1/args"
echo question > "$nl/ours/pkg/cmd/q1/kind"
printf 'job\0question\0' > "$nl/ours/pkg/cmd/q1/expanded"
link_plan "$nl/ours/pkg" > "$nl/ours/pkg/before.links"
product_digests "$nl/ours/pkg" "$nl/ours/pkg/before.links" > "$nl/ours/pkg/before.products"
audit_objects "$nl/stock/pkg" "$nl/ours/pkg" || fail "audit_objects rejected C-only no-link package"
mkdir -p "$nl/stock/pkg/cmd/l1"
printf -- '@%s/Objects.LinkFileList\0-emit-library\0-o\0%s/libC.dylib\0' "$nl/stock/pkg" "$nl/stock/pkg" > "$nl/stock/pkg/cmd/l1/args"
if audit_objects "$nl/stock/pkg" "$nl/ours/pkg" > /dev/null 2>&1; then
  fail "audit_objects allowed dropping links present in stock"
fi
rm -rf "$nl/stock/pkg/cmd/l1"
mv "$nl/stock/pkg/cmd" "$nl/stock/pkg/cmd.bak"
if audit_objects "$nl/stock/pkg" "$nl/ours/pkg" > /dev/null 2>&1; then
  fail "audit_objects allowed missing control cmd dir for no-link package"
fi
mv "$nl/stock/pkg/cmd.bak" "$nl/stock/pkg/cmd"
# Swift-library no-link package passes with verified object and fails if unverified.
mkdir -p "$nl/stock/pkg/build/debug/Lib.build" "$nl/ours/pkg/build/debug/Lib.build" "$nl/ours/pkg/cmd/c1"
echo 'public func lib() -> Int { 1 }' > "$nl/src/pkg/Lib.swift"
cp "$t/frontend.5.o" "$nl/stock/pkg/build/debug/Lib.build/Lib.swift.o"
cp "$t/frontend.5.o" "$nl/ours/pkg/build/debug/Lib.build/Lib.swift.o"
jq -n --arg f "$nl/src/pkg/Lib.swift" --arg o "$nl/stock/pkg/build/debug/Lib.build/Lib.swift.o" '{($f):{object:$o}}' > "$nl/stock/pkg/build/debug/Lib.build/output-file-map.json"
jq -n --arg f "$nl/src/pkg/Lib.swift" --arg o "$nl/ours/pkg/build/debug/Lib.build/Lib.swift.o" '{($f):{object:$o}}' > "$nl/ours/pkg/build/debug/Lib.build/output-file-map.json"
lhash=$(shasum -a 256 "$nl/ours/pkg/build/debug/Lib.build/Lib.swift.o" | awk '{print $1}')
echo compile > "$nl/ours/pkg/cmd/c1/kind"
printf '%s\t%s\t%s\n' "$nl/src/pkg/Lib.swift" "$nl/ours/pkg/build/debug/Lib.build/Lib.swift.o" "$lhash" > "$nl/ours/pkg/cmd/c1/verified"
printf '%s\t%s\n' "$nl/src/pkg/Lib.swift" "$nl/ours/pkg/build/debug/Lib.build/Lib.swift.o" > "$nl/ours/pkg/cmd/c1/batch"
printf -- '-c\0%s\0' "$nl/src/pkg/Lib.swift" > "$nl/ours/pkg/cmd/c1/args"
printf 'job\0compile\0' > "$nl/ours/pkg/cmd/c1/expanded"
audit_objects "$nl/stock/pkg" "$nl/ours/pkg" || fail "audit_objects rejected Swift-library no-link package"
echo 'audit_objects no-link C and Swift library checks passed'

# Pre-test before.map retains generated build/ sources dropped by post-test planning,
# while rejecting dropped static sources and newly added post-test map entries.
pm=$at/plugmap; mkdir -p "$pm/src/pkg" "$pm/stock/pkg/build/debug/M.build" "$pm/stock/pkg/cmd/q1" "$pm/ours/pkg/build/debug/M.build" "$pm/ours/pkg/build/plugins/outputs/p/M/d" "$pm/ours/pkg/cmd/c1"
printf -- '-print-target-info\0' > "$pm/stock/pkg/cmd/q1/args"
echo 'public func m() -> Int { 1 }' > "$pm/src/pkg/M.swift"
echo 'public func g() -> Int { 2 }' > "$pm/ours/pkg/build/plugins/outputs/p/M/d/Gen.swift"
cp "$t/frontend.5.o" "$pm/stock/pkg/build/debug/M.build/M.swift.o"
cp "$t/frontend.5.o" "$pm/ours/pkg/build/debug/M.build/M.swift.o"
cp "$t/frontend.5.o" "$pm/ours/pkg/build/debug/M.build/Gen.swift.o"
jq -n --arg f "$pm/src/pkg/M.swift" --arg o "$pm/stock/pkg/build/debug/M.build/M.swift.o" '{($f):{object:$o}}' > "$pm/stock/pkg/build/debug/M.build/output-file-map.json"
jq -n --arg f "$pm/src/pkg/M.swift" --arg o "$pm/ours/pkg/build/debug/M.build/M.swift.o" \
  --arg gf "$pm/ours/pkg/build/plugins/outputs/p/M/d/Gen.swift" --arg go "$pm/ours/pkg/build/debug/M.build/Gen.swift.o" \
  '{($f):{object:$o},($gf):{object:$go}}' > "$pm/ours/pkg/build/debug/M.build/output-file-map.json"
build_map "$pm/ours/pkg" > "$pm/ours/pkg/before.map"
relative_map "$pm/ours/pkg" "$pm/ours/pkg/before.map" > "$pm/ours/pkg/before.plan"
jq -n --arg f "$pm/src/pkg/M.swift" --arg o "$pm/ours/pkg/build/debug/M.build/M.swift.o" '{($f):{object:$o}}' > "$pm/ours/pkg/build/debug/M.build/output-file-map.json"
mhash=$(shasum -a 256 "$pm/ours/pkg/build/debug/M.build/M.swift.o" | awk '{print $1}')
ghash=$(shasum -a 256 "$pm/ours/pkg/build/debug/M.build/Gen.swift.o" | awk '{print $1}')
echo compile > "$pm/ours/pkg/cmd/c1/kind"
printf '%s\t%s\t%s\n%s\t%s\t%s\n' \
  "$pm/src/pkg/M.swift" "$pm/ours/pkg/build/debug/M.build/M.swift.o" "$mhash" \
  "$pm/ours/pkg/build/plugins/outputs/p/M/d/Gen.swift" "$pm/ours/pkg/build/debug/M.build/Gen.swift.o" "$ghash" > "$pm/ours/pkg/cmd/c1/verified"
printf 'job\0compile\0' > "$pm/ours/pkg/cmd/c1/expanded"
link_plan "$pm/ours/pkg" > "$pm/ours/pkg/before.links"
product_digests "$pm/ours/pkg" "$pm/ours/pkg/before.links" > "$pm/ours/pkg/before.products"
audit_objects "$pm/stock/pkg" "$pm/ours/pkg" || fail "audit_objects rejected generated plugin source dropped after tests"
cp "$pm/ours/pkg/before.map" "$pm/ours/pkg/before.map.bak"
printf '%s\t%s\n' "$pm/src/pkg/Dropped.swift" "$pm/ours/pkg/build/debug/M.build/Dropped.swift.o" >> "$pm/ours/pkg/before.map"
if audit_objects "$pm/stock/pkg" "$pm/ours/pkg" > /dev/null 2>&1; then
  fail "audit_objects allowed dropping static source after tests"
fi
mv "$pm/ours/pkg/before.map.bak" "$pm/ours/pkg/before.map"
jq -n --arg f "$pm/src/pkg/M.swift" --arg o "$pm/ours/pkg/build/debug/M.build/M.swift.o" \
  --arg ef "$pm/src/pkg/Added.swift" --arg eo "$pm/ours/pkg/build/debug/M.build/Added.swift.o" \
  '{($f):{object:$o},($ef):{object:$eo}}' > "$pm/ours/pkg/build/debug/M.build/output-file-map.json"
if audit_objects "$pm/stock/pkg" "$pm/ours/pkg" > /dev/null 2>&1; then
  fail "audit_objects allowed adding map entry after tests"
fi
echo 'audit_objects before.map plugin snapshot checks passed'

# Shared control source root fallback maps dependencies pinned to control src,
# while rejecting paths outside both candidate and control source roots.
sr=$at/altsrc; mkdir -p "$sr/stockrun/src/dep" "$sr/stockrun/stock/pkg/build/debug/D.build" "$sr/oursrun/src/pkg" "$sr/oursrun/ours/pkg/build/debug/D.build" "$sr/stranger"
echo 'public func d() -> Int { 3 }' > "$sr/stockrun/src/dep/Dep.swift"
echo 'public func x() -> Int { 4 }' > "$sr/stranger/Bad.swift"
printf '%s\t%s\n' "$sr/stockrun/src/dep/Dep.swift" "$sr/oursrun/ours/pkg/build/debug/D.build/Dep.swift.o" > "$sr/oursrun/ours/pkg/dep.map"
relative_map "$sr/oursrun/ours/pkg" "$sr/oursrun/ours/pkg/dep.map" "$sr/stockrun/stock/pkg/../../src" | grep -q '^src/dep/Dep.swift	' || fail "relative_map rejected control src dependency"
printf '%s\t%s\n' "$sr/stranger/Bad.swift" "$sr/oursrun/ours/pkg/build/debug/D.build/Bad.swift.o" > "$sr/oursrun/ours/pkg/bad.map"
if relative_map "$sr/oursrun/ours/pkg" "$sr/oursrun/ours/pkg/bad.map" "$sr/stockrun/stock/pkg/../../src" > /dev/null 2>&1; then
  fail "relative_map accepted unrelated source root"
fi
echo 'relative_map control source root checks passed'

# Symlinked OUT root (e.g. /tmp -> /private/tmp on macOS): relative_map and
# link_plan accept both the logical and canonical build/source prefixes.
ln -s "$sr/oursrun" "$sr/symours"
printf '%s\t%s\n' "$sr/symours/src/pkg/Gen.swift" "$sr/symours/ours/pkg/build/debug/G.build/Gen.swift.o" > "$sr/oursrun/ours/pkg/sym.map"
mkdir -p "$sr/oursrun/src/pkg" "$sr/oursrun/ours/pkg/cmd/l1"
echo 'public func g() -> Int { 5 }' > "$sr/oursrun/src/pkg/Gen.swift"
relative_map "$sr/symours/ours/pkg" "$sr/oursrun/ours/pkg/sym.map" | grep -q '^src/pkg/Gen.swift	build/debug/G.build/Gen.swift.o	' || fail "relative_map rejected symlinked build/src root"
printf 'prog\n' > "$sr/oursrun/ours/pkg/build/debug/prog"
printf 'job\0link\0-o\0%s\0object\0%s\0' "$sr/symours/ours/pkg/build/debug/prog" "$sr/symours/ours/pkg/build/debug/G.build/Gen.swift.o" > "$sr/oursrun/ours/pkg/cmd/l1/expanded"
link_plan "$sr/symours/ours/pkg" | grep -qx 'debug/prog	debug/G.build/Gen.swift.o' || fail "link_plan rejected symlinked build root"
echo 'symlinked build root checks passed'
