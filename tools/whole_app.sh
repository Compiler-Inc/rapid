#!/bin/bash
# whole_app.sh <folder with a project> <scheme> <our compiler> <work folder> [options]
#   builds a whole app from nothing, as Xcode does it, with our compiler in the place of swiftc, and prints who made what.
#   The project is copied and never changed. Nothing is loaded from the network: packages have to be there.
#     --packages <folder>    packages that were checked out before (as -clonedSourcePackagesDirPath takes them); copied too
#     --simulator <id>       the device to build for; without it any simulator
#     --configuration <name> Debug if not said
#     --only stock           the stock compiler makes everything, on the same way, for a comparison
#     --only ours            refuse requests needing a stock compile, including auxiliary outputs
#     --table <file> --image <file>   what our compiler knows of the SDK
#     --report               no build: prints the ledger of the last one again
# A build creates a new work folder under an existing parent. A report only reads it.
set -u -o pipefail
unset CDPATH
export LC_ALL=C
[ $# -ge 4 ] || { sed -n '2,13s/^# \{0,1\}//p' "$0"; exit 2; }
project=$1 scheme=$2 ours=$3 work=$4; shift 4
packages= simulator= configuration=Debug only= table= image= report=
while [ $# -gt 0 ]; do case $1 in
  --packages) packages=$2; shift 2;; --simulator) simulator=$2; shift 2;; --configuration) configuration=$2; shift 2;;
  --only) case ${2:-} in stock|ours) only=$2;; *) echo 'whole_app: --only requires stock or ours' >&2; exit 2;; esac; shift 2;;
  --table) table=$2; shift 2;; --image) image=$2; shift 2;; --report) report=1; shift;;
  *) echo "whole_app: unknown option $1" >&2; exit 2;; esac; done
here=$(cd "$(dirname "$0")" && pwd -P) || exit 1
if [ -n "$report" ]; then
  # On replay read the original run, but keep all generated files in private scratch.
  run=$(cd -P -- "$work" && pwd -P) || exit 1
  scratch=$(mktemp -d /tmp/whole-app.XXXXXXXX) || exit 1
  readonly scratch
  trap 'rm -rf "${scratch:?}"' EXIT
  work=$scratch
else
  project=$(cd -P -- "$project" && pwd -P) || exit 1
  if [ -n "$packages" ]; then packages=$(cd -P -- "$packages" && pwd -P) || exit 1; fi
  parent=$(cd -P -- "$(dirname "$work")" && pwd -P) || exit 1
  work=${parent%/}/$(basename "$work")
  ancestor=$parent
  while [ -n "$ancestor" ]; do
    if [[ "$ancestor" -ef "$project" || ( -n "$packages" && "$ancestor" -ef "$packages" ) ]]; then
      echo 'whole_app: work folder is inside an input' >&2
      exit 1
    fi
    [ "$ancestor" != / ] || break
    ancestor=${ancestor%/*}; ancestor=${ancestor:-/}
  done
  # Never reuse a caller-provided tree. mkdir also rejects dangling links and concurrent claims.
  mkdir -m 700 "$work" || { echo 'whole_app: choose a fresh work folder' >&2; exit 1; }
  run=$work
fi
ledger=$run/ledger
status=$run/build.status

prepare() {
  local stock; stock=$(xcrun --find swiftc) || exit 1; stock=$(dirname "$stock")
  mkdir -p "$work/images" "$work/toolchain/usr/bin" || exit 1
  cp -cR "$project" "$work/src" || exit 1
  [ -z "$packages" ] || cp -cR "$packages" "$work/packages" || exit 1
  # A toolchain of links. The build tool finds what the compiler can do, and its libraries, beside the compiler.
  for f in "$stock"/../*; do [ "$(basename "$f")" = bin ] || ln -s "$(cd "$(dirname "$f")" && pwd)/$(basename "$f")" "$work/toolchain/usr/"; done
  for f in "$stock"/*; do
    case "${f##*/}" in swiftc|swift-frontend) continue;; esac
    ln -s "$f" "$work/toolchain/usr/bin/" || exit 1
  done
  xcrun clang -std=c11 -O1 -Wall -Wextra "$here/mixed_swiftc.c" -o "$work/toolchain/usr/bin/swiftc" || exit 1
  cp "$work/toolchain/usr/bin/swiftc" "$work/toolchain/usr/bin/swift-frontend" || exit 1
  cp "$ours" "$work/ours" || exit 1
  { echo "stock $stock"; echo "ours $work/ours"; echo "ledger $ledger"; echo "images $work/images"
    [ -z "$table" ] || echo "table $table"; [ -z "$image" ] || echo "sdk $image"; [ -z "$only" ] || echo "only $only"; } > "$work/toolchain/usr/bin/mixed.conf" || exit 1
}

build() {
  local p; p=$(ls -d "$work"/src/*.xcworkspace 2>/dev/null | head -1)
  if [ -n "$p" ]; then p=(-workspace "$p"); else p=(-project "$(ls -d "$work"/src/*.xcodeproj | head -1)"); fi
  local to="generic/platform=iOS Simulator"; [ -z "$simulator" ] || to="platform=iOS Simulator,id=$simulator"
  xcodebuild "${p[@]}" -scheme "$scheme" -configuration "$configuration" -destination "$to" -derivedDataPath "$work/dd" \
    ${packages:+-clonedSourcePackagesDirPath "$work/packages"} -skipPackageUpdates -disableAutomaticPackageResolution -onlyUsePackageVersionsFromResolvedFile \
    -skipMacroValidation -skipPackagePluginValidation build \
    SWIFT_EXEC="$work/toolchain/usr/bin/swiftc" SWIFT_USE_INTEGRATED_DRIVER=NO COMPILER_INDEX_STORE_ENABLE=NO > "$work/build.log" 2>&1
}

# Keep map and output paths. Different targets may legitimately build the same module and source.
collect_maps() {
  local map
  find "$run/dd" -type f -name '*-OutputFileMap.json' -print0 > "$work/map-list" || return 1
  [ -s "$work/map-list" ] || { echo "whole_app: no output file maps" >&2; return 1; }
  while IFS= read -r -d '' map; do
    jq -sr --arg map "$map" '
      def path: if type == "string" and length > 0 and (test("[\r\n\t]")|not)
                then . else error("invalid path in output file map") end;
      if length != 1 or (.[0] | type) != "object" or (.[0] | length) == 0 then error("invalid output file map")
      else .[0] | to_entries[] end |
      if .key != "" and .value.object == null then error("source without object in output file map") else . end |
      select(.value.object != null) |
      [($map | path), (if .key == "" then "<whole module>" else .key | path end), (.value.object | path)] | join("\t")
    ' "$map" || return 1
  done < "$work/map-list" > "$work/requested"
  [ -s "$work/requested" ] || { echo "whole_app: no object outputs requested" >&2; return 1; }
}

# Join in both directions. A plan names one source in one invocation. A file record names
# its exact destination. A second, contradictory record must never make the first one win.
join_jobs() {
  awk -F'\t' -v only="$only" -v problem="$work/problems" '
    function bad(why, path) { print why, path >> problem }
    function job(path) { sub(/\/[0-9]+[.]o$/, "", path); return path }
    FILENAME == ARGV[1] {
      if ($1 == "plan") {
        key=$6 FS $4
        if (NF != 6 || seen[key]++ || slot[$5]++) bad("duplicate or invalid plan", $4)
        mod[key]=$3; staged[key]=$5
        j=job($5); expected[j]++
        if (index(j, $6 ".mixed/job.") != 1 || j == $5) bad("invalid staged path", $5)
      } else if ($1 == "finish") {
        if (NF != 6 || finished[$4]++ || $2 != "0" || !$6) bad("invalid driver completion", $4)
        invoked[$4]=$3; map[$4]=$5; jobs[$4]=$6
      } else if ($1 == "file") {
        if (NF != 7 || !($2 ~ /^(ours|stock|nobody)$/) || $6 == "-" || ($6 in who))
          bad("ambiguous file receipt", $4)
        who[$6]=$2; source[$6]=$4; name[$6]=$3; why[$6]=$5; origin[$6]=$7
      } else if ($1 == "step") {
        if ($2 == "nobody") bad("missing step", $4)
        if ($2 == "stock" && $4 == "object of a whole module") bad("stock object without a file receipt", $3)
        if (only == "ours" && $2 == "stock" && $4 != "question" && $4 != "plan of the jobs")
          bad("stock step in exclusive build", $4)
        if (only == "ours" && $2 == "ours" && $4 == "module image unavailable")
          bad("unavailable module image", $3)
        if ($2 == "ours" && $4 == "compile") {
          if (NF != 6 || ($6 in compiled)) bad("invalid compiler record", $3)
          compiled[$6]=$3; status[$6]=$5
        }
        if ($2 == "stock" && $4 == "plan of the jobs") {
          if (NF != 5 || ($5 in planned)) bad("duplicate or invalid driver invocation", $3)
          planned[$5]=$3
        }
      } else if ($1 != "start" && $1 != "drop") bad("unknown ledger entry", NR)
      next
    }
    {
      key=$1 FS $2; dest=$3
      if (NF != 3 || mapped[key]++ || used[dest]++) bad("invalid or duplicate map entry", dest)
      m=mod[key]; owner=who[dest]; reason=why[dest]
      j=job(staged[key])
      if (invoked[j] != m || map[j] != $1 || planned[j] != m ||
          (owner == "ours" && (compiled[j] != m || (only == "ours" && status[j] != "exit 0"))))
        bad("missing or failed compiler invocation", dest)
      if (!m || !owner || source[dest] != $2 || name[dest] != m ||
          (owner == "ours" && origin[dest] != staged[key])) {
        bad("no matching compiler receipt", dest); owner="unknown"; reason="missing or conflicting receipt"
      }
      if (only && owner != only) bad("unexpected object owner", dest)
      if (owner == "nobody") bad("object refused", dest)
      print owner FS (m ? m : "-") FS $2 FS dest FS (staged[key] ? staged[key] : "-") FS $1 FS reason
    }
    END {
      for (k in seen) if (!(k in mapped)) bad("unmapped compiler input", k)
      for (k in source) if (!(k in used)) bad("unmapped compiler output", k)
      for (k in finished) if (jobs[k] != expected[k]) bad("driver input count differs", k)
      for (k in planned) if (!(k in finished)) bad("unfinished driver invocation", k)
      for (k in compiled) if (!(k in finished)) bad("unmatched compiler invocation", k)
    }
  ' "$ledger" "$work/requested" > "$work/jobs"
}

objects() {
  local owner module source output staged map why
  : > "$work/problems" || return 1
  collect_maps && join_jobs || return 1
  while IFS=$'\t' read -r owner module source output staged map why; do
    if [ ! -f "$output" ] || [ ! -s "$output" ]; then
      owner=nobody; why='missing or empty output'
      echo "$why $output" >> "$work/problems"
    elif [ -L "$output" ] || { [ "$owner" = ours ] && [[ -L "$staged" || "$staged" -ef "$output" ]]; }; then
      owner=unknown; why='output and staged evidence must be separate regular files'
      echo "$why $output" >> "$work/problems"
    elif [ "$owner" = ours ] && ! cmp -s "$staged" "$output"; then
      owner=unknown; why='bytes differ from the staged object for this source'
      echo "$why $output" >> "$work/problems"
    fi
    printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$owner" "$module" "$source" "$output" "$why" "$map"
  done < "$work/jobs" > "$work/objects" || return 1
  [ -s "$work/objects" ] || return 1
}

# Look for Swift objects outside the maps. These records cannot prove which archives or
# prebuilt libraries were linked. Never describe mapped-object coverage as a full replacement.
unmapped() {
  local f
  cut -f3 "$work/requested" | sort -u > "$work/mapped" || return 1
  find "$run/dd/Build/Intermediates.noindex" -name '*.o' -not -path '*.mixed/*' | sort -u |
    comm -23 - "$work/mapped" > "$work/unmapped" || return 1
  while IFS= read -r f; do
    if ! otool -l "$f" > "$work/sections" 2>/dev/null || ! nm "$f" > "$work/symbols" 2>/dev/null; then
      echo "cannot inspect $f" >> "$work/problems"
    elif grep -q 'sectname __swift' "$work/sections" || grep -qE ' _?\$[sS]' "$work/symbols"; then
      echo "$f"
      echo "unattributed Swift object $f" >> "$work/problems"
    fi
  done < "$work/unmapped" > "$work/unexplained"
}

tell() {
  objects && unmapped || { echo 'whole_app: cannot verify object evidence' >&2; return 1; }
  echo "MAPPED OBJECTS BY MODULE (link inputs and archives unverified)"
  awk -F'\t' -v total="$work/total" '
    {
      m=$6; label[m]=$2; all[m]++; count[$1]++
      files[$3]++
      if ($1 == "ours") emitted[$3]++
      if ($1 == "stock") stock[$3]=1
      if ($1 == "unknown" || $1 == "nobody") missing[$3]=1
      if ($1=="ours") o[m]++
      else { r=m FS $5; n[r]++; if (n[r]>most[m]) { most[m]=n[r]; why[m]=$5 } }
    }
    END {
      for (m in all) {
        k++; complete+=o[m]==all[m]
        printf "%-32s %4d of %4d  %s\n", label[m], o[m], all[m], most[m] ? most[m] "x " substr(why[m],1,150) : "all mapped objects"
      }
      printf "TOTAL objects=%d ours=%d stock=%d nobody=%d unknown=%d modules=%d all_objects_ours=%d\n",
        NR, count["ours"], count["stock"], count["nobody"], count["unknown"], k, complete > total
      for (s in files) {
        sources++; exclusive+=files[s]==emitted[s]; any_stock+=stock[s]; unresolved+=missing[s]
      }
      printf "SOURCES distinct=%d only_ours=%d any_stock=%d any_missing_or_unknown=%d\n",
        sources, exclusive, any_stock, unresolved > total
    }' "$work/objects" | sort || return 1
  cat "$work/total" || return 1
  echo "OTHER STEPS AND OPTIONS"
  awk -F'\t' '$1=="step" || $1=="drop" { n[$2 " " $4]++ } END { for (k in n) printf "%6d %s\n", n[k], k }' "$ledger" | sort -rn || return 1
  echo "Unattributed Swift objects $(wc -l < "$work/unexplained" | tr -d ' ')"
  if [ -s "$work/problems" ]; then
    echo "whole_app: $(wc -l < "$work/problems" | tr -d ' ') attribution errors" >&2
    head -10 "$work/problems" >&2
    return 1
  fi
}

if [ -z "$report" ]; then
  prepare; SECONDS=0; build; result=$?
  printf '%s %s\n' "$result" "${only:-mixed}" > "$status.tmp" && mv "$status.tmp" "$status" || exit 1
  echo "BUILD exit $result in $SECONDS s"; [ $result = 0 ] || grep -E '(^|[^a-z])error: ' "$work/build.log" | cut -c1-300 | sort | uniq -c | sort -rn | head -20
else
  [ -s "$status" ] && read -r result mode < "$status" && [[ "$result" =~ ^[0-9]+$ && "$result" -le 255 ]] ||
    { echo 'whole_app: missing or invalid build status' >&2; exit 1; }
  case "$mode" in
    ours|stock) [ -z "$only" ] || [ "$only" = "$mode" ] || { echo 'whole_app: conflicting build modes' >&2; exit 1; }; only=$mode;;
    mixed) [ -z "$only" ] || { echo 'whole_app: mixed build cannot be relabeled' >&2; exit 1; };;
    *) echo 'whole_app: invalid build mode' >&2; exit 1;;
  esac
  echo "BUILD exit $result"
fi
[ -s "$ledger" ] || {
  echo "whole_app: no ledger: the build never came to a compiler" >&2
  [ "$result" = 0 ] || exit "$result"
  exit 1
}
tell; audit=$?
[ "$result" = 0 ] || exit "$result"
exit "$audit"
