#!/bin/bash
# Stands for swiftc in a build with the stock compiler: writes down the arguments and the folder, then lets the real one work.
d=$(mktemp -d "$RECORD_TO/$(perl -MTime::HiRes=time -e 'printf "%.4f", time')-XXXXXX"); pwd > "$d/pwd"; printf '%s\0' "$@" > "$d/args"
if [ -n "${PACKAGE_ARGS:-}" ]; then
  # Parse while response files still exist. A job beyond the adapter's
  # coverage remains a valid stock control, but cannot certify a full match.
  "$PACKAGE_ARGS" "$@" > "$d/expanded" 2> "$d/parse.log" || : > "$d/unsupported"
fi
for a in "$@"; do case $a in @*) cp "${a#@}" "$d/$(basename "$a")" 2>/dev/null;; esac; done
exec "$RECORD_FOR" "$@"
