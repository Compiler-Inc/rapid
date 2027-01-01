#!/bin/sh
# Checks the syntax of the files of this package; nothing is built.
cd "$(dirname "$0")/../../.." || exit 1
for f in one/lw_literal.c one/lw_collection.c one/lw_convert.c one/lw_optional.c one/lw_exist.c one/lw_cast.c \
         one/lw_tuple.c one/lw_regex.c; do
    [ -f "$f" ] || continue
    clang -fsyntax-only -std=c11 -Wall -Wextra -Werror -Wpedantic -Wmissing-prototypes -Ione -Icompiler -Isdk "$f" || exit 1
done
