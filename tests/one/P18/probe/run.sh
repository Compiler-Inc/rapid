export SDKROOT=$(xcrun -sdk iphonesimulator --show-sdk-path)
for f in cap conv wit cur; do xcrun swiftc -swift-version 6 -module-name M -parse-as-library -target arm64-apple-ios26.0-simulator -Onone -emit-silgen $f.swift -o $f.sil 2> $f.err || { echo "== $f"; grep error $f.err | head; }; done
wc -l *.sil
