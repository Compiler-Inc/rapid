# count_ops.awk X.sil X.ir ..: instructions of the converted functions, in SIL and in the output, by name.
# Prints the names whose numbers differ; each has to be explained by the report of sil_to_ir ("left out").
BEGIN {
    n = split("load_weak load_ref load_unowned load_ref store_weak store_ref store_unowned store_ref mark_uninitialized mark_uninit " \
              "extend_lifetime fix_lifetime thin_to_thick_function thin_to_thick end_init_let_ref move_value " \
              "unchecked_take_enum_data_addr take_enum_data_addr scalar_pack_index integer_literal throw_addr throw", w, " ")
    for (i = 1; i < n; i += 2) ours[w[i]] = w[i + 1]
}
FNR == 1 { sil = FILENAME ~ /\.sil$/; inside = 0; file = FILENAME; sub(/.*\//, "", file); sub(/\.[a-z]+$/, "", file) }
/^sil .*\{$/ { at = index($0, "] @"); s = at ? substr($0, at + 2) : substr($0, index($0, "@")); sub(/ : \$.*/, "", s); fn = file " " s; inside = 1; if (!sil) done[fn] = 1; next }
/^}/ { inside = 0 }
inside && /^  / {
    line = $0; sub(/^  /, "", line); sub(/^(%[0-9]+|\([%0-9, ]*\)) = /, "", line)
    op = line; sub(/[^a-z_0-9A-Z].*/, "", op)
    if (op == "") next
    if (sil) { if (op in ours) op = ours[op]; in_sil[fn SUBSEP op]++ } else in_ir[fn SUBSEP op]++
}
END {
    for (k in in_sil) { split(k, p, SUBSEP); if (p[1] in done) { a[p[2]] += in_sil[k]; total += in_sil[k] } }
    for (k in in_ir) { split(k, p, SUBSEP); b[p[2]] += in_ir[k] }
    for (o in a) all[o]; for (o in b) all[o]
    printf "%d instructions of converted functions in SIL\n", total
    for (o in all) if (a[o] != b[o]) printf "%-34s SIL %7d   output %7d\n", o, a[o], b[o]
}
