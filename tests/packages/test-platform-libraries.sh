#!/bin/bash
# A platform support library needs its real search path. A project copy cannot stand in for it.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/objects.sh"
root=$(mktemp -d)
trap 'rm -rf "${root:?}"' EXIT
mkdir "$root/cmd" "$root/local"
SDKROOT=$(xcrun --sdk macosx --show-sdk-path)
export SDKROOT
support="$(xcrun --sdk macosx --show-sdk-platform-path)/Developer/usr/lib"
library=
for path in "$support"/lib*.dylib; do
  [ -f "$path" ] && [ ! -L "$path" ] || continue
  library=${path##*/lib}
  library=${library%.dylib}
  break
done
[ -n "$library" ] || { echo "No platform libraries available"; exit 77; }
printf '%s\n' "$library" > "$root/libs"
verify() { check_linked_libs "$root/cmd" "$root/dirs" "$root/libs" "$SDKROOT"; }
reject() {
  if verify 2> "$root/err"; then echo "accepted an unverified library"; exit 1; fi
  grep -q 'unverified library' "$root/err"
}
printf '%s\n' "$root/local" "$support" > "$root/dirs"
verify
SDKROOT="$root/local" reject
for ext in dylib tbd a; do
  shadow="$root/local/lib$library.$ext"
  echo shadow > "$shadow"
  reject
  unlink "$shadow"
done
ln -s "$path" "$root/local/lib$library.dylib"
reject
unlink "$root/local/lib$library.dylib"
printf '%s\n' "$root/local" > "$root/dirs"
reject
echo 'platform support library checks passed'
