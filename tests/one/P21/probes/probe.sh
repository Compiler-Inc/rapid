# usage: probe.sh <name>..: writes <name>.sil, the raw form that the stock compiler makes, without comments
SDK=$(xcrun -sdk iphonesimulator --show-sdk-path)
for p in "$@"; do
  xcrun -sdk iphonesimulator swift-frontend -emit-silgen -Onone -target arm64-apple-ios26.0-simulator -sdk "$SDK" \
    -module-name M -parse-as-library -swift-version 5 -enable-bare-slash-regex "$p.swift" -o "$p.full" 2>&1 | grep error:
  sed -e 's, *// .*,,' -e '/debug_value/d' -e '/^$/d' "$p.full" > "$p.sil"
done
wc -l *.sil
