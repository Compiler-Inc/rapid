#!/bin/sh
# Emits IR text for the types in types.swift with the real layouts and frames, links it with stock code and runs that.
# It needs the tree with all packages. The layouts take closures in enum cases as escaping (f1) and the IR builder has to
# lower a payload as tl_of_stored says (o7); without that these two do not pass.
# In the root of the repository on a build machine:  sh tests/one/P28/real/run.sh [results]
set -e
T=tests/one/P28/real O=${1:-build/one-p28-real}
mkdir -p "$O"
make -s -j8 -k SAN=1 build/san/one_test > "$O/make.log" 2>&1 || { grep error: "$O/make.log"; exit 1; }
clang -std=c11 -Wall -Wextra -Werror -Wpedantic -Wmissing-prototypes -g -O1 -fsanitize=address,undefined -Icompiler -Isdk -Ione \
    -c $T/generate.c -o "$O/generate.o"
clang -fsanitize=address,undefined "$O/generate.o" $(find build/san/one build/san/compiler build/san/sdk -name '*.o') -o "$O/generate"
"$O/generate" $T "$O/ours.o" "$O/ours.ir"
for level in ${LEVELS:--Onone -O}; do
    swiftc $level -parse-as-library -module-name M $T/types.swift $T/main.swift $T/../support.swift "$O/ours.o" -Xlinker -export_dynamic -o "$O/values"
    MallocScribble=1 "$O/values"
done
