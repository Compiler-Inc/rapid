#!/bin/bash
# stop_build.sh <rapidc> <sdk table> <sdk image>: builds 40 files with 4 workers and stops the driver with each of
# 3 signals: when its workers have started, and when 5 and 20 objects are there. Then the same build runs to its end.
# Right is: it ends by that signal, no worker runs on, no unfinished file is there, and no object appears afterwards;
# and the build that is not stopped succeeds with 40 objects.
rapidc=$(cd "$(dirname "$1")" && pwd)/$(basename "$1"); table=$(cd "$(dirname "$2")" && pwd)/$(basename "$2"); image=$3
T=$(mktemp -d); trap 'rm -rf $T' EXIT; cd "$T" || exit 2
for k in $(seq 1 40); do
  awk -v k=$k 'BEGIN { for (j = 1; j <= 3000; j++) printf "public func f%d_%d(_ x: Int) -> Int { return x + %d }\n", k, j, j }' > s$k.swift
  printf '%s\t%s\n' "$T/s$k.swift" "$T/out/s$k.o" >> list.tsv; done
cat > stop.pl <<'P'
use Time::HiRes qw(sleep time);
$SIG{$_} = "DEFAULT" for qw(INT TERM HUP);
my ($name, $done) = (shift, shift);
my $p = fork; if (!$p) { open STDOUT, ">/dev/null"; open STDERR, ">/dev/null"; exec @ARGV; }
my ($t, @k) = time; while (time - $t < 60) { @k = split /\s+/, `pgrep -P $p`; last if @k && (() = glob("out/*.o")) >= $done; sleep 0.002; }
@k = split /\s+/, `pgrep -P $p`; kill $name, $p; waitpid $p, 0; my $by = $? & 127;
my @alive = grep { kill 0, $_ } @k; my @tmp = glob("out/*.tmp"); my $before = () = glob("out/*.o"); sleep 2; my $after = () = glob("out/*.o");
my %n = (INT => 2, TERM => 15, HUP => 1); my $ok = $by == $n{$name} && !@alive && !@tmp && $before == $after && $before >= $done && $after < 40 && @k;
printf "%s %s at %d objects: signal %d, workers %d, alive %d, unfinished %d, objects %d then %d\n", $ok ? "ok  " : "FAIL", $name, $done, $by, scalar @k, scalar @alive, scalar @tmp, $before, $after; exit !$ok;
P
bad=0
build=("$rapidc" --batch list.tsv -j 4 --sdk-image "$image" --module-name M -enable-testing --one=only --one-open=all --target macos --minos 14.0 --sdk 27.3 --sdk-table "$table" -sdk "$(xcrun --show-sdk-path)" -swift-version 6)
for s in INT TERM HUP; do for w in 0 5 20; do rm -rf out; mkdir out
  perl stop.pl $s $w "${build[@]}" || bad=1
done; done
rm -rf out; mkdir out; "${build[@]}" > /dev/null 2>&1; r=$?; n=$(ls out | wc -l | tr -d " "); echo "not stopped: exit $r, $n files"; [ "$r" = 0 ] && [ "$n" = 40 ] || bad=1
exit $bad
