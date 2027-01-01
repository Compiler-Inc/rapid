#!/bin/bash
# Only target queries and links of verified objects go to stock. All Swift
# sources, including generated sources, must be compiled by the selected path.
set -euo pipefail
failure=adapter
refuse() {
  echo "refused: $*" >&2
  if [ "${failure:-adapter}" != compiler ] && [ -n "${W:-}" ] && [ -d "$W" ] && [ ! -e "$W/error" ]; then
    echo refused > "$W/error"
  fi
  exit 1
}
here=${PACKAGE_HELPERS:-$(cd "$(dirname "$0")" && pwd)}
. "$here/objects.sh"
W=${WORK:-$(mktemp -d "$RECORD_TO/$(perl -MTime::HiRes=time -e 'printf "%.4f", time')-XXXXXX")}
mkdir -p "$W"
for record in args one.tsv verified done image; do
  [ ! -e "$W/$record" ] && [ ! -L "$W/$record" ] || refuse "reused command directory"
done
trap 'rc=$?; if [ "$rc" != 0 ] && [ ! -e "$W/error" ]; then if [ "$rc" -ge 128 ]; then echo interrupted > "$W/error"; else echo "$failure" > "$W/error"; fi; fi' EXIT
trap 'exit 143' TERM
trap 'exit 130' INT
pwd > "$W/pwd"
printf '%s\0' "$@" > "$W/args"
if [ -z "${PACKAGE_ARGS:-}" ]; then
  PACKAGE_ARGS=$W/arguments
  "$here/build-arguments.sh" "$PACKAGE_ARGS"
fi
if [ "${0##*/}" = swift-frontend ]; then set -- -frontend "$@"; fi
arg_rc=0
"$PACKAGE_ARGS" "$@" > "$W/expanded" || arg_rc=$?
if [ "$arg_rc" != 0 ]; then
  if [ "$arg_rc" -ge 128 ]; then exit "$arg_rc"; fi
  refuse "arguments rejected (exit $arg_rc)"
fi

job= name=main map= module= sdk= sysroot= single= out=() link=() dirs=()
: > "$W/sources"; : > "$W/objects"; : > "$W/ldirs"; : > "$W/libs"
while IFS= read -r -d '' key && IFS= read -r -d '' value; do
  case $key in
    job) job=$value;;
    source) printf '%s\n' "$value" >> "$W/sources";;
    object) printf '%s\n' "$value" >> "$W/objects"; link+=("$value");;
    arg) out+=("$value"); link+=("$value");;
    sysroot) sysroot=$value;;
    -o) [ -z "$single" ] || refuse "multiple outputs"; single=$value; link+=(-o "$value");;
    -output-file-map) [ -z "$map" ] || refuse "multiple output maps"; map=$value;;
    -emit-module-path) [ -z "$module" ] || refuse "multiple module paths"; module=$value;;
    -j) out+=("-j${JOBS:-4}");;
    -L) printf '%s\n' "$value" >> "$W/ldirs"; link+=("$key" "$value");;
    -l) printf '%s\n' "$value" >> "$W/libs"; link+=("-l$value");;
    -I|-sdk|-module-name)
      case $key in -I) dirs+=("$value");; -sdk) sdk=$value;; -module-name) name=$value;; esac
      out+=("$key" "$value"); link+=("$key" "$value");;
    *) refuse "bad argument record";;
  esac
done < "$W/expanded"

is_rcmodule() {
  [ -f "$1" ] && [ ! -L "$1" ] &&
    perl -e 'open my $f, "<", $ARGV[0] or exit 1; binmode $f; my $n = read($f, my $h, 8); exit((defined($n) && $n == 8 && $h eq "RCMODULE") ? 0 : 1)' "$1"
}

case $job in
  question|link)
    call_link=(${link[@]+"${link[@]}"})
    if [ "$job" = link ]; then
      chk_rc=0
      check_objects "$RECORD_TO" "$W/objects" || chk_rc=$?
      if [ "$chk_rc" != 0 ]; then
        if [ "$chk_rc" -ge 128 ]; then exit "$chk_rc"; fi
        refuse "unverified link object"
      fi
      if [ -s "$W/libs" ]; then
        lib_rc=0
        check_linked_libs "$RECORD_TO" "$W/ldirs" "$W/libs" "$sdk" || lib_rc=$?
        if [ "$lib_rc" != 0 ]; then
          if [ "$lib_rc" -ge 128 ]; then exit "$lib_rc"; fi
          refuse "unverified dynamic library"
        fi
      fi
      # Omit debug AST path hints pointing at internal RCMODULE images so the
      # stock linker does not report malformed bitstream warnings.
      call_link=()
      i=0
      while [ "$i" -lt "${#link[@]}" ]; do
        if [ "${link[$i]}" = "-Xlinker" ] && [ $((i + 3)) -lt "${#link[@]}" ] &&
           [ "${link[$((i + 1))]}" = "-add_ast_path" ] && [ "${link[$((i + 2))]}" = "-Xlinker" ] &&
           is_rcmodule "${link[$((i + 3))]}"; then
          i=$((i + 4))
          continue
        fi
        call_link+=("${link[$i]}")
        i=$((i + 1))
      done
    fi
    printf '%s\n' "$job" >> "$RECORD_TO/stock"
    failure=stock
    "$STOCK" ${call_link[@]+"${call_link[@]}"}
    if [ "$job" = link ] && [ -n "$single" ] && [ -f "$single" ] && [ ! -L "$single" ]; then
      record_digest "$single" > "$W/product"
    fi
    echo "$job" > "$W/kind"; exit 0;;
  compile) ;;
  *) refuse "unclassified job";;
esac
[ -z "$sysroot" ] || [ "$sysroot" = "$sdk" ] || refuse "C sysroot differs from SDK"
if [ -n "${WORK:-}" ]; then
  [ "$map" = "$W/map.json" ] || refuse "missing private survey map"
  case $module in ''|"$RECORD_TO"/modules/*) ;; *) refuse "survey image outside its work folder";; esac
  case /$module/ in */../*) refuse "unsafe survey path";; esac
fi
if [ -n "$single" ]; then
  [ -z "$map" ] && [[ $single == *.o ]] && [[ $single != *[$'\t\n\r']* ]] &&
    [ "$(awk 'END {print NR}' "$W/sources")" = 1 ] || refuse "ambiguous object output"
  printf '%s\t%s\n' "$(cat "$W/sources")" "$single" > "$W/map"
else
  [ -n "$map" ] || refuse "missing object output or map"
  object_map "$map" > "$W/map" || refuse "invalid output file map"
fi
awk -F'\t' '
  NR == FNR { if (NF != 2 || ($1 in out) || used[$2]++) exit 1; out[$1]=$2; next }
  { if (!($0 in out)) exit 1; print $0 "\t" out[$0]; delete out[$0] }
  END { for (f in out) exit 1 }
' "$W/map" "$W/sources" > "$W/batch" || refuse "map and source list do not correspond"
[ -s "$W/batch" ] || refuse "no Swift sources"
count=0
exists_any=0
while IFS=$'\t' read -r f o; do
  if [ -e "$o" ] || [ -L "$o" ]; then exists_any=1; fi
  if [ -n "${WORK:-}" ]; then
    case $o in "$W"/*) ;; *) refuse "survey object outside its work folder";; esac
    case /$o/ in */../*) refuse "unsafe survey path";; esac
  fi
  count=$((count + 1))
done < "$W/batch"
if [ -n "$module" ] && { [ -e "$module" ] || [ -L "$module" ]; }; then
  exists_any=1
fi
if [ "$exists_any" = 1 ]; then
  if [ -z "${WORK:-}" ] && prior=$(reused_compile "$RECORD_TO" "$W" "$module"); then
    printf '%s\n' "$prior" > "$W/reused"
    echo reused > "$W/kind"
    exit 0
  fi
  refuse "object path already exists"
fi

# The modules that our compiler wrote into the import directories.
for d in ${dirs[@]+"${dirs[@]}"}; do
  for f in "$d"/*.swiftmodule; do
    if [ -f "$f" ] && [ "$f" != "$module" ]; then out+=(--module-image "$f"); fi
  done
done
if [ -n "$module" ]; then
  mkdir -p "$(dirname "$module")"
  out+=(--emit-module-image "$W/image")
fi
if [ -n "${TABLE:-}" ]; then out+=(--sdk-table "$TABLE"); fi
c=("$RAPIDC" --batch "$W/batch" ${out[@]+"${out[@]}"} --sdk-image "$IMAGE"
   --one=only --one-open=all --one-report="$W/one.tsv")
printf '%s\n' "${c[@]}" > "$W/ours"
s=$(perl -MTime::HiRes=time -e 'print time')
failure=compiler
export RAPIDC_MAX_MEM_MB="${RAPIDC_MAX_MEM_MB:-2048}"
MAX_SEC="${RAPIDC_TIMEOUT_SEC:-180}"
MAX_RSS_KB=$(( ${RAPIDC_MAX_RSS_MB:-3072} * 1024 ))
r=0
"${c[@]}" > "$W/out" 2> "$W/err" &
cpid=$!
elapsed=0
killed_reason=""
ticks=0
while kill -0 "$cpid" 2>/dev/null; do
  if [ "$elapsed" -ge "$MAX_SEC" ]; then
    killed_reason="timeout after ${MAX_SEC}s"
    kill -9 "$cpid" 2>/dev/null || true
    break
  fi
  if [ "$ticks" -ge 5 ]; then
    rss="$(ps -o rss= -p "$cpid" 2>/dev/null | tr -d ' ' || true)"
    if [ -n "$rss" ] && [ "$rss" -gt "$MAX_RSS_KB" ] 2>/dev/null; then
      killed_reason="RSS limit exceeded (${rss} KiB > ${MAX_RSS_KB} KiB)"
      kill -9 "$cpid" 2>/dev/null || true
      break
    fi
    sleep 1
    elapsed=$((elapsed + 1))
  else
    sleep 0.2
    ticks=$((ticks + 1))
    if [ "$ticks" -eq 5 ]; then elapsed=$((elapsed + 1)); fi
  fi
done
wait "$cpid" || r=$?
if [ -n "$killed_reason" ]; then
  echo "rapidc: error: aborted by watchdog ($killed_reason)" >> "$W/err"
  r=124
fi
cat "$W/err" >&2
written=0
if written_objects "$W" > "$W/written"; then
  written=$(awk 'END {print NR}' "$W/written")
else
  : > "$W/written"
fi
if [ "$r" = 0 ] && [ "$written" = "$count" ]; then
  if [ -n "$module" ]; then
    [ -f "$W/image" ] && [ -s "$W/image" ] && [ ! -L "$W/image" ] || refuse "missing module image"
    mv "$W/image" "$module"
    record_digest "$module" > "$W/module.sha256"
  fi
  cp "$W/written" "$W/proof"
  mv "$W/proof" "$W/verified"
  echo compile > "$W/kind"
fi
printf '%s\t%s\t%s\t%s\t%.2f\n' "$name" "$count" "$written" "$r" \
  "$(perl -MTime::HiRes=time -e 'print time - shift' "$s")" > "$W/done"
if [ "$r" -ge 128 ]; then exit "$r"; fi
[ -f "$W/verified" ] || refuse "module $name, $written of $count objects verified, exit $r"
