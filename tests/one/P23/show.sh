#!/bin/bash
# show.sh <raw SIL> <pattern of the symbol>: these functions, without what no lowering rule depends on.
awk -v p="$2" '/^sil/ {on = ($0 ~ p)} on' "$1" | grep -vE 'extend_lifetime|Si1poiy|metatype \$@thin Int|_builtinIntegerLiteral' | cut -c1-${3:-260}
