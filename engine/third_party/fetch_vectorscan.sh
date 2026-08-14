#!/usr/bin/env bash
# ─────────────────────────────────────────────────────────────────────────────
# fetch_vectorscan.sh — no-root bootstrap of a static Hyperscan-API library
# (Vectorscan fork) for the run-bench-hyperscan baseline.
#
# Everything is fetched, built, and installed UNDER engine/third_party/hs/ —
# nothing touches the system, no sudo needed. Run once per machine (needs
# network + a C/C++17 compiler + cmake; ragel and boost are fetched and built
# locally precisely because a locked-down box won't have them).
#
#   third_party/hs/downloads/   fetched tarballs (kept for offline re-runs)
#   third_party/hs/src/         vectorscan (pinned tag), ragel, boost headers
#   third_party/hs/build/       cmake build tree
#   third_party/hs/{include,lib,bin}   the installed prefix the bench links
#
# The library is built as a STATIC lib with FAT_RUNTIME=ON (x86): one binary
# carries SSSE3→AVX2→AVX-512(+VBMI) code paths and dispatches per-CPU at
# runtime — the Hyperscan analog of the engine's Highway target dispatch — so
# the same build serves this machine and the AVX-512 bench box. Override with
# FAT_RUNTIME=OFF (plus vectorscan's native tuning) or JOBS=n if needed.
#
# For a machine with NO network: run this script on a connected machine first,
# then copy the whole repo tree (third_party/hs/downloads+src suffice; the
# script rebuilds the rest) — building from source on the target machine avoids
# all glibc/toolchain compatibility questions.
# ─────────────────────────────────────────────────────────────────────────────
set -euo pipefail
cd "$(dirname "$0")"

VS_TAG=vectorscan/5.4.12
VS_URL=https://github.com/VectorCamp/vectorscan.git
RAGEL=ragel-6.10
RAGEL_URL=https://www.colm.net/files/ragel/$RAGEL.tar.gz
BOOST=boost_1_83_0
BOOST_URL=https://archives.boost.io/release/1.83.0/source/$BOOST.tar.gz

JOBS=${JOBS:-$(nproc 2>/dev/null || echo 4)}
FAT=${FAT_RUNTIME:-ON}
PREFIX="$(pwd)/hs"

mkdir -p hs/downloads hs/src

fetch() {  # fetch <url> <dest> — curl or wget, whichever exists
    [ -f "$2" ] && return 0
    echo "── fetching $1"
    if command -v curl >/dev/null 2>&1; then curl -fL --retry 3 -o "$2" "$1"
    else wget -O "$2" "$1"; fi
}

# ── 1. vectorscan source, shallow at the pinned tag ──────────────────────────
if [ ! -d hs/src/vectorscan ]; then
    echo "── cloning vectorscan ($VS_TAG)"
    git clone --depth 1 --branch "$VS_TAG" "$VS_URL" hs/src/vectorscan
fi

# ── 2. ragel (build-time parser generator; almost never preinstalled) ────────
if [ ! -x "$PREFIX/bin/ragel" ]; then
    fetch "$RAGEL_URL" "hs/downloads/$RAGEL.tar.gz"
    rm -rf "hs/src/$RAGEL"
    tar -xzf "hs/downloads/$RAGEL.tar.gz" -C hs/src
    echo "── building ragel (local prefix, ~1 min)"
    # gnu++14: ragel 6.10 predates C++17's removal of `register`
    ( cd "hs/src/$RAGEL" &&
      ./configure --prefix="$PREFIX" CXXFLAGS="-O2 -std=gnu++14" >config.log &&
      make -j"$JOBS" >build.log 2>&1 &&
      make install >>build.log 2>&1 )
fi

# ── 3. boost (headers only — nothing is compiled or installed from it) ───────
if [ ! -d "hs/src/$BOOST/boost" ]; then
    fetch "$BOOST_URL" "hs/downloads/$BOOST.tar.gz"
    echo "── unpacking boost headers"
    tar -xzf "hs/downloads/$BOOST.tar.gz" -C hs/src "$BOOST/boost"
fi
# vectorscan's documented header-only route: boost/ visible inside its include/
[ -e hs/src/vectorscan/include/boost ] ||
    ln -s "../../$BOOST/boost" hs/src/vectorscan/include/boost

# ── 4. configure + build + install the static library ────────────────────────
echo "── configuring vectorscan (FAT_RUNTIME=$FAT)"
PATH="$PREFIX/bin:$PATH" cmake -S hs/src/vectorscan -B hs/build \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$PREFIX" \
    -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
    -DBOOST_ROOT="$(pwd)/hs/src/$BOOST" \
    -DFAT_RUNTIME="$FAT" \
    -DBUILD_AVX2=ON -DBUILD_AVX512=ON -DBUILD_AVX512VBMI=ON \
    -DBUILD_STATIC_LIBS=ON -DBUILD_SHARED_LIBS=OFF \
    -DBUILD_EXAMPLES=OFF -DBUILD_BENCHMARKS=OFF -DBUILD_UNIT=OFF \
    -DBUILD_DOC=OFF -DBUILD_TOOLS=OFF -DBUILD_CHIMERA=OFF

echo "── building vectorscan (-j$JOBS; several minutes for the fat runtime)"
cmake --build hs/build -j"$JOBS"
cmake --install hs/build >/dev/null

echo
echo "OK: $(ls "$PREFIX"/lib/libhs.a) installed."
echo "    headers: $PREFIX/include/hs/"
echo "    now run: make run-bench-hyperscan"
