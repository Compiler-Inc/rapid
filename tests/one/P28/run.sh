#!/bin/sh
# Builds the emitter with this test's own types and plan, writes the object, links it with stock code and runs that.
# Run in the root of the repository on a build machine:  sh tests/one/P28/run.sh [folder for the results]
set -e
T=tests/one/P28 O=${1:-build/one-p28}
mkdir -p "$O"
W="-std=c11 -Wall -Wextra -Werror -Wpedantic -Wmissing-prototypes -g -O1 -fsanitize=address,undefined -Icompiler -Isdk -Ione"
ONE="em_value em_enum em_struct em_exist em_cast em_class em_memory em_const em_regcache em_frame em_branch one rq rq_table em_stubs lw_stubs query_stubs"
rm -f "$O"/*.o
for f in $ONE; do clang $W -c one/$f.c -o "$O/$f.o" & done
clang $W -Dem_runtime=real_em_runtime -c one/em_a64.c -o "$O/em_a64.o" &
for f in model frame main; do clang $W -DP28_JUNK -c $T/$f.c -o "$O/$f.o" & done
for f in arena codegen_abi; do clang -std=c11 -g -O1 -Icompiler -c compiler/$f.c -o "$O/$f.o" & done
wait
# What is not found belongs to parts that the test never calls.
clang -fsanitize=address,undefined -Wl,-undefined,dynamic_lookup "$O"/*.o -o "$O/programs"
"$O/programs" "$O/written"
mv "$O/written" "$O/ours.o"
for level in -Onone -O; do
    swiftc $level -parse-as-library -module-name Values $T/support.swift $T/values.swift "$O/ours.o" -Xlinker -export_dynamic -o "$O/values"
    MallocScribble=1 "$O/values"
done
