# carried.awk: for each closure with an @isolated(any) type, the function that makes it and the actor that it carries: a
# parameter by its number or the instruction that made it. Stock gives such a closure a hidden first parameter that ours
# do not have (tl_sig_of_body), so an Optional<any Actor> is not counted.
{ sub(/ *\/\/ .*/, "") }
/^sil .*\{ *$/ {
    match($0, /@\$?[A-Za-z0-9_$]+ :/); title = substr($0, RSTART + 1, RLENGTH - 3)
    split("", from); split("", made); next
}
/^bb0\(/ {
    count = split(substr($0, 5), params, ", "); number = 0
    for (i = 1; i <= count; i++) {
        match(params[i], /%[0-9]+/); name = substr(params[i], RSTART, RLENGTH)
        made[name] = params[i] ~ /Optional<any (_Concurrency\.)?Actor>/ ? "given actor" : "parameter " number++
    }
    next
}
/^bb[0-9]+\(/ { rest = $0; while (match(rest, /%[0-9]+/)) { made[substr(rest, RSTART, RLENGTH)] = "value of a block"; rest = substr(rest, RSTART + RLENGTH) } next }
/partial_apply .*\[isolated_any\]/ {
    match($0, /\(%[0-9]+/); actor = substr($0, RSTART + 1, RLENGTH - 1)
    for (i = 0; i < 12 && (actor in from); i++) actor = from[actor]
    print title, "carries", (actor in made) ? made[actor] : actor
}
/^ *%[0-9]+ = / {
    rest = $0; sub(/^ *%[0-9]+ = /, "", rest)
    if ($3 ~ /^(copy_value|move_value|begin_borrow|init_existential_ref|enum)$/ && match(rest, /%[0-9]+/)) from[$1] = substr(rest, RSTART, RLENGTH)
    else made[$1] = $3
}
