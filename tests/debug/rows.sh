#!/bin/bash
# rows.sh <object> [text in the name]: the rows of the line table under the function that they belong to, for reading.
nm -n "$1" | grep ' [tT] ' | awk 'NR==FNR {name[$1] = $3; next} /^0x/ {a = substr($1, 3); if (a in name && name[a] != "" && !(a in seen)) {seen[a]; print name[a]}
    print "    " $2 ":" $3, $7, $8, $9, $10}' - <(dwarfdump --debug-line "$1") | awk -v want="$2" '/^[^ ]/ {on = !want || index($0, want)} on'
