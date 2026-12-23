# Installation directory of the test peers. Sourced by fetch_peers.sh and check_peers.sh.
# shellcheck shell=bash

# Marks the installation directory and every directory below it that these scripts may delete.
marker=.gstack-peers

die() {
  echo "${0##*/}: $*" >&2
  exit 1
}

say() { echo "== $*"; }

# resolve_dir <path>: sets dir to the absolute path, or refuses a dangerous one.
resolve_dir() {
  local home
  [[ -n $1 ]] || die "no installation directory: use -d or GSTACK_PEERS_DIR"
  dir=$(realpath -m -- "$1")
  # Paths go unquoted through CMake, configure and make.
  [[ $dir =~ ^[[:alnum:]_./+@-]+$ ]] || die "spaces and special characters do not work in: $dir"
  [[ $dir != / ]] || die "refusing to use /"
  for home in "${HOME:-/}" "$(getent passwd "$(id -u)" | cut -d: -f6)"; do
    home=$(realpath -m -- "${home:-/}")
    [[ $home/ != "$dir"/* ]] || die "refusing to use $dir: it is or contains the home directory"
  done
}

is_marked() { [[ -f $1/$marker && ! -L $1/$marker && ! -L $1 ]]; }

# lock_dir: only one of these scripts works in the directory at a time.
lock_dir() {
  exec {lock}>"$dir/.lock"
  flock -n "$lock" || die "another fetch_peers.sh or check_peers.sh works in $dir"
}

# fresh <path below dir>: makes the directory empty; deletes only what these scripts made.
fresh() {
  local target=$1
  [[ $target == "$dir"/?* && $target/ != */../* ]] || die "not below $dir: $target"
  if [[ -e $target || -L $target ]]; then
    is_marked "$target" || die "$target was not made by these scripts: move it away"
    rm -rf --one-file-system -- "$target"
  fi
  mkdir -p "$target"
  : >"$target/$marker"
}
