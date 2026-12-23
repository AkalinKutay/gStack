# Versions of the test peers. Sourced by fetch_peers.sh.
# Git sources are pinned by commit, archives by SHA-256; the comment names the upstream tag.
# shellcheck shell=bash disable=SC2034

# 2026.w51: the ZMQ radio (radio/zmq) is not in the v2.4.0 release.
OAI_URL=https://gitlab.eurecom.fr/oai/openairinterface5g.git
OAI_COMMIT=c5d3ed26ded26cf8ac46e47dc6d9afc807c6dc93

# asn1c and SIMDe: the commits that OAI names in cmake_targets/tools/build_helper.
ASN1C_URL=https://github.com/mouse07410/asn1c.git
ASN1C_COMMIT=940dd5fa9f3917913fd487b13dfddfacd0ded06e
SIMDE_URL=https://github.com/simd-everywhere/simde-no-tests.git
SIMDE_COMMIT=1c68d9ad60bf63f3fb527c4ee3b2319d828ffcc6

# v3.4.0
UERANSIM_URL=https://github.com/aligungr/UERANSIM.git
UERANSIM_COMMIT=29cfa8914d2db011ae7573fa09d06271928ccb95

# v2.0.0
PACKETRUSHER_URL=https://github.com/HewlettPackard/PacketRusher.git
PACKETRUSHER_COMMIT=6fef144296d4b1595e690a3d8e55c2a25407077b
PACKETRUSHER_VERSION=v2.0.0

# SHA-256 from https://go.dev/dl/?mode=json
GO_URL=https://go.dev/dl/go1.26.12.linux-amd64.tar.gz
GO_SHA256=625e6b3f7170876645a980a9c5813c1bba8b3182ba2d06f002b8dcbb599b9f1f

# v3.13.18: Sionna 2 needs Python 3.11 or later, Ubuntu 22.04 has 3.10.
PYTHON_URL=https://github.com/python/cpython.git
PYTHON_COMMIT=0d4bd512fc429e3d4eacdd113c975e161f21644d

# bzip2-1.0.8, linked into Python: torch imports networkx, which imports bz2.
BZIP2_URL=https://gitlab.com/bzip2/bzip2.git
BZIP2_COMMIT=6a8690fc8d26c815e798c588f796eabe9d684cf0

# v2.2.1; the packages are pinned in sionna-requirements.txt.
SIONNA_URL=https://github.com/NVlabs/sionna.git
SIONNA_COMMIT=e68f1b6bb891e72da4e1d5051030abc21e39364b

# v2.8.0, and the subprojects at the branches that its wrap files name
OPEN5GS_URL=https://github.com/open5gs/open5gs.git
OPEN5GS_COMMIT=157f611a530e292e40ec50f9d23f0ef5d4fcd6a6
FREEDIAMETER_URL=https://github.com/open5gs/freeDiameter.git
FREEDIAMETER_COMMIT=a109b92607ccc9e5f2b9c4cc1072ecabf0a7e1b2
LIBTINS_URL=https://github.com/open5gs/libtins.git
LIBTINS_COMMIT=bf22438172d269e6db70e27246dffd8e1f0b96e3
PROMETHEUS_URL=https://github.com/open5gs/prometheus-client-c.git
PROMETHEUS_COMMIT=a58ba25bf87a9b1b7c6be4e6f4c62047d620f402

# pkg-config module, then the Ubuntu packages that hold its development files. MicroHTTPD is
# not on a default system, so its library is unpacked with them.
UBUNTU_DEV=(
  "gnutls libgnutls28-dev nettle-dev libp11-kit-dev libtasn1-6-dev libidn2-dev libunistring-dev"
  "libgcrypt libgcrypt20-dev libgpg-error-dev"
  "libidn libidn-dev"
  "yaml-0.1 libyaml-dev"
  "libnghttp2 libnghttp2-dev"
  "libcurl libcurl4-gnutls-dev"
  "libmicrohttpd libmicrohttpd-dev libmicrohttpd12"
)

# 1.30.17
MONGOC_URL=https://github.com/mongodb/mongo-c-driver.git
MONGOC_COMMIT=0fe08e46860d53d4c9d3027157bfe58d82677348
MONGOC_VERSION=1.30.17

# SHA-256 from https://downloads.mongodb.org/current.json
MONGODB_URL=https://fastdl.mongodb.org/linux/mongodb-linux-x86_64-ubuntu2204-8.0.40.tgz
MONGODB_SHA256=c2ae5e16cecb334833ba4bd476fbad3e1b12c5bf2015fe0ce1328aed3364910d

# v4.3.0
FREE5GC_URL=https://github.com/free5gc/free5gc.git
FREE5GC_COMMIT=ab1280ed772ad1900a0c6c00ac4f7852eb9d491d
FREE5GC_VERSION=v4.3.0
FREE5GC_NFS=(nrf amf smf udr pcf udm nssf ausf chf nef upf)
