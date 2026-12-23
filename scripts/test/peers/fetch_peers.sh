#!/usr/bin/env bash
# fetch_peers.sh [-d <dir>] [-j <jobs>] [-a] [peer...]
# Builds the independent test peers from pinned sources, without root and without touching
# the system. Peers: oai ueransim packetrusher sionna open5gs free5gc (default: all).
#   -d  installation directory (default: $GSTACK_PEERS_DIR). The user chooses it: it must be
#       new, empty or made by this script, and inside a git work tree it must be ignored by git
#   -j  parallel jobs (default: $GSTACK_PEERS_JOBS or 3)
#   -a  adopt: build nothing; accept what an earlier version of this script built from the
#       same pins, and mark an installation from before the marker files
# A peer whose pins and recipe did not change is skipped; delete <dir>/<peer> to rebuild it.
# check_peers.sh starts the results.
set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
self=$here/fetch_peers.sh
# shellcheck source=common.sh
source "$here/common.sh"
# shellcheck source=pins.sh
source "$here/pins.sh"
# shellcheck source=recipes.sh
source "$here/recipes.sh"

need() {
  local tool
  for tool in "$@"; do
    command -v "$tool" >/dev/null || die "missing tool: $tool"
  done
}

need_lib() {
  local lib
  for lib in "$@"; do
    pkg-config --exists "$lib" || die "missing development package for pkg-config module: $lib"
  done
}

# run <command...>: runs it as a session of its own and waits. Ninja gives its jobs process
# groups of their own, so only the session finds all of them when this script is stopped.
run() {
  local status=0
  setsid "$@" {lock}>&- {err}>&- &
  child=$!
  wait "$child" || status=$?
  child=
  return "$status"
}

on_exit() {
  local status=$?
  trap '' INT TERM HUP
  if [[ -n $child ]]; then
    pkill -TERM --session "$child" || true
    for _ in {1..50}; do
      pgrep --session "$child" >/dev/null || break
      sleep 0.1
    done
    pkill -KILL --session "$child" || true
    wait "$child" 2>/dev/null || true
  fi
  if [[ $status -ne 0 && -n $log ]]; then
    # The redirection of the interrupted command is still in force on stderr.
    echo "${0##*/}: stopped; see $log" >&"$err"
  fi
}

# git_source <name> <url> <commit>: exact, unmodified checkout in src/<name>.
git_source() {
  local name=$1 url=$2 commit=$3 tree=$dir/src/$1 repair changed
  repair="delete it and run again: rm -rf $tree"
  if [[ ! -d $tree/.git ]]; then
    git init -q "$tree"
  fi
  if ! git -C "$tree" cat-file -e "$commit^{commit}" 2>/dev/null; then
    say "fetch $name $commit"
    run git -C "$tree" fetch -q --depth 1 "$url" "$commit" ||
      die "$name: cannot fetch $commit from $url; if $tree is damaged, $repair"
  fi
  if [[ $(git -C "$tree" rev-parse -q --verify HEAD || true) != "$commit" ]]; then
    run git -C "$tree" -c advice.detachedHead=false checkout -q --detach "$commit" ||
      die "$name: $tree has an incomplete checkout; $repair"
  fi
  [[ $(git -C "$tree" rev-parse HEAD) == "$commit" ]] ||
    die "$name: $tree is not at $commit; $repair"
  changed=$(git -C "$tree" status --porcelain --ignored) ||
    die "$name: git cannot compare $tree with $commit; $repair"
  # Python writes __pycache__ into its source tree during its own build.
  changed=$(grep -vE '^!! (.*/)?__pycache__/$' <<<"$changed" || [[ $? -eq 1 ]])
  if [[ -n $changed ]]; then
    head -n 5 <<<"$changed" >&2
    die "$name: $tree is incomplete or was changed; $repair"
  fi
}

# git_export <name> <target> [path...]: copies the pinned files into a fresh directory, for
# builds that write into their source tree.
git_export() {
  local name=$1 target=$2
  shift 2
  mkdir -p "$target"
  git -C "$dir/src/$name" archive HEAD "$@" | tar -x -C "$target"
}

# file_source <url> <sha256>: prints nothing; the verified file is dl/<basename>.
file_source() {
  local url=$1 sha256=$2 file=$dir/dl/${1##*/} actual
  if [[ ! -f $file ]]; then
    say "fetch ${url##*/}"
    mkdir -p "$dir/dl"
    run curl -fsSL --proto '=https' --proto-redir '=https' -o "$file.part" "$url" ||
      die "cannot fetch $url"
    mv "$file.part" "$file"
  fi
  actual=$(sha256sum "$file" | cut -d' ' -f1)
  [[ $actual == "$sha256" ]] ||
    die "${file##*/}: SHA-256 is $actual, expected $sha256; delete it and run again: rm $file"
}

# once <name> <function> <pin...>: runs the function unless <dir>/<name> was built from the
# same pins by the same recipe.
once() {
  local name=$1 recipe=$2 out=$dir/$1 pins stamp
  shift 2
  pins=$(printf '%s\n' "$@")
  stamp=$(printf '%s\n' "$pins"; declare -f "$recipe")
  if [[ -n $adopt ]]; then
    # An earlier recipe with the same pins counts: adopting never rebuilds.
    if [[ $(sed '/^build_[a-z0-9]* ()/,$d' "$out/.stamp") == "$pins" ]]; then
      printf '%s\n' "$stamp" >"$out/.stamp"
      say "$name: adopted"
    else
      say "$name: other pins, the next run rebuilds it"
    fi
    return
  fi
  if [[ -f $out/.stamp && $(<"$out/.stamp") == "$stamp" ]]; then
    say "$name: up to date"
    return
  fi
  say "$name: build"
  fresh "$out"
  mkdir -p "$dir/log"
  log=$dir/log/${name//\//-}.log
  run "$self" --recipe "$recipe" "$out" "$dir" "$jobs" >"$log" 2>&1
  log=
  printf '%s\n' "$stamp" >"$out/.stamp"
}

# adopt_dir: marks an installation that this script made before it had marker files. All of
# its entries must be known, and every peer in it must carry the stamp of a finished build.
adopt_dir() {
  local entry found=
  shopt -s nullglob dotglob
  for entry in "$dir"/*; do
    case ${entry##*/} in
      src | build | cache | check | dl | log | tools | .lock) ;;
      oai | ueransim | packetrusher | sionna) [[ -f $entry/.stamp ]] || die "no stamp in $entry" ;;
      *) die "$dir is not an installation of this script: unknown entry ${entry##*/}" ;;
    esac
  done
  for entry in "$dir"/{oai,ueransim,packetrusher,sionna}/.stamp "$dir"/tools/*/.stamp; do
    [[ -e $entry ]] || continue
    grep -qE '^build_[a-z0-9]+ \(\)' "$entry" || die "unknown stamp: $entry"
    found+=" ${entry%/.stamp}"
  done
  [[ -n $found ]] || die "$dir is not an installation of this script: no stamps"
  for entry in $found "$dir"/build/{asn1c,bzip2,python} "$dir"/check/*; do
    if [[ -d $entry && ! -L $entry ]]; then
      : >"$entry/$marker"
    fi
  done
  shopt -u nullglob dotglob
  : >"$dir/$marker"
}

# open_dir: creates or accepts the installation directory.
open_dir() {
  local parent=$dir
  while [[ ! -d $parent ]]; do
    parent=$(dirname "$parent")
  done
  if [[ $(git -C "$parent" rev-parse --is-inside-work-tree 2>/dev/null) == true ]]; then
    git -C "$parent" check-ignore -q "$dir" ||
      die "$dir is inside a git work tree and git does not ignore it"
  fi
  if is_marked "$dir"; then
    return
  elif [[ -n $adopt ]]; then
    [[ -d $dir ]] || die "nothing to adopt: $dir"
    adopt_dir
  elif [[ -d $dir && -n $(ls -A "$dir") ]]; then
    die "$dir is not empty and was not made by this script (-a adopts an old installation)"
  else
    mkdir -p "$dir"
    : >"$dir/$marker"
  fi
}

main() {
  local peer
  local peers=(oai ueransim packetrusher sionna open5gs free5gc)
  child='' log='' adopt=''
  dir=${GSTACK_PEERS_DIR:-}
  jobs=${GSTACK_PEERS_JOBS:-3}
  if [[ ${1:-} == --recipe ]]; then
    dir=$4 jobs=$5
    "$2" "$3"
    exit
  fi
  while getopts d:j:a option; do
    case $option in
      d) dir=$OPTARG ;;
      j) jobs=$OPTARG ;;
      a) adopt=1 ;;
      *) exit 2 ;;
    esac
  done
  shift $((OPTIND - 1))
  [[ $jobs =~ ^[1-9][0-9]*$ ]] || die "bad job count: $jobs"
  [[ $(uname -sm) == 'Linux x86_64' ]] || die "the pinned binaries are for Linux x86_64"
  resolve_dir "$dir"
  if [[ -n $adopt ]]; then
    [[ $# -eq 0 ]] || die "-a takes no peers"
  elif [[ $# -eq 0 ]]; then
    set -- "${peers[@]}"
  fi
  for peer in "$@"; do
    declare -F "peer_$peer" >/dev/null || die "unknown peer: $peer"
  done
  need git curl gcc g++ make tar sha256sum flock setsid pkill
  # A damaged src/<name>/.git must not make git work on a repository around the installation.
  unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE
  open_dir
  export GIT_CEILING_DIRECTORIES=$dir/src
  exec {err}>&2
  lock_dir
  mkdir -p "$dir"/{src,build,tools,cache}
  export CCACHE_DIR=$dir/cache/ccache
  trap on_exit EXIT
  trap 'exit 130' INT
  trap 'exit 143' TERM HUP
  if [[ -n $adopt ]]; then
    for peer in "${peers[@]}"; do
      if [[ -d $dir/$peer ]]; then
        set -- "$@" "$peer"
      fi
    done
  fi
  for peer in "$@"; do
    "peer_$peer"
  done
  say "done: $dir"
}

main "$@"
