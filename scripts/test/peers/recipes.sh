# How each peer is built. Sourced by fetch_peers.sh, which runs every build_* function in a
# session of its own; peer_* functions fetch the sources and call the builds in order.
# shellcheck shell=bash disable=SC2154

build_asn1c() {
  local out=$1 tree=$dir/build/asn1c
  fresh "$tree"
  git_export asn1c "$tree"
  cd "$tree"
  autoreconf -i
  CFLAGS='-O2 -fno-strict-aliasing' ./configure --prefix="$out"
  make -j "$jobs"
  make install
}

build_simde() {
  git_export simde "$1/simde"
}

# CPM would download a missing package without a digest; it only reports an error for
# LOCAL_PACKAGES_ONLY and goes on, so FetchContent is disconnected too.
# The targets of phy.md 8.1. Programs load their modules by name; OAI's own RPATH names the
# build directory, so $ORIGIN goes before it and the installed modules are used.
build_oai() {
  local out=$1 tree=$dir/build/oai program
  local programs=(nr-uesoftmodem nr_pucchsim nr_dlsim nr_ulsim nr_pbchsim nr_prachsim
    ldpctest polartest smallblocktest)
  local modules=(oai_zmqdevif params_libconfig params_yaml dfts ldpc)
  # Ninja reads $$ as $, CMake passes \$ through; the linker must see $ORIGIN.
  local origin='-Wl,-rpath,\$ORIGIN'
  # -I puts the pinned SIMDe before any copy in /usr/include.
  cmake -G Ninja -S "$dir/src/oai" -B "$tree" \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_C_FLAGS="-I$dir/tools/simde" -DCMAKE_CXX_FLAGS="-I$dir/tools/simde" \
    -DCMAKE_EXE_LINKER_FLAGS="$origin" -DCMAKE_MODULE_LINKER_FLAGS="$origin" \
    -DCMAKE_SHARED_LINKER_FLAGS="$origin" \
    -DASN1C_EXEC="$dir/tools/asn1c/bin/asn1c" \
    -DCPM_SOURCE_CACHE="$dir/cache/cpm" \
    -DCPM_LOCAL_PACKAGES_ONLY=ON -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
    -DOAI_ZMQ=ON
  ninja -C "$tree" -j "$jobs" "${programs[@]}" "${modules[@]}"
  for program in "${programs[@]}"; do
    install -m 755 "$tree/$program" "$out/"
  done
  install -m 755 "$tree"/lib*.so "$out/"
}

build_ueransim() {
  local out=$1 tree=$dir/build/ueransim
  cmake -G Ninja -S "$dir/src/ueransim" -B "$tree" -DCMAKE_BUILD_TYPE=Release
  ninja -C "$tree" -j "$jobs"
  (cd "$tree" && ctest --output-on-failure --no-tests=error)
  install -m 755 "$tree"/{nr-gnb,nr-ue,nr-cli,libdevbnd.so} \
    "$dir/src/ueransim/tools/nr-binder" "$out/"
  cp -r "$dir/src/ueransim/config" "$out/"
}

build_go() {
  tar -xzf "$dir/dl/${GO_URL##*/}" -C "$1" --strip-components=1
}

# Modules come from their own repositories and must match the go.sum of the pinned commit.
build_packetrusher() {
  local out=$1
  cd "$dir/src/packetrusher"
  unset GOROOT
  export PATH=$dir/tools/go/bin:$PATH GOENV=off GOTOOLCHAIN=local GOFLAGS=-mod=readonly \
    GOPROXY=direct GOSUMDB=off GOPATH=$dir/cache/go GOCACHE=$dir/cache/go-build CGO_ENABLED=0
  go build -p "$jobs" -trimpath -ldflags "-X main.version=$PACKETRUSHER_VERSION" \
    -o "$out/packetrusher" ./cmd
  # The end-to-end test of the tunnel backends; check_peers.sh runs it.
  go test -c -p "$jobs" -trimpath -o "$out/tunnel.test" \
    ./internal/control_test_engine/ue/gtp/service
  cp -r config "$out/"
}

build_bzip2() {
  local out=$1
  fresh "$dir/build/bzip2"
  git_export bzip2 "$dir/build/bzip2"
  cd "$dir/build/bzip2"
  make -j "$jobs" CFLAGS='-O2 -fPIC -D_FILE_OFFSET_BITS=64' libbz2.a
  install -m 644 bzlib.h libbz2.a "$out/"
}

build_python() {
  local out=$1 tree=$dir/build/python
  fresh "$tree"
  cd "$tree"
  BZIP2_CFLAGS=-I$dir/tools/bzip2 BZIP2_LIBS=$dir/tools/bzip2/libbz2.a \
    "$dir/src/python/configure" --prefix="$out" --with-ensurepip=install
  make -j "$jobs"
  make install
}

# The package without the ray tracer: gStack uses only sionna.phy.
build_sionna() {
  local out=$1
  git_export sionna "$out" test
  "$dir/tools/python/bin/python3" -m venv "$out/venv"
  "$out/venv/bin/python" -I -m pip --isolated --disable-pip-version-check \
    --cache-dir "$dir/cache/pip" install --index-url https://pypi.org/simple \
    --require-hashes --only-binary :all: -r "$here/sionna-requirements.txt"
}

peer_oai() {
  need cmake ninja autoreconf libtoolize bison flex pkg-config
  need_lib libzmq libconfig libsctp openssl blas yaml-cpp
  git_source asn1c "$ASN1C_URL" "$ASN1C_COMMIT"
  git_source simde "$SIMDE_URL" "$SIMDE_COMMIT"
  git_source oai "$OAI_URL" "$OAI_COMMIT"
  once tools/asn1c build_asn1c "$ASN1C_COMMIT"
  once tools/simde build_simde "$SIMDE_COMMIT"
  once oai build_oai "$OAI_COMMIT" "$ASN1C_COMMIT" "$SIMDE_COMMIT"
}

peer_ueransim() {
  need cmake ninja
  need_lib libsctp
  git_source ueransim "$UERANSIM_URL" "$UERANSIM_COMMIT"
  once ueransim build_ueransim "$UERANSIM_COMMIT"
}

peer_packetrusher() {
  git_source packetrusher "$PACKETRUSHER_URL" "$PACKETRUSHER_COMMIT"
  file_source "$GO_URL" "$GO_SHA256"
  once tools/go build_go "$GO_SHA256"
  once packetrusher build_packetrusher "$PACKETRUSHER_COMMIT" "$GO_SHA256"
}

peer_sionna() {
  need_lib openssl libffi zlib
  git_source bzip2 "$BZIP2_URL" "$BZIP2_COMMIT"
  git_source python "$PYTHON_URL" "$PYTHON_COMMIT"
  git_source sionna "$SIONNA_URL" "$SIONNA_COMMIT"
  once tools/bzip2 build_bzip2 "$BZIP2_COMMIT"
  once tools/python build_python "$PYTHON_COMMIT" "$BZIP2_COMMIT"
  once sionna build_sionna "$SIONNA_COMMIT" "$PYTHON_COMMIT" "$BZIP2_COMMIT" \
    "$(sha256sum <"$here/sionna-requirements.txt")"
}

# ubuntu_missing: Ubuntu packages with the development files that Open5GS needs and the system
# lacks (pkg-config decides).
ubuntu_missing() {
  local group
  for group in "${UBUNTU_DEV[@]}"; do
    # shellcheck disable=SC2086
    set -- $group
    pkg-config --exists "$1" || printf '%s\n' "${@:2}"
  done
}

# Unpacks development packages from the signed Ubuntu archive; nothing is installed. The
# headers must belong to the libraries that the system runs, hence the version check.
build_ubuntudev() {
  local out=$1 lib=$1/usr/lib/x86_64-linux-gnu
  local package version sha256 uri file name exact found link
  cd "$dir/dl"
  for package in $(ubuntu_missing); do
    version=$(apt-cache show --no-all-versions "$package" | sed -n 's/^Version: //p')
    sha256=$(apt-cache show "$package=$version" | sed -n 's/^SHA256: //p' | head -n 1)
    while read -r name exact; do
      found=$(dpkg-query -W -f='${Version}' "$name" 2>/dev/null || true)
      [[ -z $found || $found == "$exact" ]] ||
        die "$package $version needs $name $exact, installed is $found"
    done < <(apt-cache show "$package=$version" | sed -n 's/^Depends: //p' | tr ',' '\n' |
      sed -nE 's/^ *([^ ]+) \(= ([^)]+)\).*/\1 \2/p')
    read -r uri file _ < <(apt-get download --print-uris "$package=$version")
    [[ $uri =~ ^\'https?://([a-z0-9.-]+\.)?ubuntu\.com/ ]] ||
      die "$package is not from the Ubuntu archive: $uri"
    apt-get download -qq "$package=$version"
    [[ $(sha256sum "$file" | cut -d' ' -f1) == "$sha256" ]] || die "wrong SHA-256: $dir/dl/$file"
    dpkg-deb -x "$file" "$out"
    echo "$package $version $sha256" | tee -a "$out/packages"
  done
  sed -i "s#/usr#$out/usr#g" "$lib"/pkgconfig/*.pc
  # The packages link to the installed libraries, which are not below this directory.
  for link in "$lib"/*.so; do
    if [[ ! -e $link ]]; then
      file=/usr/lib/x86_64-linux-gnu/$(basename "$(readlink "$link")")
      rm "$link"
      [[ ! -e $file ]] || ln -s "$file" "$link"
    fi
  done
}

build_mongodb() {
  tar -xzf "$dir/dl/${MONGODB_URL##*/}" -C "$1" --strip-components=1 --wildcards '*/bin/mongod'
}

build_mongoc() {
  local out=$1 tree=$dir/build/mongoc
  cmake -G Ninja -S "$dir/src/mongoc" -B "$tree" -DBUILD_VERSION="$MONGOC_VERSION" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$out" -DCMAKE_INSTALL_LIBDIR=lib \
    -DFETCHCONTENT_FULLY_DISCONNECTED=ON -DENABLE_TESTS=OFF -DENABLE_EXAMPLES=OFF \
    -DENABLE_STATIC=OFF -DENABLE_SASL=OFF -DENABLE_SNAPPY=OFF -DENABLE_ZSTD=OFF \
    -DENABLE_CLIENT_SIDE_ENCRYPTION=OFF -DENABLE_MONGODB_AWS_AUTH=OFF
  ninja -C "$tree" -j "$jobs" install
}

build_coretools() {
  python3 -m venv "$1/venv"
  "$1/venv/bin/python" -I -m pip --isolated --disable-pip-version-check \
    --cache-dir "$dir/cache/pip" install --index-url https://pypi.org/simple \
    --require-hashes --only-binary :all: -r "$here/core-requirements.txt"
}

# Meson would clone the subprojects from moving branches: the pinned copies are put in place
# and downloads are off.
build_open5gs() {
  local out=$1 tree=$dir/build/open5gs ubuntu=$dir/tools/ubuntudev/usr
  local lib=$ubuntu/lib/x86_64-linux-gnu mongoc=$dir/tools/mongoc/lib
  fresh "$tree"
  git_export open5gs "$tree/src"
  git_export freediameter "$tree/src/subprojects/freeDiameter"
  git_export libtins "$tree/src/subprojects/libtins"
  git_export prometheus "$tree/src/subprojects/prometheus-client-c"
  export PATH=$dir/tools/coretools/venv/bin:$PATH PKG_CONFIG_PATH=$lib/pkgconfig:$mongoc/pkgconfig \
    CPPFLAGS="-I$ubuntu/include -I$ubuntu/include/x86_64-linux-gnu" \
    LDFLAGS="-L$lib -Wl,-rpath,$lib:$mongoc" \
    CXXFLAGS=-Wno-error=array-bounds # libtins sets -Werror; GCC 11 warns at -O2
  meson setup "$tree/build" "$tree/src" --prefix="$out" --libdir=lib \
    --buildtype=debugoptimized --wrap-mode=nodownload
  ninja -C "$tree/build" -j "$jobs"
  meson install -C "$tree/build" --no-rebuild
}

# The functions that run.sh of free5GC starts by default, and the UPF.
build_free5gc() {
  local out=$1 nf
  unset GOROOT
  export PATH=$dir/tools/go/bin:$PATH GOENV=off GOTOOLCHAIN=local GOFLAGS=-mod=readonly \
    GOPROXY=direct GOSUMDB=off GOPATH=$dir/cache/go GOCACHE=$dir/cache/go-build CGO_ENABLED=0
  for nf in "${FREE5GC_NFS[@]}"; do
    cd "$dir/src/free5gc-$nf/cmd"
    go build -p "$jobs" -trimpath \
      -ldflags "-X github.com/free5gc/util/version.VERSION=$FREE5GC_VERSION" \
      -o "$out/bin/$nf" main.go
  done
  cp -r "$dir/src/free5gc"/{config,cert} "$out/"
}

peer_mongodb() {
  file_source "$MONGODB_URL" "$MONGODB_SHA256"
  once tools/mongodb build_mongodb "$MONGODB_SHA256"
  once tools/coretools build_coretools "$(sha256sum <"$here/core-requirements.txt")"
}

peer_open5gs() {
  local missing
  need cmake ninja bison flex pkg-config python3
  need_lib libsctp openssl talloc zlib
  peer_mongodb
  missing=$(ubuntu_missing | tr '\n' ' ')
  if [[ -n $missing ]]; then
    need apt-get apt-cache dpkg-deb dpkg-query
    once tools/ubuntudev build_ubuntudev "$missing"
  fi
  git_source mongoc "$MONGOC_URL" "$MONGOC_COMMIT"
  git_source open5gs "$OPEN5GS_URL" "$OPEN5GS_COMMIT"
  git_source freediameter "$FREEDIAMETER_URL" "$FREEDIAMETER_COMMIT"
  git_source libtins "$LIBTINS_URL" "$LIBTINS_COMMIT"
  git_source prometheus "$PROMETHEUS_URL" "$PROMETHEUS_COMMIT"
  once tools/mongoc build_mongoc "$MONGOC_COMMIT"
  once open5gs build_open5gs "$OPEN5GS_COMMIT" "$FREEDIAMETER_COMMIT" "$LIBTINS_COMMIT" \
    "$PROMETHEUS_COMMIT" "$MONGOC_COMMIT" "$missing"
}

# The free5GC commit names the commit of every function.
peer_free5gc() {
  local nf name url commit
  peer_mongodb
  file_source "$GO_URL" "$GO_SHA256"
  once tools/go build_go "$GO_SHA256"
  git_source free5gc "$FREE5GC_URL" "$FREE5GC_COMMIT"
  for nf in "${FREE5GC_NFS[@]}"; do
    name=$(git config -f "$dir/src/free5gc/.gitmodules" --get-regexp '\.path$' "/$nf\$" |
      sed 's/\.path .*//')
    url=$(git config -f "$dir/src/free5gc/.gitmodules" "$name.url")
    commit=$(git -C "$dir/src/free5gc" rev-parse "HEAD:NFs/$nf")
    git_source "free5gc-$nf" "$url" "$commit"
  done
  once free5gc build_free5gc "$FREE5GC_COMMIT" "$GO_SHA256" "${FREE5GC_NFS[*]}"
}
