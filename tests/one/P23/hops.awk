# hops.awk: per function of raw SIL or IR, what decides where code runs: each hop with the way its actor was made, each
# call, and what is done with child tasks. Values are named by the instruction that made them. `throw` and `return`
# are left out: we give each function one block for them, stock often has several or none. For the same reason a block
# that is only reached by the end of another one is shown as part of that one.
function name_of(v,   i, n) {
    for (i = 0; i < 9 && (v in from); i++) v = from[v]
    return (v in made) ? made[v] : v
}
# The actor that a function on the isolation of its caller gets.
function given(call) {
    if (call !~ /sil_implicit_leading_param/ || !match(call, /\(%[0-9]+/)) return ""
    return " on " name_of(substr(call, RSTART + 1, RLENGTH - 1))
}
function first_value(text) { return match(text, /%[0-9]+/) ? substr(text, RSTART, RLENGTH) : "" }
function event(what) { events[block] = events[block] what "\n" }
function finish(   i, b, next_block) {
    print title
    for (i = 1; i <= blocks; i++) if (next_of[order[i]] != "" && entries[next_of[order[i]]] == 1) joined[next_of[order[i]]] = 1
    for (i = 1; i <= blocks; i++) {
        if (order[i] in joined) continue
        print "  block"
        for (b = order[i]; b != ""; b = next_block) {
            printf "%s", events[b]
            next_block = (next_of[b] != "" && entries[next_of[b]] == 1) ? next_of[b] : ""
        }
    }
}
/^sil .*\{ *$/ {
    match($0, /@\$?[A-Za-z0-9_$]+ :/); title = substr($0, RSTART + 1, RLENGTH - 3)
    split("", from); split("", made); split("", events); split("", order); split("", next_of); split("", entries); split("", joined)
    inside = 1; blocks = 0; next
}
/^}/ { if (inside) finish(); inside = 0 }
!inside { next }
/^bb/ {
    match($0, /^bb[0-9]+/); block = substr($0, 1, RLENGTH); order[++blocks] = block
    rest = $0
    while (match(rest, /%[0-9]+/)) { made[substr(rest, RSTART, RLENGTH)] = "parameter"; rest = substr(rest, RSTART + RLENGTH) }
    next
}
{
    line = $0; result = ""
    if (match(line, /^ *(%[0-9]+|\(.*\)) = /)) {
        end = RLENGTH + 1; result = first_value(substr(line, 1, end)); line = substr(line, end)
    }
    sub(/^ */, "", line); op = line; sub(/[ ,].*/, "", op); sub(/ *\/\/.*/, "", line)
    value = first_value(line)
    if (op == "br") { match(line, /bb[0-9]+/); next_of[block] = substr(line, RSTART, RLENGTH) }
    rest = line
    while (match(rest, /[ (]bb[0-9]+/)) { entries[substr(rest, RSTART + 1, RLENGTH - 1)]++; rest = substr(rest, RSTART + RLENGTH) }
    if (op ~ /^(begin_borrow|copy_value|move_value|load|load_borrow|init_existential_ref|begin_access|mark_uninitialized|unchecked_value_cast|value_cast)$/) from[result] = value
    else if (op == "enum" && value != "") from[result] = value
    else if (op == "function_ref" || op == "class_method" || op == "global_addr") {
        match(line, /[@#][A-Za-z0-9_.$]+/); made[result] = substr(line, RSTART + (op == "class_method" ? 1 : 0), RLENGTH)
        sub(/^@/, "", made[result]); sub(/^M\./, "", made[result])
    } else if (result != "") made[result] = op == "apply" ? "result of " name_of(value) : op
    if (op == "hop_to_executor") event("  hop " name_of(value))
    else if (op == "apply" || op == "try_apply") event("  " op " " name_of(value) given(line))
    else if (op ~ /async_let/ || (op == "builtin" && line ~ /(start|finish)AsyncLet/)) event("  " (op == "builtin" ? "child" : op))
    else if (op == "builtin" && line ~ /(createTask|AsyncTask|TaskToJob|ExecutorRef|errorInMain|SelfIsolation)"/) { split(line, word, "\""); event("  builtin " word[2]) }
    else if (op ~ /continuation/) event("  " op)
}
