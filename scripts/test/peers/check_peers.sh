#!/usr/bin/env bash
# check_peers.sh [-d <dir>] [peer...]
# Starts every program that fetch_peers.sh built, each peer in its own user and network
# namespace (unshare -Urn), and checks that it does its first real step. A PID namespace and a
# time limit make sure that nothing survives the check.
#   -d  installation directory (default: $GSTACK_PEERS_DIR)
# Program output is in <dir>/check/<peer>/.
set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
limit=180 # seconds for one peer
# shellcheck source=common.sh
source "$here/common.sh"

ok() { echo "ok      $*"; }

fail() {
  echo "FAILED  $*"
  failed=1
}

# expect <what> <pattern> <file> [seconds]: waits until the program printed the pattern.
expect() {
  local what=$1 pattern=$2 file=$3 left=$((${4:-10} * 10))
  until grep -qsE -- "$pattern" "$file"; do
    if ((left-- == 0)); then
      fail "$what: no '$pattern' in $PWD/$file"
      return
    fi
    sleep 0.1
  done
  ok "$what: $(grep -m1 -oE -- "$pattern" "$file")"
}

# finish <what> <pid> <file>: the background program must succeed.
finish() {
  if wait "$2"; then
    ok "$1: $(tail -n 1 "$3")"
  else
    fail "$1: $(tail -n 1 "$3")"
  fi
}

# passes <what> <pattern> <log> <command...>: status 0 and the pattern in the output.
passes() {
  local what=$1 pattern=$2 log=$3 status=0
  shift 3
  "$@" >"$log" 2>&1 || status=$?
  if ((status != 0)); then
    fail "$what: status $status, see $PWD/$log"
  elif ! grep -qE -- "$pattern" "$log"; then
    fail "$what: no '$pattern' in $PWD/$log"
  else
    ok "$what: $(grep -E -- "$pattern" "$log" | tail -n 1)"
  fi
}

# no_errors <what> <log>: the last SNR point must have a block error rate of 0. The status of
# these programs does not say so.
no_errors() {
  local what=$1 log=$2 last
  last=$(grep -E 'BLER' "$log" | tail -n 1)
  if [[ $last =~ BLER[=\ ]+0\.0+([^0-9]|$) ]]; then
    ok "$what: $last"
  else
    fail "$what: block errors at the last SNR: '$last'"
  fi
}

# Root of a user namespace holds CAP_SYS_NICE, and nrUE then asks for real-time threads: it
# aborts where RLIMIT_RTPRIO is 0 and preempts everything else at priority 97 where it is not.
without_rt() { setpriv --bounding-set -sys_nice --inh-caps -sys_nice "$@"; }

check_oai() {
  local bin=$dir/oai
  "$here/peer_stub.py" --timeout "$limit" zmq 4556 >radio.log 2>&1 &
  expect "ZMQ radio stub" 'listening' radio.log
  # n78, 20 MHz, 23.04 MS/s
  without_rt stdbuf -oL "$bin/nr-uesoftmodem" \
    -r 51 --numerology 1 --band 78 -C 3619200000 --ssb 186 -E \
    --device.name oai_zmqdevif --loader.shlibpath "$bin" \
    --zmq.[0].tx_channels tcp://127.0.0.1:4557 --zmq.[0].rx_channels tcp://127.0.0.1:4556 \
    >nrue.log 2>&1 &
  expect "nr-uesoftmodem" '\[ZMQ\] TX socket for antenna 0 bound to [^ ]*' nrue.log 30
  expect "nr-uesoftmodem, samples" 'both ways: .*' radio.log 30
  # nrUE discards 100 frames before its first cell search; the noise has no cell.
  expect "nr-uesoftmodem" 'Starting sync detection' nrue.log 30
  expect "nr-uesoftmodem" 'synch Failed' nrue.log 30
  pkill -KILL -f "$bin/nr-uesoftmodem" || true

  passes "nr_pucchsim, format 1" "test OK" pucchsim.log \
    "$bin/nr_pucchsim" -R 106 -i 4 -P 1 -b 1 -B 0 -s 0 -n 100
  passes "nr_dlsim" "test OK" dlsim.log "$bin/nr_dlsim" -n 10 -s 30 -e 9 -R 106 -b 106
  passes "nr_ulsim" "test OK" ulsim.log "$bin/nr_ulsim" -n 10 -s 20 -m 9 -R 106 -r 106
  passes "nr_pbchsim" "test OK" pbchsim.log "$bin/nr_pbchsim" -s -11 -S -8 -n 30 -R 106 -N 2
  passes "nr_prachsim, format A2" "test OK" prachsim.log \
    "$bin/nr_prachsim" -a -s -30 -n 300 -p 63 -R 106
  passes "ldpctest" "Decoding time mean" ldpctest.log "$bin/ldpctest" -l 8448 -s 10 -n 100
  no_errors "ldpctest" ldpctest.log
  passes "polartest" "BLER=" polartest.log "$bin/polartest" -q -s -10 -f 0
  no_errors "polartest" polartest.log
  passes "smallblocktest" "BLER=" smallblocktest.log \
    "$bin/smallblocktest" -l 3 -s -4 -d 1 -i 10000
  no_errors "smallblocktest" smallblocktest.log
}

# private_table: hides the host's table of UERANSIM processes. nr-cli deletes the entries of
# processes that it does not see, and this PID namespace hides those of the host.
private_table() {
  local table=/tmp/UERANSIM.proc-table
  [[ -d $table ]] || mkdir -m 777 "$table"
  mount -t tmpfs -o mode=777 tmpfs "$table"
}

check_ueransim() {
  local bin=$dir/ueransim stub
  private_table
  "$here/peer_stub.py" amf 127.0.0.5 >amf.log 2>&1 &
  stub=$!
  expect "AMF stub" 'listening' amf.log
  "$bin/nr-gnb" -c "$bin/config/open5gs-gnb.yaml" >gnb.log 2>&1 &
  "$bin/nr-ue" -c "$bin/config/open5gs-ue.yaml" >ue.log 2>&1 &
  finish "nr-gnb, NG Setup Request" "$stub" amf.log
  expect "nr-ue" 'UE switches to state .*SEARCH[^ ]*' ue.log
  "$bin/nr-cli" --dump >cli.log 2>&1 || true
  expect "nr-cli" 'imsi-999700000000001' cli.log
  expect "nr-cli" 'UERANSIM-gnb-999-70-1' cli.log
}

check_packetrusher() {
  local bin=$dir/packetrusher stub
  "$here/peer_stub.py" amf 127.0.0.1 >amf.log 2>&1 &
  stub=$!
  expect "AMF stub" 'listening' amf.log
  "$bin/packetrusher" --config "$bin/config/config.yml" --tunnel-backend userspace gnb \
    >gnb.log 2>&1 &
  finish "packetrusher, NG Setup Request" "$stub" amf.log
  PACKETRUSHER_TUN_TEST=1 passes "packetrusher, userspace GTP-U tunnel" \
    "PASS: TestTunnelEndToEnd/userspace/VRF" tunnel.log \
    "$bin/tunnel.test" -test.v -test.run '^TestTunnelEndToEnd$/^userspace$'
}

check_sionna() {
  passes "sionna.phy" "transport blocks match" sionna.log \
    "$dir/sionna/venv/bin/python" -I "$here/check_sionna.py" \
    "$dir/sionna/test"
}

# start_mongodb: an empty database in the check directory, for this namespace only.
start_mongodb() {
  mkdir db
  "$dir/tools/mongodb/bin/mongod" --dbpath db --bind_ip 127.0.0.1 --nounixsocket \
    --wiredTigerCacheSizeGB 0.25 >mongod.log 2>&1 &
  passes "mongod" "MongoDB" ready.log "${core_db[@]}" ready
}

# The whole path: registration and a PDU session of a UERANSIM UE.
check_open5gs() {
  local bin=$dir/open5gs/bin etc=$dir/open5gs/etc/open5gs ran=$dir/ueransim nf
  start_mongodb
  passes "subscriber" "added" subscriber.log "${core_db[@]}" subscriber
  ip tuntap add name ogstun mode tun
  ip addr add 10.45.0.1/16 dev ogstun
  ip link set ogstun up
  for nf in nrf scp udr udm ausf pcf bsf nssf smf upf amf; do
    "$bin/open5gs-${nf}d" -c "$etc/$nf.yaml" -l "$PWD/$nf.log" >"$nf.out" 2>&1 &
  done
  for nf in nrf scp udr udm ausf pcf bsf nssf smf upf amf; do
    expect "open5gs-${nf}d" 'initialize\.\.\.done' "$nf.log"
  done
  expect "smf and upf" 'PFCP associated.*' upf.log
  private_table
  "$ran/nr-gnb" -c "$ran/config/open5gs-gnb.yaml" >gnb.log 2>&1 &
  expect "gNB" 'NG Setup procedure is successful' gnb.log
  # nr-ue adds its routing table to this file: it gets a copy.
  cp /etc/iproute2/rt_tables .
  mount --bind rt_tables /etc/iproute2/rt_tables
  "$ran/nr-ue" -c "$ran/config/open5gs-ue.yaml" >ue.log 2>&1 &
  expect "UE" 'Initial Registration is successful' ue.log 20
  expect "UE" 'TUN interface\[uesimtun0, [0-9.]*\] is up' ue.log 20
}

# Without its UPF: that one accepts only the gtp5g kernel module, which root has to load.
check_free5gc() {
  local bin=$dir/free5gc/bin here_=$PWD nf
  start_mongodb
  export GIN_MODE=release
  for nf in nrf amf smf udr pcf udm nssf ausf chf nef; do
    # The configuration names the certificates relative to the installation.
    (cd "$dir/free5gc" && exec "$bin/$nf" -c "config/${nf}cfg.yaml" -l "$here_/$nf.log") \
      >"$nf.out" 2>&1 &
    [[ $nf != nrf ]] || sleep 1
  done
  passes "free5GC functions" "registered" functions.log \
    "${core_db[@]}" functions AMF SMF UDR PCF UDM NSSF AUSF CHF NEF
  sed 's/address: 127.0.0.1$/address: 127.0.0.18/' "$dir/ueransim/config/free5gc-gnb.yaml" >gnb.yaml
  private_table
  "$dir/ueransim/nr-gnb" -c gnb.yaml >gnb.log 2>&1 &
  expect "gNB" 'NG Setup procedure is successful' gnb.log
  if [[ -d /sys/module/gtp5g ]]; then
    (cd "$dir/free5gc" && exec "$bin/upf" -c config/upfcfg.yaml) >upf.out 2>&1 &
    expect "upf" 'UPF started' upf.out
  else
    (cd "$dir/free5gc" && timeout 10 "$bin/upf" -c config/upfcfg.yaml) >upf.out 2>&1 || true
    # Its failure path races with a goroutine: it reports the error or crashes on nil.
    expect "upf stops without gtp5g, as expected" \
      'open Gtp5g: .*not supported|forwarder\.NewDriver' upf.out 1
  fi
}

inside() {
  local peer=$1
  failed=0
  core_db=("$dir/tools/coretools/venv/bin/python" -I "$here/core_db.py")
  ip link set lo up
  fresh "$dir/check/$peer"
  cd "$dir/check/$peer"
  "check_$peer"
  exit "$failed"
}

main() {
  local peer status=0
  child=
  dir=${GSTACK_PEERS_DIR:-}
  if [[ ${1:-} == --inside ]]; then
    inside "$2"
  fi
  while getopts d: option; do
    case $option in
      d) dir=$OPTARG ;;
      *) exit 2 ;;
    esac
  done
  shift $((OPTIND - 1))
  resolve_dir "$dir"
  is_marked "$dir" || die "$dir was not made by fetch_peers.sh"
  lock_dir
  if [[ $# -eq 0 ]]; then
    set -- oai ueransim packetrusher sionna open5gs free5gc
  fi
  # Killing unshare kills the first process of the PID namespace, and with it all others.
  trap '[[ -z $child ]] || kill -KILL "$child" 2>/dev/null || true' EXIT
  for peer in "$@"; do
    declare -F "check_$peer" >/dev/null || die "unknown peer: $peer"
    [[ -f $dir/$peer/.stamp ]] || die "$peer is not built: run fetch_peers.sh"
    if [[ $peer == open5gs || $peer == free5gc ]]; then
      [[ -f $dir/ueransim/.stamp ]] || die "the check of $peer needs ueransim: run fetch_peers.sh"
    fi
    echo "== $peer"
    GSTACK_PEERS_DIR=$dir unshare -Urn --pid --fork --kill-child --mount-proc \
      timeout --kill-after=5 "$limit" "$here/check_peers.sh" --inside "$peer" {lock}>&- &
    child=$!
    wait "$child" || status=1
    child=''
  done
  exit "$status"
}

main "$@"
