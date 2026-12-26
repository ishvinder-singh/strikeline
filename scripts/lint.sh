#!/bin/bash
# Checks format, static analysis and layering. Needs clang-format-18 and clang-tidy-18 (see Dockerfile).
set -euo pipefail
cd "$(dirname "$0")/.."
build=${BUILD_DIR:-$(mktemp -d)}
mapfile -t files < <(find src apps bpf tests fuzz scripts -name '*.cc' -o -name '*.h' -o -name '*.c' | sort)
clang-format-18 --dry-run --Werror "${files[@]}"
python3 scripts/check_layering.py
cmake -S . -B "$build" --preset fuzz -DCMAKE_CXX_COMPILER=clang++-18 -DSL_VIEWER=ON > "$build.log" || { cat "$build.log"; exit 1; }
# Headers that the build makes or downloads.
cmake --build "$build" --target gtest sl_commit sl_feed_filter > /dev/null
mapfile -t sources < <(find src apps tests fuzz -name '*.cc' | sort)
printf '%s\0' "${sources[@]}" | xargs -0 -P "$(nproc)" -n 1 clang-tidy-18 -p "$build" --quiet
