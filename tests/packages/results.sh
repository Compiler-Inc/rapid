# Shared by clean and mixed package runs. Keep the multiset, including
# duplicate display names, parameters, skipped tests and failed tests.
results() (
  set -o pipefail
  LC_ALL=C perl -ne '
    s/\e\[[0-9;]*m//g;
    if (/^Test Case \x27-\[(.*)\]\x27 (passed|failed|skipped)\b/) {
      print "$2 $1\n";
    } elsif (/^\S+[ \t]+(Test .+?) (passed|failed|skipped)(?: after |: |\.?\s*$)/) {
      my ($name, $state) = ($1, $2);
      next if $name =~ /^Test run with \d+ tests?\b/;
      $name =~ s/ with \d+ issues?$//;
      print "$state $name\n";
    }
  ' "$@" | LC_ALL=C sort
)

# The event stream supplies suite-qualified test IDs even when two outcomes
# have the same printed name. Never compare timings or execution order.
events() (
  set -o pipefail
  jq -re 'if .kind == "test" then [.payload.kind, .payload.id]
    else select(.kind == "event") | .payload |
      select(.kind == "runStarted" or .kind == "runEnded" or .kind == "testStarted" or
             .kind == "testEnded" or .kind == "testSkipped" or
             .kind == "testCaseStarted" or .kind == "testCaseEnded") |
      [.kind, .testID, ([.messages[]?.symbol] | join(",")), (.testCaseID // .caseID // "")]
    end | @tsv' "$1" |
  LC_ALL=C sort
)

complete_events() {
  awk -F'\t' '
    FILENAME == ARGV[1] { if (/^passed Test /) passed++; if (/^skipped Test /) skipped++; next }
    $1=="runStarted" {runs++; next}
    $1=="runEnded" {ends++; if ($3!="pass") bad=1; next}
    !$2 {bad=1; next}
    $1=="function" || $1=="suite" {type[$2]=$1; next}
    $1=="testStarted" {open[$2]++; next}
    $1=="testEnded" {open[$2]--; seen[$2]++; if ($3!="pass") bad=1; next}
    $1=="testSkipped" {skip[$2]++; if ($3!="skip") bad=1; next}
    $1=="testCaseStarted" {cases[$2,$4]++; next}
    $1=="testCaseEnded" {cases[$2,$4]--; next}
    END {
      for (t in open) if (open[t] || !type[t]) bad=1
      for (c in cases) if (cases[c]) bad=1
      for (t in seen) if (type[t]=="function") passed -= seen[t]
      for (t in skip) {if (!type[t]) bad=1; if (type[t]=="function") skipped -= skip[t]}
      exit (bad || !runs || runs!=ends || passed || skipped)
    }' "$1" "$2"
}

read_code() {
  awk 'NR == 1 && /^(0|[1-9][0-9]?[0-9]?)$/ && $0+0 <= 255 {ok=1; print}
       END {exit !(ok && NR == 1)}' "$1"
}

# Compare both process outcomes as well as the complete lists. A matching
# failure or an empty/all-skipped run never counts as a passing suite.
compare_results() {
  local s=$1 o=$2 sc=$3 oc=$4
  if [ "$sc" != "$oc" ] || ! cmp -s "$s" "$o"; then echo wrong
  elif [ "$sc" != 0 ] || grep -q '^failed ' "$s"; then echo matched-failure
  elif ! grep -q '^passed ' "$s"; then echo no-tests
  else echo same; fi
}

package_results() {
  local s=$1 o=$2 sc oc state
  # Old controls may be shared or read-only and their results were deduplicated.
  [ -f "$s/test.log" ] && [ -f "$o/test.log" ] &&
    sc=$(read_code "$s/test.code") && oc=$(read_code "$o/test.code") &&
    results "$s/test.log" > "$o/stock.results" && results "$o/test.log" > "$o/results" ||
    { echo incomplete; return; }
  state=$(compare_results "$o/stock.results" "$o/results" "$sc" "$oc")
  if [ "$state" = wrong ]; then echo wrong; return; fi
  if [ -s "$s/test.events" ]; then
    events "$s/test.events" > "$o/stock.events" && events "$o/test.events" > "$o/ours.events" ||
      { echo incomplete; return; }
    cmp -s "$o/stock.events" "$o/ours.events" || { echo wrong; return; }
    if [ "$state" = same ]; then
      complete_events "$o/stock.results" "$o/stock.events" ||
        { echo incomplete; return; }
    fi
  elif [ "$state" = same ] && grep -q '^[a-z]* Test ' "$o/stock.results"; then
    state=log-match
  fi
  echo "$state"
}
