# awk -f values.awk STOCK.err OURS.err    two texts of tests/debug_probe.c: frame by frame, variable by variable.
# A value that the reader cannot read in stock's program is counted, not compared. In ours that is a fault.
function key(line,  name) { name = line; sub(/^ +/, "", name); sub(/: .*/, "", name); return name }
function text(line) { sub(/^ +[^:]*: /, "", line); return line }
function unread(t) { return t ~ /^(no type for|no place|constant$|unreadable|operation unknown|empty stack|malformed|no async context|entry value of|expression too deep)/ }
/^probe$/ { call[FILENAME]++; delete seen; next }
/^ [^ ]/ { seen[$1]++; frame = call[FILENAME] " " $1 " " seen[$1]; if (FILENAME == ARGV[1]) stock_frame[frame] = 1; else our_frame[frame] = 1; delete same; next }
/^  / { k = key($0); same[k]++; k = frame SUBSEP k SUBSEP same[k]; if (FILENAME == ARGV[1]) stock[k] = text($0); else ours[k] = text($0); next }
{ other[FILENAME] = other[FILENAME] " " $0 }
END {
    for (k in stock) { split(k, p, SUBSEP); if (!(p[1] in our_frame)) { frames[p[1]] = 1; continue }
        if (!(k in ours)) { missing++; print "MISSING " p[1] " " p[2] " = " stock[k] }
        else if (unread(stock[k])) { if (unread(ours[k])) neither++; else only_ours++ }
        else if (unread(ours[k])) { bad++; print "UNREAD " p[1] " " p[2] ": " ours[k] ", stock " stock[k] }
        else if (stock[k] != ours[k]) { bad++; print "OTHER " p[1] " " p[2] ": " ours[k] ", stock " stock[k] }
        else equal++ }
    for (k in ours) { split(k, p, SUBSEP); if ((p[1] in stock_frame) && !(k in stock)) { extra++; print "EXTRA " p[1] " " p[2] " = " ours[k] } }
    for (f in stock_frame) if (!(f in our_frame)) print "FRAME only in stock: " f
    for (f in our_frame) if (!(f in stock_frame)) print "FRAME only in ours: " f
    for (f in other) print "TEXT " f other[f]
    printf "equal=%d missing=%d other=%d extra=%d read-only-in-ours=%d in-neither=%d%s\n", equal, missing, bad, extra, only_ours, neither, bad + missing ? " BAD" : ""
}
