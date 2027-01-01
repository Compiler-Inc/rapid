#!/bin/bash
# get.sh: makes the lists <probe>.sig from stock SIL: one line per function, "name<TAB>attributes<TAB>type"
SDK="$(xcrun -sdk iphonesimulator --show-sdk-path)"
F="xcrun -sdk iphonesimulator swift-frontend -target arm64-apple-ios26.0-simulator -sdk $SDK -module-name M -parse-as-library -emit-silgen"
one() { f=$1; shift; $F "$@" $f.swift -o $f.sil 2> $f.err || { echo "== $f"; grep -A3 error: $f.err | head -20; }
awk '/^\/\/ (Isolation|clang name):/ { next }
/^\/\/ [^=]/ { name = substr($0, 4); next }
/^sil / { s = $0; sub(/ \{$/, "", s); i = index(s, "@$"); t = index(s, " : $"); if (!i || i > t) i = index(s, "@"); print name "\t" substr(s, i, t - i) "\t" substr(s, t + 4); name = "" }' $f.sil > $f.sig; }
one a_params -enable-experimental-feature ValueGenerics & one b_members & one c_funcs & one d_capt -disable-availability-checking & wait
one h_more & one i_main & one j_objc2 & one k_rest & one l_more -disable-availability-checking &
one e_objc -import-objc-header e_objc.h & one f_wit & one g_resil -enable-library-evolution & wait
one m_slots
wc -l *.sig
xcrun -f swiftc >/dev/null
