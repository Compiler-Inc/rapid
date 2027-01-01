# raw form of every feature program: corpus.sh <tests/features> <out dir>
SDK=$(xcrun --sdk iphonesimulator --show-sdk-path); export SDK
OUT=$2; export OUT; mkdir -p "$OUT"
cd "$1" || exit 1
one() { n=$(echo "$1" | tr / _); xcrun swift-frontend -emit-silgen -swift-version 6 -sdk "$SDK" -target arm64-apple-ios26.0-simulator -module-name M -enable-testing "$1"/*.swift -o "$OUT/$n.part" > "$OUT/$n.err" 2>&1 && mv "$OUT/$n.part" "$OUT/$n.silgen" || echo "$n"; }
export -f one
ls -d */*/ | sed 's,/$,,' | xargs -P 8 -I{} bash -c 'one {}' > "$OUT/failed"
