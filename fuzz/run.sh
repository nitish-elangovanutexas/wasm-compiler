#!/bin/sh
# usage: fuzz/run.sh BUILD_DIR SECONDS
# Seeds a fresh corpus from the test programs, then fuzzes the front end.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
corpus="$1/fuzz-corpus"
mkdir -p "$corpus"
cp "$root"/tests/programs/*.wc "$root"/tests/golden/*/*.wc "$corpus"/
exec "$1/fuzz_frontend" -max_total_time="$2" -timeout=20 -max_len=8192 \
  -dict="$root/fuzz/wc.dict" -print_final_stats=1 \
  -artifact_prefix="$1/" "$corpus"
