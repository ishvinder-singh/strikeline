#!/bin/bash
# Builds the live programs outside the source tree and runs the end-to-end tests. Needs root, for network namespaces.
set -euo pipefail
source=$(cd "$(dirname "$0")/../.." && pwd)
build=${BUILD_DIR:-$(mktemp -d)}
cmake -S "$source" -B "$build" --preset release -DCMAKE_CXX_COMPILER=g++-14 > "$build.log" || { cat "$build.log"; exit 1; }
cmake --build "$build" --target sl_world_app sl_maker_app sl_verify_app
exec python3 "$source/tests/e2e/run.py" "$build" "$@"
