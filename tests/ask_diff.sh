#!/bin/bash
# ask_diff.sh <our compiler>: -print-target-info and -version for every system where an answer changes, against the stock
# compiler. The name of the compiler, its tag and the folder of the toolchain are its own. One line for each fault.
ours=$1; stock=$(xcrun --find swiftc); n=0; faults=0; dir=$(mktemp -d) || exit 2; trap 'rm -rf "${dir:?}"' EXIT
plain() { sed -E -e '/"compilerVersion"|"swiftCompilerTag"/d' -e "s|\"${1%/bin/*}/lib/swift|\"RUNTIME|" -e 's/^Apple //; s/ \([^)]*\)$//' | grep -v '^swift-driver'; }
real=$(cd "$(dirname "$ours")" && pwd -P)/$(basename "$ours"); real=${real%/*/*}/bin/x
ask() {
  n=$((n + 1)); "$stock" "$@" 2>/dev/null > $dir/s; a=$?; "$ours" "$@" 2>$dir/e > $dir/o; b=$?
  [ $a = $b ] && diff <(plain "$stock" < $dir/s) <(plain "$real" < $dir/o) > $dir/d && return
  faults=$((faults + 1)); echo "FAULT: $* ($a, $b)"; head -6 $dir/d $dir/e
}
ask -version; ask --version; ask -print-target-info; ask -version -target arm64-apple-ios17.0
for v in 10.13 11.0 12.0 12.3 13.0 13.2 13.3 14.0 14.4 15.0 15.4 26.0 26.3.1 26.4 27.0 27.3; do ask -print-target-info -target arm64-apple-macosx$v; done
for v in 12.1 12.2 13.0 13.4 14.0 15.0 15.4 16.0 16.3 16.4 17.0 17.4 18.0 18.4 26.0 26.4 27.0; do ask -print-target-info -target arm64-apple-ios$v; done
for t in ios16.4-simulator ios26.0-simulator macos14 macosx14.4.1; do ask -print-target-info -target arm64-apple-$t; done
ask -print-target-info -target arm64-apple-ios18.0-simulator -sdk "$(xcrun --sdk iphonesimulator --show-sdk-path)"
ask -print-target-info -bogus
echo "ASK questions=$n faults=$faults"; [ $faults = 0 ]
