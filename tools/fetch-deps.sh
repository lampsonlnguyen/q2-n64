#!/usr/bin/env bash
# Fetches the pinned sources the player builds from into deps/ and applies the Q2 patch.
#   bash tools/fetch-deps.sh
set -euo pipefail
cd "$(dirname "$0")/.."
DAEDALUS_REV=580c0c409358db332149fc2903c610449434f8fc   # DaedalusX64/daedalus, 2026-10-10
mkdir -p deps
if [ ! -d deps/daedalus/.git ]; then
    git init -q deps/daedalus
    git -C deps/daedalus fetch -q --depth 1 https://github.com/DaedalusX64/daedalus "$DAEDALUS_REV"
    git -C deps/daedalus checkout -q FETCH_HEAD
    git -C deps/daedalus apply "$PWD/patches/daedalus-q2.patch"
fi
[ -d deps/glm ] || git clone -q --depth 1 --branch 1.0.1 https://github.com/g-truc/glm deps/glm
# Headers only: the Q2's firmware ships libz.so.1 (zlib 1.2.11).
[ -d deps/zlib ] || git clone -q --depth 1 --branch v1.2.11 https://github.com/madler/zlib deps/zlib
echo "deps ready"
