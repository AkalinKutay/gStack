#!/usr/bin/env bash
# Loads the kernel's SCTP on a CI runner; common_sctp_test cannot run without it. The kernels of the
# runners come without their less common modules, which are in a package of their own.
set -euo pipefail

kernel=$(uname -r)
package=linux-modules-extra-$kernel
if sudo modprobe sctp; then
  exit 0
fi
if sudo apt-get install -y --no-install-recommends "$package" && sudo modprobe sctp; then
  exit 0
fi
echo "::error::no SCTP module for kernel $kernel, neither installed nor in $package"
exit 1
