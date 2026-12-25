#!/bin/bash
# Builds and tests with one compiler and one preset, outside the source tree:  scripts/ci.sh g++-14 release
set -euo pipefail
compiler=$1
preset=$2
source=$(cd "$(dirname "$0")/.." && pwd)
build=${BUILD_DIR:-$(mktemp -d)}
cmake -S "$source" -B "$build" --preset "$preset" -DCMAKE_CXX_COMPILER="$compiler" > "$build.log" || { cat "$build.log"; exit 1; }
cmake --build "$build"
if [ "$preset" = fuzz ]; then
  mkdir -p "$build/corpus"
  "$build/fuzz/fuzz_config" -max_total_time="${FUZZ_SECONDS:-60}" -print_final_stats=1 \
    -dict="$source/fuzz/config.dict" "$build/corpus" "$source/fuzz/seeds/config"
else
  ctest --test-dir "$build" --output-on-failure
fi
