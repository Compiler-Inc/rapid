#!/bin/bash
# stock.sh <empty directory>: which inits the stock compiler gives to the classes of a header. A class has a copy of its
# own of every init that it inherits; the declarations read from the SDK have to list the same ones. Compares with stock.txt.
#   takes      the inits that a call may name (the first label; "none" for init())
#   subclass   the thunks of an empty Swift subclass, in order: the designated ones that can be called
here=$(cd "$(dirname "$0")" && pwd); cd "$1" || exit 1
flags="-target arm64-apple-ios27.0-simulator -sdk $(xcrun --sdk iphonesimulator --show-sdk-path) -I $here"
classes="Root Plain Two Own OwnSub OwnConf OwnConv Again Hidden HiddenSub NoInit NoDes NoDesSub Conf ConfO ConfSub Gen<NSString> GenSub GenSub2<NSString> Bare"
calls() {
    echo "import Q"; echo "import Foundation"
    while read -r class label; do
        case $label in none) value="";; t) value='t: "x"';; *) value="$label: 1";; esac
        echo "func f_$(echo "${class}_$label" | tr -d '<>')() throws { _ = try $class($value) }"
    done
}
for c in $classes; do for l in a b n f g dep renamed una cat c d e p o t none; do echo "$c $l"; done; done > all
calls < all > all.swift
xcrun swiftc -typecheck $flags all.swift 2>&1 | sed -n 's/^[^:]*:\([0-9]*\):[0-9]*: error:.*/\1/p' | sort -nu > errors
awk 'NR == FNR { bad[$1 - 2]; next } !(FNR in bad)' errors all > good
calls < good > good.swift
xcrun swiftc -suppress-warnings -emit-silgen $flags good.swift > good.sil || exit 1
swift_classes() {
    echo "import Q"; echo "import UIKit"
    for c in $classes UILabel UIStackView UIButton UITextField UIScrollView UINavigationController UITableViewCell; do echo "class S_${c%<*}: $c {}"; done
}
swift_classes > subclasses.swift
xcrun swiftc -suppress-warnings -emit-silgen -parse-as-library $flags subclasses.swift > subclasses.sil || exit 1
{
    for c in $classes; do
        name=${c%<*}; own=$(grep -o "function_ref @\$sSo${#name}${name}C[A-Za-z0-9_]*fC[A-Z]* " good.sil | sort -u | wc -l)
        [ "$own" -eq "$(grep -c "^$c " good)" ] || echo "$name: a call names an init of another class"
        echo "$name takes: $(grep "^$c " good | cut -d' ' -f2 | tr '\n' ' ')"
    done
    grep '^sil .*fcTo' subclasses.sil | grep -o '\$s[A-Za-z0-9_]*' | xcrun swift-demangle -simplified | sed 's/.*@objc S_//' |
        awk -F. '{ line[$1] = line[$1] " " $2; if (!($1 in seen)) { seen[$1]; order[++n] = $1 } } END { for (i = 1; i <= n; i++) print order[i] " subclass:" line[order[i]] }'
} > result
[ -f "$here/stock.txt" ] || { cat result; exit 1; }
diff "$here/stock.txt" result && echo "header inits: as written down"
