# From the top of the repository: compiles the bodies in Ours.tt, puts them in the place of stock's and compares the output.
# DOES NOT RUN NOW: it needs tests/one/spine/rt.c, spine.h and main.c, which were taken out when the pipeline got its own
# driver. Once names inside of the deinit of a struct are resolved, write Ours.tt as Ours.swift and use ../compare.sh.
D=tests/one/P45/deinits; W=$(mktemp -d) || exit 1; F="-fsanitize=address,undefined"
trap 'rm -rf "${W:?}"' EXIT
cc -std=c11 -g $F -Icompiler -Isdk -Iswiftui -Ione -Itests/one/P01 -Itests/one/spine -c -o "$W/tt_object.o" $D/tt_object.c || exit 1
O=$(ls build/san/one/*.o build/san/compiler/*.o build/san/sdk/*.o build/san/linker/*.o 2>/dev/null |
    grep -v "one/gate_[cr]\|one/gate.o\|one/dcl_image.o\|one/dcl_headers.o\|compiler/codegen_\|compiler/sema.o\|compiler/driver.o\|main.o")
cc $F -o "$W/tt_object" "$W/tt_object.o" build/san/tests/one/spine/rt.o build/san/compiler/codegen_abi.o $O 2>/dev/null || exit 1
"$W/tt_object" $D/Ours.tt "$W/ours.o" $D/Types.swift $D/main.swift || exit 1
K="-module-name M -target arm64-apple-macosx26.0 -sdk $(xcrun --show-sdk-path)"
xcrun swiftc -frontend -c $K -o "$W/main.o" -primary-file $D/main.swift $D/Types.swift || exit 1
xcrun swiftc -frontend -c $K -o "$W/types.o" -primary-file $D/Types.swift $D/main.swift || exit 1
nm -gU "$W/ours.o" | awk '{print $3}' | sort > "$W/ours.txt"
nm -gU "$W/types.o" | grep -v ' _get_type_metadata\| _symbolic\| _associated' | awk '{print $3}' | sort > "$W/types.txt"
comm -13 "$W/ours.txt" "$W/types.txt" > "$W/keep.txt"
xcrun nmedit -s "$W/keep.txt" "$W/types.o" -o "$W/theirs.o" || exit 1
xcrun swiftc -target arm64-apple-macosx26.0 -o "$W/p" "$W/main.o" "$W/ours.o" "$W/theirs.o" || exit 1
"$W/p" 2>&1 | head -c 3000 > "$W/out.txt"
cmp "$W/out.txt" $D/expected.txt && echo "P45: deinits right"
