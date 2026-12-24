#!/usr/bin/env bash
# tidy.sh [-p <build dir>] [--part <i>/<n>] [path...]
# Runs clang-tidy on the files below the paths (default: src tests) that the build compiles
# (default: build/dev). --part takes the i-th of n parts, i from 1: every n-th file of the sorted
# list. TIDY_JOBS sets the number of processes (default 4).
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
build=$root/build/dev
part=1/1
while [[ ${1:-} == -p || ${1:-} == --part ]]; do
  if [[ $1 == -p ]]; then
    build=$(realpath "$2")
  else
    part=$2
  fi
  shift 2
done
if [[ ! $part =~ ^([1-9][0-9]*)/([1-9][0-9]*)$ ]] || ((BASH_REMATCH[1] > BASH_REMATCH[2])); then
  echo "tidy.sh: --part $part is not <i>/<n> with i from 1 to n" >&2
  exit 2
fi
if [[ ! -f $build/compile_commands.json ]]; then
  echo "tidy.sh: no compile_commands.json in $build; configure it first" >&2
  exit 2
fi
if [[ $# -eq 0 ]]; then
  set -- "$root/src" "$root/tests"
fi
paths=()
for path in "$@"; do
  if [[ ! -e $path ]]; then
    echo "tidy.sh: $path does not exist" >&2
    exit 2
  fi
  paths+=("$(realpath "$path")")
done
# One pattern per file. Without any, run-clang-tidy would take every file of the build.
patterns=$(python3 - "$build/compile_commands.json" "$part" "${paths[@]}" <<'PYTHON'
import json
import os
import re
import sys

database, part, *paths = sys.argv[1:]
index, count = map(int, part.split("/"))
with open(database, encoding="utf-8") as file:
    files = {os.path.normpath(os.path.join(c["directory"], c["file"])) for c in json.load(file)}
files = sorted(f for f in files if any(f == p or f.startswith(p + "/") for p in paths))
if not files:
    sys.exit("tidy.sh: the build compiles no file below the paths")
print("\n".join(f"^{re.escape(f)}$" for f in files[index - 1::count]))
PYTHON
)
if [[ -z $patterns ]]; then
  echo "tidy.sh: part $part is empty"
  exit 0
fi
mapfile -t patterns <<<"$patterns"
# clang does not know the GCC-only warnings of the compile commands.
exec run-clang-tidy-14 -quiet -p "$build" -j "${TIDY_JOBS:-4}" \
  -extra-arg=-Wno-unknown-warning-option "${patterns[@]}"
