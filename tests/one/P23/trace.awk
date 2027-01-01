# trace.awk -v name=<builtin>: the first call of a builtin in raw SIL, with each line of its function that makes or uses an
# operand or the result. Shows who owns what: an operand that nobody destroys afterwards was consumed.
function flush_call(   i, j, n, w, want) {
    if (!hit) return
    n = split(line[hit], w, /[^%0-9]+/)
    for (i = 1; i <= n; i++) if (w[i] ~ /^%[0-9]+$/) want[w[i]] = 1
    print "== " name " in " substr(line[1], 1, 160)
    for (i = 2; i <= count; i++) {
        n = split(line[i], w, /[^%0-9]+/)
        for (j = 1; j <= n; j++) if (w[j] in want) { print "   " substr(line[i], 1, 330); break }
    }
    done = 1
}
done { exit }
/^sil / { count = 0; hit = 0 }
{ line[++count] = $0 }
!hit && index($0, "builtin \"" name "\"") { hit = count }
/^}/ { flush_call() }
