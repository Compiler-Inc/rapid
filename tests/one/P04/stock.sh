#!/bin/sh
# Writes <name>.expected next to each fixture, from what the stock compiler makes of it. Run it where Xcode is:
#     cd tests/one/P04 && sh stock.sh [name...]
# test_lists.c prints the same tables from one/ in the same form.
S=$(xcrun -sdk iphonesimulator --show-sdk-path)
F="xcrun -sdk iphonesimulator swift-frontend -target arm64-apple-ios26.0-simulator -sdk $S -module-name M -parse-as-library -package-name pkg"
W=$(mktemp -d) || exit 1
trap 'rm -rf "$W"' EXIT
clang -std=c11 -O1 -o "$W/tables" stock_tables.c || exit 1

compile() {
    how=$1; name=$2; shift 2
    $F "$@" "$how" "$name.swift" -o "$W/o" 2>"$W/err" || { grep -h '^[^ ]*: error:' "$W/err" | sort -u | head -5 >&2; return 1; }
}

# Names as test_lists.c writes them: no private discriminators, no generic arguments behind a name.
short() {
    xcrun swift-demangle -simplified -compact |
        sed -E 's/async function pointer to //g; s/\(([A-Za-z0-9_]+) in _[0-9A-F]+\)/\1/g; s/([A-Za-z0-9_])<[^()>]*>\(/\1(/g; s/([A-Za-z0-9_])<[A-Za-z0-9, ]*>\./\1./g'
}

# Reflection lists the cases with something in them first, so enums are read from the printed source.
cases() {
    $F -print-ast "$1.swift" 2>/dev/null | awk '
        /enum [A-Za-z0-9]+[^{]*\{/ { n = $0; sub(/.*enum /, "", n); sub(/[^A-Za-z0-9].*/, "", n); line = n ":"; on = 1; next }
        on && /^  (indirect )?case / {
            sub(/^  (indirect )?case /, ""); while (gsub(/\([^()]*\)/, "")) { }
            gsub(/ = [^,]*/, ""); gsub(/, /, " "); line = line " " $0
        }
        on && /^}/ { print line; on = 0 }'
}

# The tables of one type together: extensions come later in the dump.
by_type() {
    awk '!/^ / { type = $1; if (!(type in seen)) { order[++n] = type; seen[type] = "" } }
        { seen[type] = seen[type] $0 "\n" }
        END { for (i = 1; i <= n; i++) printf "%s", seen[order[i]] }'
}

fields() {
    compile -emit-irgen "$1" || return 1
    grep -oE '^@"?\$s[^" ]*[CV]MF"? = ' "$W/o" | tr -d '@" =' | while read -r t; do
        printf '%s:' "$(echo "$t" | short | sed 's/reflection metadata field descriptor //')"
        grep -F "@\"${t}\" = " "$W/o" | grep -oE '@[0-9]+' | while read -r r; do
            printf ' %s' "$(grep -E "^$r = " "$W/o" | sed -E 's/.*c"([^"]*)\\00".*/\1/')"
        done
        echo
    done
    cases "$1"
}

slots() {
    compile -emit-irgen "$1" || return 1
    "$W/tables" slots "$W/o" | short | sed -E 's/vtable thunk for .* dispatching to //'
}

# Which entries of the tables have a default: read from the ones that a module made for evolution carries.
defaults() {
    $F -enable-library-evolution -emit-silgen "$1.swift" -o "$W/o" 2>/dev/null || return 1
    awk '/^sil_default_witness_table/ { sub(/ \{.*/, ""); sub(/.* /, ""); printf "%s:", $0; on = 1; next }
        on && /^}/ { print ""; on = 0 }
        on && NF { printf " %s", ($1 == "no_default" ? "-" : $1 == "method" ? "D" : $1) }' "$W/o"
}

# Classes have method descriptors too; only those of protocols count.
requirements() {
    compile -c "$1" -enable-library-evolution || return 1
    nm -n "$W/o" | grep -v ' U ' | grep -E '\$s.*(Mp|Tq|Tn|Tl|Tb)$' | grep -v '^[^ ]* . l_got' | sed 's/^[0-9a-f]* . //' | short |
        sed -E 's/^protocol descriptor for (.*)/protocol \1/; s/^base conformance descriptor for .*: /  base /
            s/^associated type descriptor for .*\./  type /; s/^method descriptor for /  func /
            s/^associated conformance descriptor for [A-Za-z0-9]*\.[A-Za-z0-9]*\.(.*)/  conformance \1/' |
        awk '/^protocol / { name = $2 } !/^  func / || index($0, " " name ".")'
}

conformances() {
    compile -emit-silgen "$1" || return 1
    sed -nE 's/^sil_witness_table .*[ ]([A-Za-z0-9_.]+)(<[^:]*>)?: ([A-Za-z0-9_]+) .*/\1: \3/p' "$W/o" | by_type
}

witnesses() {
    compile -emit-silgen "$1" || return 1
    "$W/tables" witnesses "$W/o" | short |
        sed -nE 's/^sil_witness_table .*[ ]([A-Za-z0-9_.]+)(<[^:]*>)?: ([A-Za-z0-9_]+) .*/\1: \3/p
            s/^  associated_type ([A-Za-z0-9_]+): (.*)/  \1 = \2/p; s/^  protocol witness for (.*)/  \1/p' | by_type
}

# type: protocol and the actor of the conformance; the flags follow from the name of the table
isolation() {
    n=${1%-*}
    case $1 in
    *-infer) set -- -enable-upcoming-feature InferIsolatedConformances;;
    *-main) set -- -default-isolation MainActor;;
    *) set --;;
    esac
    compile -emit-irgen "$n" "$@" || return 1
    grep -E '^@"?\$s1M.*Mc"? = ' "$W/o" | sed -E 's/^@"?([^" ]*)"? = .*ScM.*/\1 MainActor/; s/^@"?([^" ]*)"? = .*/\1/' | xcrun swift-demangle -compact |
        sed -E 's/^protocol conformance descriptor for //; s/ in M//; s/(M|Swift)\.//g; s/<[^:]*>//; s/ : /: /' | LC_ALL=C sort
}

run() {
    case $1 in
    fields*) fields "$1";;
    slots*|overrides*|inits|noncopyable) slots "$1";;
    *-defaults) defaults "${1%-*}";;
    requirements*|noncopyable2) requirements "$1";;
    conformances*) conformances "$1";;
    witnesses*|derived) witnesses "$1";;
    isolation*) isolation "$1";;
    esac > "$W/out" && mv "$W/out" "$1.expected"
}

[ $# -gt 0 ] || set -- fields fields2 slots slots2 slots3 slots4 slots5 slots6 slots7 slots8 slots9 slots10 slots11 slots12 slots13 overrides overrides2 inits noncopyable requirements requirements2 requirements3 requirements4 requirements5 requirements6 requirements7 requirements8 requirements4-defaults requirements5-defaults requirements7-defaults requirements8-defaults requirements9-defaults noncopyable2 conformances conformances2 conformances3 witnesses witnesses2 witnesses3 witnesses4 witnesses5 witnesses6 derived isolation isolation-infer isolation-main isolation2-infer isolation2-main
for n in "$@"; do run "$n" || echo "$n: failed" >&2; done
