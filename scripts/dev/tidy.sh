#!/usr/bin/env bash
# tidy.sh [-p <build dir>] [path...]
# Runs clang-tidy on the files below the paths (default: src tests) that the build compiles
# (default: build/dev). TIDY_JOBS sets the number of processes (default 4).
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
build=$root/build/dev
if [[ ${1:-} == -p ]]; then
  build=$(realpath "$2")
  shift 2
fi
if [[ ! -f $build/compile_commands.json ]]; then
  echo "tidy.sh: no compile_commands.json in $build; configure it first" >&2
  exit 2
fi
if [[ $# -eq 0 ]]; then
  set -- "$root/src" "$root/tests"
fi
patterns=()
for path in "$@"; do
  if [[ ! -e $path ]]; then
    echo "tidy.sh: $path does not exist" >&2
    exit 2
  fi
  patterns+=("^$(realpath "$path")(/|\$)")
done
# clang does not know the GCC-only warnings of the compile commands.
exec run-clang-tidy-14 -quiet -p "$build" -j "${TIDY_JOBS:-4}" \
  -extra-arg=-Wno-unknown-warning-option "${patterns[@]}"
