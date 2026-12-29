#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Builds and runs the core benchmarks of the checked-out tree, for ci.yml's
# benchmark-gate job.
#
#   ci_bench.sh build         configure the `bench` preset from nothing and build the manifest's targets
#   ci_bench.sh run OUT       run them, then their instruction counts under valgrind, all into OUT
#
# The job measures two trees, the pull request and its base commit, and their
# counts are comparable only when both were built and run the same way. So the
# steps are here once, and the job runs one copy of this file, kept outside the
# checkout, over both trees.
#
# Needs CLANG_VERSION, and IN_IMAGE, the prefix that runs a command in the CI
# image (.github/actions/pace-image); an empty IN_IMAGE runs on this machine.
# Run it from the root of the tree to measure.
set -euo pipefail

read -ra in_image <<< "${IN_IMAGE:-}"

build() {
  local log attempt manifest targets
  log="$(mktemp)"
  # The launcher flags are left unset: setting one makes CompileCache.cmake
  # skip pace-cc. Configure is retried when it comes out with caching off.
  for attempt in 1 2 3; do
    # From nothing: a cache variable keeps the default of the tree that first configured the directory.
    rm -rf build/bench
    "${in_image[@]}" cmake --preset bench \
      -DMORPH_LINK_JOBS=1 \
      "-DCMAKE_C_COMPILER=clang-${CLANG_VERSION}" \
      "-DCMAKE_CXX_COMPILER=clang++-${CLANG_VERSION}" 2>&1 | tee "$log"
    if ! grep -q "caching disabled" "$log"; then
      break
    fi
    if [ "$attempt" -lt 3 ]; then
      echo "::warning::configure attempt $attempt came out with caching disabled; retrying"
      sleep 5
    else
      echo "::warning::the compile cache stayed disabled; this build is uncached"
    fi
  done
  # Only the targets the manifest names, at four compiles at a time: more than
  # that outgrows a hosted runner's 16 GB, and the runner dies with exit 143 or
  # "lost communication" rather than a compiler error.
  manifest="$(python3 scripts/bench/run.py build/bench --list | awk '{print $1}')"
  test -n "$manifest"
  mapfile -t targets <<< "$manifest"
  "${in_image[@]}" cmake --build build/bench --parallel 4 --target "${targets[@]}"
}

run() {
  local out="$1" status=0
  # A benchmark that fails does not stop the others, nor the second leg: what was measured is kept, and the status
  # says it is not everything.
  "${in_image[@]}" python3 scripts/bench/run.py build/bench -o "$out" || status=1
  # The cases that count instructions, under callgrind: the counts are those of the binary and its inputs, the same on
  # any x86-64 machine, so the gate can read them where timing and the hardware counter cannot be trusted. They are
  # series of their own (counter=callgrind).
  "${in_image[@]}" python3 scripts/bench/run.py build/bench --valgrind --append -o "$out" || status=1
  return "$status"
}

case "${1:-}" in
  build) build ;;
  run) run "${2:?ci_bench.sh run needs an output file}" ;;
  *) echo "usage: ci_bench.sh build | run OUT" >&2; exit 2 ;;
esac
