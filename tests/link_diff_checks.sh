#!/usr/bin/env bash
# link_diff_checks.sh <link tester> <compiler> <SDK table> <SDK image> [cache]
# Perturb one real dependency result after the compiler exits. The tester must report the fault and withhold
# the dependency from every client, even when a usable image and all objects are on disk.
set -eu
tester=$1
export REAL_COMPILER=$2
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export TRACE=$work/unexpected
args=(--rapidc "$work/driver" --sdk-table "$3" --sdk-image "$4" --corpus "$(dirname "$0")/features")
if [ $# -gt 4 ]; then args+=(--cache "$5"); fi
cat > "$work/driver" <<'SCRIPT'
#!/usr/bin/env bash
set -eu
image= previous=
for arg; do
    if [ "$previous" = --emit-module-image ]; then image=$arg; fi
    case "$FAULT:$arg" in
        plain:--one=*|plain:--one-open=*) echo "path override" >> "$TRACE"; exit 70;;
        plain:*|none:*) ;;
        *:--module-image) echo "imported after failure" >> "$TRACE"; exit 71;;
    esac
    previous=$arg
done
if [ -z "$image" ]; then exec "$REAL_COMPILER" "$@"; fi
case "$FAULT" in
    exit) "$REAL_COMPILER" "$@"; exit 17;;
    empty) "$REAL_COMPILER" "$@"; : > "$image";;
    missing) "$REAL_COMPILER" "$@" > /dev/null;;
    diagnostic) "$REAL_COMPILER" "$@" | sed $'s/^OK\t/NOTE\t/';;
    *) exec "$REAL_COMPILER" "$@";;
esac
SCRIPT
chmod +x "$work/driver"
for version in 5 6; do
    export FAULT=plain
    "$tester" "${args[@]}" --swift-version "$version" --plain modules/library_types > "$work/log"
    export FAULT=none
    "$tester" "${args[@]}" --swift-version "$version" --one all --require-native modules/library_types > "$work/log"
    for FAULT in exit empty missing diagnostic; do
        for fixture in modules/library_types testable_import/not_visible; do
            result=0
            "$tester" "${args[@]}" --swift-version "$version" --one all "$fixture" > "$work/log" || result=$?
            if [ "$result" != 1 ] || ! grep -q ' compiler: ' "$work/log" ||
               ! grep -q '^FEATURES .*wrong=[1-9]' "$work/log" || [ -e "$TRACE" ]; then
                echo "mode $version failed to isolate $FAULT in $fixture"
                cat "$work/log"
                exit 1
            fi
        done
    done
done
echo "Link tester isolated every failed dependency in modes 5 and 6"
