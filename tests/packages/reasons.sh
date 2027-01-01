#!/bin/bash
# reasons.sh <report>..     adds up reports of --one-report: files with this reason, files with no other one, files in which it comes first,
# the place in our code, the stage, the reason. Names of the program are taken out, so that equal causes count together and no source shows.
awk -F'\t' '
  function plain(t) {
    gsub(/`[^`]*`|\047[^\047]*\047|"[^"]*"/, "X", t); gsub(/\$s[A-Za-z0-9_$]+/, "X", t); gsub(/[A-Za-z_][A-Za-z0-9_]*(\.[A-Za-z_(][A-Za-z0-9_:)]*)+(<[^ ]*>)?/, "X", t)
    gsub(/the (name|function|type name|parameter|member|label) [A-Za-z_][A-Za-z0-9_]*/, "the name X", t); gsub(/(^| )[a-z_]*[A-Z][A-Za-z0-9_]+/, " X", t)
    gsub(/[0-9]+/, "N", t); return substr(t, 1, 150) }
  $1 == "-" || NF < 8 || $2 == "file" || $2 == "module" { next }
  # echoes: what an earlier reason of the same file, or another file of the module, has brought about
  $8 ~ /another file of the module is not complete|not tried, since the object is spoilt|failed without a reason|object emission failed/ { next }
  { f = FILENAME SUBSEP $1; k = $7 "\t" $2 "\t" plain($8); if (!(f in first)) first[f] = k; if (!((f, k) in seen)) { seen[f, k] = 1; many[f]++; files[k]++; last[f] = k } }
  END { for (f in first) { one[first[f]]++; if (many[f] == 1) alone[last[f]]++ } for (k in files) printf "%d\t%d\t%d\t%s\n", files[k], alone[k], one[k], k }
' "$@" | sort -t$'\t' -k1,1nr -k2,2nr
