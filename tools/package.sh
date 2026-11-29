#!/usr/bin/env bash
# Packs dist/n64.zip: one folder, .n64, holding the player, its q2app and the files it needs.
set -euo pipefail
cd "$(dirname "$0")/.."
dsrc="${DAEDALUS_SRC:-deps/daedalus}"
stage=dist/.n64
[ -f "$stage/q2-n64" ] || { echo "Build first (tools/build.sh)" >&2; exit 1; }
cp q2app "$stage/q2app"
cp "$dsrc/Data/roms.ini" "$stage/roms.ini"
mkdir -p "$stage/licenses"
cp COPYING "$stage/licenses/GPL-2.0.txt"
cp "$dsrc/copying.txt" "$stage/licenses/DaedalusX64-COPYING.txt"
cp src/SysQ2/FONT-LICENSE "$stage/licenses/Liberation-Fonts.txt"
(cd dist && rm -f n64.zip && zip -qX n64.zip .n64/q2app .n64/q2-n64 .n64/roms.ini .n64/licenses/*)
ls -l dist/n64.zip
