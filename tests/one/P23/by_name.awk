# by_name.awk: one line per function, sorted by its name. The order in which blocks are printed means nothing, so the
# blocks of a function are sorted too.
function flush_function(   i, j, t, text) {
    if (name == "") return
    for (i = 2; i <= count; i++) {
        t = block[i]
        for (j = i - 1; j > 0 && block[j] > t; j--) block[j + 1] = block[j]
        block[j + 1] = t
    }
    text = name
    for (i = 1; i <= count; i++) if (block[i] != "") text = text " [" block[i] " ]"
    print text | "sort"
}
/^ *block$/ { block[++count] = ""; next }
/^ / { block[count] = block[count] " |" $0; next }
{ flush_function(); name = $0; count = 0 }
END { flush_function() }
