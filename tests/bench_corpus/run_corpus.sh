#!/usr/bin/env bash
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
W="$(mktemp -d "${TMPDIR:-/tmp}/bench_corpus.XXXXXXXX")"
trap 'rm -rf "$W"' EXIT
ulimit -c 0
export RAPIDC_MAX_MEM_MB=2048 RAPIDC_MAX_SEC=60
python3 -B "$HERE/corpus.py" "$W" "$@"
