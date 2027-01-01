#!/bin/bash
# Usage: run.sh <one_test> [file.tt ...]   Lowers each tree, before the initialization pass, and prints the IR.
# Trees that start with `// library: shared` name more of the library than the prelude of this folder has. They take
# tests/one/prelude.swift, and with it two things that only the real library says.
here=$(cd "$(dirname "$0")" && pwd); tool=$1; shift
for f in "${@:-$here/calls.tt}"; do
    prelude=$here/prelude.swift; made=
    if head -1 "$f" | grep -q '^// library: shared'; then
        made=$(mktemp) || exit 1; prelude=$made
        awk '/^\/\/ module: _StringProcessing/ { print "public protocol TaskExecutor: AnyObject {}"; print "extension MainActor: Actor {}" } { print }' \
            "$here/../prelude.swift" > "$made"
    fi
    "$tool" tt-to-ir "$f" -m M --prelude "$prelude" --raw; status=$?
    [ "$made" ] && rm "$made"
done
exit $status
