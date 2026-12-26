#!/bin/bash
# Builds and tests with one compiler and one preset, outside the source tree:  scripts/ci.sh g++-14 release
# The preset "fuzz" runs all fuzz targets at the same time, each for FUZZ_SECONDS. The preset "tsan" runs only the tests
# with several threads.
set -euo pipefail
compiler=$1
preset=$2
source=$(cd "$(dirname "$0")/.." && pwd)
build=${BUILD_DIR:-$(mktemp -d)}

fuzz() {
  local name=$1
  local corpus=$build/corpus/$name dictionary=$source/fuzz/$name.dict
  local options=(-max_total_time="${FUZZ_SECONDS:-60}" -print_final_stats=1 -artifact_prefix="$build/$name-")
  if [ -f "$dictionary" ]; then options+=(-dict="$dictionary"); fi
  mkdir -p "$corpus"
  "$build/fuzz/fuzz_$name" "${options[@]}" "$corpus" "$source/fuzz/seeds/$name" > "$build/$name.log" 2>&1
}

# With GCC 14 on ARM, this check makes calls so slow that a test took 11 s in place of 0.4 s. The other sanitizer jobs
# keep it.
if [[ $compiler == g++* && $(uname -m) == aarch64 ]]; then
  export ASAN_OPTIONS=detect_stack_use_after_return=0
fi

# Sanitizers make a simulation several times slower.
seeds=100
if [ "$preset" = asan ]; then seeds=30; fi

options=(-DCMAKE_CXX_COMPILER="$compiler" -DSL_DST_SEEDS="$seeds")
# On macOS, the compiler decides. The image for Linux has the headers that the viewer needs.
if [[ $(uname -s) == Linux && $preset =~ ^(release|asan)$ ]]; then options+=(-DSL_VIEWER=ON); fi
cmake -S "$source" -B "$build" --preset "$preset" "${options[@]}" > "$build.log" || { cat "$build.log"; exit 1; }
cmake --build "$build"
if [ "$preset" = fuzz ]; then
  names=()
  jobs=()
  for file in "$source"/fuzz/fuzz_*.cc; do
    name=$(basename "$file" .cc)
    name=${name#fuzz_}
    fuzz "$name" &
    names+=("$name")
    jobs+=($!)
  done
  failed=0
  for i in "${!jobs[@]}"; do
    status=0
    wait "${jobs[$i]}" || status=$?
    echo "== fuzz_${names[$i]}: exit status $status"
    tail -n 25 "$build/${names[$i]}.log"
    if [ "$status" -ne 0 ]; then failed=1; fi
  done
  exit "$failed"
fi
if [ "$preset" = tsan ]; then
  ctest --test-dir "$build" --output-on-failure -R '^(Ring|RingDeathTest|Recorder|Loopback)\.'
  exit
fi
ctest --test-dir "$build" --output-on-failure -j "$(getconf _NPROCESSORS_ONLN)"
