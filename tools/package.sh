#!/usr/bin/env bash
# Packs dist/n64.zip: one folder, .n64, holding the player, its q2app and the files it needs.
# Q2 Pod starts .n64/q2-n64, which is tools/q2-n64.sh: it runs the player, .n64/q2-n64.bin,
# and logs on the card how it started and ended.
set -euo pipefail
cd "$(dirname "$0")/.."
dsrc="${DAEDALUS_SRC:-deps/daedalus}"
[ -f dist/.n64/q2-n64 ] || { echo "Build first (tools/build.sh)" >&2; exit 1; }
pkg=dist/pkg
stage=$pkg/.n64
rm -rf "$pkg"
mkdir -p "$stage/licenses"
cp dist/.n64/q2-n64 "$stage/q2-n64.bin"
cp tools/q2-n64.sh "$stage/q2-n64"
chmod 755 "$stage/q2-n64" "$stage/q2-n64.bin"
cp q2app "$stage/q2app"
cp "$dsrc/Data/roms.ini" "$stage/roms.ini"
cp COPYING "$stage/licenses/GPL-2.0.txt"
cp "$dsrc/copying.txt" "$stage/licenses/DaedalusX64-COPYING.txt"
cp src/SysQ2/FONT-LICENSE "$stage/licenses/Liberation-Fonts.txt"
# The owner's boot intro, if this tree has one (see README, Boot intro).
[ -f intro/intro.q2v ] && cp intro/intro.q2v "$stage/intro.q2v"
rm -f dist/n64.zip
(cd "$pkg" && zip -qrX ../n64.zip .n64)
ls -l dist/n64.zip
