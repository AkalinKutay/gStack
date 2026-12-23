#!/usr/bin/env bash
# format.sh [--check] [path...]
# Formats C++ and CUDA files below the paths (default: src tests); --check only reports.
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
mode=(-i)
if [[ ${1:-} == --check ]]; then
  mode=(--dry-run -Werror)
  shift
fi
if [[ $# -eq 0 ]]; then
  set -- "$root/src" "$root/tests"
fi
find "$@" -type f \( -name '*.h' -o -name '*.cpp' -o -name '*.cu' \) -print0 |
  xargs -0 --no-run-if-empty clang-format-14 --style=file "${mode[@]}"
