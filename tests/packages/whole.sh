#!/bin/bash
# whole.sh <set.tsv> <step> [name ..]     whole Swift packages: their own build and their own tests, our compiler against the stock one
#
#   stock    copies each package, builds it with the stock compiler (swift build --build-tests), runs its tests, and keeps every
#            command line that the build gave to swiftc. REDO=1 rebuilds the frozen copy in $OUT/src.
#            Use a new $OUT to take a fresh snapshot of changed package sources.
#   ours     the same build from nothing with our compiler in the place of swiftc, then the same tests.
#   survey   gives every recorded command line to our compiler, one module after the other, and goes on after a refusal.
#            Says which files are refused and why. It is for finding causes: a package counts only by `ours`.
#   mix      puts the objects of the survey in the place of stock's in the test bundle and runs the tests again. It finds wrong code early.
#   table    one line per package, and the rates of the two halves apart.
#
# This measures package build jobs through an adapter. The manifest compiler,
# target queries and linker remain stock, and dependency URLs can be redirected
# to local copies below. A clean pass requires a fully audited new control.
# Older logs can show matching outcomes, never a clean replacement build.
#
# The set is a table: name, folder below $SRC, half (practice or heldout), kind, extra arguments of swift build and swift test.
# For a heldout package nothing but counts and reasons leaves this script: no source line, no name of a file.
# $SRC: where the packages are. $OUT: where everything is written. $RAPIDC: our compiler. $IMAGE: the SDK image.
# Nothing is fetched: git may only read local files here, and a package that needs something else fails in the stock step.
set -u; export RAPIDC IMAGE TABLE
SET=${1:?a set}; STEP=${2:?a step}; shift 2
HERE=$(cd "$(dirname "$0")" && pwd); TREE=$(cd "$HERE/../.." && pwd)
export PACKAGE_HELPERS=$HERE
. "$HERE/objects.sh"
. "$HERE/results.sh"
SRC=${SRC:-$HOME/swiftsrc}; OUT=${OUT:-${RAPID_PACKAGES_OUT:-$HOME/.cache/rapid/packages-out}}; RAPIDC=${RAPIDC:-$TREE/compiler/rapidc_v6}
v=$(sed -n "s/^#define SDK_IMG_VERSION \\([0-9]*\\)u.*/\\1/p" "$TREE/sdk/sdk_image_format.h"); IMAGE=${IMAGE:-${RAPID_SDK_IMAGE:-$HOME/.cache/rapid/sdk-macos-format$v.img}}
TOOLS=$(dirname "$(xcrun --find swiftc)"); export GIT_ALLOW_PROTOCOL=file SWIFTCI_USE_LOCAL_DEPS=1
BUILD_LIMIT=${BUILD_LIMIT:-1000}; TEST_LIMIT=${TEST_LIMIT:-240}
limit() { perl -e 'alarm shift; exec @ARGV or exit 127' "$@"; }

# Keep the manifest compiler separate. Do not leave an unrecorded frontend
# or driver beside the candidate compiler.
toolchain() { # <folder> <program that stands for swiftc>
  mkdir -p "$1/usr/bin" || return 1
  local f n
  for f in "$TOOLS"/*; do
    n=${f##*/}
    case $n in
      swiftc) continue;;
      swift-frontend|swift-driver)
        if [ "$2" = "$HERE/as-swiftc.sh" ]; then ln -s swiftc "$1/usr/bin/$n" || return 1; continue; fi;;
    esac
    ln -s "$f" "$1/usr/bin/$n" || return 1
  done
  for f in lib libexec share include; do
    if [ -e "$TOOLS/../$f" ]; then ln -s "$TOOLS/../$f" "$1/usr/$f" || return 1; fi
  done
  cp "$2" "$1/usr/bin/swiftc" && chmod +x "$1/usr/bin/swiftc"
}

copy() { # <folder>: the package that holds it and all packages beside it, cloned, so that nothing in $SRC changes
  local p; mkdir -p "$OUT/src"
  for p in "$SRC/${1%%/*}" "$SRC"/*; do [ -f "$p/Package.swift" ] || [ "$p" = "$SRC/${1%%/*}" ] || continue
    [ -e "$OUT/src/$(basename "$p")" ] || { cp -cR "$p" "$OUT/src/.new.$$" && mv "$OUT/src/.new.$$" "$OUT/src/$(basename "$p")"; }; done
  # The plugin that makes documentation takes no part in a build. An empty package stands for it.
  p=$OUT/src/swift-docc-plugin; [ -d "$p" ] || { mkdir -p "$p/Sources/Empty"; echo > "$p/Sources/Empty/Empty.swift"
    printf '// swift-tools-version:5.5\nimport PackageDescription\nlet package = Package(name: "swift-docc-plugin", products: [.library(name: "Empty", targets: ["Empty"])], targets: [.target(name: "Empty")])\n' > "$p/Package.swift"; }
  # A dependency that lies beside the package is taken from there.
  BESIDE=$OUT/src perl -0pi -e 's{\.package\(\s*(?:name:\s*"[^"]*",\s*)?url:\s*"[^"]*/([^"/]+?)(?:\.git)?"\s*,(?:[^()]|\([^()]*\))*\)}{-d "$ENV{BESIDE}/$1" ? ".package(path: \"$ENV{BESIDE}/$1\")" : $&}ge' "$OUT/src/$1"/Package*.swift
}

# Asking for the test targets alone leaves release libraries closed to
# testable imports. Use the same test configuration for both builds.
build_tests() {
  local dir=$1; shift
  limit "$BUILD_LIMIT" swift build --build-system native --build-tests -Xswiftc -enable-testing \
    --cache-path "$dir/cache" --scratch-path "$dir/build" "$@"
}

stock() {
  local name=$1 dir=$2 args=$3 o=$OUT/stock/$1 s=$SECONDS
  [ -z "${REDO:-}" ] && [ -f "$o/state" ] && return
  [ ! -L "$OUT/stock" ] || { echo "refused: shared controls are read-only" >&2; return 1; }
  rm -rf "$o" && mkdir -p "$o/cmd" && copy "$dir" && toolchain "$o/tc" "$HERE/record.sh" ||
    { echo "nobuild setup" > "$o/state"; return; }
  printf '%s\t%s\n' "$dir" "$args" > "$o/request"
  export PACKAGE_ARGS=$o/arguments
  "$HERE/build-arguments.sh" "$PACKAGE_ARGS" || { echo "nobuild adapter" > "$o/state"; return; }
  ( cd "$OUT/src/$dir" && RECORD_TO=$o/cmd RECORD_FOR=$TOOLS/swiftc SWIFT_EXEC=$o/tc/usr/bin/swiftc SWIFT_EXEC_MANIFEST=$TOOLS/swiftc \
      build_tests "$o" $args ) > "$o/build.log" 2>&1
  local r=$?; [ $r = 0 ] || { echo "nobuild $r" > "$o/state"; return; }
  s=$((SECONDS - s))
  ( build_map "$o" > "$o/control.map" && relative_map "$o" "$o/control.map" > "$o/control.plan" &&
    link_plan "$o" > "$o/control.links" &&
    product_digests "$o" "$o/control.links" > "$o/control.products" &&
    echo complete > "$o/control.audit" ) 2> "$o/audit.log"
  tests "$o" "$dir" "$args" "$TOOLS/swiftc"; echo "built ${s}s" > "$o/state"
}

tests() { # <out> <folder> <args> <swiftc>
  ( cd "$OUT/src/$2" && SWIFT_EXEC=$4 SWIFT_EXEC_MANIFEST=$TOOLS/swiftc \
      limit "$TEST_LIMIT" swift test --build-system native --skip-build --cache-path "$1/cache" --scratch-path "$1/build" \
        --event-stream-output-path "$1/test.events" $3 ) > "$1/test.log" 2> "$1/test.err"
  echo $? > "$1/test.code"; results "$1/test.log" > "$1/results"
}

ours() {
  local name=$1 dir=$2 args=$3 o=$OUT/ours/$1
  [ "$(cut -d' ' -f1 "$OUT/stock/$name/state" 2>/dev/null)" = built ] || return
  rm -rf "$o" && mkdir -p "$o/cmd" && toolchain "$o/tc" "$HERE/as-swiftc.sh" && cp "$RAPIDC" "$o/rapidc" ||
    { echo "incomplete setup" > "$o/state"; return; }
  local control=$OUT/stock/$name
  printf '%s\t%s\n' "$dir" "$args" > "$o/request"
  if [ -e "$control/request" ] && ! cmp -s "$control/request" "$o/request"; then
    echo "incomplete different control" > "$o/state"; return
  fi
  export PACKAGE_ARGS=$o/arguments
  "$HERE/build-arguments.sh" "$PACKAGE_ARGS" || { echo "incomplete adapter" > "$o/state"; return; }
  ( cd "$OUT/src/$dir" && RECORD_TO=$o/cmd RAPIDC=$o/rapidc STOCK=$TOOLS/swiftc IMAGE=$IMAGE SWIFT_EXEC=$o/tc/usr/bin/swiftc \
      SWIFT_EXEC_MANIFEST=$TOOLS/swiftc build_tests "$o" -j "${SWIFT_BUILD_JOBS:-4}" $args ) > "$o/build.log" 2>&1
  local r=$?
  if [ $r != 0 ]; then
    if [ "$r" -ge 128 ]; then echo "interrupted $r" > "$o/state"
    elif grep -qsx refused "$o"/cmd/*/error; then echo "unsupported $r" > "$o/state"
    else echo "refused $r" > "$o/state"; fi
    return
  fi
  ( build_map "$o" > "$o/before.map" &&
    relative_map "$o" "$o/before.map" "$control/../../src" > "$o/before.plan" &&
    link_plan "$o" > "$o/before.links" &&
    product_digests "$o" "$o/before.links" > "$o/before.products" ) 2> "$o/audit.log" ||
    { echo "unverified link" > "$o/state"; return; }
  RECORD_TO=$o/cmd RAPIDC=$o/rapidc STOCK=$TOOLS/swiftc tests "$o" "$dir" "$args" "$o/tc/usr/bin/swiftc"
  if ! audit_objects "$control" "$o" > "$o/audit.log" 2>&1; then
    echo "unverified objects" > "$o/state"; return
  fi
  package_results "$control" "$o" > "$o/state"
  if [ ! -e "$control/request" ] && grep -qx same "$o/state"; then echo log-match > "$o/state"; fi
  evidence "$control" "$o" > "$o/evidence" || echo incomplete > "$o/state"
}

# Bind a saved outcome to the exact invocation and controls that produced it.
evidence() {
  perl -MDigest::SHA -e '
    my ($stock, $ours) = @ARGV;
    my $hash = Digest::SHA->new(256);
    sub include_file {
      my ($path) = @_;
      $hash->add($path, "\0", -f $path ? Digest::SHA->new(256)->addfile($path)->digest : "-");
    }
    for my $dir ($stock, $ours) {
      include_file("$dir/$_") for qw(state request test.log test.code test.events);
    }
    include_file("$stock/$_") for qw(control.audit control.plan control.links control.products);
    include_file("$ours/$_") for qw(rapidc compiled before.map before.plan ours.plan ours.links ours.products objects linked);
    for my $dir ($stock, $ours) {
      my $file = $dir eq $stock ? "control.links" : "ours.links";
      next unless -f "$dir/$file";
      open my $links, "<", "$dir/$file" or die "missing link plan\n";
      my %seen;
      while (<$links>) {
        my ($product) = split /\t/;
        include_file("$dir/build/$product") unless $seen{$product}++;
      }
    }
    open my $request, "<", "$ours/request" or die "missing request\n";
    my ($folder) = split /\t/, scalar <$request>;
    include_file("$ours/../../src/$folder/$_") for qw(Package.swift Package.resolved);
    for my $dir ($stock, $ours) {
      opendir my $cmd, "$dir/cmd" or die "missing jobs\n";
      for my $name (sort readdir $cmd) {
        next if $name =~ /^\./ || !-d "$dir/cmd/$name";
        my $job = "$dir/cmd/$name";
        include_file("$job/$_") for qw(kind args expanded batch out one.tsv done verified reused product module.sha256 objects);
        next unless -f "$job/expanded";
        open my $input, "<", "$job/expanded" or die "missing expansion\n";
        local $/ = "\0";
        while (my $key = <$input>) {
          my $value = <$input>; die "missing value\n" unless defined $value;
          chomp($key, $value);
          include_file($value) if $key eq "-output-file-map";
        }
      }
    }
    open my $plan, "<", "$ours/compiled" or die "missing map\n";
    while (<$plan>) { chomp; include_file($_) for split /\t/ }
    print $hash->hexdigest, "\n";
  ' "$1" "$2"
}

table() {
  local n d h k a s o state counts
  printf 'half\tkind\tpackage\tstock\ttests\tours\tstock_exit\tours_exit\n'
  while IFS=$'\t' read -r n d h k a; do case $n in ''|\#*) continue;; esac
    s=$OUT/stock/$n; o=$OUT/ours/$n
    state=$(cat "$o/state" 2>/dev/null || echo -)
    case $state in
      *$'\t'*|*$'\n'*) state=incomplete;;
      same|wrong|matched-failure|no-tests|log-match)
        printf '%s\t%s\n' "$d" "$a" | cmp -s - "$o/request" &&
          evidence "$s" "$o" | cmp -s - "$o/evidence" || state=stale;;
      -|refused\ *|unsupported\ *|interrupted\ *|incomplete*|unverified\ *) ;;
      *) state=incomplete;;
    esac
    counts=-
    if [ -r "$s/test.log" ]; then
      counts=$(results "$s/test.log" | awk '/^passed / {p++} END {print p+0 "/" NR}')
    fi
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$h" "$k" "$n" "$(cat "$s/state" 2>/dev/null || echo -)" \
      "$counts" "$state" "$(read_code "$s/test.code" 2>/dev/null || echo -)" "$(read_code "$o/test.code" 2>/dev/null || echo -)"
  done < "$SET" | sort | tee "$OUT/table.tsv"
  awk -F'\t' '$4 ~ /^built/ {n[$1]++; split($6,s," "); c[$1,s[1]]++}
    END {for (h in n) {
      printf "RATE %s: %d of %d clean passes, %d matched failures, %d without passing tests, %d log matches only", \
        h,c[h,"same"],n[h],c[h,"matched-failure"],c[h,"no-tests"],c[h,"log-match"]
      printf ", %d refused, %d unsupported, %d wrong, %d unverified, %d incomplete, %d interrupted, %d stale, %d untried\n", \
        c[h,"refused"],c[h,"unsupported"],c[h,"wrong"],c[h,"unverified"],c[h,"incomplete"],c[h,"interrupted"],c[h,"stale"],c[h,"-"]
    }}' "$OUT/table.tsv"
}

if [ "$STEP" = table ]; then table; exit; fi
mkdir -p "$OUT"
while IFS=$'\t' read -r n d h k a <&3; do case $n in ''|\#*) continue;; esac
  [ $# = 0 ] || [[ " $* " == *" $n "* ]] || continue
  case $STEP in stock) stock "$n" "$d" "$a";; ours) ours "$n" "$d" "$a";; survey) "$HERE/survey.sh" "$OUT" "$n" "$h";; mix) "$HERE/mix.sh" "$OUT" "$n";; *) echo "no step $STEP"; exit 2;; esac
  echo "$STEP $n: $(cat "$OUT/$STEP/$n/state" 2>/dev/null)"
done 3< "$SET"
