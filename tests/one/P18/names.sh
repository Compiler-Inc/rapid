# names.sh <fixture>...: writes <fixture>.names, the closures and thunks that the stock compiler makes of <fixture>.swift.
# Lines with `#` in front are kept from the old file: names that are not ours by design, with the reason. From the root.
X="xcrun -sdk iphonesimulator swiftc -target arm64-apple-ios26.0-simulator -swift-version 6 -module-name M -parse-as-library -emit-silgen -suppress-warnings"
for f in "$@"; do
  D=tests/one/P18/$f
  $X $D.swift -o $D.sil || exit 1
  touch $D.names; grep '^#' $D.names > $D.keep
  grep -E '^sil (private|shared|[a-z ]*\[(transparent|reabstraction_thunk|thunk)\])' $D.sil | grep -E '\{$' | grep -oE '\$s1?[A-Za-z0-9_]*' | sort -u |
    grep -E 'U[0-9]*_|TR|TW|F[0-9]*[a-z]*L_|TV' | grep -vFf <(sed 's/^# *//; s/ .*//; /^$/d; /^[^$]/d' $D.keep; echo '!') > $D.new
  cat $D.keep $D.new > $D.names; rm -f $D.sil $D.keep $D.new
done
