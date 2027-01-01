#!/bin/sh
# Runs programs of the stock compiler with our records in place of its own; both must print the same. A program may have
# a second file, use/<name>.swift, of which everything is stock's.
#     tests/one/P34/run.sh <test_records>        from the top of the repository
test=$1; dir=$PWD/tests/one/P34; tmp=$(mktemp -d) || exit 1; bad=0
limited() { perl -e 'alarm 20; exec @ARGV' "$@"; }
mix() {     # name level
    flags="-swift-version 6 -parse-as-library -target arm64-apple-macosx15.0 -module-name M $2"
    more=; [ -f "$dir/use/$1.swift" ] && more=$tmp/use.swift && cp "$dir/use/$1.swift" "$more"
    rm -f "$tmp"/*.s "$tmp"/rest.o "$tmp"/use.o
    echo "{\"$dir/$1.swift\": {\"assembly\": \"$tmp/$1.s\"}, \"$tmp/use.swift\": {\"assembly\": \"$tmp/use.s\"}}" > "$tmp/map.json"
    xcrun swiftc $flags "$dir/$1.swift" $more -o "$tmp/stock" && xcrun swiftc $flags -S -output-file-map "$tmp/map.json" "$dir/$1.swift" $more &&
        "$test" swap "$tmp/$1.s" "$tmp/ours.o" "$tmp/rest.s" && xcrun clang -target arm64-apple-macosx15.0 -c "$tmp/rest.s" -o "$tmp/rest.o" &&
        { [ -z "$more" ] || { xcrun clang -target arm64-apple-macosx15.0 -c "$tmp/use.s" -o "$tmp/use.o" && more=$tmp/use.o; }; } &&
        xcrun swiftc -target arm64-apple-macosx15.0 "$tmp/rest.o" $more "$tmp/ours.o" -o "$tmp/mixed" &&
        limited "$tmp/stock" > "$tmp/want" && limited "$tmp/mixed" > "$tmp/got"
    [ $? = 0 ] && [ -s "$tmp/want" ] && diff "$tmp/want" "$tmp/got"
}
for source in "$dir"/run*.swift; do
    name=$(basename "$source" .swift)
    "$test" visible "$source" "$tmp/ours.o" || { echo "FAIL: our records of $name"; bad=1; continue; }
    for level in -Onone -O; do
        if mix "$name" $level; then echo "$name: same with $level ($(grep -c . "$tmp/got") lines)"
        else echo "$name: DIFFERENT with $level"; bad=1; fi
    done
done
rm -rf "$tmp"
[ $bad = 0 ] && echo PASS || { echo FAIL; exit 1; }
