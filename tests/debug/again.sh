#!/bin/bash
# again.sh <runs> <folder> [seconds]   repeats compilations with -g. <runs>/*/cmd has one each, as a JSON list; next to it
# lie its list b.tsv and the objects it wrote without -g. With -g the same files have to come out, with the same code, and
# dwarfdump has to accept all of them. Goes on where it stopped before; one line for each run, a sum at the end.
R=$(cd "${1:?runs}" && pwd) || exit 2; O=${2:?a folder}; mkdir -p "$O" && O=$(cd "$O" && pwd); end=$((SECONDS + ${3:-100}))
for c in "$R"/*/cmd; do
  w=$(dirname "$c"); n=$(basename "$w"); g=$O/$n; [ -f "$g.txt" ] && continue
  [ $SECONDS -lt $end ] || { echo "stopped by the clock, call again"; break; }
  rm -rf "$g"; mkdir -p "$g"; sed "s|	$w/|	$g/|" "$w/b.tsv" > "$g/b.tsv"
  W=$w G=$g perl -MJSON::PP -e 'local $/; open F, "$ENV{W}/cmd"; my @c = @{decode_json(<F>)};
    for my $i (0 .. $#c) { $c[$i] =~ s/\Q$ENV{W}\E\//$ENV{G}\//; $c[$i] = "$ENV{G}/image.rmi" if $i && $c[$i - 1] eq "--emit-module-image"; }
    alarm 300; exec @c, "-g"' > "$g/out" 2> "$g/err"
  rc=$?; files=0 same=0 code=0 bad=0 lost=0 more=0
  while IFS=$'\t' read -r f o; do
    p=$w/$(basename "$o")
    if [ -f "$p" ] && [ ! -f "$o" ]; then lost=$((lost + 1)); echo "$n lost $f" >> "$g.why"; continue; fi
    [ -f "$o" ] || continue
    [ -f "$p" ] || { more=$((more + 1)); continue; }
    files=$((files + 1))
    if cmp -s <(otool -t "$p" | tail -n +2) <(otool -t "$o" | tail -n +2); then same=$((same + 1)); else code=$((code + 1)); echo "$n code $f" >> "$g.why"; fi
    dwarfdump --verify "$o" > "$g/verify" 2>&1 || { bad=$((bad + 1)); echo "$n verify $f: $(grep -m1 error "$g/verify")" >> "$g.why"; }
  done < "$g/b.tsv"
  echo "files=$files same=$same code=$code verify=$bad lost=$lost more=$more rc=$rc" > "$g.txt"; rm -rf "$g"; done
cat "$O"/*.txt | awk '{runs++; for (i = 1; i <= NF; i++) {split($i, a, "="); if (a[1] == "rc") crashed += a[2] > 1; else s[a[1]] += a[2]}}
  END {printf "AGAIN runs=%d files=%d same=%d code=%d verify=%d lost=%d more=%d crashed=%d\n", runs, s["files"], s["same"], s["code"], s["verify"], s["lost"], s["more"], crashed}'
cat "$O"/*.why 2> /dev/null | head -20; exit 0
